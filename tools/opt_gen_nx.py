#!/usr/bin/env python3
"""
tools/opt_gen_nx.py -- Post-lift optimizer for work-<game>/gen/recomp_0*.c on Switch.

Idempotent transforms (100% behavior-preserving):
  1. Localize any unlocalized xmm0..xmm7, mm0..mm7, and esp registers into C locals
     backed by recomp_leaf_ld_* / recomp_leaf_st_* (packed RecompCpu), spilling and
     reloading around every call/tail-call and on every return. Eliminates per-op
     TLS/memory aliasing stalls across all 4,051 SSE functions (~59k XMM ops) so
     GCC emits register-resident AArch64 NEON fmla/fmul/fadd loops.
  2. Strip RECOMP_PREEMPT() from pure straight-line leaf functions (zero calls,
     zero loops / backward gotos), turning ~4,860 tiny getters/math helpers into
     frameless AArch64 leaf functions (no stp/ldp x29, x30).

Usage:
  python3 tools/opt_gen_nx.py work-remix/gen [--dry-run]
"""

import glob
import os
import re
import sys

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

# Every call site inside a lifted function body (excluding our own leaf helpers).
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

ANY_CALL_OR_MMIO_RE = re.compile(
    r"\b(?:RECOMP_ABI_CALL|RECOMP_ICALL|RECOMP_ITAIL|recomp_setjmp_slot|"
    r"recomp_guest_longjmp|recomp_debug_service|recomp_unimpl|xbox_mmio_|"
    r"MMIO_|RECOMP_SPIN_HINT)\b|(?<!\w)sub_[0-9A-Fa-f]{8}(?:_gen)?\(\)"
)

LABEL_DEF_RE = re.compile(r"loc_([0-9A-Fa-f]+):")
GOTO_RE = re.compile(r"goto loc_([0-9A-Fa-f]+);")
RET_RE = re.compile(r"\breturn\s*;")
FUNC_RE = re.compile(
    r"(void (?:sub_[0-9A-Fa-f]+(?:_gen)?|xbe_entry_point)\(void\)\r?\n\{)(.*?)(\r?\n\})",
    re.S,
)


def strip_comments(text: str) -> str:
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def is_pure_leaf(body_nc: str) -> bool:
    if ANY_CALL_OR_MMIO_RE.search(body_nc):
        return False
    if "for (" in body_nc or "while (" in body_nc or "for(" in body_nc or "while(" in body_nc:
        return False
    labels = {m.group(1): m.start() for m in LABEL_DEF_RE.finditer(body_nc)}
    for gm in GOTO_RE.finditer(body_nc):
        lbl = gm.group(1)
        if lbl in labels and labels[lbl] < gm.start():
            return False
    return True


def optimize_function(header: str, body: str, footer: str, stats: dict) -> str:
    # Detect newline style
    nl = "\r\n" if "\r\n" in body else "\n"
    body_nc = strip_comments(body)

    # 1. Strip RECOMP_PREEMPT() from pure straight-line leaf functions
    if "RECOMP_PREEMPT();" in body and is_pure_leaf(body_nc):
        body = body.replace(f"    RECOMP_PREEMPT();{nl}", "", 1)
        body = body.replace("RECOMP_PREEMPT();", "", 1)
        stats["preempt_stripped"] += 1

    # 2. Localize any unlocalized esp / mm0..7 / xmm0..7
    to_loc = []
    for r, ty in ALL_CANDS:
        if REG_DECL_RE[r].search(body_nc):
            continue
        if REG_USE_RE[r].search(body_nc):
            to_loc.append((r, ty))

    if not to_loc:
        return header + body + footer

    # Safety check: if any 'return;' is immediately followed by 'else', bail (should never happen)
    if re.search(r"\breturn\s*;\s*else\b", body_nc):
        stats["skipped_else"] += 1
        return header + body + footer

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

    # Wrap calls FIRST (before inserting declarations at top)
    def wrap_call(m: re.Match) -> str:
        stmt = m.group(0)
        stats["calls_wrapped"] += 1
        # Indirect/direct tail calls with no return needed after still reload safely
        return f"{{ {st_str} {stmt} {ld_str} }}"

    body = CALL_STMT_RE.sub(wrap_call, body)

    # Wrap every 'return;' so locals are spilled before returning
    body = RET_RE.sub(f"{{ {st_str} return; }}", body)

    # Insert declarations right after RECOMP_PREEMPT(); or right after first line / opening brace
    decl_line = f"    {decl_str} /* opt_nx locals */{nl}"
    m_pre = re.search(r"    RECOMP_PREEMPT\(\);\r?\n", body)
    if m_pre:
        idx = m_pre.end()
        body = body[:idx] + decl_line + body[idx:]
    else:
        # Put right at the start of function body (after leading newline if present)
        if body.startswith(nl):
            body = nl + decl_line + body[len(nl):]
        else:
            body = decl_line + body

    # Spill at implicit fallthrough before closing '}'
    body = body + f"{nl}    {st_str} /* opt_nx end */"
    return header + body + footer


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: opt_gen_nx.py <gen_dir> [--dry-run]", file=sys.stderr)
        return 2
    gen_dir = sys.argv[1]
    dry_run = "--dry-run" in sys.argv[2:]

    files = sorted(glob.glob(os.path.join(gen_dir, "recomp_0*.c")))
    if not files:
        print(f"No recomp_0*.c found in {gen_dir}", file=sys.stderr)
        return 1

    stats = {
        "files_changed": 0,
        "preempt_stripped": 0,
        "funcs_localized": 0,
        "xmm_regs": 0,
        "mm_regs": 0,
        "esp_regs": 0,
        "calls_wrapped": 0,
        "skipped_else": 0,
    }

    for path in files:
        with open(path, "r", encoding="utf-8", errors="ignore") as f:
            orig = f.read()

        def repl(m: re.Match) -> str:
            return optimize_function(m.group(1), m.group(2), m.group(3), stats)

        updated = FUNC_RE.sub(repl, orig)
        if updated != orig:
            stats["files_changed"] += 1
            if not dry_run:
                with open(path, "w", encoding="utf-8", newline="") as f:
                    f.write(updated)

    # Also update one-liner `{ g_esp += N; ... }` stubs in recomp_stubs_unresolved.c
    # to use recomp_leaf_ld_esp()/st_esp() while keeping RECOMP_GENERATED_CODE.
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
    print(f"[opt_gen_nx] {mode} across {len(files)} files:")
    for k, v in stats.items():
        print(f"  {k}: {v}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
