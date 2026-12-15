#!/usr/bin/env python3
"""Rebase Grim Dawn 32-bit PE32 modules into non-overlapping guest addresses
and build a cross-DLL export/IAT resolution manifest."""

import json
import os
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "translator"))

from pe32 import PE32  # noqa: E402
from rebase_pe import rebase  # noqa: E402

MODULE_LAYOUT = [
    ("grimdawn", "Grim Dawn.exe", 0x00400000),
    ("engine", "Engine.dll", 0x10000000),
    ("game", "Game.dll", 0x11000000),
    ("direct3d11", "Direct3D11.dll", 0x12000000),
    ("directinput", "DirectInput.dll", 0x12100000),
    ("ds8sound", "DS8Sound.dll", 0x12200000),
    ("lua51", "lua51.dll", 0x12300000),
]


def main():
    ref_dir = ROOT / "reference" / "win32"
    out_dir = ROOT / "build" / "rebased"
    out_dir.mkdir(parents=True, exist_ok=True)

    manifest = {"modules": {}, "exports_by_dll": {}, "cross_module_iat": {}}

    # Pass 1: Rebase each PE32 module to its assigned guest base
    for mod_id, filename, target_base in MODULE_LAYOUT:
        src = ref_dir / filename
        dst = out_dir / filename
        if not src.exists():
            raise FileNotFoundError(f"Missing reference binary: {src}")

        pe_orig = PE32(src.read_bytes())
        if pe_orig.image_base == target_base:
            shutil.copy2(src, dst)
            reloc_count = 0
        else:
            reloc_count = rebase(str(src), str(dst), target_base)

        pe = PE32(dst.read_bytes())
        exports_by_name = {}
        exports_by_ord = {}
        if hasattr(pe, "exports"):
            exps = pe.exports()
            if isinstance(exps, dict):
                for k, v in exps.items():
                    if isinstance(k, str):
                        exports_by_name[k] = v
                    elif isinstance(k, int):
                        exports_by_ord[k] = v
            elif isinstance(exps, list):
                for item in exps:
                    if isinstance(item, tuple) and len(item) >= 2:
                        exports_by_name[item[0]] = item[1]

        manifest["modules"][mod_id] = {
            "filename": filename,
            "guest_base": f"0x{pe.image_base:08x}",
            "image_size": f"0x{pe.size_of_image:08x}" if hasattr(pe, "size_of_image") else None,
            "entry_point": f"0x{pe.entry_point:08x}" if hasattr(pe, "entry_point") else None,
            "relocations_applied": reloc_count,
            "export_count": len(exports_by_name),
        }
        manifest["exports_by_dll"][filename.lower()] = {
            "module": mod_id,
            "guest_base": f"0x{pe.image_base:08x}",
            "by_name_count": len(exports_by_name),
        }
        print(f"  {mod_id:12s} ({filename:16s}) -> 0x{pe.image_base:08x} (relocs={reloc_count:6d})")

    out_manifest = out_dir / "module_manifest.json"
    out_manifest.write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Wrote {out_manifest}")


if __name__ == "__main__":
    main()
