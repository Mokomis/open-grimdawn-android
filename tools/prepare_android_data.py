"""Stage rebased Grim Dawn PE32 modules (and optional assets) onto an Android device via adb."""

import argparse
import os
from pathlib import Path
import subprocess

REPO = Path(__file__).resolve().parents[1]
PACKAGE = "org.opengrimdawn.android"
REBASED_FILES = (
    "lua51.dll",
    "Direct3D11.dll",
    "DirectInput.dll",
    "DS8Sound.dll",
    "Engine.dll",
    "Game.dll",
    "Grim Dawn.exe",
)


def find_adb(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve()
    for env in ("ANDROID_SDK_ROOT", "ANDROID_HOME"):
        val = os.environ.get(env)
        if val:
            cand = Path(val) / "platform-tools/adb"
            if cand.is_file():
                return cand
    default = Path.home() / "Library/Android/sdk/platform-tools/adb"
    if default.is_file():
        return default
    return Path("adb")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--rebased-dir", type=Path, default=REPO / "build/rebased")
    ap.add_argument("--game-dir", type=Path, help="Optional Grim Dawn PC install directory with database/ & resources/")
    ap.add_argument("--adb-serial", help="ADB device serial")
    ap.add_argument("--adb", type=Path, help="Path to adb binary")
    args = ap.parse_args()

    adb = find_adb(args.adb)
    base = [str(adb)]
    if args.adb_serial:
        base += ["-s", args.adb_serial]

    dest_root = f"/sdcard/Android/data/{PACKAGE}/files"
    subprocess.run(base + ["shell", f"mkdir -p '{dest_root}/rebased'"], check=True)

    rebased = args.rebased_dir.resolve()
    to_push = []
    for fname in REBASED_FILES:
        src = rebased / fname
        if not src.is_file():
            raise FileNotFoundError(f"Missing rebased module: {src}")
        to_push.append(str(src))

    subprocess.run(base + ["push", *to_push, f"{dest_root}/rebased/"], check=True)

    if args.game_dir is not None:
        gd = args.game_dir.resolve()
        for sub in ("database", "resources"):
            sub_dir = gd / sub
            if sub_dir.is_dir():
                print(f"Pushing {sub_dir} -> {dest_root}/{sub}/...")
                subprocess.run(base + ["push", str(sub_dir), f"{dest_root}/"], check=True)

    print(f"Staged {len(REBASED_FILES)} rebased modules into {dest_root}/rebased/")


if __name__ == "__main__":
    main()
