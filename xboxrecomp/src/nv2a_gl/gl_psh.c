/*
 * gl_psh.c -- NV2A texture shader + register combiners as a GLSL fragment
 * shader.
 *
 * The register values are the XDK's pixel-shader tokens, which D3D writes to
 * the combiner registers unchanged, so the encoding is the XDK's:
 *
 *   input byte (ICW, final CW0/CW1): reg[3:0] | ALPHA 0x10 | mapping[7:5]
 *   colour/alpha OCW:  CD dst[3:0] AB dst[7:4] SUM dst[11:8]
 *                      CD_DOT 12, AB_DOT 13, MUX 14, scale/bias [17:15],
 *                      CD_BLUE_TO_ALPHA 18, AB_BLUE_TO_ALPHA 19
 *   CONTROL:           stage count [7:0], MUX_MSB 8, UNIQUE_C0 12, UNIQUE_C1 16
 *   final CW1:         E, F, G bytes; CLAMP_SUM 0x80, COMPLEMENT_V1 0x40,
 *                      COMPLEMENT_R0 0x20 in the low byte
 *   SHADER_STAGE_PROGRAM: 5 bits per texture stage (PS_TEXTUREMODES)
 *
 * Registers: 0 zero, 1 C0, 2 C1, 3 fog, 4 V0 (diffuse), 5 V1 (specular),
 * 8-11 T0-T3, 12 R0, 13 R1, and for the final combiner only 14 V1R0_SUM and
 * 15 EF_PROD. R0.a starts as T0.a.
 *
 * ponytail: the bump-map and dot-product texture modes (DOT_ST and friends)
 * sample as plain 2D, and cube maps read black on GL (Vulkan samples them);
 * the dependent AR/GB lookups are done. They are the
 * next thing to add when a title's surfaces need them.
 */
#include "gl_psh.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char  *p;
    size_t left;
    int    overflow;
} Out;

static void emit(Out *o, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (o->overflow)
        return;
    va_start(ap, fmt);
    n = vsnprintf(o->p, o->left, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->left) {
        o->overflow = 1;
        return;
    }
    o->p += n;
    o->left -= (size_t)n;
}

static const char *reg_name(uint32_t reg, int stage, const Nv2aPshKey *k,
                            char *buf, size_t n)
{
    switch (reg) {
    case 1:
        snprintf(buf, n, "u_c0[%d]", (k->control & (1u << 12)) ? stage : 0);
        return buf;
    case 2:
        snprintf(buf, n, "u_c1[%d]", (k->control & (1u << 16)) ? stage : 0);
        return buf;
    case 3:  return "FOG";
    case 4:  return "V0";
    case 5:  return "V1";
    case 8:  return "T0";
    case 9:  return "T1";
    case 10: return "T2";
    case 11: return "T3";
    case 12: return "R0";
    case 13: return "R1";
    case 14: return "V1R0";
    case 15: return "EF";
    default: return "ZERO";
    }
}

/* One general-combiner input, mapped. `alpha_portion` selects the
 * float-valued (alpha) path, where the RGB channel bit means blue.
 * Tracks guaranteed [0,1] UNORM range (`rgb_unorm`/`a_unorm` bitmasks) so
 * redundant max(x,0) / clamp(x,0,1) ops are omitted with bit-identical math. */
static void input(Out *o, uint32_t b, int stage, int alpha_portion,
                  const Nv2aPshKey *k, uint16_t rgb_unorm, uint16_t a_unorm,
                  int *out_zero, int *out_unorm)
{
    char nb[16];
    uint32_t reg = b & 0xFu;
    /* V1R0_SUM and EF_PROD exist only in the final combiner. */
    const char *r = reg >= 14u ? "ZERO"
                               : reg_name(reg, stage, k, nb, sizeof nb);
    const char *x;
    char val[40];
    int use_alpha = (b >> 4) & 1;
    uint32_t map = (b >> 5) & 7;
    int src_u;

    if (!strcmp(r, "ZERO")) {
        /* The zero register through each mapping, as a literal: the same
         * values, without max(ZERO.rgb, 0.0) and friends for the compiler. */
        static const char *const v[8] = { "0.0", "1.0", "-1.0", "1.0", "-0.5", "0.5", "0.0", "0.0" };
        if (out_zero)  *out_zero  = (map == 0u || map == 6u || map == 7u);
        if (out_unorm) *out_unorm = (map != 2u && map != 4u);
        if (alpha_portion) emit(o, "%s", v[map]);
        else               emit(o, "vec3(%s)", v[map]);
        return;
    }
    if (out_zero) *out_zero = 0;
    if (alpha_portion)
        snprintf(val, sizeof val, "%s.%s", r, use_alpha ? "a" : "b");
    else if (use_alpha)
        snprintf(val, sizeof val, "vec3(%s.a)", r);
    else
        snprintf(val, sizeof val, "%s.rgb", r);
    x = val;
    src_u = use_alpha ? (int)((a_unorm >> reg) & 1u) : (int)((rgb_unorm >> reg) & 1u);

    switch (map) {
    case 0: /* unsigned: registers are always in [-1,1], so max(x,0) is in [0,1] */
        if (src_u) emit(o, "%s", x);
        else       emit(o, "max(%s, 0.0)", x);
        if (out_unorm) *out_unorm = 1;
        break;
    case 1: /* unsigned invert */
        if (src_u) emit(o, "(1.0 - %s)", x);
        else       emit(o, "(1.0 - clamp(%s, 0.0, 1.0))", x);
        if (out_unorm) *out_unorm = 1;
        break;
    case 2: /* expand normal */
        if (src_u) emit(o, "(2.0 * %s - 1.0)", x);
        else       emit(o, "(2.0 * max(%s, 0.0) - 1.0)", x);
        if (out_unorm) *out_unorm = 0;
        break;
    case 3: /* expand negate */
        if (src_u) emit(o, "(1.0 - 2.0 * %s)", x);
        else       emit(o, "(1.0 - 2.0 * max(%s, 0.0))", x);
        if (out_unorm) *out_unorm = 0;
        break;
    case 4: /* half-bias normal */
        if (src_u) emit(o, "(%s - 0.5)", x);
        else       emit(o, "(max(%s, 0.0) - 0.5)", x);
        if (out_unorm) *out_unorm = 0;
        break;
    case 5: /* half-bias negate */
        if (src_u) emit(o, "(0.5 - %s)", x);
        else       emit(o, "(0.5 - max(%s, 0.0))", x);
        if (out_unorm) *out_unorm = 0;
        break;
    case 6: /* signed identity */
        emit(o, "(%s)", x);
        if (out_unorm) *out_unorm = src_u;
        break;
    default: /* signed negate */
        emit(o, "(-(%s))", x);
        if (out_unorm) *out_unorm = 0;
        break;
    }
}

static const char *dst_name(uint32_t reg)
{
    switch (reg) {
    case 4:  return "V0";
    case 5:  return "V1";
    case 8:  return "T0";
    case 9:  return "T1";
    case 10: return "T2";
    case 11: return "T3";
    case 12: return "R0";
    case 13: return "R1";
    default: return NULL;           /* 0 discards; others are not writable */
    }
}

static const char *scale_bias(uint32_t op)
{
    switch (op) {
    case 1:  return "(%s - 0.5)";
    case 2:  return "(%s * 2.0)";
    case 3:  return "((%s - 0.5) * 2.0)";
    case 4:  return "(%s * 4.0)";
    case 6:  return "(%s * 0.5)";
    default: return "(%s)";
    }
}

/* Emit scale/bias + minimal exact clamp for a combiner output; returns 1 if
 * the resulting value is guaranteed to be in [0.0, 1.0]. */
static int emit_scale_clamp(Out *o, const char *var, uint32_t op,
                            int in_unorm, int in_nonneg)
{
    char e[64];
    if (op == 1u || op == 3u) {
        snprintf(e, sizeof e, scale_bias(op), var);
        emit(o, "        %s = clamp(%s, -1.0, 1.0);\n", var, e);
        return 0;
    }
    if (op == 2u || op == 4u) {
        snprintf(e, sizeof e, scale_bias(op), var);
        if (in_nonneg) {
            emit(o, "        %s = clamp(%s, 0.0, 1.0);\n", var, e);
            return 1;
        }
        emit(o, "        %s = clamp(%s, -1.0, 1.0);\n", var, e);
        return 0;
    }
    if (op == 6u) {
        if (in_unorm) {
            emit(o, "        %s = %s * 0.5;\n", var, var);
            return 1;
        }
        if (in_nonneg) {
            emit(o, "        %s = clamp(%s * 0.5, 0.0, 1.0);\n", var, var);
            return 1;
        }
        emit(o, "        %s = clamp(%s * 0.5, -1.0, 1.0);\n", var, var);
        return 0;
    }
    /* Identity scale/bias (op == 0, 5, 7) */
    if (in_unorm)
        return 1;
    if (in_nonneg) {
        emit(o, "        %s = clamp(%s, 0.0, 1.0);\n", var, var);
        return 1;
    }
    emit(o, "        %s = clamp(%s, -1.0, 1.0);\n", var, var);
    return 0;
}

static void stage(Out *o, int i, const Nv2aPshKey *k,
                  uint16_t *rgb_unorm, uint16_t *a_unorm)
{
    uint32_t cicw = k->color_icw[i], cocw = k->color_ocw[i];
    uint32_t aicw = k->alpha_icw[i], aocw = k->alpha_ocw[i];
    uint16_t ru_in = *rgb_unorm, au_in = *a_unorm;
    uint16_t ru_out = ru_in, au_out = au_in;

    /* Only what this stage's outputs use (2026-10-20: the Switch's Mesa
     * spent ~70 ms a program, most of it on code computed and dropped). The
     * sum/mux needs both products; blue-to-alpha reads AB or CD. Same order
     * as before: products, sum, then scale/bias and clamp, then writes. */
    {
        uint32_t rAB = (cocw >> 4) & 0xFu, rCD = cocw & 0xFu, rS = (cocw >> 8) & 0xFu;
        uint32_t raAB = (aocw >> 4) & 0xFu, raCD = aocw & 0xFu, raS = (aocw >> 8) & 0xFu;
        const char *dAB = dst_name(rAB), *dCD = dst_name(rCD), *dS = dst_name(rS);
        const char *daAB = dst_name(raAB), *daCD = dst_name(raCD), *daS = dst_name(raS);
        int b2a_ab = (cocw & (1u << 19)) && dAB, b2a_cd = (cocw & (1u << 18)) && dCD;
        int nAB = dAB || dS || b2a_ab, nCD = dCD || dS || b2a_cd;
        int naAB = daAB || daS, naCD = daCD || daS;
        const char *mux = (k->control & (1u << 8)) ? "(R0.a >= 0.5)"
                                                   : "((int(R0.a * 255.0 + 0.5) & 1) != 0)";
        int cAB_z = 0, cAB_u = 0, cAB_nn = 0, cCD_z = 0, cCD_u = 0, cCD_nn = 0;
        int cS_u = 0, cS_nn = 0;
        int aAB_z = 0, aAB_u = 0, aAB_nn = 0, aCD_z = 0, aCD_u = 0, aCD_nn = 0;
        int aS_u = 0, aS_nn = 0;
        int out_cAB_u = 0, out_cCD_u = 0, out_cS_u = 0;
        int out_aAB_u = 0, out_aCD_u = 0, out_aS_u = 0;

        emit(o, "    { /* stage %d */\n", i);
        if (nAB) {
            int zA = 0, uA = 0, zB = 0, uB = 0;
            emit(o, "        vec3 cA = "); input(o, cicw >> 24, i, 0, k, ru_in, au_in, &zA, &uA); emit(o, ";\n");
            emit(o, "        vec3 cB = "); input(o, cicw >> 16, i, 0, k, ru_in, au_in, &zB, &uB); emit(o, ";\n");
            emit(o, "        vec3 cAB = %s;\n", (cocw & (1u << 13)) ? "vec3(dot(cA, cB))" : "cA * cB");
            cAB_z = zA || zB;
            if (cAB_z) { cAB_u = 1; cAB_nn = 1; }
            else if (cocw & (1u << 13)) { cAB_u = 0; cAB_nn = (uA && uB); }
            else { cAB_u = (uA && uB); cAB_nn = cAB_u; }
        }
        if (nCD) {
            int zC = 0, uC = 0, zD = 0, uD = 0;
            emit(o, "        vec3 cC = "); input(o, cicw >> 8, i, 0, k, ru_in, au_in, &zC, &uC); emit(o, ";\n");
            emit(o, "        vec3 cD = "); input(o, cicw, i, 0, k, ru_in, au_in, &zD, &uD);      emit(o, ";\n");
            emit(o, "        vec3 cCD = %s;\n", (cocw & (1u << 12)) ? "vec3(dot(cC, cD))" : "cC * cD");
            cCD_z = zC || zD;
            if (cCD_z) { cCD_u = 1; cCD_nn = 1; }
            else if (cocw & (1u << 12)) { cCD_u = 0; cCD_nn = (uC && uD); }
            else { cCD_u = (uC && uD); cCD_nn = cCD_u; }
        }
        if (dS) {
            if (cocw & (1u << 14)) {
                emit(o, "        vec3 cS = %s ? cCD : cAB;\n", mux);
                cS_u = cAB_u && cCD_u;
                cS_nn = cAB_nn && cCD_nn;
            } else {
                emit(o, "        vec3 cS = cAB + cCD;\n");
                cS_u = (cAB_z && cCD_u) || (cCD_z && cAB_u);
                cS_nn = cAB_nn && cCD_nn;
            }
        }
        if (naAB) {
            int zA = 0, uA = 0, zB = 0, uB = 0;
            emit(o, "        float aA = "); input(o, aicw >> 24, i, 1, k, ru_in, au_in, &zA, &uA); emit(o, ";\n");
            emit(o, "        float aB = "); input(o, aicw >> 16, i, 1, k, ru_in, au_in, &zB, &uB); emit(o, ";\n");
            emit(o, "        float aAB = aA * aB;\n");
            aAB_z = zA || zB;
            aAB_u = aAB_z || (uA && uB);
            aAB_nn = aAB_u;
        }
        if (naCD) {
            int zC = 0, uC = 0, zD = 0, uD = 0;
            emit(o, "        float aC = "); input(o, aicw >> 8, i, 1, k, ru_in, au_in, &zC, &uC); emit(o, ";\n");
            emit(o, "        float aD = "); input(o, aicw, i, 1, k, ru_in, au_in, &zD, &uD);      emit(o, ";\n");
            emit(o, "        float aCD = aC * aD;\n");
            aCD_z = zC || zD;
            aCD_u = aCD_z || (uC && uD);
            aCD_nn = aCD_u;
        }
        if (daS) {
            if (aocw & (1u << 14)) {
                emit(o, "        float aS = %s ? aCD : aAB;\n", mux);
                aS_u = aAB_u && aCD_u;
                aS_nn = aAB_nn && aCD_nn;
            } else {
                emit(o, "        float aS = aAB + aCD;\n");
                aS_u = (aAB_z && aCD_u) || (aCD_z && aAB_u);
                aS_nn = aAB_nn && aCD_nn;
            }
        }

        /* Scale/bias, minimal exact clamp to the signed/unorm range. */
        if (dAB || b2a_ab)
            out_cAB_u = emit_scale_clamp(o, "cAB", (cocw >> 15) & 7u, cAB_u, cAB_nn);
        if (dCD || b2a_cd)
            out_cCD_u = emit_scale_clamp(o, "cCD", (cocw >> 15) & 7u, cCD_u, cCD_nn);
        if (dS)
            out_cS_u = emit_scale_clamp(o, "cS", (cocw >> 15) & 7u, cS_u, cS_nn);
        if (daAB)
            out_aAB_u = emit_scale_clamp(o, "aAB", (aocw >> 15) & 7u, aAB_u, aAB_nn);
        if (daCD)
            out_aCD_u = emit_scale_clamp(o, "aCD", (aocw >> 15) & 7u, aCD_u, aCD_nn);
        if (daS)
            out_aS_u = emit_scale_clamp(o, "aS", (aocw >> 15) & 7u, aS_u, aS_nn);

        if (dAB)  { emit(o, "        %s.rgb = cAB;\n", dAB);  if (out_cAB_u) ru_out |= (uint16_t)(1u << rAB);  else ru_out &= (uint16_t)~(1u << rAB); }
        if (dCD)  { emit(o, "        %s.rgb = cCD;\n", dCD);  if (out_cCD_u) ru_out |= (uint16_t)(1u << rCD);  else ru_out &= (uint16_t)~(1u << rCD); }
        if (dS)   { emit(o, "        %s.rgb = cS;\n",  dS);   if (out_cS_u)  ru_out |= (uint16_t)(1u << rS);   else ru_out &= (uint16_t)~(1u << rS);  }
        if (daAB) { emit(o, "        %s.a = aAB;\n",   daAB); if (out_aAB_u) au_out |= (uint16_t)(1u << raAB); else au_out &= (uint16_t)~(1u << raAB); }
        if (daCD) { emit(o, "        %s.a = aCD;\n",   daCD); if (out_aCD_u) au_out |= (uint16_t)(1u << raCD); else au_out &= (uint16_t)~(1u << raCD); }
        if (daS)  { emit(o, "        %s.a = aS;\n",    daS);  if (out_aS_u)  au_out |= (uint16_t)(1u << raS);  else au_out &= (uint16_t)~(1u << raS);  }
        /* Blue-to-alpha replaces the alpha written to the AB / CD destination. */
        if (b2a_ab) { emit(o, "        %s.a = cAB.b;\n", dAB); if (out_cAB_u) au_out |= (uint16_t)(1u << rAB); else au_out &= (uint16_t)~(1u << rAB); }
        if (b2a_cd) { emit(o, "        %s.a = cCD.b;\n", dCD); if (out_cCD_u) au_out |= (uint16_t)(1u << rCD); else au_out &= (uint16_t)~(1u << rCD); }
    }
    emit(o, "    }\n");
    *rgb_unorm = ru_out;
    *a_unorm = au_out;
}

/* A final-combiner input: clamped to [0,1], optionally inverted. Its C0 and
 * C1 are its own (SPECULAR_FOG_FACTOR0/1), not a general stage's: read as
 * stage 0's, NFSU2's colour grading added its red channel mask to the whole
 * picture. */
static void final_input(Out *o, uint32_t b, int alpha_only, const Nv2aPshKey *k,
                        uint16_t rgb_unorm, uint16_t a_unorm)
{
    char nb[16];
    uint32_t reg = b & 0xFu;
    const char *r = reg == 1u ? "u_fc0"
                  : reg == 2u ? "u_fc1"
                  : reg_name(reg, 0, k, nb, sizeof nb);
    int use_alpha = (b >> 4) & 1;
    int invert = (b >> 5) & 1;
    int src_u;
    char val[40];

    if (!strcmp(r, "ZERO")) {
        if (alpha_only) emit(o, "%s", invert ? "1.0" : "0.0");
        else            emit(o, "%s", invert ? "vec3(1.0)" : "vec3(0.0)");
        return;
    }
    if (alpha_only)
        snprintf(val, sizeof val, "%s.%s", r, use_alpha ? "a" : "b");
    else if (use_alpha)
        snprintf(val, sizeof val, "vec3(%s.a)", r);
    else
        snprintf(val, sizeof val, "%s.rgb", r);

    src_u = (reg == 1u || reg == 2u) ? 1
          : (use_alpha ? (int)((a_unorm >> reg) & 1u) : (int)((rgb_unorm >> reg) & 1u));
    if (src_u) {
        if (invert) emit(o, "(1.0 - %s)", val);
        else        emit(o, "%s", val);
    } else {
        if (invert) emit(o, "(1.0 - clamp(%s, 0.0, 1.0))", val);
        else        emit(o, "clamp(%s, 0.0, 1.0)", val);
    }
}

/* The earlier stage a dependent mode reads (SHADER_OTHER_STAGE_INPUT):
 * stage 1 always reads T0; stage 2 selects with bits [19:16], stage 3 with
 * [23:20]. */
static int input_stage(const Nv2aPshKey *k, int t)
{
    int s = t <= 1 ? 0 : (int)((k->other_input >> (t == 2 ? 16 : 20)) & 0xF);
    return s < t ? s : t - 1;
}

static void tex_fetch(Out *o, int t, uint32_t mode, const Nv2aPshKey *k)
{
    switch (mode) {
    case 15:                                         /* DEPENDENT_AR */
    case 16:                                         /* DEPENDENT_GB */
        /* A lookup indexed by an earlier stage's colour -- NFSU2's colour
         * grading does red through one and green/blue through the other.
         * The coordinates are already normalised. Sampled at the stage's own
         * texcoords, the green/blue lookup read black and races were red. */
        if (t == 0) {
            emit(o, "    vec4 T%d = vec4(0.0);\n", t);
            break;
        }
        emit(o, "    vec4 T%d = texture(t%d, T%d.%s);\n", t, t, input_stage(k, t),
             mode == 15 ? "ar" : "gb");
        break;
    case 0:                                          /* NONE */
        emit(o, "    vec4 T%d = vec4(0.0);\n", t);
        break;
    case 4:                                          /* PASS_THROUGH */
        emit(o, "    vec4 T%d = clamp(vT%d, 0.0, 1.0);\n", t, t);
        break;
    case 5:                                          /* CLIP_PLANE */
        emit(o, "    if (any(lessThan(vT%d, vec4(0.0)))) discard;\n"
                "    vec4 T%d = vec4(0.0);\n", t, t);
        break;
    case 3:                                          /* CUBE_MAP */
        /* Car reflections. The direction is (s, t, r), not divided by q
         * (xemu does the same). Vulkan only: nv2a_vk binds cube views,
         * nv2a_gl does not, so GL still reads black. */
        if (nv2a_shader_vk)
            emit(o, "    vec4 T%d = texture(t%d, vT%d.xyz);\n", t, t, t);
        else
            emit(o, "    vec4 T%d = vec4(0.0);\n", t);
        break;
    default: {                                       /* 2D (+ the rest, for now) */
        if (mode == 1u) {
            /* Branchless projective divide (zero UIF/ELSE/ENDIF divergence on Maxwell). */
            emit(o, "    float w%d = mix(1.0, vT%d.w, step(1e-8, abs(vT%d.w)));\n", t, t, t);
            emit(o, "    vec4 T%d = texture(t%d, vT%d.xy * (u_tscale[%d] / w%d));\n", t, t, t, t, t);
        } else {
            emit(o, "    vec4 T%d = texture(t%d, vT%d.xy * u_tscale[%d]);\n", t, t, t, t);
        }
        break;
    }
    }
}

int nv2a_gl_psh(const Nv2aPshKey *k, char *buf, size_t cap)
{
    Out o = { buf, cap, 0 };
    uint32_t count = k->control & 0xFF;
    uint32_t i;
    /* All inputs start guaranteed in [0,1] (UNORM textures, clamped vD0/vD1,
     * 8-bit constants, clamped FOG, ZERO, R0.a=T0.a, R1=0). */
    uint16_t rgb_unorm = 0x3F3Fu;
    uint16_t a_unorm   = 0x3F3Fu;

    if (count > 8)
        count = 8;
    if (nv2a_shader_vk) {
        /* Vulkan (nv2a_vk): std140 block at binding 1 -- vec2 array
         * elements take 16 bytes -- and samplers at bindings 2..5,
         * samplerCube for a CUBE_MAP stage. */
        emit(&o,
            "#version 450\n"
            "layout(location = 0) in vec4 vD0; layout(location = 1) in vec4 vD1;\n"
            "layout(location = 2) in vec4 vT0; layout(location = 3) in vec4 vT1;\n"
            "layout(location = 4) in vec4 vT2; layout(location = 5) in vec4 vT3;\n"
            "layout(location = 6) in float vFog;\n");
        for (i = 0; i < 4; i++)
            emit(&o, "layout(set = 0, binding = %u) uniform %s t%u;\n", i + 2,
                 ((k->shader_program >> (5 * i)) & 0x1F) == 3 ? "samplerCube" : "sampler2D",
                 i);
        emit(&o,
            "layout(std140, set = 0, binding = 1) uniform FsU {\n"
            "    vec2 u_tscale[4];\n"
            "    vec4 u_c0[8]; vec4 u_c1[8];\n"
            "    vec4 u_fc0; vec4 u_fc1;\n"
            "    vec4 u_fogcolor;\n"
            "    int u_alpha_func; float u_alpha_ref;\n"
            "};\n"
            "layout(location = 0) out vec4 fragColor;\n"
            "void main() {\n");
    } else
    emit(&o,
        "#version 330 core\n"
        "in vec4 vD0; in vec4 vD1; in vec4 vT0; in vec4 vT1;\n"
        "in vec4 vT2; in vec4 vT3; in float vFog;\n"
        "uniform sampler2D t0; uniform sampler2D t1;\n"
        "uniform sampler2D t2; uniform sampler2D t3;\n"
        "uniform vec2 u_tscale[4];\n"
        "uniform vec4 u_c0[8]; uniform vec4 u_c1[8];\n"
        "uniform vec4 u_fc0; uniform vec4 u_fc1;\n"
        "uniform vec4 u_fogcolor;\n"
        "uniform int u_alpha_func; uniform float u_alpha_ref;\n"
        /* signed blending done in two passes (nv2a_gl.c, sgn_draw): 1 the
         * negative part, 2 the positive part, of the output read as signed
         * bytes; GL only */
        "#define NV2A_SGN 1\n"
        "uniform int u_sgn;\n"
        "out vec4 fragColor;\n"
        "void main() {\n");
    for (i = 0; i < 4; i++)
        tex_fetch(&o, (int)i, (k->shader_program >> (5 * i)) & 0x1F, k);
    emit(&o,
        "    vec4 ZERO = vec4(0.0);\n"
        "    vec4 V0 = vD0, V1 = vD1;\n"
        "    vec4 R0 = vec4(0.0, 0.0, 0.0, T0.a), R1 = vec4(0.0);\n"
        "    vec4 FOG = vec4(u_fogcolor.rgb, clamp(vFog, 0.0, 1.0));\n");
    for (i = 0; i < count; i++)
        stage(&o, (int)i, k, &rgb_unorm, &a_unorm);

    /* Final combiner. */
    {
        uint32_t cw0 = k->final0, cw1 = k->final1;
        int v1_u = (rgb_unorm >> 5) & 1u;
        int r0_u = (rgb_unorm >> 12) & 1u;
        const char *v1e = (cw1 & 0x40)
            ? (v1_u ? "(1.0 - V1.rgb)" : "(1.0 - clamp(V1.rgb, 0.0, 1.0))")
            : (v1_u ? "V1.rgb"         : "clamp(V1.rgb, 0.0, 1.0)");
        const char *r0e = (cw1 & 0x20)
            ? (r0_u ? "(1.0 - R0.rgb)" : "(1.0 - clamp(R0.rgb, 0.0, 1.0))")
            : (r0_u ? "R0.rgb"         : "clamp(R0.rgb, 0.0, 1.0)");
        emit(&o, "    vec4 V1R0 = vec4(%s + %s, 0.0);\n", v1e, r0e);
        if (cw1 & 0x80) {
            emit(&o, "    V1R0 = clamp(V1R0, 0.0, 1.0);\n");
            rgb_unorm |= (uint16_t)(1u << 14);
        } else {
            rgb_unorm &= (uint16_t)~(1u << 14);
        }
        a_unorm |= (uint16_t)(1u << 14);
        emit(&o, "    vec4 EF = vec4(");
        final_input(&o, cw1 >> 24, 0, k, rgb_unorm, a_unorm);
        emit(&o, " * ");
        final_input(&o, cw1 >> 16, 0, k, rgb_unorm, a_unorm);
        emit(&o, ", 0.0);\n");
        rgb_unorm |= (uint16_t)(1u << 15);
        a_unorm   |= (uint16_t)(1u << 15);
        emit(&o, "    vec3 fA = "); final_input(&o, cw0 >> 24, 0, k, rgb_unorm, a_unorm); emit(&o, ";\n");
        emit(&o, "    vec3 fB = "); final_input(&o, cw0 >> 16, 0, k, rgb_unorm, a_unorm); emit(&o, ";\n");
        emit(&o, "    vec3 fC = "); final_input(&o, cw0 >> 8, 0, k, rgb_unorm, a_unorm);  emit(&o, ";\n");
        emit(&o, "    vec3 fD = "); final_input(&o, cw0, 0, k, rgb_unorm, a_unorm);       emit(&o, ";\n");
        emit(&o, "    float fG = "); final_input(&o, cw1 >> 8, 1, k, rgb_unorm, a_unorm); emit(&o, ";\n");
        emit(&o, "    fragColor = vec4(fA * fB + (1.0 - fA) * fC + fD, fG);\n");
    }
    {
        /* RECOMP_GL_PROBE=1 (nv2a_gl.c): every draw writes plain green, so
         * a picture that stays black tells draws from textures apart. */
        static int probe = -1;
        if (probe < 0) {
            const char *e = getenv("RECOMP_GL_PROBE");
            probe = e && *e == '1';
        }
        if (probe)
            emit(&o, "    fragColor = vec4(0.0, 1.0, 0.0, 1.0);\n");
    }
    /* Branchless 3-bit alpha-test mask: NV2A/GL 0x200..0x207 low 3 bits are
     * directly (gt << 2) | (eq << 1) | lt (exact for all 8 compare funcs). */
    emit(&o,
        "    fragColor = clamp(fragColor, 0.0, 1.0);\n"
        "    float ar = fragColor.a * 255.0;\n"
        "    int cmp = int(ar < u_alpha_ref) | (int(ar == u_alpha_ref) << 1) | (int(ar > u_alpha_ref) << 2);\n"
        "    if ((u_alpha_func & cmp) == 0) discard;\n"
        "#ifdef NV2A_SGN\n"
        "    if (u_sgn != 0) {\n"
        "        vec4 b = floor(fragColor * 255.0 + 0.5);\n"
        "        vec4 sv = (b - step(128.0, b) * 256.0) / 255.0;\n"
        "        fragColor = u_sgn == 1 ? max(-sv, 0.0) : max(sv, 0.0);\n"
        "    }\n"
        "#endif\n"
        "}\n");
    return o.overflow ? -1 : (int)(cap - o.left);
}
