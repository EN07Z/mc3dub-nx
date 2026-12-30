#!/usr/bin/env python3
"""
tools/opt_gen_nx.py -- Post-lift optimizer for work-<game>/gen/recomp_0*.c on Switch.

Idempotent, 100% behavior-preserving transforms:
  1. Rename functions natively overridden in src/games/remix/recomp_fast_nx.c
     from sub_XXXXXXXX -> sub_XXXXXXXX_orig so the -O3 NEON/C overrides link
     cleanly (and _orig stays available for comparison/difftesting).
  2. Inline direct call sites to ultra-hot tiny leaves (sub_002DAE60 _ftol2,
     sub_0041A2C0 cvttss2si, sub_000E8F30 array getter), eliminating guest
     stack pushes, TLS register spills/reloads, and cross-TU branch overhead.
  3. Strip RECOMP_PREEMPT() from non-looping, non-ICALL, non-self-recursive
     functions (eliminating ~1,000,000+ redundant g_gil_contended loads/sec
     and allowing small callees to compile frameless).
  4. Localize any unlocalized xmm0..xmm7, mm0..mm7, and esp registers into C
     locals backed by recomp_leaf_ld_* / recomp_leaf_st_*.
  5. Apply profile-guided Cortex-A57 hot/cold section & optimization attributes
     (RECOMP_HOT_FUNC = hot + -O3 in .text.hot for Top 500 racing functions;
     RECOMP_COLD_FUNC = cold + -Os in .text.unlikely for untouched cold code)
     from config/remix/hot_funcs_nx.txt so 87%+ of Core 0 fits contiguously in
     Cortex-A57 L1I / L2 / ITLB.

Usage:
  python3 tools/opt_gen_nx.py work-remix/gen [--hot config/remix/hot_funcs_nx.txt] [--dry-run]
"""

import glob
import os
import re
import sys

# Functions natively implemented in src/games/remix/recomp_fast_nx.c.
NATIVE_OVERRIDES = {
    "sub_00416360",  # D3D::WriteCombineFlush (atomic seq_cst fence, no 0x100410 spin)
    "sub_004163C0",  # D3DDevice::KickOff (release-ordered DMA_PUT, no 0x100410 spin)
    "sub_00416470",  # D3DDevice::KickOffAndDrain (release-ordered DMA_PUT, no 0x100410 spin)
    "sub_002DAE60",  # MSVC _ftol2
    "sub_0041A2C0",  # cvttss2si
    "sub_000E8F30",  # array getter
    "sub_0008AB20",  # Mat4x4_Multiply (NEON)
    "sub_0008B5D0",  # Mat4x4_MultiplyThis (NEON)
    "sub_0008B5F0",  # Vec4_TransformByMat4x4 (NEON)
    "sub_001A2C70",  # Frustum_TestSphere (NEON)
    "sub_00086DE0",  # Mat3x3_FromEulerAngles (sinf/cosf)
    "sub_0008AF80",  # Mat4x4_Copy
    "sub_0008B080",  # Mat4x4_TransposeInPlace
    "sub_002D3040",  # UpdateCameraMatrices (fused NEON)
    "sub_00418C70",  # FastInvSqrt
    "sub_00418D00",  # Vec3_Normalize
    "sub_00416860",  # D3D::BeginPush
    "sub_00412D80",  # D3D::PushMethod1
    "sub_00412DB0",  # D3DDevice_SetRenderState
    "sub_004137F0",  # D3DDevice_SetTextureStageState
    "sub_004123D0",  # D3DDevice_SetTexture
    "sub_00415130",  # D3DDevice_SetStreamSource
    "sub_00414EB0",  # D3D::SetVertexShaderConstantCached
    "sub_00414F10",  # D3D::SetVertexShaderConstant1
    "sub_00415010",  # D3D::SetVertexShaderConstantN
    "sub_00413240",  # D3DDevice_SetTextureFactor
    "sub_00416020",  # TransposeMat4IntoPushbuf
    "sub_004201E0",  # D3D::EncodeRegisterCombinerInput
    "sub_0041DCF0",  # D3D::CommonSetRenderStateDispatcher
    "sub_0041DD70",  # D3D::LazySetStateVB
    "sub_00417820",  # D3DDevice_DrawIndexedVertices
    "sub_000E74A0",  # MeshStrip_Draw
    "sub_000DCF10",  # MeshStrip_DrawByIdx
    "sub_00416DFF",  # D3DDevice_ApplyStateBlock
    "sub_004145D0",  # D3DResource_AddRef
    "sub_00414610",  # D3DResource_Release
    "sub_0037C901",  # D3DXEffect_FindParam
    "sub_0037D396",  # D3DXEffect_SetTexture
    "sub_0042B3CC",  # WMA GetBits
    # Wave-2 native C / NEON overrides (+16 functions, ~12.5% self time)
    "sub_00418AA0",  # D3D Mat4x4_Multiply (NEON, 1.24M calls)
    "sub_00420280",  # D3D::LazySetCombiners (inlines 29 calls to 4201E0)
    "sub_0041CC20",  # D3D::LazySetTextureState
    "sub_00413950",  # D3D::UpdateViewportAndFog
    "sub_00415530",  # D3DDevice::SetVertexShader
    "sub_0041DAF0",  # D3D::LazySetTransforms (NEON)
    "sub_001A2F40",  # Frustum_TestSphere2 (fused NEON)
    "sub_0019A460",  # Light_GetCount (1.01M calls)
    "sub_0019FCE0",  # Light_Lookup
    "sub_0037F975",  # D3DXEffect::ApplyPass
    "sub_000E4F30",  # MC3 Texture::Bind
    "sub_0004F4F0",  # MC3 Material::Apply
    "sub_0004FB50",  # MC3 Material::DrawPasses (22.3% incl)
    "sub_000DD480",  # MC3 Mesh::DrawBuckets (15.0% incl)
    "sub_000DD550",  # MC3 Mesh::DrawBucketsLOD (20.5% incl)
    "sub_000E9360",  # MC3 ModelGroup::Draw (12.7% incl)
    # HUD indicator / sprite fixes (PRESS BACK overscan + upscale repeat-wrap border)
    "sub_000D0AF0",  # hudIndicator::OnLayout
    "sub_000D1010",  # hudIndicator::Draw
    "sub_000C4C90",  # hudSprite::Draw(pos, size, color)
    "sub_000C4A30",  # hudSprite::Draw(size, color)
    # Switch driving control default face-button flip (A<->B, X<->Y; menus keep A=Accept/B=Back)
    "sub_00269720",  # ControllerMaps::Load (tune/controller.maps presets)
    "sub_00276940",  # ControllerMap::SetDefault (fallback default map)
}

# Timer/ISR/worker functions that hold the guest lock (not sampled on Core 0
# by r32_prof, so keep them in .text.hot at -O3 to minimize GIL stall!).
EXTRA_HOT_FUNCS = {
    "sub_0044692D", "sub_00446853", "sub_004467CC", "sub_00446C46",
    "sub_00446776", "sub_00446313", "sub_00446FAF", "sub_004465C8",
    "sub_004462EF", "sub_00446674", "sub_0044480C", "sub_00442628",
    "sub_000172DE",
}

ALL_CANDS = (
    [("esp", "uint32_t")]
    + [(f"mm{i}", "RecompMmx") for i in range(8)]
    + [(f"xmm{i}", "RecompXmm") for i in range(8)]
)

REG_USE_RE = {r: re.compile(rf"\b(?:g_)?{r}\b") for r, _ in ALL_CANDS}
REG_DECL_RE = {
    r: re.compile(rf"\b(?:uint32_t|RecompMmx|RecompXmm)\s+g_{r}\s*=")
    for r, _ in ALL_CANDS
}

CALL_STMT_RE = re.compile(
    r"(?:"
    r"RECOMP_ABI_CALL\([^;]*?\);"
    r"|RECOMP_ICALL_SAFE_AT\([^;]*?\);"
    r"|RECOMP_ICALL_SAFE\([^;]*?\);"
    r"|RECOMP_ICALL\([^;]*?\);"
    r"|RECOMP_ITAIL\([^;]*?\);"
    r"|(?<!\w)sub_[0-9A-Fa-f]{8}(?:_gen)?\(\);"
    r"|recomp_guest_longjmp\([^;]*?\);"
    r"|recomp_debug_service\([^;]*?\);"
    r")"
)

LABEL_DEF_RE = re.compile(r"loc_([0-9A-Fa-f]+):")
GOTO_RE = re.compile(r"goto loc_([0-9A-Fa-f]+);")
RET_RE = re.compile(r"\breturn\s*;")

FUNC_RE = re.compile(
    r"((?:RECOMP_(?:HOT|COLD)_FUNC\s+)?void (sub_[0-9A-Fa-f]+(?:_gen|_orig)?|xbe_entry_point)\(void\)\r?\n\{)(.*?)(\r?\n\})",
    re.S,
)

# Full direct call line generated by lifter (with optional opt_nx xmm/mm wrap):
#   PUSH32(esp, 0x...u); ... RECOMP_ABI_CALL(0x002DAE60u, sub_002DAE60); ... /* call 0x002DAE60 */
DIRECT_CALL_LINE_RE = re.compile(
    r"([ \t]*)PUSH32\(esp,\s*0x[0-9A-Fa-f]+u\);[^\r\n]*?"
    r"RECOMP_ABI_CALL\(0x(002DAE60|0041A2C0|000E8F30)u,\s*sub_\2\);"
    r"[^\r\n]*?/\*\s*call 0x\2\s*\*/"
)


def strip_comments(text: str) -> str:
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def has_loop_or_icall_or_selfrec(fn_name: str, body_nc: str) -> bool:
    if "RECOMP_ICALL" in body_nc or "RECOMP_ITAIL" in body_nc or "RECOMP_SPIN_HINT" in body_nc:
        return True
    if "for (" in body_nc or "while (" in body_nc or "for(" in body_nc or "while(" in body_nc:
        return True
    # Check self-recursion (ignoring own name in comments, already stripped)
    if fn_name in body_nc:
        return True
    labels = {m.group(1): m.start() for m in LABEL_DEF_RE.finditer(body_nc)}
    for gm in GOTO_RE.finditer(body_nc):
        lbl = gm.group(1)
        if lbl in labels and labels[lbl] < gm.start():
            return True
    return False


def load_hot_profile(hot_path: str):
    hot_top = set()
    warm_all = set()
    if not hot_path or not os.path.exists(hot_path):
        return hot_top, warm_all
    rows = []
    with open(hot_path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            p = line.split()
            if len(p) >= 4 and p[0].startswith("sub_"):
                rows.append((p[0], int(p[1]), int(p[2]), int(p[3])))
    for name, sh, ih, calls in rows:
        warm_all.add(name)
    # Top 500 by self_hits (or high call count >= 100k) -> .text.hot + -O3
    by_self = sorted(rows, key=lambda r: -r[1])
    for name, sh, ih, calls in by_self[:500]:
        if sh > 0:
            hot_top.add(name)
    for name, sh, ih, calls in rows:
        if calls >= 100000:
            hot_top.add(name)
    return hot_top, warm_all


def inline_hot_calls(body: str, stats: dict) -> str:
    body_nc = strip_comments(body)
    has_eax = bool(re.search(r"\buint32_t\s+g_eax\s*=", body_nc))
    has_ecx = bool(re.search(r"\buint32_t\s+g_ecx\s*=", body_nc))
    has_edx = bool(re.search(r"\buint32_t\s+g_edx\s*=", body_nc))
    has_esp = bool(re.search(r"\buint32_t\s+g_esp\s*=", body_nc))
    has_fp  = bool(re.search(r"\bint\s+g_fp_top\s*=", body_nc))

    def repl(m: re.Match) -> str:
        indent = m.group(1)
        addr = m.group(2)
        if addr == "002DAE60":
            if has_fp:
                stats["inline_ftol2"] += 1
                st_eax = "g_eax = (uint32_t)_ft_r;" if has_eax else "recomp_leaf_st_eax((uint32_t)_ft_r);"
                st_edx = "g_edx = (uint32_t)(_ft_r >> 32);" if has_edx else "recomp_leaf_st_edx((uint32_t)(_ft_r >> 32));"
                return (
                    f"{indent}{{ double _ft_v = g_fp_stack[g_fp_top]; g_fp_top = (g_fp_top + 1u) & 7u; "
                    f"uint64_t _ft_r = recomp_ftol2_u64(_ft_v); {st_eax} {st_edx} }} /* inline _ftol2 */"
                )
            return m.group(0)
        elif addr == "0041A2C0":
            if has_esp:
                stats["inline_cvt_f2i"] += 1
                st_eax = "g_eax = _ci;" if has_eax else "recomp_leaf_st_eax(_ci);"
                return (
                    f"{indent}{{ uint32_t _ci = (uint32_t)MMX_CVT_F2I(MEMF(esp), 1); "
                    f"{st_eax} esp += 4u; }} /* inline 0x0041A2C0 */"
                )
            return m.group(0)
        elif addr == "000E8F30":
            if has_esp and has_ecx:
                stats["inline_000E8F30"] += 1
                st_eax = "g_eax = _gv;" if has_eax else "recomp_leaf_st_eax(_gv);"
                return (
                    f"{indent}{{ uint32_t _gi = MEM32(esp); uint32_t _gv = MEM32(MEM32(ecx + 8u) + _gi * 4u); "
                    f"{st_eax} ecx = _gi; esp += 4u; }} /* inline 0x000E8F30 */"
                )
            return m.group(0)
        return m.group(0)

    return DIRECT_CALL_LINE_RE.sub(repl, body)


def optimize_function(header: str, fn_name: str, body: str, footer: str,
                      hot_top: set, warm_all: set, stats: dict) -> str:
    nl = "\r\n" if "\r\n" in body else "\n"

    # Strip any prior RECOMP_HOT_FUNC / RECOMP_COLD_FUNC prefix for idempotency
    clean_hdr = re.sub(r"^RECOMP_(?:HOT|COLD)_FUNC\s+", "", header)

    # 1. Rename natively overridden functions -> sub_XXXXXXXX_orig
    if fn_name in NATIVE_OVERRIDES:
        clean_hdr = clean_hdr.replace(f"void {fn_name}(void)", f"void {fn_name}_orig(void)", 1)
        fn_name = fn_name + "_orig"
        stats["native_renamed"] += 1

    # 2. Inline direct calls to ultra-hot tiny leaves (skip _orig)
    if not fn_name.endswith("_orig"):
        body = inline_hot_calls(body, stats)

    body_nc = strip_comments(body)

    # 3. Strip RECOMP_PREEMPT() from non-looping, non-ICALL, non-self-recursive functions
    if "RECOMP_PREEMPT();" in body and not has_loop_or_icall_or_selfrec(fn_name, body_nc):
        body = body.replace(f"    RECOMP_PREEMPT();{nl}", "", 1)
        body = body.replace("RECOMP_PREEMPT();", "", 1)
        stats["preempt_stripped"] += 1

    # 4. Localize any unlocalized esp / mm0..7 / xmm0..7
    to_loc = []
    for r, ty in ALL_CANDS:
        if REG_DECL_RE[r].search(body_nc):
            continue
        if REG_USE_RE[r].search(body_nc):
            to_loc.append((r, ty))

    if to_loc and not re.search(r"\breturn\s*;\s*else\b", body_nc):
        stats["funcs_localized"] += 1
        for r, _ in to_loc:
            if r.startswith("xmm"):
                stats["xmm_regs"] += 1
            elif r.startswith("mm"):
                stats["mm_regs"] += 1
            elif r == "esp":
                stats["esp_regs"] += 1

        decl_str = " ".join(f"{ty} g_{r} = recomp_leaf_ld_{r}();" for r, ty in to_loc)
        st_str = " ".join(f"recomp_leaf_st_{r}(g_{r});" for r, _ in to_loc)
        ld_str = " ".join(f"g_{r} = recomp_leaf_ld_{r}();" for r, _ in to_loc)

        def wrap_call(m: re.Match) -> str:
            stmt = m.group(0)
            stats["calls_wrapped"] += 1
            return f"{{ {st_str} {stmt} {ld_str} }}"

        body = CALL_STMT_RE.sub(wrap_call, body)
        body = RET_RE.sub(f"{{ {st_str} return; }}", body)

        decl_line = f"    {decl_str} /* opt_nx locals */{nl}"
        m_pre = re.search(r"    RECOMP_PREEMPT\(\);\r?\n", body)
        if m_pre:
            idx = m_pre.end()
            body = body[:idx] + decl_line + body[idx:]
        else:
            if body.startswith(nl):
                body = nl + decl_line + body[len(nl):]
            else:
                body = decl_line + body

        body = body + f"{nl}    {st_str} /* opt_nx end */"

    # 5. Profile-guided Cortex-A57 hot/cold section placement
    if hot_top or warm_all:
        if fn_name in hot_top:
            clean_hdr = "RECOMP_HOT_FUNC " + clean_hdr
            stats["marked_hot"] += 1
        elif fn_name.endswith("_orig") or (fn_name.startswith("sub_") and fn_name not in warm_all):
            clean_hdr = "RECOMP_COLD_FUNC " + clean_hdr
            stats["marked_cold"] += 1

    return clean_hdr + body + footer


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: opt_gen_nx.py <gen_dir> [--hot <hot_funcs.txt>] [--dry-run]", file=sys.stderr)
        return 2
    gen_dir = sys.argv[1]
    dry_run = "--dry-run" in sys.argv[2:]
    hot_path = None
    for i, a in enumerate(sys.argv[2:], 2):
        if a == "--hot" and i + 1 < len(sys.argv):
            hot_path = sys.argv[i + 1]
    if hot_path is None:
        default_hot = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                   "config", "remix", "hot_funcs_nx.txt")
        if os.path.exists(default_hot):
            hot_path = default_hot

    hot_top, warm_all = load_hot_profile(hot_path)
    hot_top |= EXTRA_HOT_FUNCS
    warm_all |= EXTRA_HOT_FUNCS
    files = sorted(glob.glob(os.path.join(gen_dir, "recomp_0*.c")))
    if not files:
        print(f"No recomp_0*.c found in {gen_dir}", file=sys.stderr)
        return 1

    stats = {
        "files_changed": 0,
        "native_renamed": 0,
        "inline_ftol2": 0,
        "inline_cvt_f2i": 0,
        "inline_000E8F30": 0,
        "preempt_stripped": 0,
        "funcs_localized": 0,
        "xmm_regs": 0,
        "mm_regs": 0,
        "esp_regs": 0,
        "calls_wrapped": 0,
        "marked_hot": 0,
        "marked_cold": 0,
    }

    for path in files:
        with open(path, "r", encoding="utf-8", errors="ignore") as f:
            orig = f.read()

        def repl(m: re.Match) -> str:
            return optimize_function(m.group(1), m.group(2), m.group(3), m.group(4),
                                     hot_top, warm_all, stats)

        updated = FUNC_RE.sub(repl, orig)
        if updated != orig:
            stats["files_changed"] += 1
            if not dry_run:
                with open(path, "w", encoding="utf-8", newline="") as f:
                    f.write(updated)

    stubs_path = os.path.join(gen_dir, "recomp_stubs_unresolved.c")
    if os.path.exists(stubs_path):
        with open(stubs_path, "r", encoding="utf-8", errors="ignore") as f:
            stxt = f.read()
        snew = re.sub(
            r"\{\s*(?:g_esp|recomp_cpu_ptr\(\)->esp)\s*\+=\s*(\d+)\s*;",
            r"{ recomp_leaf_st_esp(recomp_leaf_ld_esp() + \1u);",
            stxt,
        )
        if snew != stxt and not dry_run:
            with open(stubs_path, "w", encoding="utf-8", newline="") as f:
                f.write(snew)

    mode = "DRY-RUN" if dry_run else "APPLIED"
    print(f"[opt_gen_nx] {mode} across {len(files)} files (hot_top={len(hot_top)}, warm={len(warm_all)}):")
    for k, v in stats.items():
        print(f"  {k}: {v}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
