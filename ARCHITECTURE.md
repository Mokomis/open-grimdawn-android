# Open Grim Dawn Android — Feasibility & Architecture Spec

**Reference Target:** *Grim Dawn* (Steam AppID `219990`, BuildID `26655545`, 32-bit x86 + DirectX 11)  
**Analysis Evidence:** Static PE32 import, export, and load-config evidence generated via REA (`rea-agents@6.8.0`) in `analysis/rea/`, behavioral RE handoff in [analysis/Grim-Dawn-PE32-Neon.md](analysis/Grim-Dawn-PE32-Neon.md), and host/translator coverage diff in [analysis/HOST_COVERAGE_AUDIT.md](analysis/HOST_COVERAGE_AUDIT.md).

---

## 1. Executive Summary

*Grim Dawn* (32-bit x86 / DirectX 11) is an unusually clean match for the `open-amalur-android` AOT recompilation architecture (`x86-32 -> C -> ARM64` + native Win32/Vulkan Android host):

1. **Compact proprietary code (~16.1 MB mapped):** The entire proprietary game + engine + hardware plugins span 6 PE32 modules (`Grim Dawn.exe`, `Engine.dll`, `Game.dll`, `Direct3D11.dll`, `DirectInput.dll`, `DS8Sound.dll`). `Widget.dll` is editor-only and not imported by the game.
2. **Clean plugin isolation:** `Grim Dawn.exe`, `Engine.dll`, and `Game.dll` have **zero direct Direct3D, DirectInput, or DirectSound imports**. All graphics, input, and audio pass through three tiny plugin DLLs (`Direct3D11.dll` 115 KB, `DirectInput.dll` 44 KB, `DS8Sound.dll` 39 KB).
3. **31,409+ exported C++ symbols:** `Engine.dll` (6,293 exports) and `Game.dll` (25,116 exports) expose full C++ mangled class/method names. This enables **symbol-based hooking and automated re-lifting** across future 1.3.x patches instead of brittle raw offsets.
4. **Zero TLS callbacks & full relocation tables:** All 6 core PE32 modules have `tls_cbs = 0` and `reloc = True`, making deterministic non-overlapping rebasing in a single 32-bit guest address space straightforward.
5. **High reuse from `open-amalur-android`:** The 32-bit x86 translator (`translator/`), Win32 threading/sync/file host, `oa_dxbc.c` + `oa_vk_*` D3D11-to-Vulkan backend, XInput adapter, and offline Steam callback stubs map almost 1:1 onto Grim Dawn's external surface.

---

## 2. Core Module Inventory & Proposed Guest Memory Map

All 6 modules are PE32 (`0x10b`), relocatable (`reloc=True`), with zero TLS callbacks and `IMAGE_GUARD_CF_INSTRUMENTED` (`0x100`). Because the DLLs all default to `0x10000000`, we rebase them once at translation time using `rebase_pe.py`:

| Module | File Size | Image Size | Default Base | Proposed Guest Base | Exports | SafeSEH Handlers |
| :--- | ---: | ---: | :---: | :---: | ---: | ---: |
| `Grim Dawn.exe` | 3.64 MB | `0x003ad000` (3.68 MB) | `0x00400000` | `0x00400000` | 26 | 1,002 |
| `Engine.dll` | 3.50 MB | `0x00389000` (3.54 MB) | `0x10000000` | `0x10000000` | 6,293 | 1,189 |
| `Game.dll` | 8.62 MB | `0x008a7000` (8.65 MB) | `0x10000000` | `0x11000000` | 25,116 | 2,171 |
| `Direct3D11.dll` | 0.11 MB | `0x00022000` (0.13 MB) | `0x10000000` | `0x12000000` | 164 | 55 |
| `DirectInput.dll` | 0.04 MB | `0x00010000` (0.06 MB) | `0x10000000` | `0x12100000` | 34 | 9 |
| `DS8Sound.dll` | 0.04 MB | `0x0000e000` (0.05 MB) | `0x10000000` | `0x12200000` | 37 | 17 |

### Cross-Module Internal Import Graph
* `Grim Dawn.exe` -> `Engine.dll` (992), `Game.dll` (2,864)
* `Game.dll` -> `Engine.dll` (1,182)
* `Direct3D11.dll` -> `Engine.dll` (45)
* `DirectInput.dll` -> `Engine.dll` (10)
* `DS8Sound.dll` -> `Engine.dll` (44)
* Hardware plugins (`Direct3D11.dll`, `DirectInput.dll`, `DS8Sound.dll`) are loaded dynamically by `Engine.dll` via `LoadLibraryA` / `GetProcAddress`.

---

## 3. External API Surface & Host Strategy

Across all 6 core modules combined, the deduplicated external import surface is compact:

### A. Graphics, Input, and Audio (Reuse `open-amalur-android` Host)
| DLL | Unique Imports | Strategy |
| :--- | :---: | :--- |
| `d3d11.dll` | 1 (`D3D11CreateDevice`) | Reuse `open-amalur-android` D3D11->Vulkan COM/draw backend (`oa_vk_*`, `oa_dxbc.c`); wire missing `UpdateSubresource` (slot 48), `CopyResource` (slot 47), `GenerateMips` (slot 54), and `ResolveSubresource` (slot 57) in `oa_vk_setup.inc`, plus `Texture2DMS` (`dim=7`, `ld_ms`) or deferred stub for `DSResolvePixelShader`. |
| `dxgi.dll` | 1 (`CreateDXGIFactory1`) | Reuse `oa_vk_dxgi.inc` and export `CreateDXGIFactory1` in the DXGI HLE table. |
| `d3dcompiler_43.dll` | 2 (`D3DCompile`, `D3DReflect`) | **Verified:** `D3DCompile` is used for 6 hardcoded internal shaders (`SimpleVertexShader`, `SimplePixelShader`, `InternalVertexShader`, `TexturedPixelShader`, `ColoredPixelShader`, `DSResolvePixelShader`; `vs_5_0`/`ps_5_0`, `Flags1=0x9000`, verbatim HLSL + SHA-256 archived in `analysis/Grim-Dawn-PE32-Neon.md`) plus 1 dynamic yellow debug PS (`D:10010B03`). Precompile the 6 shaders offline to FXC DXBC and serve them by hash; all game shaders live in `resources/Shaders.arc` (SSH v4 container `53 53 48 04` with LZ4-compressed `.arc` records). `D3DReflect` (`GetDesc`, `GetResourceBindingDesc`, `GetResourceBindingDescByName`, `GetConstantBufferByIndex`, `GetOutputParameterDesc`) is already covered by `reflection_android.inc`. **No runtime HLSL compiler is needed on Android.** |
| `xinput1_3.dll` | 1 (`ord:2` = `XInputGetState`) | Direct Android gamepad + virtual touch-pad bridge. |
| `dinput8.dll` | 1 (`DirectInput8Create`) | Minimal stub (keyboard/mouse/touch routed through Win32 + XInput). |
| `dsound.dll` | 4 (ordinals 2, 7, 11, 12) | **Verified:** Implement a `DirectSound8` (`IDirectSound8` + `IDirectSoundBuffer8`) compatibility layer over an Oboe/AAudio mixer rather than replacing `DS8SoundSystem`, preserving guest `libvorbisfile.dll` decoding/callbacks (`S:10001E70..10001EF0`) and `DS8OggStreamThread`. |

### B. Win32 OS Surface
| DLL | Unique Imports | Notes |
| :--- | :---: | :--- |
| `KERNEL32.dll` | 95 | Standard file I/O, `CreateThread`, `CriticalSection`, `Event`, `Mutex`, `WaitFor*`, `VirtualAlloc`, `MapViewOfFile`, `LoadLibraryA`/`GetProcAddress`, `QueryPerformanceCounter`. Almost 1:1 overlap with `open-amalur-android`; add `GetOverlappedResult` (used by `E:10078D81`), `GetPhysicallyInstalledSystemMemory`, and dynamic `InitializeConditionVariable`/`SleepConditionVariableCS`/`WakeAllConditionVariable`. |
| `USER32.dll` | 64 | Window lifecycle, message pump, cursor/input events, display enumeration. |
| `GDI32.dll` | 21 | Monitor/font/surface queries (mostly stub/minimal bridge). |
| `ADVAPI32.dll` / `SHELL32.dll` / `WINMM.dll` / `ole32.dll` / `PSAPI.dll` | 16 total | Registry/save-path redirection (`SHGetSpecialFolderPathA` with `CSIDL_PERSONAL=5` -> app-private `\My Games\Grim Dawn` root), `timeGetTime`/`timeBeginPeriod`, memory stats. |
| `WS2_32.dll` / `IPHLPAPI.dll` / `WININET.dll` | 37 total | Offline stub for Phase 1; POSIX socket bridge later if LAN/multiplayer is desired. |

### C. Dynamic MSVC 14 CRT / STL (Key Difference vs. Amalur)
| DLL | Unique Imports | Strategy |
| :--- | :---: | :--- |
| `api-ms-win-crt-*.dll` (11 DLLs) | 152 | Standard C99/UCRT functions (`stdio`, `string`, `math`, `heap`, `time`, `filesystem`, `runtime`) -> bridge directly to Android Bionic libc/libm (extending `crt_port.c`). |
| `VCRUNTIME140.dll` | 19 | **Confirmed:** Lift 32-bit `VCRUNTIME140.dll` alongside `MSVCP140.dll` to preserve `FS:[0]` C++ EH (`_CxxThrowException`, `__CxxFrameHandler3`, `_except_handler3`, `_except_handler4_common`). `Engine.dll` carries recoverable `catch` blocks (`_TheoraGenericException`, `std::bad_alloc` at `E:101E1305`/`101E299F`), so `translator/eh.py` continuation unwinding must stay active. |
| `MSVCP140.dll` | 49 | **Confirmed:** Lift 32-bit `MSVCP140.dll` directly into the guest address space (`1,301` static call/tail sites; 24-byte `std::basic_string` objects and allocators cross `Grim Dawn.exe <-> Engine.dll <-> Game.dll` at `Engine::Initialize`, `GetRootSavePath`, `GetBaseDataPathFromOptions`, `Options::Load`). |

### E. Translator ISA & CPUID Strategy
* **Higher-ISA blocks in `Engine.dll`:** Static analysis identified SSE4.1 (`PMULLD`, `DPPS`, `BLENDVPS`) and AVX2/FMA (`VPERMQ`, `VZEROUPPER`, `VFNMADD213PS`) in `Engine.dll` (`E:101F49E0..102734D5`). Keep `OSXSAVE`/AVX/FMA/SSE4.1 disabled in `x86_cpuid` so `CPUID`/`XGETBV` dispatch stays on SSE/SSE2 paths, and audit lifted trap reports for any unguarded `FISTTP` or SSE4.1 instructions.

### D. Third-Party & Telemetry Libraries
| DLL | Unique Imports | Strategy |
| :--- | :---: | :--- |
| `FreeImage.dll` | 18 | Native ARM64 bridge (real FreeImage or `stb_image` wrapper for `LoadFromMemory`, `ConvertTo32Bits`, `GetWidth/Height/Bits/Pitch`). |
| `libvorbisfile.dll` | 7 | Native ARM64 `libvorbisfile` bridge (`ov_open_callbacks`, `ov_read`, `ov_info`, `ov_time_seek`, etc.). |
| `zlibwapi.dll` | 3 | Native ARM64 `zlib` bridge (`ord:1, 26, 39`). |
| `lua51.dll` | 1 static (`lua_newstate`) + dynamic `GetProcAddress` (`lua_*`) | **Verified (Phase 0):** `Grim Dawn.exe`, `Engine.dll`, and `Game.dll` resolve the Lua 5.1 C API via `GetProcAddress` and pass guest `lua_CFunction` callbacks. Because `lua51.dll` is only `340 KB` of plain C, **lift `lua51.dll` directly into the guest address space** (`0x12300000`) to avoid guest<->host Lua callback thunking. |
| `steam_api.dll` | 14 | Offline Steam stub (reusing `open-amalur-android/native/steam_*.inc`). |
| `StatReport.dll` / `CrashReport.dll` | 12 total | No-op stubs (log crashes locally on Android instead). |

---

## 4. Patch Resilience Strategy (1.3.x Updates)

*Grim Dawn* is currently receiving post-*Fangs of Asterkarn* `1.3.x` balance/bugfix patches. To keep maintenance low:
1. **Symbol-first hooking:** Bind all host overrides and UI/gameplay hooks to **exported C++ symbol names** in `Engine.dll`/`Game.dll` (resolved at translation/link time from the PE export table) rather than raw VA offsets.
2. **Scripted multi-PE translator:** Keep `Grim Dawn.exe`, `Engine.dll`, `Game.dll`, and the 3 plugin DLLs driven by a single reproducible manifest so a new Steam/GOG patch can be re-lifted automatically.
3. **Keep visual upgrades in the Vulkan host:** ACES filmic tone mapping, mip-chain bloom, half-res GTAO, forced 16x AF, SMAA/SGSR upscaling, and soft PCF shadows live entirely in the Vulkan backend and survive game patches with zero rework.

---

## 5. Phased Implementation Plan

* **Milestone 0 — Multi-PE Lifting & Environment Audit:**
  * Extend `open-amalur-android/translator` (`rebase_pe.py` + `lift.py`) to lift all 6 core modules + `lua51.dll` + `MSVCP140.dll` + `VCRUNTIME140.dll` and resolve cross-DLL IATs cleanly into a single static C/ARM64 link unit.
  * Precompile the 6 verbatim internal HLSL shaders from `analysis/Grim-Dawn-PE32-Neon.md` (`Flags1=0x9000`, `vs_5_0`/`ps_5_0`) into FXC DXBC blobs for the `D3DCompile` shim.
* **Milestone 0.5 — Isolated `Direct3D11.dll` Render Proof (ARM64):**
  * Close the D3D11/DXGI host gaps (`CreateDXGIFactory1`, `UpdateSubresource`, `CopyResource`, `GenerateMips`, `ResolveSubresource`, `Texture2DMS` handling for `DSResolvePixelShader`).
  * Lift `Direct3D11.dll` (115 KB) standalone and prove `CreateRenderDevice` -> `Initialize` -> `CreatePrimarySurface` -> shader creation -> backbuffer clear -> `PresentSurface` on Android/Vulkan.
* **Milestone 1 — Full `WinMain` Boot Probe & First Frame on Android:**
  * Wire Win32/UCRT + missing OS/Steam shims (`GetOverlappedResult`, `SHGetSpecialFolderPathA`, condition variables, `GetPhysicallyInstalledSystemMemory`, `SteamInternal_FindOrCreateUserInterface`, AppID `219990`) + `FreeImage`/`zlib`/`vorbis` bridges.
  * Boot intact `Grim Dawn.exe` -> `Engine.dll` -> `Game.dll` (`InitializeObjects`) and reach the main menu on Android.
* **Milestone 2 — Playable Gameplay, Audio, & Gamepad/Touch:**
  * Complete `dsound.dll` (`2, 7, 11, 12`) -> Oboe/AAudio mixer preserving guest `DS8SoundSystem` + `libvorbisfile.dll`, `XInput` + touch HUD overlay (respecting `GameEngine::SetInputMode` modes 0/1/2), and offline `.arc`/`.arz` setup flow.
* **Milestone 3 — Visual & Mobile UX Polish:**
  * Inject Vulkan visual enhancements (ACES tone mapping, 16x AF, cleaner shadows, GTAO, SMAA/SGSR) and high-DPI mobile HUD improvements.
