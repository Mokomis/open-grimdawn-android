"""Compile and link the Android ARM64 Vulkan shared library (build/android/libgrimdawn.so)."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import platform
import subprocess
import sys

REPO = Path(__file__).resolve().parents[1]
LIFTED_MODS = ("direct3d11", "directinput", "ds8sound", "engine", "game", "grimdawn")


def find_host_tag(toolchain_root: Path) -> str:
    sys_name = platform.system().lower()
    if sys_name == "darwin":
        for tag in ("darwin-x86_64", "darwin-arm64"):
            if (toolchain_root / tag).is_dir():
                return tag
    elif sys_name == "linux":
        return "linux-x86_64"
    elif os.name == "nt":
        return "windows-x86_64"
    for p in sorted(toolchain_root.iterdir()):
        if p.is_dir():
            return p.name
    raise FileNotFoundError(f"No prebuilt LLVM host toolchain found in {toolchain_root}")


def needs_rebuild(src: Path, obj: Path, extra_deps=()) -> bool:
    if not obj.is_file():
        return True
    obj_m = obj.stat().st_mtime
    if src.stat().st_mtime > obj_m:
        return True
    for d in extra_deps:
        if d.is_file() and d.stat().st_mtime > obj_m:
            return True
    return False


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "--ndk",
        type=Path,
        default=Path(os.environ.get(
            "ANDROID_NDK_HOME",
            str(Path.home() / "Library/Android/sdk/ndk/29.0.14206865"),
        )),
    )
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 4))
    ap.add_argument("--edition", choices=("gog", "steam"), default="gog",
                    help="target binary edition (gog or steam)")
    ap.add_argument("--output", type=Path, default=None)
    ap.add_argument("--rebuild", action="store_true", help="force recompilation of all objects")
    pgo_grp = ap.add_mutually_exclusive_group()
    pgo_grp.add_argument("--pgo-gen", action="store_true", help="build instrumented binary for PGO profile capture")
    pgo_grp.add_argument("--pgo-use", type=Path, default=None, help="path to merged .profdata for PGO optimization")
    args = ap.parse_args()

    is_steam = (args.edition == "steam")
    if args.output is None:
        args.output = REPO / ("build/android/libgrimdawn_steam.so" if is_steam else "build/android/libgrimdawn.so")

    ndk = args.ndk.resolve()
    toolchain_root = ndk / "toolchains/llvm/prebuilt"
    host_tag = find_host_tag(toolchain_root)
    exe = ".exe" if os.name == "nt" else ""
    clang = toolchain_root / host_tag / "bin" / f"clang{exe}"
    clangxx = toolchain_root / host_tag / "bin" / f"clang++{exe}"
    if not clang.is_file():
        raise FileNotFoundError(f"NDK clang not found at {clang}")
    if not clangxx.is_file():
        raise FileNotFoundError(f"NDK clang++ not found at {clangxx}")

    out_dir = args.output.parent
    out_dir.mkdir(parents=True, exist_ok=True)
    shader_headers = out_dir / "shader-headers"
    pgo_suffix = "_pgo_gen" if args.pgo_gen else ("_pgo_use" if args.pgo_use else "")
    obj_root = out_dir / (("obj_steam" if is_steam else "obj") + pgo_suffix)
    lifted_root = REPO / ("build/lifted_steam" if is_steam else "build/lifted")
    inc_root = REPO / ("build/inc_steam" if is_steam else "build/inc")

    # 1. Compile SPIR-V shader headers
    sys.path.insert(0, str(REPO / "tools"))
    from compile_shaders import compile_shaders
    compile_shaders(REPO / "native/shaders", ndk, shader_headers)

    common = [
        "--target=aarch64-linux-android29",
        "-march=armv8-a", "-moutline-atomics",
        "-flto=thin",
        "-fPIC",
        "-fno-emulated-tls",
        "-g0",
        "-fwrapv",
        "-fno-strict-aliasing",
        "-std=c11",
    ]
    if is_steam:
        common.append("-DOGD_STEAM_BUILD=1")
    if args.pgo_gen:
        common.extend(["-fprofile-generate", "-DOGD_PGO_GEN=1"])
    elif args.pgo_use is not None:
        profdata = args.pgo_use.resolve()
        if not profdata.is_file():
            raise FileNotFoundError(f"PGO profdata not found: {profdata}")
        common.extend([f"-fprofile-use={profdata}", "-Wno-profile-instr-unprofiled", "-Wno-profile-instr-out-of-date"])
    inc_common = [
        "-I", str(REPO / "native/runtime"),
        "-I", str(REPO / "native/third_party"),
        "-I", str(REPO / "native/third_party/lua-5.1.5"),
        "-I", str(REPO / "native/vulkan"),
        "-I", str(REPO / "native/ui"),
        "-I", str(REPO / "native/android"),
        "-I", str(REPO / "native/android/app"),
        "-I", str(REPO / "native/android/vk_support"),
        "-I", str(shader_headers),
        "-I", str(ndk / "sources/android/native_app_glue"),
    ]
    for opt_inc in (
        REPO / "native/third_party/include/windows",
        REPO / "native/third_party/include/directx",
        REPO / "native/third_party/include/vulkan",
    ):
        if opt_inc.is_dir():
            inc_common.extend(["-I", str(opt_inc)])

    jobs = []

    # 2. Hand-written runtime & Android sources
    rt_dir = obj_root / "rt"
    rt_dir.mkdir(parents=True, exist_ok=True)

    strict_rt = [
        ("ogd_android_main.o", REPO / "native/android/ogd_android_main.c"),
        ("ogd_ucrt.o",         REPO / "native/runtime/ogd_ucrt.c"),
        ("ogd_win32_stubs.o",  REPO / "native/runtime/ogd_win32_stubs.c"),
        ("ogd_winsock.o",      REPO / "native/runtime/ogd_winsock.c"),
        ("ogd_dsound.o",       REPO / "native/runtime/ogd_dsound.c"),
        ("ogd_vorbis.o",       REPO / "native/runtime/ogd_vorbis.c"),
        ("ogd_lua51.o",        REPO / "native/runtime/ogd_lua51.c"),
        ("ogd_d3dcompile.o",   REPO / "native/vulkan/ogd_d3dcompile.c"),
        ("oa_dxbc.o",          REPO / "native/runtime/oa_dxbc.c"),
    ]
    if is_steam:
        strict_rt.append(("ogd_steam_api.o", REPO / "native/steam/ogd_steam_api.c"))
    else:
        strict_rt.append(("ogd_fast_guest.o", REPO / "native/runtime/ogd_fast_guest.c"))
    for obj_name, src in strict_rt:
        obj = rt_dir / obj_name
        flags = common + [
            "-O3", "-ffp-contract=off", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DOGD_USE_VULKAN_BACKEND",
        ] + inc_common
        jobs.append((src, obj, flags, ()))

    shared_rt = [
        ("rt_core.o",              REPO / "native/runtime/rt_core.c"),
        ("rt_kernel32.o",          REPO / "native/runtime/rt_kernel32.c"),
        ("rt_sync.o",              REPO / "native/runtime/rt_sync.c"),
        ("rt_dinput.o",            REPO / "native/runtime/rt_dinput.c"),
        ("rt_host_android.o",      REPO / "native/android/rt_host_android.c"),
        ("android_native_app_glue.o", ndk / "sources/android/native_app_glue/android_native_app_glue.c"),
    ]
    for obj_name, src in shared_rt:
        obj = rt_dir / obj_name
        flags = common + [
            "-O3", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
            "-Wno-sign-compare", "-DOGD_USE_VULKAN_BACKEND",
        ] + inc_common
        jobs.append((src, obj, flags, ()))

    vk_incs = list((REPO / "native/vulkan").glob("*.inc")) + list((REPO / "native/android/vk_support").glob("*.inc")) + list(shader_headers.glob("*.h"))
    jobs.append((
        REPO / "native/vulkan/graphics_android.c",
        rt_dir / "graphics_android.o",
        common + ["-O3", "-ffp-contract=off", "-DOGD_USE_VULKAN_BACKEND",
                  "-Wno-unused-function", "-Wno-unused-parameter"] + inc_common,
        tuple(vk_incs),
    ))
    jobs.append((
        REPO / "native/vulkan/oa_vk_fullscreen.c",
        rt_dir / "oa_vk_fullscreen.o",
        common + ["-O3", "-ffp-contract=off", "-DOGD_USE_VULKAN_BACKEND",
                  '-DOA_BUILD_PROFILE="O3-SAFE-SURFACE"', "-Wno-unused-function", "-Wno-unused-parameter"] + inc_common,
        tuple(vk_incs),
    ))

    lua_dir = obj_root / "lua51_native"
    lua_dir.mkdir(parents=True, exist_ok=True)
    for src in sorted((REPO / "native/third_party/lua-5.1.5").glob("*.c")):
        jobs.append((
            src,
            lua_dir / (src.stem + ".o"),
            common + ["-O2", "-Wno-deprecated-declarations", "-I", str(REPO / "native/third_party/lua-5.1.5")],
            (),
            clang,
        ))

    ui_dir = obj_root / "ui"
    ui_dir.mkdir(parents=True, exist_ok=True)
    cpp_common = [
        "--target=aarch64-linux-android29",
        "-march=armv8-a", "-moutline-atomics",
        "-fPIC",
        "-fno-emulated-tls",
        "-g0",
        "-O2",
        "-std=c++17",
        "-fno-exceptions",
        "-fno-rtti",
        "-I", str(REPO / "native/third_party/imgui"),
        "-I", str(REPO / "native/ui"),
    ]
    imgui_deps = (
        REPO / "native/third_party/imgui/imgui.h",
        REPO / "native/ui/ogd_imgui_menu.h",
    )
    for cpp_src in (
        REPO / "native/third_party/imgui/imgui.cpp",
        REPO / "native/third_party/imgui/imgui_draw.cpp",
        REPO / "native/third_party/imgui/imgui_tables.cpp",
        REPO / "native/third_party/imgui/imgui_widgets.cpp",
        REPO / "native/ui/ogd_imgui_menu.cpp",
    ):
        jobs.append((cpp_src, ui_dir / (cpp_src.stem + ".o"), cpp_common, imgui_deps, clangxx))

    adreno_dir = REPO / "native/android/third_party/adrenotools"
    adreno_obj_dir = obj_root / "adrenotools"
    adreno_obj_dir.mkdir(parents=True, exist_ok=True)
    adreno_cpp_flags = [
        "--target=aarch64-linux-android29",
        "-march=armv8-a", "-moutline-atomics",
        "-fPIC", "-fno-emulated-tls", "-g0", "-O2", "-std=c++20",
        "-Wno-unused-parameter", "-Wno-missing-field-initializers",
        "-I", str(REPO / "native/android"),
        "-I", str(adreno_dir / "include"),
        "-I", str(adreno_dir),
        "-I", str(adreno_dir / "lib/linkernsbypass"),
    ]
    for cpp_src in (
        REPO / "native/android/ogd_vk_driver.cpp",
        adreno_dir / "src/driver.cpp",
        adreno_dir / "src/bcenabler.cpp",
        adreno_dir / "lib/linkernsbypass/android_linker_ns.cpp",
        adreno_dir / "lib/linkernsbypass/elf_soname_patcher.cpp",
    ):
        jobs.append((cpp_src, adreno_obj_dir / (cpp_src.stem + ".o"), adreno_cpp_flags, (), clangxx))

    # 3. Lifted PE32 shards
    lifted_inc = ["-I", str(REPO / "native/runtime"), "-I", str(inc_root)]
    for mod in LIFTED_MODS:
        mod_src_dir = lifted_root / mod
        mod_obj_dir = obj_root / mod
        mod_obj_dir.mkdir(parents=True, exist_ok=True)
        srcs = sorted(list(mod_src_dir.glob("shard_*.c")) + list(mod_src_dir.glob("dispatch_*.c")))
        if not srcs:
            raise FileNotFoundError(f"No lifted C files found in {mod_src_dir}")
        tso_flag = "-DX86_TSO=1" if mod in ("engine", "direct3d11", "ds8sound") else "-DX86_TSO=0"
        for src in srcs:
            opt = "-O3"
            fp_flag = "-ffp-contract=off"
            obj = mod_obj_dir / (src.stem + ".o")
            flags = common + [
                opt, fp_flag, tso_flag, "-DX86_FLOAT_PLAIN=1", "-DX86_RESTRICT=restrict",
                "-fvisibility=hidden", "-fno-semantic-interposition",
                "-Wno-unused-label", "-Wno-unused-variable", "-Wno-unused-parameter",
            ] + lifted_inc
            jobs.append((src, obj, flags, ()))

    all_objs = [j[1] for j in jobs]
    to_build = jobs if args.rebuild else [j for j in jobs if needs_rebuild(j[0], j[1], j[3])]
    print(f"Android build: {len(to_build)}/{len(jobs)} objects to compile (-j {args.jobs})", flush=True)

    def compile_one(item):
        src, obj, flags = item[0], item[1], item[2]
        compiler = item[4] if len(item) > 4 else clang
        res = subprocess.run([compiler, *flags, "-c", src, "-o", obj],
                             capture_output=True, text=True)
        if res.returncode != 0:
            return (src, res.stdout + res.stderr, res.returncode)
        return None

    if to_build:
        done = 0
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for err in pool.map(compile_one, to_build):
                if err is not None:
                    src, msg, code = err
                    print(f"COMPILE ERROR ({code}): {src}\n{msg}", file=sys.stderr)
                    sys.exit(code)
                done += 1
                if done % 50 == 0 or done == len(to_build):
                    print(f"  compiled {done}/{len(to_build)}", flush=True)

    rsp = out_dir / "objects.rsp"
    rsp.write_text("\n".join(f'"{o.as_posix()}"' for o in all_objs) + "\n", encoding="utf-8")

    lto_cache_dir = out_dir / (("lto_cache_steam" if is_steam else "lto_cache") + pgo_suffix)
    lto_cache_dir.mkdir(parents=True, exist_ok=True)
    link_cmd = [
        str(clangxx),
        "--target=aarch64-linux-android29",
        "-flto=thin",
        "-fuse-ld=lld",
        f"-Wl,--thinlto-jobs={args.jobs}",
        f"-Wl,--thinlto-cache-dir={lto_cache_dir}",
        "-shared",
        f"@{rsp}",
        "-o", str(args.output),
        "-static-libstdc++",
        "-Wl,--no-undefined",
        "-Wl,-Bsymbolic-functions",
        "-Wl,-z,max-page-size=16384",
        "-Wl,-z,common-page-size=16384",
        "-Wl,-u,ANativeActivity_onCreate",
    ]
    if not is_steam:
        link_cmd.extend(["-Wl,--wrap=f_004C5CE0", "-Wl,--wrap=f_004C6870",
                         "-Wl,--wrap=f_1021E5D0", "-Wl,--wrap=f_10164840", "-Wl,--wrap=f_1004DA80",
                         "-Wl,--wrap=f_100D1D60", "-Wl,--wrap=f_100D3F50", "-Wl,--wrap=f_100D4660",
                         "-Wl,--wrap=f_100D4A20", "-Wl,--wrap=f_100D4AF0", "-Wl,--wrap=f_100B5B90",
                         "-Wl,--wrap=f_10112D50", "-Wl,--wrap=f_10220D00", "-Wl,--wrap=f_10220DC0"])
    else:
        link_cmd.extend(["-Wl,--wrap=f_004C8EF0", "-Wl,--wrap=f_004C9A80",
                         "-Wl,--wrap=f_10222EF0", "-Wl,--wrap=f_101631A0", "-Wl,--wrap=f_1004E940",
                         "-Wl,--wrap=f_100CDF50", "-Wl,--wrap=f_100D0140", "-Wl,--wrap=f_100D0850",
                         "-Wl,--wrap=f_100D0C10", "-Wl,--wrap=f_100D0CE0", "-Wl,--wrap=f_100B1D70",
                         "-Wl,--wrap=f_10111190", "-Wl,--wrap=f_10225620", "-Wl,--wrap=f_102256E0"])
    link_cmd.extend(["-lm", "-llog", "-landroid", "-laaudio", "-lz", "-ldl"])
    if args.pgo_gen:
        link_cmd.append("-fprofile-generate")
    elif args.pgo_use is not None:
        link_cmd.append(f"-fprofile-use={args.pgo_use.resolve()}")
    print(f"Linking {args.output} ({len(all_objs)} objects)...", flush=True)
    res = subprocess.run(link_cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(f"LINK ERROR:\n{res.stdout}\n{res.stderr}", file=sys.stderr)
        sys.exit(res.returncode)
    print(f"Built {args.output} ({args.output.stat().st_size} bytes)", flush=True)

    # 4. Build AdrenoTools hook shared libraries alongside args.output
    hook_src_dir = adreno_dir / "src/hook"
    hook_impl_so = out_dir / "libhook_impl.so"
    hook_impl_cmd = [
        str(clangxx),
        "--target=aarch64-linux-android29",
        "-march=armv8-a", "-moutline-atomics",
        "-fPIC", "-fno-emulated-tls", "-g0", "-O2", "-std=c++20",
        "-fvisibility=hidden",
        "-Wno-unused-parameter",
        "-I", str(adreno_dir / "include"),
        "-I", str(adreno_dir),
        "-I", str(adreno_dir / "lib/linkernsbypass"),
        "-shared",
        str(hook_src_dir / "hook_impl.cpp"),
        str(adreno_dir / "lib/linkernsbypass/android_linker_ns.cpp"),
        str(adreno_dir / "lib/linkernsbypass/elf_soname_patcher.cpp"),
        "-o", str(hook_impl_so),
        "-static-libstdc++",
        "-Wl,-soname,libhook_impl.so",
        "-Wl,-z,max-page-size=16384",
        "-Wl,-z,common-page-size=16384",
        "-llog", "-landroid", "-ldl",
    ]
    res = subprocess.run(hook_impl_cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(f"HOOK LINK ERROR ({hook_impl_so.name}):\n{res.stdout}\n{res.stderr}", file=sys.stderr)
        sys.exit(res.returncode)

    for hook_c, hook_so_name in (
        ("main_hook.c", "libmain_hook.so"),
        ("file_redirect_hook.c", "libfile_redirect_hook.so"),
        ("gsl_alloc_hook.c", "libgsl_alloc_hook.so"),
    ):
        hook_so = out_dir / hook_so_name
        hook_cmd = [
            str(clang),
            "--target=aarch64-linux-android29",
            "-march=armv8-a", "-moutline-atomics",
            "-fPIC", "-fno-emulated-tls", "-g0", "-O2", "-std=c11",
            "-fvisibility=hidden",
            "-I", str(adreno_dir / "include"),
            "-shared",
            str(hook_src_dir / hook_c),
            str(hook_impl_so),
            "-o", str(hook_so),
            f"-Wl,-soname,{hook_so_name}",
            "-Wl,-z,global",
            "-Wl,-z,max-page-size=16384",
            "-Wl,-z,common-page-size=16384",
        ]
        res = subprocess.run(hook_cmd, capture_output=True, text=True)
        if res.returncode != 0:
            print(f"HOOK LINK ERROR ({hook_so_name}):\n{res.stdout}\n{res.stderr}", file=sys.stderr)
            sys.exit(res.returncode)
    print(f"Built AdrenoTools hooks in {out_dir}", flush=True)


if __name__ == "__main__":
    main()
