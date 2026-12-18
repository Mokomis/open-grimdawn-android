#!/usr/bin/env python3
"""Prepare, rebase, and statically lift the isolated Steam v1.3.1.1 PE32 modules."""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "translator"))

from pe32 import PE32  # noqa: E402
from rebase_pe import rebase  # noqa: E402

STEAM_EXE_SHA256 = "3816f2f49b939b17a3c9f696df855a0dbd433d23f1dfc2d67517e53ba20f02d5"
DEFAULT_STEAM_EXE = Path(
    "/Users/rwillmore/Downloads/OGD-Dual-Android/Neon/private-input/Grim-Dawn-SteamShip-1.3.1.1.exe"
)
DEFAULT_STEAM_DLL_DIR = REPO / "build/win32_steam1311_backup"

MODULE_LAYOUT = [
    ("grimdawn", "Grim Dawn.exe", 0x00400000),
    ("engine", "Engine.dll", 0x10000000),
    ("game", "Game.dll", 0x11000000),
    ("direct3d11", "Direct3D11.dll", 0x12000000),
    ("directinput", "DirectInput.dll", 0x12100000),
    ("ds8sound", "DS8Sound.dll", 0x12200000),
    ("lua51", "lua51.dll", 0x12300000),
]


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--steam-exe", type=Path, default=DEFAULT_STEAM_EXE)
    ap.add_argument("--dll-dir", type=Path, default=DEFAULT_STEAM_DLL_DIR)
    ap.add_argument("--llvm", type=Path, default=Path("/opt/homebrew/opt/llvm/lib"))
    ap.add_argument("--skip-translate", action="store_true")
    args = ap.parse_args()

    steam_exe = args.steam_exe.resolve()
    if not steam_exe.is_file():
        raise FileNotFoundError(f"Missing Steam translation input: {steam_exe}")
    exe_sha = hashlib.sha256(steam_exe.read_bytes()).hexdigest()
    if exe_sha != STEAM_EXE_SHA256:
        raise RuntimeError(
            f"Unexpected Steam executable SHA-256: {exe_sha} (expected {STEAM_EXE_SHA256})"
        )

    rebased_dir = REPO / "build/rebased_steam"
    lifted_root = REPO / "build/lifted_steam"
    inc_dir = REPO / "build/inc_steam"
    rebased_dir.mkdir(parents=True, exist_ok=True)
    lifted_root.mkdir(parents=True, exist_ok=True)
    inc_dir.mkdir(parents=True, exist_ok=True)

    for mod_id, filename, target_base in MODULE_LAYOUT:
        src = steam_exe if mod_id == "grimdawn" else (args.dll_dir / filename)
        dst = rebased_dir / filename
        if not src.is_file():
            raise FileNotFoundError(f"Missing Steam binary: {src}")

        pe_orig = PE32(src.read_bytes())
        if pe_orig.image_base == target_base:
            shutil.copy2(src, dst)
            relocs = 0
        else:
            relocs = rebase(str(src), str(dst), target_base)
        pe = PE32(dst.read_bytes())
        print(f"  rebased {mod_id:12s} ({filename:16s}) -> 0x{pe.image_base:08x} (relocs={relocs})", flush=True)

    if args.skip_translate:
        return

    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    for mod_id, filename, _ in MODULE_LAYOUT:
        if mod_id == "lua51":
            continue
        out_mod = lifted_root / mod_id
        print(f"Lifting {mod_id} -> {out_mod} ...", flush=True)
        subprocess.run(
            [
                sys.executable,
                str(REPO / "translator/translate.py"),
                mod_id,
                str(rebased_dir / filename),
                "--llvm",
                str(args.llvm),
                "--output",
                str(out_mod),
                "--include-dir",
                str(inc_dir),
            ],
            cwd=REPO,
            env=env,
            check=True,
        )


if __name__ == "__main__":
    main()
