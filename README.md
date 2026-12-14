# MHGU Recompiled — Android

A native Android application for **Monster Hunter Generations Ultimate (MHGU)**. The game runs through a recompiled native runtime with Vulkan rendering and configurable touch/controller input. It is not a console emulator.

This repository is a fork of [KHORNE's gu-native](https://github.com/khorne-hub/gu-native), which builds on [MHGU Recomp by Rokk (Morerokk)](https://github.com/morerokk/MHGURecomp). This fork adds Android application integration, touch controls, graphics options, custom shaders, mod and cheat management, multiplayer integrations and diagnostic tools.

> **Required game version:** MHGU **1.4.0**. Cheat files must match build ID `FB08F1D20FD1204F`.
>
> **Bring your own game files.** No ROM, game executable, game assets, encryption keys or copyrighted game content is included.

## Contents

- [Device requirements](#device-requirements)
- [First launch and game files](#first-launch-and-game-files)
- [Current application menu](#current-application-menu)
- [Touch controls and controllers](#touch-controls-and-controllers)
- [Graphics, audio and performance](#graphics-audio-and-performance)
  - [Runtime performance status and validation checklist](docs/RUNTIME_PERFORMANCE_STATUS.md)
  - [Performance Monitor guide](docs/PERFORMANCE_MONITOR.md)
- [Custom GLSL and ReShade shaders](#custom-glsl-and-reshade-shaders)
  - [GLSL shader guide](docs/USER_GLSL_SHADERS.md)
  - [ReShade user guide](docs/USER_RESHADE_GUIDE.md)
- [Mods, cheats and extra content](#mods-cheats-and-extra-content)
- [Forge 2.0.0 plugin support](#forge-200-plugin-support)
- [Multiplayer and lag compensation](#multiplayer-and-lag-compensation)
  - [MoveSync animation synchronization guide](docs/MULTIPLAYER_MOVESET_SYNC.md)
- [Saves, verification and the on-device builder](#saves-verification-and-the-on-device-builder)
- [Detailed Log and diagnostics](#detailed-log-and-diagnostics)
  - [Normal vs Detailed Log guide](docs/LOGGING_GUIDE.md)
  - [Log prefix reference](docs/LOG_PREFIX_REFERENCE.md)
- [Build and download](#build-and-download)
- [Known limitations](#known-limitations)
- [Credits & licenses](#credits--licenses)
- [Legal](#legal)

## Device requirements

The Android package is built for **arm64-v8a**.

- Android 9 or newer.
- A 64-bit ARM processor.
- A GPU driver that exposes the Vulkan features required by the renderer. The runtime checks Vulkan support during startup; Vulkan 1.2-capable drivers are required.
- Sufficient free storage for the app, game files, shader/pipeline caches, mods and saves.
- Touchscreen input. A Bluetooth or USB game controller is optional.

Actual graphics features depend on the GPU, Vulkan driver, memory capacity and Android version. An option appearing in the menu does not guarantee that every device supports it. When an optional feature or texture format is unavailable, the runtime may use a compatibility path or disable that feature.

## First launch and game files

1. Install the Android APK.
2. Open the app and choose the folder containing your own MHGU game files.
3. Grant the Android file-access permission requested by the app so it can read the selected game folder.
4. Use **Verify game files** from the System page to check the selected installation.
5. Start the game after verification reports that the required files are present.

The runtime targets MHGU **1.4.0**. The expected game data includes the corresponding RomFS update and shader package:

```text
nativeNX/system/app_shader/AppShaderPackage.mfx
```

Verification checks the selected files and reports missing, truncated, modified or version-mismatched data. It does not download copyrighted files or repair an installation by replacing game content. Obtain updates and game data through sources you are legally entitled to use.

Keep the game folder and save folder backed up before installing mods or changing files.

## Current application menu

The in-game settings interface has seven main pages:

| Page | Main contents |
| --- | --- |
| **Controls** | Touch layouts, button mapping, combined buttons, controller mapping and saved control profiles |
| **Graphics & Audio** | Resolution, render scale, upscaling, anti-aliasing, frame rate, HUD and sound |
| **Shader** | GLSL shaders, ReShade presets and shader library |
| **Multiplayer** | Local network, internet hubs, crossplay settings, chat, friends and lag compensation |
| **Mods & Cheats** | Mod load order, conflicts, cheats, additional content and Forge plugin information |
| **System** | App information, game folder, verification, save tools, log sharing and the on-device builder |
| **Credits & Licenses** | Project credits and third-party license notices |

Some runtime configuration fields are internal or are not separate top-level menu entries. This table describes the current in-game navigation.

## Touch controls and controllers

### Touchscreen controls

The touch interface provides configurable controls for hunting and menu navigation:

- Movement stick, camera drag, attacks, evade, guard, sheathe and menu controls.
- Weapon-aware bow and bowgun controls. The separate ranged layout, fire, reload/melee, aim and ammo-arrow controls are off by default and can be enabled individually.
- A separate menu pad for navigating game menus.
- Optional lock-on and target switching.
- Configurable touch opacity, button size, position, camera speed and camera smoothing.
- Floating-stick behaviour, vibration, long-press hiding and slide-between-buttons behaviour.
- A touch-layout editor for moving, resizing, showing, hiding and customizing buttons and HUD elements.
- Saved control profiles for alternative layouts.
- Custom button pictures: import PNG, JPG or WebP images and assign them to touch controls.

The layout editor can also reposition supported HUD elements. Layouts are saved in the app configuration and can be backed up with the app's data.

### Map Button

The optional **Map Button** appears during a hunt and toggles the in-game minimap between visible and hidden. It can be enabled or disabled in the touch-button list, then moved and resized with **Customize controls and HUD**. It is a separate control from the minimap itself and does not change map or quest data.

### 15 Combined Buttons

The app provides **15 configurable combined-button slots**. Each slot can trigger multiple game inputs together while held. Combined buttons can be assigned to supported touch controls or controller inputs. Their button combinations are configurable from the Controls settings.

### Controller support

A connected game controller can be configured through the controller-mapping page. The app supports configurable face-button presentation, editable mappings and combined-button bindings. Hardware input is handled separately from the touchscreen layout, so touch controls can be hidden while a controller is being used.

## Graphics, audio and performance

Graphics and performance options are exposed under **Graphics & Audio**. Available controls include:

- Display resolution, 3D render resolution, render scale, aspect ratio, field of view and HUD sizing.
- MSAA and FXAA options where compatible with the selected rendering path.
- FidelityFX Super Resolution 3.1 upscaling and supported frame-generation paths.
- Upscaler quality, sharpness and supported motion/reactive controls.
- Frame-rate limit, VSync, shader prewarming and runtime performance options.
- **HUD Protect**: runs ReShade before the game draws its HUD. It applies to ReShade only; custom GLSL still processes the final image, including the HUD. FSR and the PS1 colour filter must be off. A fallback frame is not protected; check Detailed Log for `[reshade] pre-HUD applied`.
- Low-end presets and individual controls for effects such as shadows, grass, particles, bloom and depth of field.

- **Graphics & Audio > Advanced** contains the Monster HP multipliers and retained Comforts settings.
- Colour adjustments, HDR-related display handling where supported, PS1-style filtering and smooth-gradient rendering.
- Audio volume, background mute and reverb settings.

The renderer uses Vulkan. It probes device capabilities and logs relevant GPU features. Unsupported optional capabilities are not assumed to exist simply because the device uses a recent Android version.

### HUD Size and Text Outline

- **HUD Size** scales the game's quest HUD from 100% down to 60%, in 5% steps. The setting changes the overall HUD scale rather than individually resizing each HUD element.
- **Text Outline** adds a dark outline around quest dialogue and help-box lettering to improve readability over bright backgrounds. It does not outline every label or every piece of text in the game.

### Texture format compatibility

When the GPU cannot sample a BC texture format directly, the renderer can use a Vulkan compute decoder for BC1–BC5; the CPU decoder remains the fallback. BC6H and BC7 use the CPU path, and ASTC fallback behaviour is unchanged. Decoded textures use more memory than compressed sources, and the compute path is not guaranteed to be faster on every device.

### Audio output timing

On Android, the audio output asks SDL for a 480-frame device buffer by default (10 ms at 48 kHz). The actual device period is queried at runtime; device behaviour can differ from the requested hint. Detailed Log records the requested hint and actual output period when available.

## Custom GLSL and ReShade shaders

The **Shader** page has separate **GLSL** and **ReShade** views, plus a renderer selector. The views manage their own files; changing the active renderer is separate. Selecting a GLSL shader activates GLSL and disables ReShade. Selecting a ReShade effect or preset activates ReShade and disables GLSL. **Use built-in renderer** turns both custom renderers off. Saved selections are retained, and switching renderers does not require a game restart.

### GLSL

GLSL shaders are single-pass Vulkan GLSL 450 fragment shaders. Import one `.glsl` file from **Shader → GLSL → Import GLSL shader**. The source-file limit is 2 MiB. Imported files are listed in the GLSL view; select a file to activate it. The renderer watches the source and reloads changed shaders. A compilation or pipeline failure falls back to the built-in presentation path.

Basic shader interface:

```glsl
#version 450
layout(set = 0, binding = 0) uniform sampler2D t;
layout(set = 0, binding = 1) uniform sampler2D depthTex; // optional scene depth
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;

void main() {
    o = texture(t, uv);
}
```

- `t` is the final game image, including the HUD.
- `depthTex` is optional raw device depth (0–1), not linear eye-space distance. Depth can be unavailable in some scenes; do not assume a particular near/far plane or forward/reversed-Z convention.
- `uv` is the fullscreen texture coordinate, and `o` is the output colour.

**GLSL processes the HUD as part of the final image. HUD Protect does not apply to GLSL**; that option is for ReShade only.

#### Live GLSL parameters

A shader can expose up to 16 settings in the app. Add comments in this format:

```glsl
// @param saturation float 1.18 0.0 2.0 0.01 Saturation
// @param enabled bool 1 0 1 1 Enable effect
// @param quality int 2 1 4 1 Quality
```

The fields are parameter name, type, default, minimum, maximum, step and display label. Supported types are `float`, `int` and `bool`. Use the value in the shader as `PARAM_<name>`, for example `PARAM_saturation`. The app supplies the parameter block at set 0, binding 2; do not declare another resource at that binding. Values can be adjusted without recompiling the shader and are saved per shader in a `.params` sidecar file. **Reset shader parameters** restores the defaults from the comments.

See the [GLSL shader guide](docs/USER_GLSL_SHADERS.md) for the complete interface and the [MHGU World-style DoF example](examples/glsl/mhgu_world_style_v5_3_dof_controls.glsl) for a shader with editable controls.

### ReShade

ReShade has two separate kinds of files:

- A **shader pack** contains effect source files (`.fx`), include files (`.fxh` and related files) and sometimes textures used by the effects.
- A **preset** is an INI file. It selects techniques and stores their parameter values; it normally does not contain the shader source.

Import the shader-pack ZIP first through **Shader → ReShade → Library**. Keep its internal folders intact so relative include and texture paths continue to work. The pack is installed under `shaders/library/<pack-name>/`. Then import the preset INI through **Presets**; presets are stored separately under `shaders/presets/`. The library can be searched by effect filename, package folder or technique name. A selected preset can be exported with **Export selected ReShade preset (.ini)**. Export copies the INI and its current technique selection; it does not bundle the referenced shader files or textures.

The preset's `Techniques=` line controls which effects are enabled. `TechniqueSorting=` controls ordering and can contain optional effects that are not enabled. Start with one technique and add others after confirming that it loads. When multiple packs contain the same FX filename, qualify the effect with its package path after `@`:

```ini
Techniques=ADOF@qUINT-master/Shaders/qUINT_dof.fx
TechniqueSorting=ADOF@qUINT-master/Shaders/qUINT_dof.fx

[qUINT_dof.fx]
bADOF_AutofocusEnable=1
fADOF_AutofocusCenter=0.5,0.5
fADOF_RenderResolutionMult=0.5
fADOF_BokehIntensity=0.2
```

Use the exact FX filename and parameter names from the installed pack. A path after `@` must match the folder structure under `shaders/library/`. The resolver reports ambiguous duplicate matches rather than choosing an arbitrary file.

The Android ReShade renderer is a **partial Vulkan implementation**, not full desktop ReShade compatibility. It supports multiple graphics passes, intermediate render targets, multiple render targets, blend state, sRGB output and stencil handling, with a limited compute path. Effects that require unsupported features may be skipped. `AVAILABLE` means the source and dependencies were accepted; it does not guarantee that Vulkan pipeline creation or frame execution succeeded. Check the loaded/skipped technique information in Detailed Log.

#### HUD Protect

**HUD Protect** is an optional ReShade-only setting. It runs ReShade before the game draws its HUD, so the HUD can be drawn over the processed scene. It supports colour effects and compatible depth-dependent effects when the current frame provides usable scene colour/depth targets.

For a test, select the **ReShade** renderer, enable **HUD Protect**, turn **FSR** and the **PS1 colour filter** off, and keep frame generation and HDR10 disabled. Enable Detailed Log and look for `[reshade] pre-HUD applied`. For ADOF/DOF or MXAO, also confirm that depth was paired and at least one depth-dependent technique actually executed. `AVAILABLE` alone is not proof of execution.

A frame that falls back to the normal presentation path is not guaranteed to protect the HUD. Depth may also be unavailable in menus, cutscenes, loading screens or particular gameplay scenes; the runtime skips depth-dependent techniques rather than inventing depth data.

#### Example presets

- [Build 2 Full Purple](examples/MHGU_Build2_HUD_Protection_Full_Purple.ini) is a colour-only diagnostic. The scene should turn purple while later HUD draws retain their original colour; it is not a gameplay preset.
- [Build 2 qUINT ADOF](examples/MHGU_Build2_ADOF_HUD_Protection.ini) is a one-technique depth/HUD test. It requires the qUINT shader pack with its include files installed in the matching library path.
- [MHGU ReWild SDR v2](examples/MHGU_ReWild_SDR_v2.ini) is a larger eight-technique colour/obscurance preset. It is multi-pass and may be demanding on mobile GPUs.

For the full import walkthrough, supported shader features, depth behaviour and troubleshooting, see the [ReShade user guide](docs/USER_RESHADE_GUIDE.md).

## Mods, cheats and extra content

### Mods

Import supported mod folders or ZIP archives containing `romfs`, `exefs`, `cheats` or native-NX content. On Android, **Add a mod accepts ZIP archives only**; the desktop import flow also supports mod folders. Imported mods can be enabled, disabled and reordered. When multiple mods replace the same file, load order determines which copy takes precedence; the Mods page can report conflicts.

### Cheats

Import Atmosphère-style `.txt` cheat files and enable supported codes from the Cheats page. Cheat files must match MHGU 1.4.0 and build ID `FB08F1D20FD1204F`. Files for another build are not compatible and may be ignored.

### DLC and event content

The app provides an import path for additional content already present in a save or backup that belongs to the player. No DLC, event quests or other game content is supplied by this repository. Some raw content-import paths remain development-gated and are not part of the normal user flow.

### Android import flow

Cheat text files and mod ZIP archives open directly in Android's system file picker. Mod folders are not offered by the Android Add a mod action. Shader files, button images and save files use their respective import activities; the game folder and save folder use dedicated folder-selection pages.

Only install mods, cheats and plugins from sources you trust. Cheats and executable patches can alter game state or affect multiplayer sessions. Use them only with the agreement of everyone in the session.

## Forge 2.0.0 plugin support

The runtime includes a **baseline Forge 2.0.0 integration**. It covers plugin loading/execution and selected graphics/runtime APIs, including NVN lifecycle callbacks, swap-chain texture access/registration, Vulkan ImGui texture access and additional ImDrawList wrappers.

Implemented Forge filesystem functions include:

- `forge_fs_fileExists`
- `forge_fs_openFile`
- `forge_fs_getFileSize`
- `forge_fs_readFile`
- `forge_fs_closeFile`

The filesystem calls use the game's own SDK and mounted filesystems. The runtime tracks files opened through the Forge API to help identify plugin file operations during a crash. Detailed Log can profile these calls per plugin without printing paths or file contents.

A compatibility alias for `forge_mem_getMainRoDataAddr` is also registered for plugins that import that spelling, including plugin builds such as the Weapon Tree mod. This only resolves that API name; it is not a blanket compatibility guarantee for every version of that plugin or every Forge API it may call.

This is not a guarantee that every Forge plugin or every Forge API is compatible. Plugins may depend on APIs that are not yet implemented. Native plugins can affect stability and execute code with the app's permissions; use only trusted plugins.

### Forge guest memory regions

The current guest layout has a primary plugin allocation range and a separate extended range for plugins that do not fit in the primary range. The trampoline, stub and HLE regions remain separate:

| Region | Guest address range (end exclusive) | Capacity | Purpose |
| --- | --- | ---: | --- |
| Primary plugin region | `0x03200000–0x03E00000` | 12 MiB | Plugin NRO images and BSS; tried first for each plugin |
| Hook trampolines | `0x03E00000–0x03F00000` | 1 MiB | Original-function trampoline code |
| Forge stubs | `0x03F00000–0x04000000` | 1 MiB | Forge-generated ARM stubs executed by the interpreter |
| HLE heap | `0x04000000–0x08000000` | 64 MiB | Guest-visible allocations made by host-implemented HLE functions |
| Extended plugin region | `0xF0100000–0xF8100000` | 128 MiB | Fallback allocation range for plugin images and BSS that do not fit in the primary region |

The extended plugin range is separate from the 78 MiB span below the game's own heap; it is placed above the guest stack range. A plugin is first loaded into the 12 MiB primary region. Only when it does not fit does the loader try the 128 MiB extended region. Each plugin allocation includes its image and BSS, with a 64 KiB alignment allowance between modules. These capacities are address-space limits, not memory committed in full at startup.

The HLE heap ends at `0x08000000`. The game's own heap begins separately at `HEAP_BASE = 0x08000000`; it is not part of the HLE heap.

## Multiplayer and lag compensation

Multiplayer options include local-network play, internet hubs, supported crossplay modes, hub discovery, chat and friends features. Networking depends on compatible game versions and the selected backend. The optional MoveSync animation path and its two-device validation procedure are documented in the [MoveSync guide](docs/MULTIPLAYER_MOVESET_SYNC.md); animation synchronization is not considered verified until both clients display the modded motion correctly.

The default internet hub is a community-operated service, not a service operated by this repository's maintainers. A hub server can see the connecting player's IP address. Review the online notice and connect only to servers you trust.

### Lag compensation

Lag compensation can be enabled or disabled under **Settings → Multiplayer → Hub → Lag compensation**.

The implementation is for the app's **native Local Play network**, including LAN sessions and the app's internet hubs. It shares locally confirmed melee, bow and bowgun hits with the game that owns the large monster, then applies eligible reports after validation against the owning player's hunt state. Detailed Log records reports queued, applied and discarded, queue pressure, malformed reports, trust checks and authority/readiness filtering.

Lag compensation is **not used for crossplay**; crossplay retains the original game's hit handling. The feature does not synchronize every damage source. Kinsects, phials, gunlance shells, thrown items, cannons and Palico attacks remain on the original path. For consistent behaviour, all participants in a native Local Play group should use builds with the same lag-compensation protocol.

**Small-monster synchronization is off by default.** Its implementation remains under investigation because small monsters may fail to attack players in some circumstances.

## Saves, verification and the on-device builder

- **Game folder:** select the directory containing your own game files.
- **Verify game files:** compare the selected installation against the files expected by this runtime. Verification reports problems; it does not supply replacement game content.
- **Save import/export:** import a save from a document picker and export a copy to a folder you choose. Before replacing an existing save, the app keeps a backup of the current save files.
- **Save folder:** select a folder that can be accessed by your preferred backup or synchronization workflow.
- **On-device game-code builder:** build the required game-code output on the Android device using the app's builder workflow. The builder can run as a foreground service and displays progress while it works.
- **App version and updates:** inspect the installed app version and check the repository's latest stable release from the System page.

Keep separate backups of important saves before importing or replacing them.

## Detailed Log and diagnostics

The shared \`log.txt\` contains the normal app/runtime log and, when enabled, additional Detailed Log diagnostics. **Detailed Log is off by default; the normal log is always active.** Disabling Detailed Log does not hide startup information, effective settings, important load/network/device state, warnings, errors or fatal messages.

### Normal log

The normal log covers:

- App/runtime version, session timestamps, Android/device information and startup milestones.
- Vulkan/device initialization, selected renderer/device and important capability or initialization failures.
- Effective configuration, non-default settings and configuration changes.
- Game-file verification, loader/module status, mod/plugin load results and important file errors.
- Important renderer, shader, texture, audio and Android input failures.
- Controller connection/selection and important control-state changes.
- Multiplayer room/hub/crossplay state changes, join/leave/refusal and network failures.
- Import/save/system-operation results, warnings and crash/fatal information.

### Detailed Log

Detailed Log adds sampled or event-driven diagnostics for:

- RAM, memory maps, thermal/performance-hint and Android performance monitoring.
- Renderer summaries, frame-time distributions, Vulkan draw/dispatch and supported GPU profiling.
- Texture upload/hash/write-watch, BC compute vs CPU fallback, decode timings and decoded-texture cache statistics.
- NVN texture/sampler slot summaries and per-slot allocation/registration/finalization/free lifecycle traces.
- FSR/upscaler and ReShade internals, including depth, pass/technique, motion-vector and resource diagnostics.
- Audio device periods, queue/mix/renderer traces, detailed controller/touch/HID activity and input-loop profiling.
- Multiplayer LDN packet/room telemetry and crossplay RPC/chat diagnostics.
- Asset/file profiling, JIT/dispatch/Forge profiling, hitch/attack-window and lag-compensation diagnostics when their corresponding subsystem is active.

The subsystem producing data depends on the current device, renderer, game scene and enabled features. Most periodic summaries use roughly 10-second windows; the Vulkan interval summary is about 2 seconds, the Android input-loop summary about 60 seconds, and HID state changes are aggregated over about 1 second. Event-based records appear when a relevant action or failure occurs.

**Important for texture-slot diagnosis:** enable Detailed Log before loading the game resources, preferably before entering the hunt. Lifecycle history cannot reconstruct registrations or resource events that happened before capture began. When investigating \`type mismatch: want=3 have=1\`, correlate the same guest pool and exact slot index across \`[texslot-life]\` records; a prior-live flag or descriptor overwrite alone is not proof of a collision.

Detailed Log is observational and is not a performance benchmark. It does not force a GPU format or enable FSR/ReShade. Review the log before sharing it publicly because device details, file paths, room/player names, network addresses and outgoing crossplay chat text may appear in applicable records.

For the full category-by-category explanation and collection instructions, read the [Normal vs Detailed Log guide](docs/LOGGING_GUIDE.md) and the [Log prefix reference](docs/LOG_PREFIX_REFERENCE.md). When reporting an issue, use **Share log** from the System page and include the reproduction steps and approximate session time.

## Build and download

### Download

Use the repository's [Releases](../../releases) page for published Android APKs. Do not assume an APK from another fork or an older commit contains the same features as this branch.

### Android debug build

The repository includes a GitHub Actions workflow named **Build Android debug APK**. It builds the `arm64-v8a` Android package on a Windows GitHub Actions runner, verifies the required native libraries and Phone Builder bundle, then uploads a debug APK artifact. The workflow is **manual-only**: open the Actions tab, choose **Build Android debug APK**, select the development branch to build, then choose **Run workflow**. Pushes to branches do not start a build automatically:

```text
mhgu-android-arm64-debug
```

The artifact is temporary and has a 7-day retention period. This debug workflow requires the repository's Android signing secrets:

- `ANDROID_KEYSTORE_BASE64`
- `ANDROID_KEYSTORE_PASSWORD`
- `ANDROID_KEY_ALIAS`
- `ANDROID_KEY_PASSWORD`

The release workflow is separate and is not triggered by this debug build; a signed public release is created only when its release workflow is explicitly run and the release tag matches `VERSION`.

### Source version

The repository-root `VERSION` file supplies the app's visible version and Android `versionName`. `VERSION_CODE` supplies the Android package version code and must increase for a published update. Current source values: **1.0.1.5** and version code **20**.

## Known limitations

- The runtime targets MHGU 1.4.0; game data and cheat compatibility are version-specific.
- Vulkan support and optional graphics features depend on the device and driver.
- Forge 2.0.0 support is a selected API baseline, not full compatibility with every plugin.
- Lag compensation applies only to eligible large-monster hit reports in native Local Play. It does not cover all weapon damage sources or crossplay.
- Custom GLSL is single-pass Vulkan GLSL 450, with a 2 MiB source limit and a maximum of 16 annotated parameters.
- DLC/raw extra-content import paths may be restricted or experimental.
- A successful CI build does not replace testing on the intended Android device, GPU driver and legally obtained game files.

## Credits & licenses

- **[Rokk (Morerokk) — MHGU Recomp](https://github.com/morerokk/MHGURecomp):** original recompiler, runtime and tooling foundation on which this project ultimately builds. The upstream project's own code is released under the MIT License. Its copyright and permission notice are retained in [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES).
- **[KHORNE — gu-native](https://github.com/khorne-hub/gu-native):** the immediate upstream Android-oriented project from which this repository was forked. Its project license and distribution conditions are preserved in [LICENSE](LICENSE).
- **Third-party components:** see [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES) for the libraries, upstream projects and their respective license notices.

**Important licensing distinction:** the MIT license for MHGU Recomp applies to the upstream portions identified by that license; it does not automatically relicense the rest of this Android fork. The repository's own [LICENSE](LICENSE) applies to the app/source portions it covers and requires the author's prior written permission for publishing builds of this project or redistributing its app/source code. Read that file before sharing APKs, source archives or modified builds. The upstream MIT license also does not cover Monster Hunter game code or data.
 
## Legal

You must supply your own copy of Monster Hunter Generations Ultimate and all game files required by the runtime. This repository does not distribute game code, ROMs, encryption keys or copyrighted game assets. Monster Hunter, Capcom and Nintendo are trademarks of their respective owners. This project is not affiliated with or endorsed by Capcom or Nintendo.
