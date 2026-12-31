#!/usr/bin/env python3
"""
dk_shaders.py -- Offline DKSH Maxwell shader pipeline for mc3remix-nx (Deko3D).

Compiles:
  1. All fixed-pass shaders (fullscreen VS, color-to-depth, zconv, movie YUV
     upscale, UI upscale, FXAA/sharpen/fill present, fill steady, touchpad,
     placeholder, and generic fallback VS/FS).
  2. Game vertex/fragment shaders from one or more progcache.bin files
     (NVPC records, using tools/dk_emit compiled from gl_vsh.c + gl_psh.c).
  3. Optional GLSL dump files from RECOMP_GL_SHADER_DUMP=<dir>.

Every shader is compiled offline with devkitPro's `uam` into a DKSH module and
packed into a single keyed DKPK v1 binary (`mc3dub.dkpk`).

Usage:
  python3 tools/dk_shaders.py --out work-remix/shaders/mc3dub.dkpk \
      [--progcache path/to/progcache.bin ...] \
      [--dump-dir path/to/shader_dump] \
      [--uam /opt/devkitpro/tools/bin/uam]
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

DK_PACK_MAGIC = 0x4B504B44  # "DKPK"
DK_PACK_VERSION = 1
DK_STAGE_VERTEX = 0
DK_STAGE_FRAGMENT = 1
FNV64_BASIS = 14695981039346656037
FNV64_PRIME = 1099511628211


def fnv1a64(data: bytes, h: int = FNV64_BASIS) -> int:
    for b in data:
        h = ((h ^ b) * FNV64_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


def fixed_key(name: str) -> int:
    return fnv1a64(name.encode("ascii"))


# ---------------------------------------------------------------------------
# Fixed-pass shaders (GLSL 4.60 for uam, explicit bindings, 256-byte UBOs)
# ---------------------------------------------------------------------------

FIXED_SHADERS: dict[str, tuple[str, str]] = {
    "fixed:vs_fullscreen": (
        "vert",
        """#version 460
layout(location = 0) out vec2 vUV;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vUV = p;
    /* True OriginUpperLeft (matches thug2-nx kBlitHlsl): p=(0,0) -> NDC (-1,+1) (row 0 = top). */
    gl_Position = vec4(p * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}
""",
    ),
    "fixed:vs_present": (
        "vert",
        """#version 460
layout(binding = 0) uniform sampler2D u_state;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_rcp_max;  /* xy = rcp, zw = max */
    vec4 u_full;     /* u0 u1 v0 v1 */
    vec4 u_crop;     /* u0 u1 v0 v1 */
    vec4 u_band_opt; /* xy = band, z = sharp, w = flags (bit0=fill, bit1=steady, bit2=fxaa, bit3=flipy) */
    vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec2 vUV;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
    int flags = int(u_band_opt.w + 0.5);
    bool do_fill = (flags & 1) != 0;
    bool do_flipy = (flags & 8) != 0;
    vec2 t = vec2(p.x, do_flipy ? (1.0 - p.y) : p.y);
    bool filled = do_fill && (textureLod(u_state, vec2(0.5), 0.0).r >= 0.5);
    vec4 R = filled ? u_crop : u_full;
    vUV = vec2(mix(R.x, R.y, t.x), mix(R.z, R.w, t.y));
}
""",
    ),
    "fixed:fs_color_to_depth": (
        "frag",
        """#version 460
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_src;
layout(location = 0) out vec4 oColor;
void main() {
    ivec2 sz = textureSize(u_src, 0);
    vec4 c = texelFetch(u_src, clamp(ivec2(vUV * vec2(sz)), ivec2(0), sz - 1), 0);
    vec3 b = floor(vec3(c.a, c.r, c.g) * 255.0 + 0.5);
    gl_FragDepth = (b.x * 65536.0 + b.y * 256.0 + b.z) / 16777215.0;
    oColor = vec4(0.0);
}
""",
    ),
    "fixed:fs_zconv": (
        "frag",
        """#version 460
layout(early_fragment_tests) in;
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_depth;
layout(std140, binding = 0) uniform FixedU {
    vec4 p0; /* unused: canonical ARGB (mid, lo, 0, hi); ABGR uses hardware view swizzle */
    vec4 p1; vec4 p2; vec4 p3; vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
void main() {
    ivec2 sz = textureSize(u_depth, 0);
    float z = texelFetch(u_depth, clamp(ivec2(vUV * vec2(sz)), ivec2(0), sz - 1), 0).r;
    uint v = uint(clamp(z, 0.0, 1.0) * 16777215.0 + 0.5);
    float hi = float(v >> 16u) * (1.0 / 255.0);
    float mid = float((v >> 8u) & 255u) * (1.0 / 255.0);
    float lo = float(v & 255u) * (1.0 / 255.0);
    oColor = vec4(mid, lo, 0.0, hi);
}
""",
    ),
    "fixed:fs_movie_yuv": (
        "frag",
        """#version 460
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_y;
layout(binding = 1) uniform sampler2D u_u;
layout(binding = 2) uniform sampler2D u_v;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_m0;
    vec4 u_m1;
    vec4 u_m2;
    vec4 u_sz;    /* out w, h; luma w, h */
    vec4 u_misc;  /* x = alpha */
    vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
vec4 cr(float t) {
    float t2 = t * t, t3 = t2 * t;
    return vec4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0,
                -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2);
}
void main() {
    vec2 uv = vUV;
    vec2 p = uv * u_sz.zw - 0.5, f = fract(p);
    ivec2 b = ivec2(floor(p)) - 1, mx = ivec2(u_sz.zw) - 1;
    vec4 wx = cr(f.x), wy = cr(f.y);
    float yv = 0.0;
    for (int j = 0; j < 4; j++) {
        float row = 0.0;
        for (int i = 0; i < 4; i++)
            row += wx[i] * texelFetch(u_y, clamp(b + ivec2(i, j), ivec2(0), mx), 0).r;
        yv += wy[j] * row;
    }
    vec4 c = vec4(clamp(yv, 0.0, 1.0), texture(u_u, uv).r, texture(u_v, uv).r, 1.0);
    oColor = vec4(clamp(vec3(dot(u_m0, c), dot(u_m1, c), dot(u_m2, c)), 0.0, 1.0), u_misc.x);
}
""",
    ),
    "fixed:fs_ui_scale": (
        "frag",
        """#version 460
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_src;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_sz; /* out w, h; source w, h */
    vec4 p1; vec4 p2; vec4 p3; vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
vec4 cr(float t) {
    float t2 = t * t, t3 = t2 * t;
    return vec4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0,
                -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2);
}
void main() {
    vec2 p = vUV * u_sz.zw - 0.5, f = fract(p);
    ivec2 b = ivec2(floor(p)) - 1, mx = ivec2(u_sz.zw) - 1;
    vec4 wx = cr(f.x), wy = cr(f.y), acc = vec4(0.0);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            vec4 c = texelFetch(u_src, clamp(b + ivec2(i, j), ivec2(0), mx), 0);
            acc += wx[i] * wy[j] * vec4(c.rgb * c.a, c.a);
        }
    float a = clamp(acc.a, 0.0, 1.0);
    oColor = vec4(a > 0.0 ? clamp(acc.rgb / max(acc.a, 1e-4), 0.0, 1.0) : vec3(0.0), a);
}
""",
    ),
    "fixed:fs_present_fxaa": (
        "frag",
        """#version 460
layout(early_fragment_tests) in;
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_tex;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_rcp_max;  /* xy = rcp, zw = max */
    vec4 u_full;     /* u0 u1 v0 v1 */
    vec4 u_crop;     /* u0 u1 v0 v1 */
    vec4 u_band_opt; /* xy = band, z = sharp, w = flags */
    vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
/* ClampToEdge sampler clamps lower bound in HW; only clamp upper crop edge. */
vec3 S(vec2 p) { return texture(u_tex, min(p, u_rcp_max.zw)).rgb; }
float L(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
float LA(vec2 p) { return L(S(p)); }
void main() {
    vec2 uv = vUV;
    vec2 r = u_rcp_max.xy;
    vec3 cM = S(uv);
    vec3 cn = S(uv + vec2(0.0, -r.y)), cs = S(uv + vec2(0.0, r.y));
    vec3 ce = S(uv + vec2(r.x, 0.0)), cw = S(uv + vec2(-r.x, 0.0));
    float m = L(cM), n = L(cn), s = L(cs), e = L(ce), w = L(cw);
    float lo = min(m, min(min(n, s), min(e, w)));
    float hi = max(m, max(max(n, s), max(e, w)));
    float range = hi - lo;
    if (range < max(0.0312, hi * 0.125)) {
        float sharp = u_band_opt.z;
        if (sharp > 0.0) {
            vec3 mn = min(cM, min(min(cn, cs), min(ce, cw)));
            vec3 mx = max(cM, max(max(cn, cs), max(ce, cw)));
            vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
            vec3 wt = -amp * sharp;
            cM = clamp((cM + wt * (cn + cs + ce + cw)) / (1.0 + 4.0 * wt), 0.0, 1.0);
        }
        oColor = vec4(cM, 1.0);
    } else {
        float nw = LA(uv + vec2(-r.x, -r.y)), ne = LA(uv + vec2(r.x, -r.y));
        float sw = LA(uv + vec2(-r.x, r.y)), se = LA(uv + vec2(r.x, r.y));
        float eh = abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e);
        float ev = abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
        bool horz = eh >= ev;
        float a = horz ? n : w, b = horz ? s : e;
        float ga = a - m, gb = b - m;
        bool sideA = abs(ga) >= abs(gb);
        float grad = 0.25 * max(abs(ga), abs(gb));
        float stp = horz ? r.y : r.x;
        float side = sideA ? a : b;
        if (sideA) stp = -stp;
        float mid = 0.5 * (m + side);
        vec2 p0 = uv, dir = horz ? vec2(r.x, 0.0) : vec2(0.0, r.y);
        if (horz) p0.y += 0.5 * stp; else p0.x += 0.5 * stp;
        vec2 pn = p0 - dir, pp = p0 + dir;
        float en = LA(pn) - mid, ep = LA(pp) - mid;
        bool dn = abs(en) >= grad, dp = abs(ep) >= grad;
        /* FXAA 3.11 Console / Quality-12 (5 steps: cuts Maxwell regs & size ~2.5x). */
        const float Q[5] = float[5](1.0, 1.5, 2.0, 2.0, 4.0);
        for (int i = 0; i < 5 && !(dn && dp); i++) {
            if (!dn) { pn -= dir * Q[i]; en = LA(pn) - mid; dn = abs(en) >= grad; }
            if (!dp) { pp += dir * Q[i]; ep = LA(pp) - mid; dp = abs(ep) >= grad; }
        }
        float distN = horz ? uv.x - pn.x : uv.y - pn.y;
        float distP = horz ? pp.x - uv.x : pp.y - uv.y;
        bool nearN = distN < distP;
        float dist = min(distN, distP), span = distN + distP;
        bool good = ((nearN ? en : ep) < 0.0) != (m - mid < 0.0);
        float off = (good && span > 1e-6) ? (0.5 - dist / span) : 0.0;
        float avg = (2.0 * (n + s + e + w) + nw + ne + sw + se) * (1.0 / 12.0);
        float sp = clamp(abs(avg - m) / range, 0.0, 1.0);
        sp = (-2.0 * sp + 3.0) * sp * sp;
        off = max(off, sp * sp * 0.75);
        vec2 f = uv;
        if (horz) f.y += off * stp; else f.x += off * stp;
        oColor = vec4(S(f), 1.0);
    }
}
""",
    ),
    "fixed:fs_present_fast": (
        "frag",
        """#version 460
layout(early_fragment_tests) in;
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_tex;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_rcp_max;
    vec4 u_full;
    vec4 u_crop;
    vec4 u_band_opt;
    vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
vec3 S(vec2 p) { return texture(u_tex, min(p, u_rcp_max.zw)).rgb; }
void main() {
    vec2 uv = vUV;
    vec3 cM = S(uv);
    float sharp = u_band_opt.z;
    if (sharp > 0.0) {
        vec2 r = u_rcp_max.xy;
        vec3 cn = S(uv + vec2(0.0, -r.y)), cs = S(uv + vec2(0.0, r.y));
        vec3 ce = S(uv + vec2(r.x, 0.0)), cw = S(uv + vec2(-r.x, 0.0));
        vec3 mn = min(cM, min(min(cn, cs), min(ce, cw)));
        vec3 mx = max(cM, max(max(cn, cs), max(ce, cw)));
        vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
        vec3 wt = -amp * sharp;
        cM = clamp((cM + wt * (cn + cs + ce + cw)) / (1.0 + 4.0 * wt), 0.0, 1.0);
    }
    oColor = vec4(cM, 1.0);
}
""",
    ),
    "fixed:fs_present_bars": (
        "frag",
        """#version 460
layout(early_fragment_tests) in;
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_tex;
layout(binding = 1) uniform sampler2D u_state;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_rcp_max;
    vec4 u_full;
    vec4 u_crop;
    vec4 u_band_opt;
    vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
vec3 S(vec2 p) { return texture(u_tex, clamp(p, 0.5 * u_rcp_max.xy, u_rcp_max.zw)).rgb; }
bool bars() {
    for (int k = 0; k < 8; k++) {
        float v = mix(u_full.z, u_full.w, (float(k) + 0.5) / 8.0);
        vec3 a = texture(u_tex, vec2(u_band_opt.x, v)).rgb;
        vec3 b = texture(u_tex, vec2(u_band_opt.y, v)).rgb;
        if (max(max(a.r, a.g), max(a.b, max(b.r, max(b.g, b.b)))) > 0.008) return false;
    }
    return true;
}
void main() {
    int flags = int(u_band_opt.w + 0.5);
    bool do_fill = (flags & 1) != 0;
    bool do_flipy = (flags & 8) != 0;
    vec2 t = vec2(vUV.x, do_flipy ? (1.0 - vUV.y) : vUV.y);
    bool filled = do_fill && bars();
    vec4 R = filled ? u_crop : u_full;
    vec2 uv = vec2(mix(R.x, R.y, t.x), mix(R.z, R.w, t.y));
    oColor = vec4(S(uv), 1.0);
}
""",
    ),
    "fixed:fs_fill_steady": (
        "frag",
        """#version 460
layout(early_fragment_tests) in;
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_tex;
layout(binding = 1) uniform sampler2D u_state;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_full;
    vec4 u_band; /* xy = band centres, z = band width */
    vec4 p2; vec4 p3; vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
void main() {
    float cur = texture(u_state, vec2(0.5)).r;
    /* Probe interior first: if the whole frame is black (fade-to-black),
     * hold the current fill state so transitions never trigger a false zoom. */
    bool has_pic = false;
    for (int iy = 0; iy < 3 && !has_pic; iy++) {
        float cv = mix(u_full.z, u_full.w, (float(iy) + 1.0) / 4.0);
        for (int ix = 0; ix < 3; ix++) {
            float cu = mix(u_full.x, u_full.y, (float(ix) + 1.5) / 5.0);
            vec3 c = texture(u_tex, vec2(cu, cv)).rgb;
            if (max(c.r, max(c.g, c.b)) > 0.012) { has_pic = true; break; }
        }
    }
    if (!has_pic) {
        oColor = vec4(cur);
        return;
    }
    /* Full 3 x 12 grid across both side bands (matches nv2a_gl.c geometry),
     * requiring BOTH outer bands to be genuinely black (<= 1 lit sample per
     * side of 36). Loading-screen circles are already frozen via fill_freeze,
     * so dark 16:9 garage scenes with checkerboard borders never false-zoom. */
    int litL = 0, litR = 0;
    for (int k = 0; k < 12; k++) {
        float v = mix(u_full.z, u_full.w, (float(k) + 0.5) / 12.0);
        for (int c = -1; c <= 1; c++) {
            float du = float(c) * 0.3 * u_band.z;
            vec3 a = texture(u_tex, vec2(u_band.x + du, v)).rgb;
            vec3 b = texture(u_tex, vec2(u_band.y + du, v)).rgb;
            if (max(a.r, max(a.g, a.b)) > 0.008) litL++;
            if (max(b.r, max(b.g, b.b)) > 0.008) litR++;
        }
    }
    bool is_43 = (litL <= 1) && (litR <= 1);
    float s = cur + (is_43 ? 0.125 : -0.125);
    oColor = vec4(clamp(s, 0.0, 1.0));
}
""",
    ),
    "fixed:fs_touchpad": (
        "frag",
        """#version 460
layout(location = 0) in vec2 vUV;
layout(binding = 0) uniform sampler2D u_tex;
layout(location = 0) out vec4 oColor;
void main() {
    oColor = texture(u_tex, vUV);
}
""",
    ),
    "fixed:fs_placeholder": (
        "frag",
        """#version 460
layout(location = 0) in vec2 vUV;
layout(std140, binding = 0) uniform FixedU {
    vec4 u_color;
    vec4 p1; vec4 p2; vec4 p3; vec4 p4; vec4 p5; vec4 p6; vec4 p7;
    vec4 pad[8];
};
layout(location = 0) out vec4 oColor;
void main() {
    oColor = u_color;
}
""",
    ),
    "fixed:vs_fallback": (
        "vert",
        """#version 460
layout(location = 0) in vec4 v0;
layout(location = 3) in vec4 v3;
layout(location = 9) in vec4 v9;
layout(std140, binding = 0) uniform DkVsU {
    vec4 u_surf;
    vec4 u_vpoff;
    vec4 u_aa;
    vec4 u_m[4];
    vec4 u_mv[4];
    vec4 u_tm[16];
    vec4 u_fogplane;
    vec4 u_fog0;
    vec4 u_fog1;
    vec4 u_pad[2];
};
layout(location = 0) out vec4 vD0;
layout(location = 1) out vec4 vD1;
layout(location = 2) out vec4 vT0;
layout(location = 3) out vec4 vT1;
layout(location = 4) out vec4 vT2;
layout(location = 5) out vec4 vT3;
layout(location = 6) out float vFog;
void main() {
    int xform = int(u_aa.w);
    if (xform == 1) {
        vec4 clip = vec4(dot(u_m[0], v0), dot(u_m[1], v0), dot(u_m[2], v0), dot(u_m[3], v0));
        float w = abs(clip.w) < 1e-6 ? 1e-6 : clip.w;
        vec3 sw = clip.xyz + u_vpoff.xyz * w;
        sw.xy *= u_aa.xy;
        gl_Position = vec4(sw.x * u_surf.x - w, -(sw.y * u_surf.y - w), clamp(sw.z * u_surf.z, 0.0, w), w);
    } else {
        float w = (v0.w > 0.0) ? 1.0 / v0.w : 1.0;
        gl_Position = vec4(v0.x * w * u_surf.x - w, -(v0.y * w * u_surf.y - w), clamp(v0.z * w * u_surf.z, 0.0, w), w);
    }
    vD0 = clamp(v3, 0.0, 1.0);
    vD1 = vec4(0.0, 0.0, 0.0, 1.0);
    vT0 = v9; vT1 = vec4(0.0); vT2 = vec4(0.0); vT3 = vec4(0.0);
    vFog = 1.0;
}
""",
    ),
    "fixed:fs_fallback": (
        "frag",
        """#version 460
layout(location = 0) in vec4 vD0;
layout(location = 2) in vec4 vT0;
layout(std140, binding = 0) uniform DkFsU {
    vec4 u_tscale[4];
    vec4 u_c0[8];
    vec4 u_c1[8];
    vec4 u_fc0;
    vec4 u_fc1;
    vec4 u_fogcolor;
    int  u_alpha_func;
    float u_alpha_ref;
    int  u_sgn;
    int  u_pad0;
};
layout(binding = 0) uniform sampler2D t0;
layout(location = 0) out vec4 fragColor;
void main() {
    /* Graceful textured fallback for any unseen NV2A combiner key (still logged to progcache_missing.bin). */
    float w0 = mix(1.0, vT0.w, step(1e-8, abs(vT0.w)));
    vec4 tex = texture(t0, vT0.xy * (u_tscale[0].xy / w0));
    fragColor = clamp(tex * vD0, 0.0, 1.0);
    float ar = fragColor.a * 255.0;
    int cmp = int(ar < u_alpha_ref) | (int(ar == u_alpha_ref) << 1) | (int(ar > u_alpha_ref) << 2);
    if ((u_alpha_func & cmp) == 0) discard;
}
""",
    ),
}


def find_uam(explicit: str | None) -> str:
    if explicit and os.path.isfile(explicit):
        return explicit
    for cand in (
        "/opt/devkitpro/tools/bin/uam",
        "/opt/devkitpro/tools/bin/uam.exe",
        r"C:\devkitPro\tools\bin\uam.exe",
        shutil.which("uam") or "",
    ):
        if cand and os.path.isfile(cand):
            return cand
    sys.exit("error: uam not found (pass --uam <path>)")


def find_or_build_dk_emit(repo_root: str, work_dir: str) -> str:
    exe = os.path.join(work_dir, "dk_emit.exe" if os.name == "nt" else "dk_emit")
    src = os.path.join(repo_root, "tools", "dk_emit.c")
    vsh = os.path.join(repo_root, "xboxrecomp", "src", "nv2a_gl", "gl_vsh.c")
    psh = os.path.join(repo_root, "xboxrecomp", "src", "nv2a_gl", "gl_psh.c")
    hdr = os.path.join(repo_root, "xboxrecomp", "src", "nv2a_dk", "dk_pack.h")
    deps = [src, vsh, psh, hdr]
    if os.path.isfile(exe) and all(os.path.getmtime(exe) >= os.path.getmtime(d) for d in deps):
        return exe
    cc = shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("error: no host C compiler (clang/gcc) found to build tools/dk_emit.c")
    os.makedirs(work_dir, exist_ok=True)
    cmd = [cc, "-O2", "-std=c11", "-o", exe, src, vsh, psh, "-lm"]
    print("building dk_emit:", " ".join(cmd))
    subprocess.run(cmd, check=True)
    return exe


def compile_dksh(uam: str, stage: str, src_path: str, out_path: str) -> bytes:
    cmd = [uam, "-s", stage, "-o", out_path, src_path]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"uam failed ({stage} {os.path.basename(src_path)}):\n{res.stdout}\n{res.stderr}"
        )
    with open(out_path, "rb") as f:
        return f.read()


def align_up(n: int, a: int) -> int:
    return (n + a - 1) & ~(a - 1)


def write_pack(out_path: str, entries: list[tuple[int, int, bytes]]) -> None:
    entries.sort(key=lambda e: (e[0], e[1]))
    hdr_size = 32  # 8 * uint32
    tbl_size = len(entries) * 24  # uint64 + 4*uint32
    data_start = align_up(hdr_size + tbl_size, 256)

    blob = bytearray()
    table = bytearray()
    cur = data_start
    for key, stage, dksh in entries:
        cur = align_up(cur, 256)
        pad = cur - (data_start + len(blob))
        if pad:
            blob.extend(b"\x00" * pad)
        table.extend(struct.pack("<QIIII", key, stage, cur, len(dksh), 0))
        blob.extend(dksh)
        cur += len(dksh)

    header = struct.pack(
        "<IIIIIIII",
        DK_PACK_MAGIC,
        DK_PACK_VERSION,
        len(entries),
        hdr_size,
        data_start,
        0,
        0,
        0,
    )
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(table)
        f.write(b"\x00" * (data_start - hdr_size - tbl_size))
        f.write(blob)


def main() -> int:
    ap = argparse.ArgumentParser(description="Compile mc3remix-nx DKSH shader pack (mc3dub.dkpk)")
    ap.add_argument("--out", required=True, help="Output .dkpk file path")
    ap.add_argument("--progcache", action="append", default=[], help="NVPC progcache.bin (repeatable)")
    ap.add_argument("--uam", default=None, help="Path to devkitPro uam binary")
    ap.add_argument("--work", default=None, help="Temp/build dir for dk_emit")
    args = ap.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    uam = find_uam(args.uam)
    work_dir = args.work or os.path.join(os.path.dirname(os.path.abspath(args.out)), "build")
    os.makedirs(work_dir, exist_ok=True)

    packed: dict[tuple[int, int], bytes] = {}
    failed = 0

    with tempfile.TemporaryDirectory(prefix="mc3dk_") as td:
        # 1. Compile all fixed-pass shaders
        for name, (stage_str, glsl) in FIXED_SHADERS.items():
            ext = ".vert" if stage_str == "vert" else ".frag"
            sp = os.path.join(td, name.replace(":", "_") + ext)
            op = sp + ".dksh"
            with open(sp, "w", encoding="utf-8", newline="\n") as f:
                f.write(glsl)
            stage = DK_STAGE_VERTEX if stage_str == "vert" else DK_STAGE_FRAGMENT
            key = fixed_key(name)
            try:
                dksh = compile_dksh(uam, stage_str, sp, op)
                packed[(key, stage)] = dksh
                print(f"  [ok] {name:28s} key=0x{key:016x} ({len(dksh)} bytes)")
            except RuntimeError as e:
                print(f"  [FAIL] {e}", file=sys.stderr)
                failed += 1

        # 2. Emit & compile game shaders from progcache.bin files
        caches = [p for p in args.progcache if os.path.isfile(p)]
        if caches:
            emitter = find_or_build_dk_emit(repo_root, work_dir)
            for idx, pc in enumerate(caches):
                sub = os.path.join(td, f"pc_{idx}")
                os.makedirs(sub, exist_ok=True)
                subprocess.run([emitter, pc, sub], check=True)
                mf = os.path.join(sub, "manifest.txt")
                if not os.path.isfile(mf):
                    continue
                with open(mf, "r", encoding="utf-8") as f:
                    for line in f:
                        parts = line.strip().split()
                        if len(parts) != 3:
                            continue
                        stage_str, key_hex, fname = parts
                        key = int(key_hex, 16)
                        stage = DK_STAGE_VERTEX if stage_str == "vert" else DK_STAGE_FRAGMENT
                        if (key, stage) in packed:
                            continue
                        sp = os.path.join(sub, fname)
                        op = sp + ".dksh"
                        try:
                            dksh = compile_dksh(uam, stage_str, sp, op)
                            packed[(key, stage)] = dksh
                        except RuntimeError as e:
                            print(f"  [FAIL] {e}", file=sys.stderr)
                            failed += 1

    entries = [(k, s, b) for (k, s), b in packed.items()]
    write_pack(args.out, entries)
    total_kb = os.path.getsize(args.out) / 1024.0
    print(f"wrote {args.out}: {len(entries)} DKSH module(s), {total_kb:.1f} KiB, {failed} failure(s)")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
