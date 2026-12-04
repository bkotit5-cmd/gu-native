# MHGU Recompiled — Android

A native Android application for **Monster Hunter Generations Ultimate (MHGU)**. The game runs through a recompiled native runtime with Vulkan rendering and configurable touch/controller input. It is not a console emulator.

This repository is a fork of [KHORNE's gu-native](https://github.com/khorne-hub/gu-native), which is itself based on the MHGU Recomp project. This fork adds Android application integration, touch controls, graphics options, custom shaders, mod and cheat management, multiplayer integrations and diagnostic tools.

> **Required game version:** MHGU **1.4.0**. Cheat files must match build ID `FB08F1D20FD1204F`.
>
> **Bring your own game files.** No ROM, game executable, game assets, encryption keys or copyrighted game content is included.

## Contents

- [Device requirements](#device-requirements)
- [First launch and game files](#first-launch-and-game-files)
- [Current application menu](#current-application-menu)
- [Touch controls and controllers](#touch-controls-and-controllers)
- [Graphics, audio and performance](#graphics-audio-and-performance)
- [Custom GLSL and ReShade shaders](#custom-glsl-and-reshade-shaders)
  - [ReShade workflow](#reshade)
  - [ReShade user guide](docs/USER_RESHADE_GUIDE.md)
  - [Build 1 Full Purple HUD-protection test preset](examples/MHGU_Build1_HUD_Protection_Full_Purple.ini)
  - [MHGU ReWild SDR v2 preset](#mhgu-rewild-sdr-v2-preset)
  - [MXAO development: depth, FRAMECOUNT and FOV](#mxao-development-depth-framecount-and-fov)
- [Mods, cheats and extra content](#mods-cheats-and-extra-content)
- [Forge 2.0.0 plugin support](#forge-200-plugin-support)
- [Multiplayer and lag compensation](#multiplayer-and-lag-compensation)
- [Saves, verification and the on-device builder](#saves-verification-and-the-on-device-builder)
- [Detailed Log and diagnostics](#detailed-log-and-diagnostics)
- [Build and download](#build-and-download)
- [Known limitations](#known-limitations)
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
| **Shader** | Installed GLSL shaders, live parameters, shader import and removal |
| **Multiplayer** | Local network, internet hubs, crossplay settings, chat, friends and lag compensation |
| **Mods & Cheats** | Mod load order, conflicts, cheats, additional content and Forge plugin information |
| **System** | App information, game folder, verification, save tools, log sharing and the on-device builder |
| **Credits & Licenses** | Project credits and third-party license notices |

Some runtime configuration fields are internal or are not separate top-level menu entries. This table describes the current in-game navigation.

## Touch controls and controllers

### Touchscreen controls

The touch interface provides configurable controls for hunting and menu navigation:

- Movement stick, camera drag, attacks, evade, guard, sheathe and menu controls.
- Weapon-aware ranged controls for aiming, firing, ammunition and special attacks.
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
- **ReShade does not affect the HUD**: keeps Build 1 colour-only pre-HUD processing intact; Build 2 runs depth-dependent effects before the HUD only when colour/depth provenance is proven. If depth validation fails, depth effects are skipped rather than moved to the HUD-bearing present path. FSR and the PS1 colour filter must be off.
- Low-end presets and individual controls for effects such as shadows, grass, particles, bloom and depth of field.
- Colour adjustments, HDR-related display handling where supported, PS1-style filtering and smooth-gradient rendering.
- Audio volume, background mute and reverb settings.

The renderer uses Vulkan. It probes device capabilities and logs relevant GPU features. Unsupported optional capabilities are not assumed to exist simply because the device uses a recent Android version.

### HUD Size and Text Outline

- **HUD Size** scales the game's quest HUD from 100% down to 60%, in 5% steps. The setting changes the overall HUD scale rather than individually resizing each HUD element.
- **Text Outline** adds a dark outline around quest dialogue and help-box lettering to improve readability over bright backgrounds. It does not outline every label or every piece of text in the game.

### Texture format compatibility

Some game textures use BCn or ASTC compression. When the GPU cannot sample the required format, the renderer now attempts a Vulkan compute decoder for **BC1–BC5** and uploads the decoded result. If compute setup, device limits or buffer allocation prevent that path, the existing CPU decoder remains the fallback. **BC6H and BC7 remain CPU-decoded**; ASTC fallback is also unchanged. The expanded image still uses more memory than the compressed source, and compute decoding must be measured on the target GPU rather than assumed to improve every workload.

The runtime also includes texture upload workers, Vulkan resource tracking and NVN texture-slot protection. These systems are intended to improve robustness and make texture-related stalls or resource problems easier to diagnose. Their effect must be measured on the target device.

### Audio output timing

On Android, the audio output asks SDL for a 480-frame device buffer by default (10 ms at 48 kHz). The actual device period is queried at runtime; device behaviour can differ from the requested hint. Detailed Log records the requested hint and actual output period when available.

## Custom GLSL and ReShade shaders

The **Shader** page contains two separate renderer tabs: **GLSL** and **ReShade**. A separate renderer selector at the top switches between the built-in presentation renderer, custom GLSL and ReShade. Selecting ReShade disables GLSL as the active renderer but retains the last GLSL file selection for later use; switching back to the built-in renderer also preserves both saved shader choices.

### GLSL

The GLSL tab manages custom **single-pass Vulkan GLSL fragment shaders**. It lists installed `.glsl` files, marks the active shader, allows shader selection and removal, switches back to the built-in renderer, and exposes annotated live parameters. **Import GLSL shader (.glsl)** opens the Android document picker and copies the selected shader into the app's `shaders/` directory. The Android source-file limit is 2 MiB. Shader changes are detected and hot-reloaded by the render thread without restarting the game.

The renderer expects Vulkan GLSL 450. A custom shader receives the final game image, including the 2D HUD, through `t`. The optional scene-depth sampler is `depthTex` at set 0, binding 1. When compatible HUD-mask capture is available, `hudMask` is bound at set 0, binding 3; its red channel marks HUD pixels. The renderer uses the mask to preserve the original HUD after the custom shader. If required capture data is unavailable for a frame, the renderer uses the original presentation path rather than risking a corrupted HUD.

Minimal shader example:

```glsl
#version 450
layout(set = 0, binding = 0) uniform sampler2D t;
layout(set = 0, binding = 1) uniform sampler2D depthTex; // optional scene depth
layout(set = 0, binding = 3) uniform sampler2D hudMask;  // optional HUD mask
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;

void main() {
    o = texture(t, uv);
}
```

- `t`: resolved game image, including the HUD (binding 0).
- `depthTex`: optional raw device depth, in the 0..1 range (binding 1). It is not linearized eye-space distance.
- `hudMask`: optional HUD mask (binding 3), red channel 1 for HUD and 0 for scene.
- `uv`: fullscreen texture coordinates.
- `o`: output pixel colour.
- Fragment entry point: `main`; source-file limit: 2 MiB.

Do not assume a particular camera near/far plane, forward/reversed-Z convention or depth availability in every scene. Camera near/far uniforms and a separate depth prepass are not provided. Depth-based effects must linearize device depth appropriately and should use `hudMask` to avoid sampling or blurring HUD pixels.

### Live GLSL parameters

Add comments to a GLSL file to expose up to 16 controls:

```glsl
#version 450
// @param saturation float 1.18 0.0 2.0 0.01 Saturation
// @param enabled bool 1 0 1 1 Enable effect
// @param quality int 2 1 4 1 Quality
```

Format:

```text
// @param <name> <type> <default> <minimum> <maximum> <step> <display label>
```

Supported types are `float`, `int` and `bool`. The app injects a parameter uniform block at **set 0, binding 2** and exposes each value in shader code as `PARAM_<name>`. Do not declare another resource at binding 2. Values are clamped to the declared range and applied through a uniform buffer without recompiling the shader. Per-shader values are stored in a sidecar file named `<shader>.params`. **Reset shader parameters** restores the defaults defined in the GLSL comments.

A compile or pipeline failure is logged and falls back to the built-in presentation shader. Custom GLSL replaces the built-in presentation filters in SDR. HDR output uses the native presentation path.

### ReShade

The **Settings → Shader → ReShade** tab manages ReShade presets and shader effects. ReShade is a separate renderer from custom GLSL: selecting a ReShade effect or preset activates ReShade and disables GLSL, but the last GLSL shader remains saved. Selecting **Use built-in renderer** disables both custom renderers without deleting their saved selections.

This Android implementation uses the app's native ReShade FX compiler and Vulkan renderer. It does not inject the Windows ReShade DLL or load desktop add-on DLLs.

#### Importing shader files and presets

ReShade uses three kinds of files:

| File | What it does |
| --- | --- |
| **Shader-pack ZIP** | Installs the actual effect source files (`.fx`), include files (`.fxh`, etc.) and supported textures. |
| **Preset INI** | Selects effects and stores their parameter values. It normally does not contain the shader source code. |
| **Individual FX file** | Installs or selects one ReShade effect directly. |

A preset cannot run an effect if the required `.fx` source, include file or texture has not been installed.

1. Open **Settings → Shader → ReShade → Library** and import the shader-pack ZIP.
2. Keep the ZIP's original folder structure. Do not flatten its folders or rename files.
3. Open **Presets** and import the matching `.ini` file.
4. Review the effect status and resolve `MISSING` or `UNSUPPORTED` effects.
5. Select the preset, then make sure **ReShade** is the active renderer.

Shader packs are installed under `shaders/library/<pack-name>/`; preset INI files are stored under `shaders/presets/`. Nested ZIP files are expanded into matching subfolders so relative include and texture paths remain intact. The importer validates paths and files, rejects traversal/duplicate paths and enforces archive safety limits. It does not install executables, shared libraries, Windows ReShade DLL add-ons or unrelated binary files.

A ZIP containing exactly one root-level ReShade preset INI can have that preset imported and selected automatically. If there is no single unambiguous root-level preset, import the intended INI separately.

#### How a preset selects effects

The most important INI entries are:

| INI entry | Purpose |
| --- | --- |
| `Techniques=` | The effects enabled by the preset. |
| `TechniqueSorting=` | The order used for the effects. It can also list effects that are not enabled. |
| `EffectSearchPaths=` | Locations used to find effect source files. |
| `TextureSearchPaths=` | Locations used to find external texture assets. |
| `[EffectName.fx]` | Parameters and settings for that effect. |

For example, this INI enables one MXAO effect and points to its source file:

~~~ini
Techniques=MXAO@qUINT-master/Shaders/qUINT_mxao.fx
TechniqueSorting=MXAO@qUINT-master/Shaders/qUINT_mxao.fx

[TECHNIQUES]
MXAO@qUINT-master/Shaders/qUINT_mxao.fx=true
~~~

The example assumes the imported library contains `qUINT-master/Shaders/qUINT_mxao.fx`. The text after `@` is a package-relative source path. Use the path that actually exists in the ZIP you imported.

`Techniques=` decides which effects are enabled. An effect listed only in `TechniqueSorting=` is not automatically activated. If different shader packs contain files with the same name, use a package-relative path after `@` to avoid selecting the wrong copy. The resolver rejects absolute paths and `..` traversal.

The **Presets** view shows the imported INI files and their techniques. You can enable or disable techniques there. The **Library** view indexes FX files, include files and supported textures. It also records duplicate filenames and dependency findings.

#### Effect status and compatibility

| Status | Meaning |
| --- | --- |
| `AVAILABLE` | The source and required dependencies were found, and the FX parser accepted the source. Vulkan pipeline creation or execution can still fail later. |
| `MISSING` | The source file, include, required texture or unambiguous source path could not be found. |
| `UNSUPPORTED` | The current Android FX parser/compiler cannot accept the source. |

`AVAILABLE` is an initial source check, not proof that the effect ran. Check the runtime log for loaded/skipped techniques and executed passes, then inspect the image.

The Android ReShade renderer is a **partial native Vulkan implementation**, not full desktop ReShade compatibility. It supports multi-pass graphics effects, intermediate render targets, multiple render targets, per-target blend state, sRGB output and stencil handling. A limited compute path supports selected typed 1D/2D storage images, sampled images, uniform buffers, bounded dispatch and selected atomics.

Some desktop features are not implemented, including storage buffers, 3D images, formatless storage images, unsupported atomics and same-pass sampled/storage aliases. HDR10 and frame-generation presentation bypass this ReShade executor. An imported shader pack may therefore contain effects that cannot run on this Android renderer.

The runtime attempts to isolate failed techniques so working effects can remain active. If one effect fails during execution, its partial output is discarded and later effects may continue. If no enabled effect can run, the game uses its original presentation image. Start with one or two effects when testing a new preset, then add the rest after confirming the first effects work.

Preset parameter values can be read from the INI, but arbitrary ReShade uniforms and preset variables are not exposed as a complete live editor. Edit the INI values before importing/selecting the preset when a parameter is not available in the UI.

#### Scene depth and depth-based effects

Effects such as MXAO, screen-space ambient occlusion and depth of field need scene depth. The renderer requests depth only when an enabled effect actually uses a depth sampler.

Depth is not guaranteed in every scene. Menus, loading screens, cutscenes and gameplay may expose different attachments. The depth image must also belong to the correct scene-colour target and have a supported format, extent, mip/layer and sample count. If usable depth is unavailable, depth-dependent effects may be skipped while colour-only effects continue. The renderer does not fabricate depth or silently use an unrelated image.

A depth image being captured does not automatically mean it is correct for every effect. Incorrect pairing, depth orientation, UV mapping or camera projection assumptions can still produce black halos, flicker or incorrect MXAO shading.

For an initial MXAO test, enable MXAO alone and, where supported by the selected iMMERSE source, use Full Rate:

~~~ini
[MartysMods_MXAO.fx]
SHADING_RATE=0
~~~

Full Rate avoids the alternating Half Rate sampling pattern and helps isolate depth/reconstruction problems. It can cost more GPU time, so treat it as a diagnostic setting rather than a universal performance recommendation.

#### ReShade HUD protection: Build 1 and Build 2

The optional **Graphics & Audio → ReShade does not affect the HUD** setting (**Graphics.ReShadeHUDProtect**) is **off by default**. Select **ReShade** as the active renderer, enable this option, and keep FSR and the PS1 colour filter disabled for testing.

The protection runs ReShade before the first draw identified as HUD. It uses a render-state heuristic; it is not a separate UI layer or a pixel-accurate HUD mask. A missed or incorrectly identified HUD boundary is possible.

- **Build 1 — colour-only effects:** processes the scene before the detected HUD draw when the enabled effects do not sample scene depth.
- **Build 2 — depth-dependent effects:** can also process effects such as MXAO before the HUD when the scene-colour and depth images pass strict pairing and forward-Z checks.

Build 2 checks the scene-colour image identity, image view and extent, the depth image's sampleable format and subresource, and evidence of forward-Z from a full-view depth clear recorded for the same depth `VkImage` in the current guest frame (near 1.0, LESS/LESS_EQUAL comparison and 0..1 viewport depth range). Supported MSAA depth-resolve conditions must also be met. A same-sized but unrelated texture or a previous frame's clear trace is not accepted as a valid pair.

If a check fails, depth-dependent techniques are skipped for that frame; they are not moved to the ordinary presentation path while HUD Protect is active. Colour-only techniques may still run on H before the HUD. If no colour-only output is produced, ReShade is skipped for that frame. The same depth fail-safe applies when the first-HUD stage is not reached. This preserves HUD at the cost of temporarily missing ADOF/MXAO. `pre-HUD applied` confirms execution and copy-back; it does not prove that every HUD element was excluded or that the effect looks correct.

**Build 1 test — Full Purple**

1. Import the [Full Purple test preset](examples/MHGU_Build1_HUD_Protection_Full_Purple.ini) and the shader ZIP containing `gshade-shaders/Shaders/ColorMatrix.fx`.
2. Select the **ReShade** renderer.
3. Enable **ReShade does not affect the HUD**.
4. Keep FSR and the PS1 colour filter off.
5. Enter gameplay.

The 3D scene should receive a strong purple tint while later HUD draws retain their original colours. This is a diagnostic colour-only preset, not a final gameplay colour grade.

**Build 2 test — ADOF first**

1. Enable ADOF only. Turn MXAO, WatchDogs Tonemapping and Clarity off; keep the existing ADOF parameter values unchanged.
2. Select **ReShade**, enable **ReShade does not affect the HUD**, keep FSR/PS1 filtering off, and enable **Detailed Log**.
3. Test in a gameplay area with stable 3D geometry. Allow one frame for H to be learned after changing renderer or preset.
4. Look for `inference=forward_z_candidate`, `depth capture status=...` with `source=pre-hud-tracked-scene-pair`, `pre-HUD depth ready` and `[reshade] pre-HUD applied`.
5. Confirm that ADOF affects the 3D scene while the map, gauges, icons, text and prompts remain sharp. If pairing is rejected, ADOF must be skipped for that frame rather than run on the HUD-bearing presentation image.
6. After ADOF is verified, test MXAO alone. Only then test the combined preset.

A `pre_hud_*` rejection means the depth technique was not run for that frame. Do not interpret missing DOF/MXAO as a preset-loading failure when the log explicitly reports a depth-pairing rejection.

#### Detailed Log and troubleshooting

Enable **Detailed Log** before importing the shader pack or selecting the preset. Useful ReShade records include:

| Log record | What to check |
| --- | --- |
| `library inventory` / `library snapshot manifest` | Installed FX/include/texture counts, duplicate filenames and missing dependencies. |
| `preset source selection` | The FX source selected for a technique, or whether the path was missing/ambiguous. |
| `Vulkan preset ready` / `runtime ready` | Enabled/loaded/skipped techniques, pass count, target memory and depth requirement. |
| `depth capture status` | Whether scene depth was captured and the rejection reason. |
| `depth convention sample` | Evidence used to identify forward-Z. |
| `pre-HUD depth ready` | Build 2 accepted a paired depth image for pre-HUD processing. |
| `[reshade] pre-HUD applied` | ReShade ran before the detected HUD draw and copied its output back to H. |
| `technique execution rollback` | An effect failed during execution and its partial output was discarded. |
| `memory budget reached` | Render-target memory safety budget prevented further allocations. |

Common checks:

- **No visual change:** confirm ReShade is the active renderer, the intended preset is selected and at least one effect loaded and executed.
- **`MISSING`:** import the shader ZIP and check the effect path after `@`, include paths and texture paths.
- **`UNSUPPORTED` or compile failure:** disable that effect and test a simpler one; the source may use unsupported FX features.
- **MXAO/DOF skipped:** inspect `depth capture status` and try a gameplay scene instead of a menu.
- **HUD still affected:** check whether `pre-HUD depth ready` and `pre-HUD applied` appeared, or whether the frame fell back to normal presentation.
- **Stutter on first activation:** the initial scan, FX compilation, Vulkan pipeline creation and texture upload can cause a temporary hitch. Compare performance after loading has finished.

For a useful issue report, reproduce the problem in one scene with one preset selected, then use **System → Share log**. Include the preset name, shader-pack name, scene type and a brief description of what looked wrong.

The [ReShade user guide](docs/USER_RESHADE_GUIDE.md) contains the extended import, runtime and diagnostic reference. The [GLSL shader guide](docs/USER_GLSL_SHADERS.md) covers the separate single-pass GLSL workflow.

### MHGU ReWild SDR v2 preset

[**MHGU ReWild SDR v2 preset**](examples/MHGU_ReWild_SDR_v2.ini) adapts the eight techniques enabled by the user-provided `MH_Wilds ReWild SDR v2.ini`: AmbientLight, CAS, qUINT Lightroom, ContrastStretch, FakeHDR, PD80 Bloom, FGFX Large Scale Perceptual Obscurance/Irradiance and PD80 Color Gradients. The source INI's larger `TechniqueSorting=` list is not copied as active effects; only its eight `Techniques=` entries are enabled.

The preset uses package-qualified paths from the user's installed `fx shader.zip` collection. GShade effects use the `gshade-shaders/Shaders/` subfolder, while Lightroom resolves specifically to `qUINT-master/Shaders/qUINT_lightroom.fx`; this avoids duplicate-basename ambiguity. Preserve the ZIP's folder structure when importing it.

The source parameters are retained. The Android-specific substitutions are static values for source annotations the runtime does not animate yet: AmbientLight's `AL_t` ping-pong value is fixed at zero, and `frametime` values are fixed at **16.666667 ms** for a 60 FPS target. These values do not automatically follow a different FPS cap. The original Bloom quality macro (`BLOOM_QUALITY_0_TO_2=1`) and LSPO auto-gain disable macro are preserved.

This is a visual-style port, not a lightweight preset. AmbientLight, FGFX LSPO and PD80 Bloom use multi-pass processing. It avoids the extreme MXAO IDGAF sample preset but has not been benchmarked against it on-device. The preset intentionally does not enable MXAO, ADOF, WatchDogs Tonemapping or Clarity.

### MXAO development: depth, FRAMECOUNT and FOV

The `reshade-development` branch includes runtime integration work for the iMMERSE `MartysMods_MXAO.fx` path:

- **FRAMECOUNT:** scalar 32-bit `bool`, `int`, `uint` and `float` uniforms annotated with `source="framecount"` are registered by reflected metadata. The counter is staged once per ReShade presentation before the transient Vulkan uniform upload. This supports the frame-parity branch used by MXAO Half Rate.
- **Projection FOV:** Automatic `_MARTYSMODS_GLOBAL_FOV` is derived from the effective vertical FOV recorded by `camera_fovy()` after the app's projection changes. It is expressed in degrees; it is not calculated as a guessed `60 × Display.FOV` multiplier. A per-effect or root `PreprocessorDefinitions` value can override it.
- **Depth diagnostics:** Detailed Log records paired scene-colour/depth extents, Vulkan format, aspect, samples, mip/layer and capture source. A `captured` status proves that a depth image was bound, not that every sampled depth value or reconstructed world-space normal is correct.

The uploaded MHGU ReShade test log for app build **1.0.1.4 (19)** recorded a 4/4-pass MXAO Full Rate execution (including two compute passes), one registered FRAMECOUNT uniform, a captured 1816×836 depth input and `output_active=1`. With `Display.FOV=1.45`, the automatic MXAO macro was logged as **58.000 degrees**. These records confirm execution in that test scene, not correct depth reconstruction in every scene or HUD separation.

The MXAO MAX/IDGAF test produced a clearly visible effect but with a substantial performance cost. ReWild is an alternative multi-pass colour/obscurance stack; its performance must also be measured.

The current work does not replace the depth-capture pairing heuristic, add a separate depth prepass or split ReShade's colour image into world and HUD layers. Do not treat pass execution, a `captured` status or a plausible ADOF result as proof that MXAO depth linearization and normal reconstruction are universally correct.

## Mods, cheats and extra content

### Mods

Import supported mod folders or ZIP archives containing `romfs`, `exefs`, `cheats` or native-NX content. Imported mods can be enabled, disabled and reordered. When multiple mods replace the same file, load order determines which copy takes precedence; the Mods page can report conflicts.

### Cheats

Import Atmosphère-style `.txt` cheat files and enable supported codes from the Cheats page. Cheat files must match MHGU 1.4.0 and build ID `FB08F1D20FD1204F`. Files for another build are not compatible and may be ignored.

### DLC and event content

The app provides an import path for additional content already present in a save or backup that belongs to the player. No DLC, event quests or other game content is supplied by this repository. Some raw content-import paths remain development-gated and are not part of the normal user flow.

### Android import flow

Cheat files, mod archives/folders, shader files, button images and save files are selected through Android's system document picker or the corresponding native Android import activity. Mod content is staged, validated and passed to the existing installer. The game folder and save folder use their dedicated folder-selection pages.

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

Multiplayer options include local-network play, internet hubs, supported crossplay modes, hub discovery, chat and friends features. Networking depends on compatible game versions and the selected backend.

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

The shared `log.txt` includes the app/runtime version, session-relative timestamps, relevant startup information, settings that differ from defaults and configuration changes made during the session. Frame-interval summaries report p50, p90 and p99 intervals, the longest interval and the count of intervals over 100 ms.

**Detailed Log is off by default, but the standard log is not disabled.** With it off, normal startup, device/Android information, Vulkan initialization, effective configuration, loader/module and mod/plugin load results, write-watch fallback notices, warnings, errors and crash/fatal messages remain available in `log.txt` and Android Logcat. Detailed Log adds event-driven records and sampled subsystem summaries; it does not replace the standard log.

| Subsystem | What the log records |
| --- | --- |
| **Vulkan and textures** | Vulkan interval counters, GPU wait time, draw/dispatch activity, upload/hash work, BC1–BC5 compute decoding, CPU fallback reasons, BC GPU timestamp timings when supported, CPU decode timings, decoded-cache hit/miss/eviction totals and format capability probing |
| **Asset-level profiling** | Top eight main-RomFS files by combined open/read time every 10 seconds, with virtual asset path, base-game or mod source label, read count, bytes, open time, read time and longest read |
| **NVN texture slots** | Texture/sampler allocations and frees, lock contention and wait time, live slots preserved, and texture registration state at slot release |
| **Android write-watch** | Active backend, renderer queries, changed pages and protection faults. If `userfaultfd` is unavailable, the log records the failure reason and `errno`/system error before falling back to `mprotect`; Detailed Log adds a structured diagnostic |
| **JIT** | Effective JIT state, generated blocks/instructions/bytes, 32 MiB arena size per guest thread, arena resets and interpreter fallbacks. The larger arena is intended to reduce cache resets; its memory impact still needs device testing |
| **Dispatch** | Dispatch v2 is enabled by default on this development branch. Its two-way guest-function cache, HLE cache and page-indexed lookup are profiled separately, including second-way hits, HLE lookups and function-table lookups. Set `MHGU_PERF_DISPATCH=0` to compare with the legacy path |
| **Forge plugins** | Per-plugin execution wall/CPU timing and per-plugin filesystem call counts, errors, bytes and timing |
| **High-FPS attack windows** | Hunter/monster attack-window alignment counts and adjustment categories |
| **Hitch profiler** | Long frame intervals by thread; intentional pauses while the in-game menu is held reset the profiler baseline, and the input polling thread is excluded from frame-hitch reports |
| **Loader and file-open diagnostics** | Loader summaries distinguish imports successfully bound to host functions; failed filesystem opens report the guest-visible path, open mode and preserved error code |
| **Native Local Play lag compensation** | Reports queued/applied/discarded, damage totals, queue pressure, malformed reports, trust checks and owner/peer readiness decisions |
| **Audio** | Android sample-frame hint, actual device period, output queue target and existing periodic mix/queue statistics |
| **Input and display** | HID state changes are aggregated into approximately one-second summaries instead of one line per button transition; Android input-loop summary, controller dispatch setup, accessibility setup, frame-cap and frame-generation display requests |
| **Imports and files** | Android import picker requests, save-journal commits/recovery/discards, and detailed `OpenFile` failures with the guest-visible virtual path, mode and `errno` (not the host-private app path) |

Most new subsystem summaries use approximately 10-second windows. Vulkan's existing interval report runs approximately every 2 seconds; the Android input-loop summary runs every 60 seconds; HID state-change aggregation uses an approximately one-second window and emits only when transitions occurred. Event-based records are emitted when a relevant state change or failure occurs. Some statistics only appear when the corresponding subsystem is active. Dispatch v2 statistics should be read as a breakdown: second-way cache hits can still be included in the aggregate slow-path counter, so compare the sub-counters and actual frame/CPU measurements rather than interpreting that aggregate as pure table misses.

Detailed Log does not enable every experimental feature or force a GPU format. Its image-format capability probe is probe-only and does not change the game's selected texture format. For BC texture diagnostics, DetailedLog records which mip levels use compute or CPU fallback, the reason a level falls back, compressed and decoded byte totals, CPU preparation/decode timings, and Vulkan compute timestamp averages and maxima where queue timestamps are supported. GPU timestamp results are polled after their submission completes; reading them does not force a queue-wide wait. If the device does not expose compute timestamps, CPU-side timings and path counts remain available.

The asset profiler adds a 10-second summary of the eight main-RomFS files with the highest combined open/read time. Each entry reports the game's virtual asset path, the actual provider label (base, mod folder or merged-mods), read count, bytes, accumulated open/read time and maximum individual read time. It reports file/archive assets as they are read; it does not unpack .arc containers to name textures embedded inside them.

The decoded-texture cache is an LRU of CPU-decoded BCn/ASTC pixel data, not a shared Vulkan-image cache. Its default host-memory budget is 64 MiB, with a 16 MiB per-entry limit. Set MHGU_TEX_DECODE_CACHE_MB=0 to disable it, or 1–256 to set the budget in MiB. It only helps when identical compressed content is decoded again through the CPU fallback; it does not cache BC1–BC5 compute-decoder output or avoid the normal GPU upload. Detailed Log reports cache hits, misses, bytes reused, estimated CPU decode time saved, evictions and resident memory. These diagnostics are intended for diagnosis, not as a benchmark guarantee or an optimization by themselves.

Sensitive information is intentionally limited: Detailed Log summaries do not include raw lag-compensation payloads, credentials or private IP values. Forge filesystem profiling reports operation names and aggregated timings rather than file contents; a failed guest `OpenFile` diagnostic may include the sanitized guest-visible virtual path, mode and error code, but not the host-private app path. Ordinary error messages remain available even when Detailed Log is off.

When reporting a problem, reproduce it with Detailed Log enabled and use **Share log** from the System page. Include the steps that caused the issue and the approximate time in the log.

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

The repository-root `VERSION` file supplies the app's visible version and Android `versionName`. `VERSION_CODE` supplies the Android package version code and must increase for a published update. Current source values: **1.0.1.4** and version code **19**.

## Known limitations

- The runtime targets MHGU 1.4.0; game data and cheat compatibility are version-specific.
- Vulkan support and optional graphics features depend on the device and driver.
- Forge 2.0.0 support is a selected API baseline, not full compatibility with every plugin.
- Forge 2.0.0 support is a selected API baseline, not full compatibility with every plugin.
- Lag compensation applies only to eligible large-monster hit reports in native Local Play. It does not cover all weapon damage sources or crossplay.
- Custom GLSL is single-pass Vulkan GLSL 450, with a 2 MiB source limit and a maximum of 16 annotated parameters.
- DLC/raw extra-content import paths may be restricted or experimental.
- A successful CI build does not replace testing on the intended Android device, GPU driver and legally obtained game files.

## Legal

You must supply your own copy of Monster Hunter Generations Ultimate and all game files required by the runtime. This repository does not distribute game code, ROMs, encryption keys or copyrighted game assets. Monster Hunter, Capcom and Nintendo are trademarks of their respective owners. This project is not affiliated with or endorsed by Capcom or Nintendo.
