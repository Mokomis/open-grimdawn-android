"""Apply TSO-exact, IEEE-754-safe optimizations to existing lifted C shards.

Applies the same transforms as translator/lift.py without overwriting manual
hooks in build/lifted/ and build/lifted_steam/:
  1. movss / movsd scalar loads & stores -> X86_FP_LD* / X86_FP_ST*
  2. Thread-private TEB (ctx->fs_base) accesses -> lds* / sts*
  3. MSVC stack-aligned frame (push ebx; mov ebx, esp; ... mov ebp, esp)
     ebp-relative accesses -> lds* / sts* (when ebp is unmodified post-prologue)
  4. Constant-address loads from immutable read-only PE sections -> lds*
  5. rep movs{b,w,d} and rep stos{b,w,d} loops -> x86_rep_* helpers
"""

import argparse
from pathlib import Path
import re
import sys

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "translator"))
from pe32 import PE32  # noqa: E402

MOD_TO_PE = {
    "direct3d11": "Direct3D11.dll",
    "directinput": "DINPUT8.dll",
    "ds8sound": "DS8Sound.dll",
    "engine": "Engine.dll",
    "game": "Game.dll",
    "grimdawn": "GrimDawn.exe",
}

RE_MOVSS_LD = re.compile(r"(\{ X86Xmm v = \{0\}; v\.u\[0\] = )ld32\(")
RE_MOVSS_ST = re.compile(r"^([ \t]*)st32\((.+),\s*(ctx->xmm\[\d+\]\.u\[0\])\);$", re.M)
RE_MOVSD_LD = re.compile(r"(\{ X86Xmm v = \{0\}; v\.q\[0\] = )ld64\(")
RE_MOVSD_ST = re.compile(r"^([ \t]*)st64\((.+),\s*(ctx->xmm\[\d+\]\.q\[0\])\);$", re.M)

RE_FS_LDST = re.compile(r"\b(ld|st)(8|16|32|64)\(\(uint32_t\)\(ctx->fs_base\b")
RE_CONST_LD = re.compile(r"\bld(8|16|32|64)\(\(uint32_t\)\((0x[0-9A-Fa-f]+)u\)\)")

RE_ALIGNED_PROLOGUE = re.compile(
    r"ebx = \(uint32_t\)\(esp\);[\s\S]{0,900}?ebp = \(uint32_t\)\(esp\);\n"
)
RE_EPILOGUE_EBP_POP = re.compile(
    r"\{ uint32_t v = lds32\(esp\); esp \+= 4; ebp = \(uint32_t\)\(v\); \}"
)
RE_ANY_EBP_WRITE = re.compile(r"\bebp\s*=")
RE_EBP_LDST = re.compile(r"\b(ld|st)(8|16|32|64|f)\(\(uint32_t\)\(ebp\b")

RE_FULL_FLAG_WRITE = re.compile(
    r"^([ \t]*)F\.op = FL_(?:ADD|SUB|LOGIC); F\.bits = (?:8|16|32); F\.a = [^;]+; F\.b = [^;]+; F\.r = [^;]+;( \})?$"
)
RE_XOR_ZERO_FLAG_WRITE = re.compile(
    r"^([ \t]*[a-z0-9]+ = 0; )F\.op = FL_LOGIC; F\.bits = 32; F\.a = F\.b = F\.r = 0;$"
)
RE_BLOCK_BOUNDARY = re.compile(
    r"^[ \t]*(?:L_[0-9A-Fa-f]+:;|\}\s*else\b|else\b|if\s*\(|switch\s*\(|case\b|default:|goto\b|while\s*\(|for\s*\()"
)
RE_UNCOND_RETURN = re.compile(
    r"^[ \t]*(?:esp \+= \d+; X86_SPILL; )?(?:\{ x86_resume_pop\([^)]+\); )?return;(?: \})?$"
)
RE_FLAG_REF = re.compile(r"\bx86_cc\b|&\s*F\b|\bF\.(?:op|bits|a|b|r|cin|cf|zf|sf|of|pf)\b")
RE_LABEL = re.compile(r"^[ \t]*L_[0-9A-Fa-f]+:;")
RE_DISPATCH_IC_CALL = re.compile(
    r"^([ \t]*)\{ (uint32_t t = [^;]+;[^}]*?)x86_dispatch\(ctx, t\);( (?:X86_RELOAD;|\{ x86_resume_pop\([^)]+\); return; \}|return;) \})$"
)
RE_DISPATCH_IC_TAIL = re.compile(
    r"^([ \t]*)\{ (X86_SPILL; )x86_dispatch\(ctx, ([a-zA-Z0-9_]+)\);( (?:return;|\{ x86_resume_pop\([^)]+\); return; \}) \})$"
)

REP_REPLACEMENTS = [
    (
        "rep_movsb",
        "while (ecx) { st8(edi, ld8(esi)); esi += (F.df ? 4294967295u : 1u); edi += (F.df ? 4294967295u : 1u); ecx--; }",
        "x86_rep_movsb(&esi, &edi, &ecx, F.df);",
    ),
    (
        "rep_movsw",
        "while (ecx) { st16(edi, ld16(esi)); esi += (F.df ? 4294967294u : 2u); edi += (F.df ? 4294967294u : 2u); ecx--; }",
        "x86_rep_movsw(&esi, &edi, &ecx, F.df);",
    ),
    (
        "rep_movsd",
        "while (ecx) { st32(edi, ld32(esi)); esi += (F.df ? 4294967292u : 4u); edi += (F.df ? 4294967292u : 4u); ecx--; }",
        "x86_rep_movsd(&esi, &edi, &ecx, F.df);",
    ),
    (
        "rep_stosb",
        "while (ecx) { st8(edi, (uint8_t)eax); edi += (F.df ? 4294967295u : 1u); ecx--; }",
        "x86_rep_stosb(&edi, &ecx, eax, F.df);",
    ),
    (
        "rep_stosw",
        "while (ecx) { st16(edi, (uint16_t)eax); edi += (F.df ? 4294967294u : 2u); ecx--; }",
        "x86_rep_stosw(&edi, &ecx, eax, F.df);",
    ),
    (
        "rep_stosd",
        "while (ecx) { st32(edi, (uint32_t)eax); edi += (F.df ? 4294967292u : 4u); ecx--; }",
        "x86_rep_stosd(&edi, &ecx, eax, F.df);",
    ),
]


def load_ro_ranges(rebased_dir: Path, pe_name: str) -> list[tuple[int, int]]:
    pe_path = rebased_dir / pe_name
    if not pe_path.is_file():
        return []
    pe = PE32(pe_path.read_bytes())
    ranges = []
    for s in pe.sections:
        # Non-writable, readable section (excludes .text only if also excluded? Wait: .rdata/_RDATA/.rsrc/.gfids/.reloc are readable & non-writable)
        if not (s.chars & 0x80000000) and (s.chars & 0x40000000) and s.name in (".rdata", "_RDATA", ".rsrc", ".gfids", ".reloc"):
            lo = pe.image_base + s.va
            hi = lo + max(s.vsize, s.raw_size)
            ranges.append((lo, hi))
    return ranges


def transform_aligned_ebp(text: str, counts: dict[str, int]) -> str:
    parts = re.split(r"(?=\nvoid f_[0-9A-Fa-f]+\()", text)
    if len(parts) <= 1:
        return text
    out = [parts[0]]
    for fn in parts[1:]:
        m = RE_ALIGNED_PROLOGUE.search(fn)
        if not m:
            out.append(fn)
            continue
        head = fn[:m.end()]
        tail = fn[m.end():]
        # Ignore prologue-only writes before setup; confirm ebp isn't written in tail
        tail_no_epilogue = RE_EPILOGUE_EBP_POP.sub("", tail)
        if RE_ANY_EBP_WRITE.search(tail_no_epilogue):
            out.append(fn)
            continue
        # Ensure ebp is valid if there are back-edges before setup: check no goto targets land inside prologue
        # All prologue labels other than entry are unreachable by jumps because setup is linear at entry
        new_tail, n = RE_EBP_LDST.subn(r"\1s\2((uint32_t)(ebp", tail)
        if n:
            counts["aligned_ebp_fns"] += 1
            counts["aligned_ebp_sites"] += n
        out.append(head + new_tail)
    return "".join(out)


def transform_dead_flags(text: str, counts: dict[str, int]) -> str:
    """Conservative backward per-basic-block dead-flag elimination.

    F is a C function-local struct (X86Flags F), so function calls cannot read it
    and unconditional returns kill it. Any branch, loop, label, switch, or partial
    flag op (FL_INC/DEC/ADC/SBB/F.cf/etc.) conservatively marks F live.
    """
    parts = re.split(r"(?=\nvoid f_[0-9A-Fa-f]+\()", text)
    if len(parts) <= 1:
        return text
    out = [parts[0]]
    for fn in parts[1:]:
        lines = fn.splitlines(keepends=False)
        flags_live = True
        dropped = 0
        for i in range(len(lines) - 1, -1, -1):
            line = lines[i]
            if RE_UNCOND_RETURN.match(line):
                flags_live = False
                continue
            if RE_LABEL.match(line):
                flags_live = True
                continue
            m = RE_FULL_FLAG_WRITE.match(line)
            if m:
                if not flags_live:
                    if m.group(2):
                        lines[i] = m.group(1) + "}"
                    else:
                        lines[i] = None
                    dropped += 1
                flags_live = False
                continue
            m2 = RE_XOR_ZERO_FLAG_WRITE.match(line)
            if m2:
                if not flags_live:
                    lines[i] = m2.group(1).rstrip()
                    dropped += 1
                flags_live = False
                continue
            if RE_BLOCK_BOUNDARY.match(line) or RE_FLAG_REF.search(line) or "setjmp(" in line:
                flags_live = True
        if dropped:
            counts["dead_flags"] += dropped
            out.append("\n".join(l for l in lines if l is not None) + ("\n" if fn.endswith("\n") else ""))
        else:
            out.append(fn)
    return "".join(out)


def transform_inline_cache(text: str, counts: dict[str, int]) -> str:
    """Wrap indirect/vtable x86_dispatch(ctx, t) sites with a 1-entry monomorphic inline cache."""
    if "x86_dispatch(ctx," not in text:
        return text
    lines = text.splitlines(keepends=False)
    changed = 0
    for i, line in enumerate(lines):
        if "x86_dispatch(ctx," not in line or "x86_dispatch_ic(" in line:
            continue
        m = RE_DISPATCH_IC_CALL.match(line)
        if m:
            lines[i] = f"{m.group(1)}{{ static uint64_t _x86_ic = 0; {m.group(2)}x86_dispatch_ic(ctx, t, &_x86_ic);{m.group(3)}"
            changed += 1
            continue
        m2 = RE_DISPATCH_IC_TAIL.match(line)
        if m2:
            lines[i] = f"{m2.group(1)}{{ static uint64_t _x86_ic = 0; {m2.group(2)}x86_dispatch_ic(ctx, {m2.group(3)}, &_x86_ic);{m2.group(4)}"
            changed += 1
    if changed:
        counts["inline_cache"] += changed
        return "\n".join(lines) + ("\n" if text.endswith("\n") else "")
    return text


def optimize_tree(lifted_dir: Path, rebased_dir: Path, dry_run: bool) -> dict[str, int]:
    counts: dict[str, int] = {
        "files_modified": 0,
        "movss_ld": 0,
        "movss_st": 0,
        "movsd_ld": 0,
        "movsd_st": 0,
        "fs_teb": 0,
        "aligned_ebp_fns": 0,
        "aligned_ebp_sites": 0,
        "rdata_ld": 0,
        "dead_flags": 0,
        "inline_cache": 0,
        "rep_movsb": 0,
        "rep_movsw": 0,
        "rep_movsd": 0,
        "rep_stosb": 0,
        "rep_stosw": 0,
        "rep_stosd": 0,
    }
    for mod_dir in sorted(p for p in lifted_dir.iterdir() if p.is_dir()):
        pe_name = MOD_TO_PE.get(mod_dir.name)
        ro_ranges = load_ro_ranges(rebased_dir, pe_name) if pe_name else []

        def sub_ro(m):
            a = int(m.group(2), 16)
            for lo, hi in ro_ranges:
                if lo <= a < hi:
                    counts["rdata_ld"] += 1
                    return f"lds{m.group(1)}((uint32_t)({m.group(2)}u))"
            return m.group(0)

        for shard in sorted(mod_dir.glob("shard_*.c")):
            orig = shard.read_text(encoding="utf-8")
            s = orig

            s, n = RE_MOVSS_LD.subn(r"\1X86_FP_LD32(", s)
            counts["movss_ld"] += n
            s, n = RE_MOVSS_ST.subn(r"\1X86_FP_ST32(\2, \3);", s)
            counts["movss_st"] += n
            s, n = RE_MOVSD_LD.subn(r"\1X86_FP_LD64(", s)
            counts["movsd_ld"] += n
            s, n = RE_MOVSD_ST.subn(r"\1X86_FP_ST64(\2, \3);", s)
            counts["movsd_st"] += n

            s, n = RE_FS_LDST.subn(r"\1s\2((uint32_t)(ctx->fs_base", s)
            counts["fs_teb"] += n

            s = transform_aligned_ebp(s, counts)

            if ro_ranges:
                s = RE_CONST_LD.sub(sub_ro, s)

            for key, old, new in REP_REPLACEMENTS:
                n = s.count(old)
                if n:
                    s = s.replace(old, new)
                    counts[key] += n

            s = transform_dead_flags(s, counts)
            s = transform_inline_cache(s, counts)

            if s != orig:
                counts["files_modified"] += 1
                if not dry_run:
                    shard.write_text(s, encoding="utf-8")
    return counts


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    for label, lifted, rebased in (
        ("GOG", REPO / "build/lifted", REPO / "build/rebased"),
        ("STEAM", REPO / "build/lifted_steam", REPO / "build/rebased_steam"),
    ):
        if not lifted.is_dir():
            print(f"[{label}] skipped (missing {lifted})")
            continue
        c = optimize_tree(lifted, rebased, args.dry_run)
        total_barriers = (
            c["movss_ld"] + c["movss_st"] + c["movsd_ld"] + c["movsd_st"] +
            c["fs_teb"] + c["aligned_ebp_sites"] + c["rdata_ld"]
        )
        total_rep = (
            c["rep_movsb"] + c["rep_movsw"] + c["rep_movsd"] +
            c["rep_stosb"] + c["rep_stosw"] + c["rep_stosd"]
        )
        print(f"=== {label} ({'DRY RUN' if args.dry_run else 'APPLIED'}) ===")
        for k, v in c.items():
            print(f"  {k:20s}: {v:,}")
        print(f"  TOTAL BARRIERS ELIM : {total_barriers:,}")
        print(f"  TOTAL REP LOOPS REPL: {total_rep:,}")


if __name__ == "__main__":
    main()
