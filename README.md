<p align="center">
  <img src="docs/open_grimdawn_logo.png" alt="Open Grim Dawn" width="560" />
</p>

# Open Grim Dawn (Android)

> **Redesigned Launcher, Installer & In-Game Menu!**
>
> Inspired by Elden Native's launcher and in-game menu flow, Open Grim Dawn now opens into a **Title-Screen Launcher** with a **1-Screen Auto-Detecting Installer**, a top-bar release update pill, and a **left-docked two-column in-game settings drawer** (`L3 + R3`) with full controller and D-Pad navigation.
>
> Steam and GOG `v1.3.1.2` installations remain cleanly separated in isolated folders so files never mix, and existing game saves remain unaffected.

Android compatibility runtime and native Vulkan renderer for **Grim Dawn**, built with static x86-to-ARM64 binary translation, a native Direct3D 11 → Vulkan 1.1/1.2/1.3 graphics backend, XInput gamepad & virtual mouse controls, an in-game Dear ImGui settings overlay, custom UI font support, and POSIX LAN multiplayer.

> **Legal Notice:** Open Grim Dawn contains **zero** copyrighted Grim Dawn assets, databases, shaders, audio, or executables. You must supply your own legitimately owned PC copy of Grim Dawn (**Steam or GOG**, patched to **`v1.3.1.2`**).
>
> **Interested in how the port works under the hood?** Jump down to [Technical Deep Dive: Engine & Translation Architecture](#technical-deep-dive-engine--translation-architecture) or read [ARCHITECTURE.md](ARCHITECTURE.md).

---

## Table of Contents

- [Hardware Requirements & Tested Devices](#hardware-requirements--tested-devices)
- [Supported PC Editions, Expansions, DLC & Mods](#supported-pc-editions-expansions-dlc--mods)
- [Installation, Storage & Save Management](#installation-storage--save-management)
- [The In-Game Features Menu (`L3 + R3`)](#the-in-game-features-menu-l3--r3)
- [Upscaling & Rendering Options — Pros & Cons](#upscaling--rendering-options--pros--cons)
- [New Features Built for Android](#new-features-built-for-android)
- [Mali & Non-Snapdragon Hardening (Community Testing Wanted)](#mali--non-snapdragon-hardening-community-testing-wanted)
- [Automated Crash Reporting & GitHub Issue Workflow](#automated-crash-reporting--github-issue-workflow)
- [LAN Multiplayer & Non-Local Play](#lan-multiplayer--non-local-play)
- [Controls Quick Reference](#controls-quick-reference)
- [Troubleshooting & Known Limitations](#troubleshooting--known-limitations)
- [Building & Signing from Source](#building--signing-from-source)
- [Contributing Partners, Libraries & Font Credits](#contributing-partners-libraries--font-credits)
- [Technical Deep Dive: Engine & Translation Architecture](#technical-deep-dive-engine--translation-architecture)
- [License & Architecture](#license--architecture)

---

## Hardware Requirements & Tested Devices

### Tested Reference Hardware
Open Grim Dawn has been developed and extensively verified live on:
- **AYN Odin 3 Portal** — Qualcomm Snapdragon 8 Elite / Adreno 830 (`1920×1080` 120 Hz OLED, Android 15 / API 35, Vulkan 1.3)

![Gameplay on AYN Odin 3 Portal](docs/screenshots/gameplay_crucible.png)
*In-game Devil's Crossing session (`v1.3.1.2`) running on AYN Odin 3 Portal with OLED Rich grading, `0.70×` 1080p UI scale, and top-left `Menu [L3+R3]` pill.*

### Measured Performance (AYN Odin 3 Portal)
- **In-Game (Everything Maxed Out, `100% Native 1920×1080`, `OLED Rich`, `Uncapped / 120 Hz` `FIFO`):**
  - **Heavy combat / dense scenes (~900–1,300+ draw calls/frame, e.g. Crucible):** **~60–70 FPS** (`61.8–70.7 FPS` measured)
  - **Standard exploration & lighter areas (~500–700 draw calls/frame):** **~80–97 FPS** (`81.0–97.2 FPS` measured)
  - **Why it doesn't stay locked at 120 FPS in dense combat:** Grim Dawn's legacy engine is CPU/draw-call bound in heavy fights rather than GPU-limited on Adreno 830. Setting a **60 FPS Cap** gives rock-steady frame pacing with lower heat and better battery life.
- **Other Devices:** Mid-range Snapdragon and ARM Mali handhelds/phones should use the **Medium (Balanced)** (`60 FPS` cap, `83%` 3D scale) or **Low (Budget)** (`30 FPS` cap, `67%` 3D scale, Half-Res Software BC) presets for steady frame pacing and lower thermals.

### Minimum & Recommended Requirements

| Tier | Specification |
|---|---|
| **OS** | Android 10 (API 29) or newer *(Android 11+ / API 30+ recommended for automatic crash trace collection)* |
| **CPU** | 64-bit ARM (`arm64-v8a`, baseline ARMv8-A compatible) |
| **GPU** | Vulkan 1.1+ capable GPU *(Adreno 730+ for High/Native presets; mid-range Adreno and ARM Mali supported via software BC fallback & scaling presets)* |
| **RAM** | **6 GB minimum** *(use Low/Medium preset or Half-Res Software BC on Mali)* · **8 GB+ recommended** (especially with all 3 expansions) |
| **Storage** | **~8 GB** free for Base Game · **~15 GB** free for Base + Crucible + all 3 expansions *(Internal Storage or removable microSD card)* |

---

## Supported PC Editions, Expansions, DLC & Mods

Both **Steam** and **GOG** PC installations work directly — no Steam client or Steam DRM is required on Android.

### Required: Base Game Patched to `v1.3.1.2`
- Because Open Grim Dawn translates the `v1.3.1.2` 32-bit PC binaries (`Grim Dawn.exe`, `Engine.dll`, `Game.dll`, `Direct3D11.dll`, `DirectInput.dll`, `DS8Sound.dll`), your Steam or GOG installation on PC **must be patched to `v1.3.1.2`** before copying files. Steam and GOG binaries are translated into separate native libraries (`libgrimdawn_steam.so` and `libgrimdawn.so`) and kept in isolated app folders so files are never mixed.
- Always select the **root `Grim Dawn/` folder** containing the 32-bit binaries and `database/` — **do not** select `x64/`.
- **No expansions or DLC are required** to play; only the patched base game is mandatory.

### Optional Expansions, DLC & Mods
Any expansions or DLCs you own can be imported inside your main PC folder, from a DLC bundle folder (such as `Crucible/`), or one at a time afterward:

| Content | Expected Path(s) | Notes |
|---|---|---|
| **Base Game** *(Required)* | `database/database.arz`, `resources/*.arc`, 6 root 32-bit PE binaries | Automatically rebased into `rebased/` on-device during import |
| **Crucible DLC** *(Optional)* | `mods/survivalmode/`, `survivalmode1/`, `survivalmode2/`, `survivalmode3/` | Supports Base (`SurvivalMode.arz`), AoM (`SurvivalMode1.arz`), FG (`SurvivalMode2.arz`), and FoA (`SurvivalMode3.arz`) tiers |
| **Ashes of Malmouth** *(Optional)* | `gdx1/` | Importable with full PC folder or standalone `gdx1` folder |
| **Forgotten Gods** *(Optional)* | `gdx2/` | Importable with full PC folder or standalone `gdx2` folder |
| **Fangs of Asterkarn** *(Optional)* | `gdx3/` | Requires `v1.3.1.2` base game patch |
| **Other Content DLCs** *(Optional)* | `dlc/`, root `*.dlc` | Copied automatically when present in full/bundle folders |
| **Community Mods** *(Optional)* | `mods/<modname>/` | Loaded via **Custom Game** inside Grim Dawn *(`.arz` / `.arc` / Lua script mods)* |
| **Loyalist Packs 1–4 & Backer Medals** | Bundled inside base `v1.3.1.2` archives | All meshes, textures, icons, and DBR records ship inside `database.arz` & `resources/*.arc`. Because Android has no Steam client to verify cosmetic DLC ownership, **transferring a PC save where you have already claimed those items is the only way to use Loyalist Packs 1–4 and Backer Medals on Android** (Crucible and `gdx1–gdx3` work directly from their imported folders without needing a save transfer). Claim them on PC first, then bring your `save/` over via **Import Saves (Restore)**. |
| **Grim Dawn Soundtrack** | `Grim Dawn Soundtrack/` | Standalone audio albums; optional and not needed by the game engine |

### Mod Compatibility (What Works & What Doesn't)

- **Mods That Work (`mods/<modname>/` & `settings/text_en/`):**
  - Standard Grim Dawn mods built strictly out of game data — `.arz` databases, `.arc` asset archives, custom maps, textures, audio, text overrides, and **Lua 5.1** scripts (launched via **Custom Game**), provided the mod supports Grim Dawn `v1.3.1.2`.
  - Examples of supported mod types: total conversions & mastery packs (**Reign of Terror**, **Dawn of Masteries**, **Grimarillion**), balance/drop mods (**Smash N Grab**), text/UI color overrides (**Rainbow Filter** via `settings/text_*/`), custom campaigns, and community translations.
- **Built-in `.zip` Installer (`Mods & Rainbow Filter`):**
  - Open Grim Dawn does **not** bundle copyrighted Grim Dawn localization files or third-party mods inside the APK. Instead, download the community **Rainbow Filter `.zip`** (matching your game version/language) or any compatible custom mod `.zip` and import it directly from **Mods & Rainbow Filter** on the launcher home screen with one tap.
  - **Rainbow Filter (`Install Rainbow ZIP`):** Auto-detects `settings/text_*/` or flat `tags_*.txt` archives, extracts safely with zip-slip checks, and adds **Enable / Disable / Remove** toggles without re-importing. Works across languages and palettes.
  - **Custom Mods (`Install Mod (.zip)`):** Auto-detects `mods/<ModName>/` or `<ModName>/{database,resources}/` archives, lists installed mods with size and status, and provides **Enable / Disable / Remove** toggles while protecting official DLC folders (`survivalmode`, `gdx1`–`gdx3`).
- **Mods & External Tools That Will NOT Work on Android:**
  - Any Windows `.exe` launcher, `.dll` injector, x86/x64 runtime memory patcher, or DirectX overlay hook — Open Grim Dawn runs as a statically translated native ARM64 Android app, not a Windows x86/x64 process.
  - Incompatible tools: **Grim Internals**, **DPYes**, **Grim Dawn Item Assistant (GDIA)** live background sync, **ReShade / SpecialK / GrimCam**, and live Windows memory trainers.
  - **GD Stash / GD Defiler:** These desktop tools will not run on Android directly, but you can export your saves (**Export Saves (Backup)**), edit characters/stash on a PC, and restore them via **Import Saves (Restore)**.

---

## Installation, Storage & Save Management

Open Grim Dawn keeps **Steam** (`.../files/steam/`) and **GOG** (`.../files/gog/`) cleanly separated inside `Android/data/org.opengrimdawn.android/files/` on your chosen drive for simple setup and one-tap removal:

1. Update Grim Dawn on PC (Steam or GOG) to **`v1.3.1.2`**, then copy the root `Grim Dawn` folder (and any standalone DLC folders) to your device or microSD card.
2. Install the Open Grim Dawn APK and open the **Title-Screen Launcher**:
   - **Hero Backdrop & Quick Controls:** Features a dark-fantasy hero backdrop, circular gold-framed crest, a one-tap **`GOG | STEAM`** edition toggle pill in the top-right corner, a **`Logs`** shortcut, and a top-bar **`Up To Date`** / glowing pulsing **`● Update Available`** release notifier.
   - **Primary Actions & Unified Sub-Pages:** Tap **`Play`** (or **`+ Add Grim Dawn`** when not yet installed) to launch directly, or open **`Mods & Rainbow Filter`**, **`Saves & DLC`**, and **`Settings`** (Vulkan driver, shader precompilation, and crash/diagnostic reports).
3. Use the **1-Screen Auto-Detecting Installer (`Install Grim Dawn`)**:
   - Pick your install target — **Internal Storage** (`.../Android/data/org.opengrimdawn.android/files`) or **SD Card** *(automatically detected with free space shown when inserted)*.
   - Select your root **`Grim Dawn/`** PC folder *(containing the 32-bit binaries and `database/`, not `x64/`)* and optional standalone DLC folders via **`+ Separate DLC Folder`**.
   - The installer automatically detects **GOG vs. Steam `v1.3.1.2`** and bundled DLCs, rebases the 6 PE32 binaries on-device (no PC helper script needed), and applies smart defaults (**`0.82×` Extra Large 1080p UI scale**, **Shader Precompile On**, and safe GPU/driver defaults).
4. **Save Backup, Auto-Backup & Updates:**
   - **Auto-Backup Saves (`Saves & DLC`):** Pick a persistent folder (e.g. `Documents` or SD card) via Android's Storage Access Framework to mirror `save/` incrementally on game exit, so uninstalling never loses characters. Manual **Export Saves** / **Import Saves** remain available anytime.
   - **1-Tap In-App APK Updater:** When the launcher top-bar pill pulses **`● Update Available`**, tap it to view the release's **What's New** patch notes, download the verified APK in-app with a progress bar, and install in-place without losing game files or saves *(with a GitHub browser fallback)*.

![Open Grim Dawn Title-Screen Launcher](docs/screenshots/launcher_home.png)
*Elden Native–inspired Title-Screen Launcher with bespoke dark-fantasy artwork, `GOG | STEAM` edition pill, top-bar `Up To Date` / pulsing `● Update Available` notifier, and `Logs` shortcut.*

![1-Screen Install Grim Dawn Screen](docs/screenshots/setup_installer.png)
*1-Screen auto-detecting installer (`Install Grim Dawn`) with Internal/SD Card storage picker, standalone DLC import, and smart `0.82×` UI / shader precompile / driver defaults.*

---

## The In-Game Features Menu (`L3 + R3`)

Open Grim Dawn embeds a **Dear ImGui** overlay directly inside the Vulkan render loop as a **left-docked two-column drawer** styled in obsidian and Grim Dawn gold. Press **`L3 + R3`** (click both thumbsticks) at any time—or tap the subtle **`Menu [L3+R3]`** pill in the top-left corner—to adjust settings live without restarting.

The drawer displays the live **`FPS | Driver`** subtitle at top-left, 5 vertical section buttons along the left rail, a scrollable settings sheet on the right, pinned **`Resume Game`** and **`Launcher & Setup`** buttons at the bottom, and **tap-outside-to-close** over the dimmed game view. It supports full **controller navigation (D-Pad / Left Stick / `A` = Select / `B` or `Start` = Close / `L1` & `R1` = Switch Section)**—automatically pausing Virtual Mouse while open so gamepad focus always works—as well as **touchscreen** input, and saves all changes automatically to `scaling.ini`.

> **Tip — Cursor Mode (`R3`):** Clicking down on the **right joystick (`R3`)** activates **Virtual Mouse / Cursor Mode** anywhere in the game (Left Stick moves the cursor, `A` = Left Click, `B` = Right Click) so you can easily reach any menus, tooltips, or options that cannot be selected with standard controller navigation. Click **`R3`** again to switch back.

| Section | What's Inside |
|---|---|
| **Display & Graphics** | **Quick Profiles** (`Low (30 FPS / Mali)`, `Battery (40 FPS)`, `Balanced (60 FPS)`, `Max (120 Hz)`), **UI Font** selector, **Render Resolution** (`Native`, `83%`, `67%`, auto-paired with **Upscaler**), **Upscaler**, **OLED Grading** (7 presets), **Colorblind Filter** (`Protanopia`/`Deuteranopia`/`Tritanopia`), **Anisotropic Filtering** (`8x`/`16x Forced`), **RCAS Sharpening**, **Pre-UI Subpixel Edge AA**, **Emissive Bloom**, and **2x Shadow Map Resolution (Next Launch)** |
| **Performance & Driver** | **FPS Cap**, **Present Mode** (`FIFO` / `Mailbox`), **Performance Overlay**, **Hide Top-Corner Menu Pill**, **Force Software BC1-BC5 Decode (Mali Test)** & **Half-Res Software BC Textures (4x Less RAM)**, active Vulkan driver info (**System Default** vs custom **AdrenoTools / Turnip**), **Download Latest Turnip**, **Import `.zip` (Setup)**, **Apply & Restart Game**, **Refresh Driver List**, and **Safe Vulkan Mode (No Pipeline Cache)** |
| **Controls & Camera** | **Camera & Dash Smoothing** (`Off`, `Standard`, `Extra Smooth`), **Virtual Mouse Mode (`R3`)** toggle, **Controller Rumble / Haptics** (`Off`, `Hits Only`, `Combat & Actions`, `Low`/`Medium`/`High` strength, `Test Rumble`), and **Controller Shortcuts** reference |
| **Audio** | **Sound Profile** presets (`Original`, `Handheld`, `Headphones`, `Night`), plus real-time sliders for **Dialogue Boost** (`1.0×` – `3.0×`), **Ambient Ducking Floor** (`15%` – `100%`), and **3D Distance Rolloff** (`0.5×` – `2.5×`) |
| **System & DLC** | Live **GPU / Frame Rate / Draws-per-Frame / Texture Mode / Swapchain** telemetry, installed status for Base Game, Crucible, and expansions (`gdx1–gdx3`), plus shortcuts to **Launcher & Setup**, **Crash / Diagnostic Report**, and **Save `scaling.ini`** |

![In-Game Left-Docked Drawer — Display & Graphics](docs/screenshots/imgui_settings.png)
*Left-docked two-column in-game drawer (`L3 + R3`) on **Display & Graphics** with live `FPS | Driver` subtitle, pinned `Resume Game` / `Launcher & Setup` actions, and tap-outside-to-close footer hints.*

![In-Game Left-Docked Drawer — Performance & Driver](docs/screenshots/imgui_drawer_perf.png)
***Performance & Driver** section showing the gold gamepad focus ring during D-Pad/Left Stick navigation, frame pacing, Mali texture compatibility toggles, and Vulkan driver controls.*

---

## Upscaling & Rendering Options — Pros & Cons

Because Grim Dawn's legacy Direct3D 11 engine is often **CPU / draw-call bound** rather than purely pixel-shader bound on flagship 1080p handhelds, upscaling helps most on **mid-range GPUs, ARM Mali devices, battery-saving profiles, or >1080p panels**.

| Mode | How It Works | Pros | Cons / When to Use |
|---|---|---|---|
| **None (Native)** | Renders 3D scene directly at full swapchain resolution (`100%`) | Sharpest UI and world edges; zero extra post-pass GPU overhead | Highest pixel-fill cost on budget GPUs or QHD+/4K screens |
| **SGSR v1 (Spatial)** | Qualcomm Snapdragon Game Super Resolution single-pass spatial edge-aware upscaler | Very fast single-pass fragment shader; clean edges with low overhead | Slight softening compared to native 100%; spatial only (doesn't add temporal detail) |
| **FSR 1.0 (EASU + RCAS)** | AMD FidelityFX Super Resolution spatial upscaling + adaptive sharpening | Broad GPU compatibility (works cleanly on Mali & Adreno); crisp sharpening on foliage & stone textures via RCAS | Can introduce mild ringing/over-sharpening artifacts at `50%` scale |
| **SGSR v2 (Temporal)** | Two-pass temporal upscaler combining history accumulation with depth/motion | Better temporal stability and reduced shimmering at lower render scales (`67%` / `50%`) | Higher bandwidth/GPU pass cost than v1; may show faint ghosting on fast camera dashes |

### Companion Graphics Toggles
- **Render Resolution (`Native`, `83%`, `67%`):** One-tap resolution selector inside **Display & Graphics** that preserves your display's aspect ratio, writes `options.txt`, and automatically pairs **`SGSR v1`** below Native (with an inline **`Apply Resolution & Restart`** button).
- **OLED Grading Mode (7 presets):** `Off`, `OLED Rich`, `Filmic ACES`, `Gothic Contrast` (cool shadows), `Warm Torchlight` (golden fire/amber highlights), `Vibrant ARPG` (punchy loot & spells), and `Grimdark Noir` (desaturated bleach-bypass). Eliminates dark-zone banding and deepens blacks for OLED displays like the Odin 3 Portal.
- **Colorblind Filter (`Off`, `Protanopia`, `Deuteranopia`, `Tritanopia`):** Linear-light LMS Daltonization to make loot rarity colors and enemy AoEs easier to distinguish.
- **Pre-UI Subpixel Edge AA & Emissive Bloom (Opt-In, Default Off):** Optional edge-aware anti-aliasing for foliage/armor and a soft thresholded glow for spells, shrines, and torches — both run *before* UI compositing so HUD text stays razor sharp, with zero extra cost when disabled.
- **Anisotropic Filtering (`Game Default`, `8x Forced`, `16x Forced`) & RCAS Sharpening:** Crisp ground and foliage detail on native 1080p OLED panels.
- **2x High-Res Shadows:** Doubles shadow map resolution cleanly on capable GPUs.
- **Swapchain Present Mode:**
  - **`FIFO (Standard VSync)` *(Recommended)*:** Consistent frame pacing, lowest battery heat, tear-free.
  - **`Mailbox (Low Latency)`:** Cuts input latency at high refresh rates when FPS stays below/above cap, at higher power draw.
- **FPS Cap (`Uncapped`, `30`, `40`, `60`, `90`, `120`):** Set `30`/`40` FPS for thermals/battery on mid-range hardware, or `60`/`120`/`Uncapped` on flagships.

---

## New Features Built for Android

Beyond getting Grim Dawn running cleanly on ARM64 Vulkan, Open Grim Dawn includes several quality-of-life improvements tailored specifically for handhelds and phones:

- **Combat & Action Controller Rumble / Haptics:** Game-event symbol hooks drive dual-motor Android `VibratorManager` / controller haptics exclusively on combat hits to/from your character, crits, evades, and heavy skill shakes — never triggered by ambient audio or music.
- **Custom Vulkan Driver Manager & Shader Precompilation:** Built-in **Performance & Driver** section supports **System Default** or **AdrenoTools / Turnip** `.zip` drivers with one-tap download, import, and startup pipeline precompilation.
- **Title-Screen Launcher, 1-Screen Installer & Update Pill:** Elden Native–inspired launcher with bespoke artwork, a glowing pulsing **`● Update Available`** notifier in the top bar, a 1-screen auto-detecting installer, and isolated GOG and Steam `v1.3.1.2` folders for binaries, saves, and shader caches.
- **Mobile TBDR & Native Runtime Performance (`v1.0.34`):** Pre-transitioned SRV-capable render targets eliminate mid-pass TBDR splits (`26 → 23` passes/frame), paired with an O(1) two-level 64 KB dispatch table, `restrict`-annotated lifted shards, and Profile-Guided Optimization (`+16.5%` FPS on Odin 3 Portal 1080p uncapped 3D menu, baseline `armv8-a` / `X86_TSO=1`).
- **Controller-First & Text Input Polish:** Full XInput support, **Camera & Dash Smoothing**, usable **Skills / Mastery tree & Inventory navigation**, **Virtual Mouse (`R3`)** with cursor parking, automatic Virtual Mouse pause when the `L3+R3` drawer opens, native Android keyboard popup for in-game text fields, and a **`0.82×`** Extra Large 1080p UI scale default (with `0.50×`/`0.60×`/`0.70×`/`0.82×` options) so inventory and bottom HUD bars fit cleanly without clipping.
- **Readable UI Fonts (Optional, SIL OFL):** Switch live between Grim Dawn's default font and four high-legibility open-source fonts (`Alegreya Sans`, `Atkinson Hyperlegible`, `Inter`, `Lexend`) tuned individually so item tooltips, skill trees, and HUD numbers stay readable on small screens without overflowing UI panels.
- **Spatial Audio Rebalancing:** Dedicated **Sound Profile** presets plus **Dialogue Boost**, **Ambient Ducking** during NPC speech, and **3D Rolloff** sliders keep voice lines clear over loud combat or water ambience.
- **OLED Enhancement & Sharpening:** Debanded dark tones, contrast grading, RCAS sharpening, and forced anisotropic filtering tailored for handheld OLED panels.
- **All-in-One Android Storage & Save Manager:** Supports Internal Storage and removable SD Cards inside a single app folder, on-device PE32 rebasing, plus one-tap **Export / Import Saves**.
- **Lifecycle & Cutout Polish:** Native pause/background/sleep audio muting (`APP_CMD_PAUSE` / `TERM_WINDOW` / `LOST_FOCUS`), Android game-mode metadata (`android:isGame="true"`), edge-to-edge `shortEdges` display cutout support, and an Android Adaptive Icon.

---

## Mali & Non-Snapdragon Hardening (Community Testing Wanted)

**98% of mobile Vulkan port issues hit ARM Mali and budget GPUs first.** To avoid leaving non-Snapdragon players behind, Open Grim Dawn includes a full set of compatibility safeguards and automatic fallbacks:

- **Universal ARMv8-A Binary:** Compiled with `-march=armv8-a -moutline-atomics` and statically linked `libc++` (`-static-libstdc++`) so older MediaTek Dimensity, Exynos, and Google Tensor chips run without illegal-instruction or missing-library errors.
- **Automatic Software BC1–BC5 Texture Decoding:** At startup, the Vulkan backend checks `textureCompressionBC`; on GPUs lacking desktop block compression (common across Mali drivers), compressed textures are transparently decoded to `RGBA8` (`oa_vk_bc_decode.inc`).
- **Half-Res Software BC Textures (`sw_bc_half_res`):** Skips mip 0 during software BC decoding to cut uncompressed texture RAM and bandwidth by **4×**, preventing out-of-memory kills on 4–6 GB devices.
- **GPU-Tier First-Run Auto-Preset:** Before your first frame, `ogd_scaling_init_defaults_for_gpu()` detects GPU vendor (`vendorID == 0x13B5` for ARM Mali), hardware BC support, and total device RAM to automatically pick `Low`, `Medium`, or `High` defaults without slowing down flagship Snapdragon devices.
- **Conservative Mali Sampler Limits:** Automatically caps anisotropic filtering at `4×` on Mali (`g_is_mali`) and disables negative mip LOD bias (`-0.35`) to avoid tile-cache thrashing.
- **Vulkan 1.1/1.2 Feature & Extension Gating:** Queries device capabilities before enabling `samplerAnisotropy`, `depthClamp`, `depthBiasClamp`, `independentBlend`, `dualSrcBlend`, `fillModeNonSolid`, `shaderClipDistance`, `D24S8`/`D16` depth formats (falling back to `D32_SFLOAT*`), and Vulkan 1.1/1.2 dynamic rendering / extended dynamic state extensions.

> **Important Note on Mali Status:** While the software BC1–BC5 decoder and half-res texture mode were tested on Adreno 830 using the built-in **Force Software BC1-BC5 Texture Decode** test toggle, **we have not yet tested on physical ARM Mali hardware**. Real-world Mali drivers often surface unique shader-compiler or extension quirks—**we are relying on Mali users to report crashes and visual glitches via GitHub Issues** so we can patch them quickly!

---

## Automated Crash Reporting & GitHub Issue Workflow

To make reporting Mali or device-specific crashes effortless, Open Grim Dawn includes built-in crash detection and one-tap log bundling:

1. **Automatic Post-Crash Detection (Android 11+):** If the previous run ended in a native crash (`SIGSEGV`/`SIGABRT`), Java crash, ANR, or low-memory kill (`ApplicationExitInfo`), the next launch automatically opens the **Previous Crash Detected** screen instead of looping into another crash.
2. **Manual Access Anytime:** Tap **Logs** on the launcher top bar (**Launcher → Settings → Crash Report / Logs**), or press **`L3 + R3` → System & DLC → Crash / Diagnostic Report** in-game.
3. **Privacy-Safe Diagnostic Bundle (`diagnostics/open-grimdawn-crash-report.zip`):**
   - `report.txt`: Device & SoC (`Build.MODEL`, `SOC_MODEL`), Android API level, app version, Vulkan `GPU` & `GPU_CAPS`, auto-preset tier, `scaling.ini` settings, and Android exit history.
   - `scaling.ini`
   - `ogd_vulkan.log` (up to 4 MB tail)
   - `pc-runtime.log` (up to 4 MB tail)
   - Up to 2 Android exit traces (`android-exit-trace-*.pb` / `.txt`)
   - **Contains zero game archives, zero PE binaries, and zero character saves.**
4. **One-Tap Submission:** Tap **Create & Share Report (.zip)** to export/share the ZIP, then tap **Open GitHub Issue** to launch [GitHub Issues](https://github.com/Mokomis/open-grimdawn-android/issues/new) pre-filled with your device/GPU summary and instructions to drag-and-drop `open-grimdawn-crash-report.zip`.

![Automated Crash & Diagnostic Report Screen](docs/screenshots/crash_report.png)
*Post-crash diagnostic screen capturing device/SoC, Vulkan GPU capabilities, `scaling.ini`, and Android exit reasons with 1-tap ZIP sharing and GitHub Issue filing.*

---

## LAN Multiplayer & Non-Local Play

Open Grim Dawn includes a native POSIX Winsock (`ws2_32` / `wsock32` / `iphlpapi`) bridge (`native/runtime/ogd_winsock.c`) enabling real multiplayer over IP without Steamworks:

- **How It Works:** On the same Wi-Fi / local network, **Multiplayer → Host (LAN)** opens real UDP sockets on your Android LAN IP (`getifaddrs`), and another device running Open Grim Dawn on the same network can **join via the LAN browser or Direct IP connect**.
- **Important Limitation — No Internet Steam Server List:** Because there is no Steam client on Android, public Steam matchmaking lobbies will not populate.
- **Playing Over the Internet (Non-Local LAN Play):** To play with friends outside your home Wi-Fi, connect all devices onto the same virtual LAN subnet using a third-party mesh VPN / virtual LAN app (such as **ZeroTier**, **Tailscale**, or a **WireGuard** peer network), then host in LAN mode and join using the host's virtual LAN IP via **Direct IP** / LAN discovery. *(Ensure your router/VPN doesn't isolate peers or block UDP ports.)*

![LAN Multiplayer Host Screen](docs/screenshots/lan_multiplayer.png)
*Hosting a LAN multiplayer session on Android via the native POSIX Winsock bridge.*

---

## Controls Quick Reference

| Input | Function |
|---|---|
| **Left Stick** | Move character · Navigate Launcher & `L3+R3` drawer · Move Virtual Mouse when `R3` active |
| **Right Stick** | Aim / Camera rotation |
| **`L3 + R3`** *(click both sticks)* | Open / close **Open Grim Dawn** left-docked settings drawer (`Menu [L3+R3]`) |
| **`L1 / R1`** *(drawer open)* | Switch between sections inside the `L3+R3` settings drawer |
| **`R3`** *(click Right Stick)* | Toggle **Virtual Mouse Cursor** (`A` = Left Click, `B` = Right Click) |
| **D-Pad / Face Buttons / Triggers** | Skills, Evade/Dash, Inventory, Skill Tree, NPC Dialogue · Full drawer navigation (`A` = Select, `B` / `Start` = Close) |
| **Touchscreen** | Direct tap support on menus, HUD, `Menu [L3+R3]` pill, and tap outside drawer to close |

---

## Troubleshooting & Known Limitations

- **Crash right at startup / black screen after import:** Make sure your PC copy is patched to **`v1.3.1.2`**, that the matching **GOG** or **STEAM** edition pill is active in the launcher (**Install Grim Dawn** auto-detects from your selected folder), and that you selected the **root `Grim Dawn/` folder** (not `x64/`). Look inside `<game_root>/rebased/` to verify the 6 rebased PE files exist.
- **Loyalist Pack items & Backer Medals missing at Kory the Keeper:** Because Android has no Steam client to verify cosmetic DLC ownership, packs gated by Steam entitlement cannot be claimed directly in-game on Android. **Transferring a PC save that already claimed those items is the only way to use Loyalist Packs 1–4 and Backer Medals** (use **Import Saves (Restore)** in **Launcher → Saves & DLC**; Crucible and `gdx1–gdx3` work normally without this).
- **Low FPS or Stuttering on Mid-Range / Mali Devices:** Open **`L3 + R3` → Display & Graphics**, pick **Low (Budget)**, then check **Performance & Driver** to enable **Half-Res Software BC Textures** (if on Mali) and set **FPS Cap** to `30` or `40`.
- **Upgrading / Reinstalling Without Losing Saves:** Always tap **Export Saves (Backup)** in **Launcher → Saves & DLC** before uninstalling Android apps, because Android clears `Android/data/org.opengrimdawn.android/files/` on uninstall.

---

## Building & Signing from Source

### Prerequisites
- Python 3.10+
- Android NDK r29 (`ANDROID_NDK_HOME`)
- Android SDK Platform 35 & Build-Tools (`ANDROID_SDK_ROOT`)
- OpenJDK 17 or 21 (`JAVA_HOME`)

### Build Native Library & APK

```bash
# 1. Build universal ARMv8-A native libraries (GOG + Steam)
python3 tools/build_android_so.py
python3 tools/build_android_so.py --edition steam

# 2. Build debug-signed, 16 KB page-aligned dual-edition APK
python3 tools/build_apk.py --debug-sign
```

To build a release-signed APK:

```bash
python3 tools/build_apk.py \
  --keystore /path/to/release.jks \
  --key-alias mykey \
  --password-env OGD_KEYSTORE_PASS
```

---

## Contributing Partners, Libraries & Font Credits

### Contributing Partner
- **Google Neon AI** — Contributing engineering partner used throughout development of the static x86-to-ARM64 translation workflow, native Vulkan renderer, Android host runtime, and tooling.

### Third-Party Libraries & Fonts

- **[Dear ImGui](https://github.com/ocornut/imgui)** (MIT License) — In-game settings overlay UI
- **[Lua 5.1.5](https://www.lua.org/)** (MIT License) — Embedded scripting runtime bridge
- **[stb_image / stb_truetype](https://github.com/nothings/stb)** (MIT / Public Domain) — Image & TTF font rasterization
- **Bundled Optional UI Fonts (SIL Open Font License 1.1):**
  - *Alegreya Sans*, *Atkinson Hyperlegible*, *Inter*, *Lexend*

---

## Technical Deep Dive: Engine & Translation Architecture

Rather than running Grim Dawn inside an emulator or Wine container, Open Grim Dawn **statically translates** the 32-bit x86 game binaries to native **ARM64 C** and runs them directly against a purpose-built native Vulkan and Android host runtime inside dual edition libraries (`libgrimdawn.so` for GOG and `libgrimdawn_steam.so` for Steam).

### 1. Static x86-to-ARM64 Translation & Guest Memory Layout
Grim Dawn cleanly isolates all graphics, input, and audio calls inside three thin hardware plugin DLLs (`Direct3D11.dll`, `DirectInput.dll`, `DS8Sound.dll`), leaving `Grim Dawn.exe`, `Engine.dll`, and `Game.dll` with zero direct DX/audio OS dependencies. At launch, all 6 32-bit PE32 modules are mapped at non-overlapping guest base addresses (`OgdPeRebaser.java` applies `HIGHLOW` base relocations directly on-device during PC import):

| PE32 Module | Mapped Base | Role |
|---|---|---|
| `Grim Dawn.exe` | `0x00400000` | Game executable entry (`WinMain`) & top-level loop |
| `Engine.dll` | `0x10000000` | World engine, simulation, UI, audio/render plugin loader |
| `Game.dll` | `0x11000000` | Gameplay rules, skills, loot, quests, Crucible & expansions |
| `Direct3D11.dll` | `0x12000000` | Grim Dawn D3D11 renderer plugin |
| `DirectInput.dll` | `0x12100000` | Grim Dawn input plugin |
| `DS8Sound.dll` | `0x12200000` | Grim Dawn audio plugin |

- **Native ARM64 Compilation (`tools/build_android_so.py`):** All 300+ lifted translation units are compiled with `-march=armv8-a -moutline-atomics` and linked statically against `libc++` into `libgrimdawn.so`, with `CPUID` dispatching strictly along SSE/SSE2 paths and full PE TLS + Win32 exception-handling support.
- **Cross-Module IAT & HLE Dispatch (`ogd_android_main.c`):** Resolves cross-DLL exports at load time while routing external OS/middleware imports into native ARM64 C implementations.

### 2. Direct3D 11 → Vulkan 1.1/1.2/1.3 Renderer (`native/vulkan/`, `native/runtime/oa_dxbc.c`)
- **DXBC → SPIR-V Translation & Precompiled Shaders:** Converts Grim Dawn's `vs_5_0`/`ps_5_0` DXBC bytecode from `Shaders.arc` into Vulkan SPIR-V at runtime and serves precompiled internal D3D shaders (`Simple`, `Internal`, `Textured`, `Colored`, `DSResolve`) via `d3dcompiler_43.dll` HLE without needing an HLSL compiler on Android.
- **Vulkan Dynamic Rendering, Drivers & Fallbacks:** Supports Vulkan 1.3 core dynamic rendering with automatic fallback to `VK_KHR_dynamic_rendering`, `VK_EXT_extended_dynamic_state`, and `D32_SFLOAT` depth formats on Vulkan 1.1/1.2 drivers, plus optional **AdrenoTools / Turnip** driver loading (`libadrenotools_hook.so`) and per-driver Vulkan pipeline cache / shader recipe precompilation (`shader-recipes-v1.bin`).
- **Mali-Safe Texture Pipeline:** Detects hardware `textureCompressionBC` support; when missing (or forced via `scaling.ini`), `oa_vk_bc_decode.inc` decodes BC1–BC5 blocks to `RGBA8` in software (with optional mip-0 skip via `sw_bc_half_res` for `4×` less RAM).
- **Post-Processing & Overlay:** Runs optional 3D render scaling (`SGSR v1/v2`, `FSR 1.0`), `OLED` debanding/tonemapping, swapchain `FIFO`/`Mailbox` pacing, and renders the **Dear ImGui** overlay (`oa_imgui_vk.inc`) natively into the final swapchain pass.

### 3. Native Android HLE Host (`native/runtime/`, `native/android/`)
- **Win32 & UCRT (`rt_kernel32.c`, `rt_sync.c`, `ogd_win32_stubs.c`, `ogd_ucrt.c`):** Bridges file I/O (including `My Games/Grim Dawn` save-path redirection under `<game_root>`), virtual memory, threads, synchronization primitives, C++ STL/UCRT calls, `zlib` (`zlibwapi.dll`), image decoding (`FreeImage` → `stb_image`), and `libvorbisfile` (`Ogg` streaming) directly to Android/Bionic.
- **DirectSound8 Software Mixer (`ogd_dsound.c` → AAudio):** Preserves guest `DS8SoundSystem` and Ogg streaming threads, mixing 16-bit PCM buffers at 48 kHz with live **Dialogue Boost**, **Ambient Ducking** during speech, **3D Distance Rolloff**, and automatic zero-latency muting on Android pause/background/sleep.
- **Native Lua 5.1.5 Bridge (`ogd_lua51.c`):** Runs native ARM64 PUC-Rio Lua 5.1.5 with `X86Ctx` CFunction trampolines so UI/quest/mod scripts execute at full native speed.
- **POSIX LAN Networking (`ogd_winsock.c`):** Maps `ws2_32.dll` / `wsock32.dll` / `iphlpapi.dll` to real Android POSIX sockets (`getifaddrs` interface discovery + `ISteamMatchmakingServerListResponse` refresh dispatch) for local Wi-Fi LAN & Direct IP play without Steamworks.
- **UI Fonts, Input & Combat Haptics (`ogd_gdi_font.inc`, `ogd_android_main.c`):** Intercepts Grim Dawn's `.fnt` (`FNTD`) bitmap font generator with `stb_truetype` rasterization of bundled SIL OFL `.ttf` fonts, bridges Android text dialogs cleanly into guest edit boxes, translates gamepad/touch events into `XInput`, `DInput`, Skill Tree D-pad navigation, `Camera & Dash Smoothing`, and the `R3` Virtual Mouse cursor, and dispatches combat/action rumble via `rt_hook_export` symbol hooks to Android's `VibratorManager`.

See [ARCHITECTURE.md](ARCHITECTURE.md) for the complete module import/export tables and early analysis breakdown.

---

## License & Architecture

- **Architecture Deep Dive:** See [ARCHITECTURE.md](ARCHITECTURE.md) for details on the static x86-to-ARM64 translator, runtime stubs, Vulkan D3D11 backend, and Android integration.
- **License:** Open Grim Dawn's Android launcher, translation toolchain, native runtime, and Vulkan backend are released under the [MIT License](LICENSE). **Grim Dawn** and all original game assets remain the copyright and property of Crate Entertainment, LLC.
