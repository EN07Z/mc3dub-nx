/*
 * dk_emit.c -- Host helper for tools/dk_shaders.py.
 *
 * Reads NVPC records from a progcache.bin file (same layout as nv2a_gl.c) and
 * emits Deko3D / uam-compatible GLSL 4.60 vertex and fragment shaders using
 * the project's own gl_vsh.c and gl_psh.c translators.
 *
 * Usage:
 *   dk_emit <progcache.bin> <out_dir>
 *
 * Writes:
 *   <out_dir>/vs_<key16>.vert
 *   <out_dir>/fs_<key16>.frag
 *   <out_dir>/manifest.txt   ("<stage> <key16> <filename>")
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../xboxrecomp/src/nv2a_dk/dk_pack.h"
#include "../xboxrecomp/src/nv2a_gl/gl_psh.h"
#include "../xboxrecomp/src/nv2a_gl/gl_vsh.h"

typedef struct {
    uint32_t   magic, xform, vp_start, slots;
    Nv2aPshKey pk;
    uint32_t   prog[136][4];
} ProgRec;

/* Rewrite gl_vsh.c's GLSL 3.30 core / 4.50 source into uam GLSL 4.60 matching
 * DkVsUniforms (binding 0) and DkVsConsts (binding 1). */
static int emit_vs_dk(uint32_t xform, const uint32_t (*prog)[4],
                      uint32_t slots, uint32_t vp_start,
                      char *out, size_t cap)
{
    static const char header[] =
        "#version 460\n"
        "layout(location = 0) in vec4 v0;\n"
        "layout(location = 1) in vec4 v1;\n"
        "layout(location = 2) in vec4 v2;\n"
        "layout(location = 3) in vec4 v3;\n"
        "layout(location = 4) in vec4 v4;\n"
        "layout(location = 5) in vec4 v5;\n"
        "layout(location = 6) in vec4 v6;\n"
        "layout(location = 7) in vec4 v7;\n"
        "layout(location = 8) in vec4 v8;\n"
        "layout(location = 9) in vec4 v9;\n"
        "layout(location = 10) in vec4 v10;\n"
        "layout(location = 11) in vec4 v11;\n"
        "layout(location = 12) in vec4 v12;\n"
        "layout(location = 13) in vec4 v13;\n"
        "layout(location = 14) in vec4 v14;\n"
        "layout(location = 15) in vec4 v15;\n"
        "layout(std140, binding = 0) uniform DkVsU {\n"
        "    vec4 u_surf;\n"
        "    vec4 u_vpoff;\n"
        "    vec4 u_aa;\n"
        "    vec4 u_m[4];\n"
        "    vec4 u_mv[4];\n"
        "    vec4 u_tm[16];\n"
        "    vec4 u_fogplane;\n"
        "    vec4 u_fog0;\n"
        "    vec4 u_fog1;\n"
        "    vec4 u_pad[2];\n"
        "};\n"
        "layout(std140, binding = 1) uniform DkVsC {\n"
        "    vec4 c[192];\n"
        "};\n"
        "layout(location = 0) out vec4 vD0;\n"
        "layout(location = 1) out vec4 vD1;\n"
        "layout(location = 2) out vec4 vT0;\n"
        "layout(location = 3) out vec4 vT1;\n"
        "layout(location = 4) out vec4 vT2;\n"
        "layout(location = 5) out vec4 vT3;\n"
        "layout(location = 6) out float vFog;\n"
        "vec4 R0, R1, R2, R3, R4, R5, R6, R7, R8, R9, R10, R11;\n"
        "vec4 oPos, o1, o2, oD0, oD1, oFog, oPts, oB0, oB1, oT0, oT1, oT2, oT3;\n"
        "float nv2a_rcp(float x) { return x != 0.0 ? 1.0 / x : 1.884467e+19; }\n"
        "float nv2a_fog_eq(float d) {\n"
        "    if (u_fog0.w != 0.0) d = abs(d);\n"
        "    int eq = int(u_fog0.z);\n"
        "    if (eq == 0) return u_fog1.x + d * u_fog1.y - 1.0;\n"
        "    if (eq == 1) return u_fog1.x + exp2(d * u_fog1.y * 16.0) - 1.5;\n"
        "    return u_fog1.x + exp2(-d * d * u_fog1.y * u_fog1.y * 32.0) - 1.5;\n"
        "}\n"
        "float nv2a_rcc(float x) {\n"
        "    float y = nv2a_rcp(x); float a = clamp(abs(y), 5.42101e-20, 1.884467e+19);\n"
        "    return y < 0.0 ? -a : a;\n"
        "}\n"
        "vec4 nv2a_exp(float x) { float f = floor(x); return vec4(exp2(f), x - f, exp2(x), 1.0); }\n"
        "vec4 nv2a_log(float x) {\n"
        "    float a = abs(x);\n"
        "    if (a == 0.0) return vec4(-1.884467e+19, 1.0, -1.884467e+19, 1.0);\n"
        "    float e = floor(log2(a));\n"
        "    return vec4(e, a / exp2(e), log2(a), 1.0);\n"
        "}\n"
        "vec4 nv2a_lit(vec4 s) {\n"
        "    float lx = max(s.x, 0.0), ly = max(s.y, 0.0), w = clamp(s.w, -127.996, 127.996);\n"
        "    return vec4(1.0, lx, (lx > 0.0 && ly > 0.0) ? exp2(w * log2(ly)) : 0.0, 1.0);\n"
        "}\n"
        "vec2 nv2a_snap(vec2 sw, float w) {\n"
        "    return w > 0.0 ? (trunc(sw / w * 16.0) / 16.0 - vec2(u_surf.w, u_aa.z)) * w : sw;\n"
        "}\n"
        "vec4 nv2a_clip(vec3 sw, float w) {\n"
        "    float z = sw.z * u_surf.z;\n"
        "    sw.xy = nv2a_snap(sw.xy, w);\n"
        "    return vec4(sw.x * u_surf.x - w, -(sw.y * u_surf.y - w),\n"
        "                w > 0.0 ? clamp(z, 0.0, w) : z, w);\n"
        "}\n";

    static const char fixed_main[] =
        "#define NV2A_TM(v, i) vec4(dot(u_tm[i * 4], v), dot(u_tm[i * 4 + 1], v), "
        "dot(u_tm[i * 4 + 2], v), dot(u_tm[i * 4 + 3], v))\n"
        "float nv2a_ffp_fog() {\n"
        "    if (u_fog0.x == 0.0) return 1.0;\n"
        "    int gen = int(u_fog0.y);\n"
        "    if (gen == 0) return v4.a;\n"
        "    vec3 eye = vec3(dot(u_mv[0], v0), dot(u_mv[1], v0), dot(u_mv[2], v0));\n"
        "    float d;\n"
        "    if (gen == 1) d = length(eye);\n"
        "    else if (gen == 6) d = v5.x;\n"
        "    else d = dot(u_fogplane.xyz, eye) + u_fogplane.w;\n"
        "    if (gen == 3) d = abs(d);\n"
        "    return nv2a_fog_eq(d);\n"
        "}\n"
        "void main() {\n"
        "    int xform = int(u_aa.w);\n"
        "    if (xform == 1) {\n"
        "        vec4 clip = vec4(dot(u_m[0], v0), dot(u_m[1], v0),\n"
        "                         dot(u_m[2], v0), dot(u_m[3], v0));\n"
        "        float w = abs(clip.w) < 1e-6 ? 1e-6 : clip.w;\n"
        "        vec3 sw = clip.xyz + u_vpoff.xyz * w;\n"
        "        sw.xy *= u_aa.xy;\n"
        "        gl_Position = nv2a_clip(sw, w);\n"
        "    } else {\n"
        "        float w = (v0.w > 0.0) ? 1.0 / v0.w : 1.0;\n"
        "        gl_Position = nv2a_clip(v0.xyz * w, w);\n"
        "    }\n"
        "    vD0 = clamp(v3, 0.0, 1.0); vD1 = clamp(v4, 0.0, 1.0);\n"
        "    vT0 = NV2A_TM(v9, 0); vT1 = NV2A_TM(v10, 1);\n"
        "    vT2 = NV2A_TM(v11, 2); vT3 = NV2A_TM(v12, 3);\n"
        "    vFog = nv2a_ffp_fog();\n"
        "}\n";

    static const char prog_main[] =
        "void main() {\n"
        "    R0 = R1 = R2 = R3 = R4 = R5 = R6 = R7 = R8 = R9 = R10 = R11 = vec4(0.0);\n"
        "    oPos = o1 = o2 = oFog = oPts = vec4(0.0);\n"
        "    oD0 = oD1 = oB0 = oB1 = vec4(0.0, 0.0, 0.0, 1.0);\n"
        "    oT0 = oT1 = oT2 = oT3 = vec4(0.0, 0.0, 0.0, 1.0);\n"
        "    nv2a_program();\n"
        "    float w = abs(oPos.w) < 1e-6 ? 1e-6 : oPos.w;\n"
        "    vec3 s = vec3(oPos.xy * u_aa.xy, oPos.z);\n"
        "    gl_Position = nv2a_clip(s * w, w);\n"
        "    vD0 = clamp(oD0, 0.0, 1.0); vD1 = clamp(oD1, 0.0, 1.0);\n"
        "    vT0 = oT0; vT1 = oT1; vT2 = oT2; vT3 = oT3;\n"
        "    vFog = u_fog0.x == 0.0 ? 1.0 : nv2a_fog_eq(oFog.x);\n"
        "}\n";

    size_t pos = 0;
    int n;

    nv2a_shader_vk = 0;
    n = snprintf(out, cap, "%s", header);
    if (n < 0 || (size_t)n >= cap) return -1;
    pos += (size_t)n;

    if (xform == 2) {
        n = nv2a_gl_vsh_program(prog, slots, vp_start, out + pos, cap - pos);
        if (n < 0) return -1;
        pos += (size_t)n;
        n = snprintf(out + pos, cap - pos, "%s", prog_main);
    } else {
        n = snprintf(out + pos, cap - pos, "%s", fixed_main);
    }
    if (n < 0 || (size_t)n >= cap - pos) return -1;
    pos += (size_t)n;
    return (int)pos;
}

/* Convert gl_psh.c's Vulkan-dialect GLSL 4.50 output (with cube map support)
 * to Deko3D uam GLSL 4.60 matching DkFsUniforms (binding 0) and samplers
 * at bindings 0..3.
 *
 * Four specialized variants per combiner key (100% pixel-identical):
 *   mode 0 (fs_):    Early-Z, no alpha-test discard, no signed-blend (~95% of px)
 *   mode 1 (fsaez_): Early-Z + branchless 3-bit alpha-test discard, no signed-blend (dw==0 && st==0)
 *   mode 2 (fsa_):   Late-Z  + branchless 3-bit alpha-test discard, no signed-blend (dw==1 || st==1)
 *   mode 3 (fssgn_): Early-Z + branchless 3-bit alpha-test + signed-blend two-pass (dw==0 && st==0) */
static int emit_fs_dk(const Nv2aPshKey *pk, int mode, char *out, size_t cap)
{
    static char raw[128 * 1024];
    static const char dk_head[] =
        "#version 460\n"
        "layout(location = 0) in vec4 vD0; layout(location = 1) in vec4 vD1;\n"
        "layout(location = 2) in vec4 vT0; layout(location = 3) in vec4 vT1;\n"
        "layout(location = 4) in vec4 vT2; layout(location = 5) in vec4 vT3;\n"
        "layout(location = 6) in float vFog;\n";
    static const char dk_head_ez[] =
        "#version 460\n"
        "layout(early_fragment_tests) in;\n"
        "layout(location = 0) in vec4 vD0; layout(location = 1) in vec4 vD1;\n"
        "layout(location = 2) in vec4 vT0; layout(location = 3) in vec4 vT1;\n"
        "layout(location = 4) in vec4 vT2; layout(location = 5) in vec4 vT3;\n"
        "layout(location = 6) in float vFog;\n";
    static const char dk_ubo_nosgn[] =
        "layout(std140, binding = 0) uniform DkFsU {\n"
        "    vec4 u_tscale_v[4];\n"
        "    vec4 u_c0[8]; vec4 u_c1[8];\n"
        "    vec4 u_fc0; vec4 u_fc1;\n"
        "    vec4 u_fogcolor;\n"
        "    int u_alpha_func; float u_alpha_ref; int u_sgn; int u_pad0;\n"
        "    vec4 u_pad[8];\n"
        "};\n"
        "layout(location = 0) out vec4 fragColor;\n"
        "void main() {\n"
        "    vec2 u_tscale[4] = vec2[4](u_tscale_v[0].xy, u_tscale_v[1].xy, u_tscale_v[2].xy, u_tscale_v[3].xy);\n";
    static const char dk_ubo_sgn[] =
        "layout(std140, binding = 0) uniform DkFsU {\n"
        "    vec4 u_tscale_v[4];\n"
        "    vec4 u_c0[8]; vec4 u_c1[8];\n"
        "    vec4 u_fc0; vec4 u_fc1;\n"
        "    vec4 u_fogcolor;\n"
        "    int u_alpha_func; float u_alpha_ref; int u_sgn; int u_pad0;\n"
        "    vec4 u_pad[8];\n"
        "};\n"
        "#define NV2A_SGN 1\n"
        "layout(location = 0) out vec4 fragColor;\n"
        "void main() {\n"
        "    vec2 u_tscale[4] = vec2[4](u_tscale_v[0].xy, u_tscale_v[1].xy, u_tscale_v[2].xy, u_tscale_v[3].xy);\n";

    int len;
    char *body;
    size_t pos = 0;
    int i, n, has_clip = 0;
    int use_ez = (mode != 2) && !has_clip;

    for (i = 0; i < 4; i++) {
        if (((pk->shader_program >> (5 * i)) & 0x1F) == 5)
            has_clip = 1;
    }
    use_ez = (mode != 2) && !has_clip;

    nv2a_shader_vk = 1; /* enables samplerCube for CUBE_MAP stages */
    len = nv2a_gl_psh(pk, raw, sizeof raw);
    nv2a_shader_vk = 0;
    if (len < 0)
        return -1;

    body = strstr(raw, "void main() {");
    if (!body)
        return -1;
    body += strlen("void main() {");

    if (mode == 0) {
        char *tail = strstr(body, "    float ar = fragColor.a * 255.0;");
        if (tail) {
            tail[0] = '}';
            tail[1] = '\n';
            tail[2] = '\0';
        }
    }

    n = snprintf(out, cap, "%s", use_ez ? dk_head_ez : dk_head);
    if (n < 0 || (size_t)n >= cap) return -1;
    pos += (size_t)n;

    for (i = 0; i < 4; i++) {
        const char *st = ((pk->shader_program >> (5 * i)) & 0x1F) == 3 ? "samplerCube" : "sampler2D";
        n = snprintf(out + pos, cap - pos, "layout(binding = %d) uniform %s t%d;\n", i, st, i);
        if (n < 0 || (size_t)n >= cap - pos) return -1;
        pos += (size_t)n;
    }

    n = snprintf(out + pos, cap - pos, "%s%s", (mode == 3) ? dk_ubo_sgn : dk_ubo_nosgn, body);
    if (n < 0 || (size_t)n >= cap - pos) return -1;
    pos += (size_t)n;
    return (int)pos;
}

static int seen_add(uint64_t *arr, size_t *count, size_t cap, uint64_t k)
{
    size_t i;
    for (i = 0; i < *count; i++)
        if (arr[i] == k) return 0;
    if (*count < cap)
        arr[(*count)++] = k;
    return 1;
}

static int write_file(const char *path, const char *buf, int len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (fwrite(buf, 1, (size_t)len, f) != (size_t)len) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    static char glsl[256 * 1024];
    static uint64_t seen_vs[16384], seen_fs[16384];
    size_t n_vs = 0, n_fs = 0;
    const char *in_path, *out_dir;
    char mf_path[1024], sh_path[1024];
    FILE *in, *mf;
    ProgRec rec;
    uint32_t recs = 0;

    if (argc < 3) {
        fprintf(stderr, "usage: dk_emit <progcache.bin> <out_dir>\n");
        return 2;
    }
    in_path = argv[1];
    out_dir = argv[2];

    in = fopen(in_path, "rb");
    if (!in) {
        fprintf(stderr, "dk_emit: cannot open %s\n", in_path);
        return 1;
    }
    snprintf(mf_path, sizeof mf_path, "%s/manifest.txt", out_dir);
    mf = fopen(mf_path, "w");
    if (!mf) {
        fclose(in);
        fprintf(stderr, "dk_emit: cannot open %s\n", mf_path);
        return 1;
    }

    /* Always emit the shared fixed-function / pre-transformed game VS. */
    {
        uint64_t k = dk_game_vs_fixed_key();
        int n = emit_vs_dk(1, NULL, 0, 0, glsl, sizeof glsl);
        if (n > 0 && seen_add(seen_vs, &n_vs, 16384, k)) {
            snprintf(sh_path, sizeof sh_path, "%s/vs_%016llx.vert", out_dir, (unsigned long long)k);
            write_file(sh_path, glsl, n);
            fprintf(mf, "vert %016llx vs_%016llx.vert\n", (unsigned long long)k, (unsigned long long)k);
        }
    }

    while (fread(&rec, sizeof rec, 1, in) == 1) {
        if (rec.magic != DK_PROG_REC_MAGIC)
            break;
        recs++;

        if (rec.xform == 2 && rec.slots > 0 && rec.slots <= 136) {
            uint64_t vk = dk_game_vs_vp_key(rec.prog, rec.slots, rec.vp_start);
            if (seen_add(seen_vs, &n_vs, 16384, vk)) {
                int n = emit_vs_dk(2, rec.prog, rec.slots, rec.vp_start, glsl, sizeof glsl);
                if (n > 0) {
                    snprintf(sh_path, sizeof sh_path, "%s/vs_%016llx.vert", out_dir, (unsigned long long)vk);
                    write_file(sh_path, glsl, n);
                    fprintf(mf, "vert %016llx vs_%016llx.vert\n", (unsigned long long)vk, (unsigned long long)vk);
                }
            }
        }

        if (rec.pk.control != 0xFFFFFFFFu) {
            dk_canonicalize_psh_words((uint32_t *)&rec.pk);
            uint64_t fk = dk_game_fs_key(&rec.pk, sizeof rec.pk);
            if (seen_add(seen_fs, &n_fs, 16384, fk)) {
                int n = emit_fs_dk(&rec.pk, 0, glsl, sizeof glsl);
                if (n > 0) {
                    snprintf(sh_path, sizeof sh_path, "%s/fs_%016llx.frag", out_dir, (unsigned long long)fk);
                    write_file(sh_path, glsl, n);
                    fprintf(mf, "frag %016llx fs_%016llx.frag\n", (unsigned long long)fk, (unsigned long long)fk);
                }
            }
            uint64_t fek = dk_game_fs_atez_key(&rec.pk, sizeof rec.pk);
            if (seen_add(seen_fs, &n_fs, 16384, fek)) {
                int n = emit_fs_dk(&rec.pk, 1, glsl, sizeof glsl);
                if (n > 0) {
                    snprintf(sh_path, sizeof sh_path, "%s/fsaez_%016llx.frag", out_dir, (unsigned long long)fek);
                    write_file(sh_path, glsl, n);
                    fprintf(mf, "frag %016llx fsaez_%016llx.frag\n", (unsigned long long)fek, (unsigned long long)fek);
                }
            }
            uint64_t fak = dk_game_fs_atest_key(&rec.pk, sizeof rec.pk);
            if (seen_add(seen_fs, &n_fs, 16384, fak)) {
                int n = emit_fs_dk(&rec.pk, 2, glsl, sizeof glsl);
                if (n > 0) {
                    snprintf(sh_path, sizeof sh_path, "%s/fsa_%016llx.frag", out_dir, (unsigned long long)fak);
                    write_file(sh_path, glsl, n);
                    fprintf(mf, "frag %016llx fsa_%016llx.frag\n", (unsigned long long)fak, (unsigned long long)fak);
                }
            }
            uint64_t fsk = dk_game_fs_sgn_key(&rec.pk, sizeof rec.pk);
            if (seen_add(seen_fs, &n_fs, 16384, fsk)) {
                int n = emit_fs_dk(&rec.pk, 3, glsl, sizeof glsl);
                if (n > 0) {
                    snprintf(sh_path, sizeof sh_path, "%s/fssgn_%016llx.frag", out_dir, (unsigned long long)fsk);
                    write_file(sh_path, glsl, n);
                    fprintf(mf, "frag %016llx fssgn_%016llx.frag\n", (unsigned long long)fsk, (unsigned long long)fsk);
                }
            }
        }
    }

    fclose(mf);
    fclose(in);
    printf("dk_emit: %u records -> %zu unique VS, %zu unique FS\n", recs, n_vs, n_fs);
    return 0;
}
