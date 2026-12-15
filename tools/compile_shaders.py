"""Compile GLSL shaders into SPIR-V C headers for the Android Vulkan renderer."""

import argparse
import os
from pathlib import Path
import platform
import struct
import subprocess

REPO = Path(__file__).resolve().parents[1]

SHADERS = {
    "oa_hdr_shaders.h": (
        ("fullscreen.vert", "oa_hdr_vertex"),
        ("highlights.frag", "oa_hdr_merge_fragment"),
        ("hdr_present.frag", "oa_hdr_output_fragment"),
    ),
    "oa_pause_spv.h": (
        ("pause.vert", "oa_pause_vertex"),
        ("pause.frag", "oa_pause_fragment"),
    ),
    "waterfall_composite.h": (
        ("waterfall_composite.frag", "waterfall_fragment"),
    ),
    "oa_upscale_shaders.h": (
        ("upscale_sgsr.frag", "oa_upscale_sgsr_fragment"),
        ("upscale_fsr_easu.frag", "oa_upscale_fsr_easu_fragment"),
        ("upscale_fsr_rcas.frag", "oa_upscale_fsr_rcas_fragment"),
        ("upscale_sgsr2_convert.frag", "oa_upscale_sgsr2_convert_fragment"),
        ("upscale_sgsr2_upscale.frag", "oa_upscale_sgsr2_upscale_fragment"),
        ("ogd_oled_grade.frag", "ogd_oled_grade_fragment"),
    ),
    "ogd_imgui_shaders.h": (
        ("imgui.vert", "ogd_imgui_vertex"),
        ("imgui.frag", "ogd_imgui_fragment"),
    ),
}


def find_shader_tools(ndk: Path) -> Path:
    shader_root = ndk / "shader-tools"
    sys_name = platform.system().lower()
    candidates = []
    if sys_name == "darwin":
        candidates += ["darwin-x86_64", "darwin-arm64"]
    elif sys_name == "linux":
        candidates += ["linux-x86_64"]
    elif os.name == "nt":
        candidates += ["windows-x86_64"]
    for tag in candidates:
        p = shader_root / tag
        if p.is_dir():
            return p
    for p in sorted(shader_root.iterdir()):
        if p.is_dir():
            return p
    raise FileNotFoundError(f"No shader-tools directory found under {shader_root}")


def compile_shaders(sources: Path, ndk: Path, output: Path) -> None:
    tools = find_shader_tools(ndk)
    exe = ".exe" if os.name == "nt" else ""
    glslc = tools / f"glslc{exe}"
    validator = tools / f"spirv-val{exe}"
    output.mkdir(parents=True, exist_ok=True)
    for header, shaders in SHADERS.items():
        content = []
        for filename, symbol in shaders:
            src = sources / filename
            spirv = output / (filename + ".spv")
            hdr_path = output / header
            if hdr_path.is_file() and hdr_path.stat().st_mtime >= src.stat().st_mtime and spirv.is_file():
                data = spirv.read_bytes()
            else:
                subprocess.run([glslc, "--target-env=vulkan1.3", "-O", src, "-o", spirv], check=True)
                if validator.is_file():
                    subprocess.run([validator, "--target-env", "vulkan1.3", spirv], check=True)
                data = spirv.read_bytes()
            words = struct.unpack(f"<{len(data) // 4}I", data)
            content.append(f"static const uint32_t {symbol}[] = {{")
            for offset in range(0, len(words), 8):
                content.append("    " + ", ".join(f"0x{word:08x}" for word in words[offset:offset + 8]) + ",")
            content.append("};")
        (output / header).write_text("\n".join(content) + "\n", encoding="utf-8")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--ndk", type=Path, default=Path(os.environ.get(
        "ANDROID_NDK_HOME",
        str(Path.home() / "Library/Android/sdk/ndk/29.0.14206865"),
    )))
    ap.add_argument("--sources", type=Path, default=REPO / "native/shaders")
    ap.add_argument("--output", type=Path, default=REPO / "build/android/shader-headers")
    args = ap.parse_args()
    compile_shaders(args.sources, args.ndk, args.output)
    print(f"Compiled shader headers into {args.output}")


if __name__ == "__main__":
    main()
