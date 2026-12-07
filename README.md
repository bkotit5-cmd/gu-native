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
- [Custom GLSL and ReShade shaders](#custom-glsl-and-reshade-shaders)
  - [ReShade preset creation guide (this README)](#complete-reshade-preset-creation-guide)
  - [Extended ReShade technical guide](docs/USER_RESHADE_GUIDE.md)
  - [Build 2 Full Purple HUD-protection test preset](examples/MHGU_Build2_HUD_Protection_Full_Purple.ini)
  - [Build 2 qUINT ADOF depth/HUD test preset](examples/MHGU_Build2_ADOF_HUD_Protection.ini)
  - [MHGU ReWild SDR v2 preset](#mhgu-rewild-sdr-v2-preset)
  - [MXAO development: depth, FRAMECOUNT and FOV](#mxao-development-depth-framecount-and-fov)
- [Mods, cheats and extra content](#mods-cheats-and-extra-content)
- [Forge 2.0.0 plugin support](#forge-200-plugin-support)
- [Multiplayer and lag compensation](#multiplayer-and-lag-compensation)
- [Saves, verification and the on-device builder](#saves-verification-and-the-on-device-builder)
- [Detailed Log and diagnostics](#detailed-log-and-diagnostics)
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
- **ReShade does not affect the HUD**: opt-in Build 2 pre-HUD processing for colour-only and depth-dependent ReShade effects, including compatible ADOF/DOF techniques. FSR and the PS1 colour filter must be off; successful protection is confirmed by the `[reshade] pre-HUD applied` log record.
- Low-end presets and individual controls for effects such as shadows, grass, particles, bloom and depth of field.

- **Capture HUD trace** in Advanced closes the settings page and records one game frame's HUD draw calls and texture state in `log.txt` for diagnostics.- **Graphics & Audio > Advanced** also contains the retained hunting/gameplay options from removed internal pages: monsters on the map, damage numbers, classic and Wilds-style monster health bars, monster-HP multipliers, gathering, quest rewards and comfort options.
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

### ReShade presets and shader library

The **Shader → ReShade** tab supports importing ReShade `.ini` presets, individual `.fx` effects and shader-pack `.zip` archives. Presets are stored under `shaders/presets/`; effect sources and supporting assets are stored separately under `shaders/library/<pack-name>/`. Selecting ReShade disables the custom GLSL renderer but does not delete the remembered GLSL selection.

A preset is not a shader library. Its enabled `Techniques=` entries refer to effect source files, and those files may depend on `.fxh` includes and external textures. The resolver also reads `TechniqueSorting`, `EffectSearchPaths`, `TextureSearchPaths` and effect parameter sections. `Techniques=` controls which effects are enabled; `TechniqueSorting=` controls ordering and may contain optional techniques that are not enabled.

The **Presets** view lists imported INI files and their techniques. Technique enablement is saved to the selected INI. Parameter values from INI sections can be inspected, but arbitrary ReShade uniforms and preset variables are not exposed as a full live editor. The **Library** view indexes FX files, include files and supported texture assets. Its scan manifest records source paths, package information, declared techniques, duplicate filename/technique groups, dependency findings and feature flags.

ZIP imports preserve relative folders and expand nested ZIPs into a matching subfolder. The importer validates paths, rejects traversal and duplicate paths (case-insensitive), validates extracted files by reading them back, and retains the previous package if a replacement fails final validation. Import limits are 8,192 expanded entries, 32 MiB per retained entry, 512 MiB total expanded input and nested ZIP depth 3. Supported assets include FX/include source files, supported images/textures, INI files and documentation. Executables, shared libraries, desktop add-on DLLs and unrelated binary assets are not installed. A single root-level ReShade preset INI is selected automatically; if there is no single unambiguous root preset, import the intended INI separately.

When a preset references a shader by filename only, multiple collections may provide different files with the same basename. The resolver reports equally suitable duplicate matches as ambiguous rather than silently selecting an arbitrary copy. Prefer a package-relative effect path after `@`, for example `Bloom@MyPack/Effects/Bloom.fx`, when a library contains duplicate filenames. Absolute paths and `..` traversal are rejected.

#### Build 2: ReShade HUD protection for colour and depth effects

The **Graphics & Audio → ReShade does not affect the HUD** option (**Graphics.ReShadeHUDProtect**) enables pre-HUD ReShade processing. It is **off by default**. When the runtime logs `[reshade] pre-HUD applied`, the ReShade output has been copied into the scene image before the game draws the HUD. This protects later HUD draws from the processed scene output. For a depth preset, also confirm that a depth pair was captured and at least one depth technique executed; otherwise the frame may have applied only its colour techniques.

**Required test settings:** select the **ReShade** renderer, enable **ReShade does not affect the HUD**, disable **FSR** and the **PS1 colour filter**, and keep frame generation/HDR10 presentation disabled while validating the native ReShade path. A depth effect also needs a valid scene-depth attachment in the current scene.

Build 2 learns the scene-colour target H from a completed presentation, then detects the first HUD draw on a later frame. It ends the game render pass, pairs H with the captured scene depth when required, executes ReShade, copies the result back into H, and resumes the game render pass. The HUD is drawn afterward, over the processed scene. The depth candidate is read without consuming the ordinary presentation candidate during pre-HUD validation. Once ReShade execution starts, the same frame is not replayed at present, avoiding duplicate FRAMECOUNT and autofocus-history updates.

If H, depth pairing, MSAA resolving, render-target state or first-HUD detection cannot be used safely before execution starts, that frame can fall back to the original present-time route. A fallback frame is **not** proof of HUD protection because the present image may already contain HUD/UI. If execution has already started but an effect or output copy fails, the runtime deliberately does not execute the stack a second time; that frame may miss the ReShade result instead of advancing temporal state twice. The pre-HUD pass also occurs before the game's final brightness/gamma presentation draw, so its final colour treatment can differ from the fallback route.

For the complete sequence, fallback cases and log interpretation, read the [Build 2 HUD-protection section in the ReShade guide](docs/USER_RESHADE_GUIDE.md#build-2-pre-hud-protection-for-colour-and-depth-dependent-effects).

#### ReShade preset quick start

A ReShade preset is an **INI configuration**, not the shader source. Import the shader-pack ZIP first under **Shader → ReShade → Library**, preserving its directory structure; then import the preset INI under **Shader → ReShade → Presets**. Start with one effect and use a package-qualified source path to avoid duplicate filename ambiguity.

Minimal qUINT ADOF activation:

```ini
Techniques=ADOF@qUINT-master/Shaders/qUINT_dof.fx
TechniqueSorting=ADOF@qUINT-master/Shaders/qUINT_dof.fx

[qUINT_dof.fx]
bADOF_AutofocusEnable=1
fADOF_AutofocusCenter=0.5,0.5
fADOF_AutofocusRadius=0.6
fADOF_AutofocusSpeed=0.1
fADOF_RenderResolutionMult=0.5
fADOF_ShapeRadius=12.0
fADOF_BokehIntensity=0.2
```

The path after `@` must match the actual library folder and file path on the device. Parameter names must match the uniforms declared by the FX source. Use the included [Build 2 qUINT ADOF example](examples/MHGU_Build2_ADOF_HUD_Protection.ini) as a starting point rather than assuming every qUINT package version has identical defaults.

#### HUD-protection test presets

- [Build 2 Full Purple](examples/MHGU_Build2_HUD_Protection_Full_Purple.ini) is the colour-only sanity test. It makes the 3D scene strongly purple while later HUD draws should retain their original colour. It is intentionally exaggerated and is not a gameplay preset.
- [Build 2 qUINT ADOF](examples/MHGU_Build2_ADOF_HUD_Protection.ini) is the depth-dependent test. Import the qUINT shader package with its includes and keep the package folder named/path-qualified as shown in the INI, or edit the path to match your Library.
- [MHGU ReWild SDR v2](examples/MHGU_ReWild_SDR_v2.ini) is an eight-technique multi-pass colour/obscurance adaptation, not a lightweight baseline and not an ADOF test.

To verify a protected ADOF frame with **Detailed Log** enabled, look for a successful pre-HUD depth pair, a depth technique summary with at least one technique executed, and `[reshade] pre-HUD applied`. A technique marked `AVAILABLE` only confirms source/dependency resolution, not actual Vulkan execution. Depth availability can differ between gameplay, menus, cutscenes and loading screens; when valid scene depth is absent, depth-dependent techniques are skipped rather than given fabricated depth.

The native Android ReShade renderer is a **partial Vulkan implementation**, not desktop ReShade compatibility. Multiple graphics passes, intermediate render targets, multiple render targets, blend state, sRGB output and stencil handling are supported, alongside a limited compute path. Storage buffers, 3D images, formatless storage images, unsupported atomics, same-pass sampled/storage aliases and other unimplemented features are not supported. HDR10 and frame-generation presentation bypass this ReShade executor. Windows injector hooks and add-on DLLs are not used.

Preset loading is partially fault-isolated. If a group compile fails for a non-memory reason, its techniques can be retried individually. At execution time, a failed technique is rolled back to its input colour so later techniques can continue. If no enabled technique can be compiled, the original game presentation is used.

ReShade render-target memory is guarded by a **256 MiB aggregate safety budget**. If memory pressure prevents any usable technique from loading, the runtime can retry at progressively lower internal target scales (100%, 75%, 67%, 50%, 40%, then 33%). If some techniques have already loaded, they are retained and further allocations stop for that attempt. The budget includes an implementation reserve; it is not a measurement of the GPU's total physical memory.

**Detailed Log** records library inventory and duplicate groups, selected effect paths, missing dependencies, FX compilation, technique skips, depth capture status, target allocations, memory-budget decisions, pass failures and execution results. An `AVAILABLE` status or a successful import does not prove the effect rendered; confirm loaded/skipped counts and frame-execution records on the target device.

See the [ReShade user guide](docs/USER_RESHADE_GUIDE.md) for the full preset-authoring tutorial, parameter examples, depth/HUD workflow, performance guidance and troubleshooting. The [GLSL shader guide](docs/USER_GLSL_SHADERS.md) covers the separate single-pass GLSL workflow.

#### Complete ReShade preset creation guide

This workflow is included here in the root README so it can be followed without opening the separate `docs/` directory.

##### 1. Understand the two different files

A ReShade preset and a shader pack are not the same thing:

- **Shader pack** contains the actual `.fx` effect source, `.fxh`/include dependencies and sometimes LUTs or other textures.
- **Preset `.ini`** selects techniques and stores their parameter values. It normally does not contain the effect code.

Import the shader pack first through **Shader → ReShade → Library**, then import the `.ini` through **Shader → ReShade → Presets**. Keep the ZIP's original folder structure. Flattening a package can break relative include paths and texture references.

For example, if the imported library looks like this:

```text
shaders/library/
└── qUINT-master/
    └── Shaders/
        ├── qUINT_dof.fx
        └── qUINT_common.fxh
```

the effect's package-relative path is `qUINT-master/Shaders/qUINT_dof.fx`. The directory after `@` in the preset must match the folder and file actually installed on the device.

##### 2. Start with one effect and an explicit source path

The smallest useful preset contains `Techniques=` and `TechniqueSorting=`:

```ini
Techniques=ADOF@qUINT-master/Shaders/qUINT_dof.fx
TechniqueSorting=ADOF@qUINT-master/Shaders/qUINT_dof.fx
```

- `Techniques=` is the active list. Only entries in this list are enabled.
- `TechniqueSorting=` defines the intended technique order/list presented to the runtime. It may contain optional entries that are not active.
- The name before `@` must exactly match the technique declared in the FX source.
- The path after `@` identifies the package-relative source file. Use it when multiple packs contain the same filename.

Do not copy a very long `TechniqueSorting=` list from a desktop preset into `Techniques=`. Presets commonly include optional techniques that are not intended to run simultaneously.

##### 3. Add effect parameters

Effect values go into a section named after the FX filename, including `.fx`. The following qUINT ADOF example uses parameter names declared by `qUINT_dof.fx`:

```ini
[qUINT_dof.fx]
bADOF_AutofocusEnable=1
fADOF_AutofocusCenter=0.5,0.5
fADOF_AutofocusRadius=0.6
fADOF_AutofocusSpeed=0.1
fADOF_ManualfocusDepth=0.001
fADOF_NearBlurCurve=6.0
fADOF_FarBlurCurve=1.5
fADOF_RenderResolutionMult=0.5
fADOF_ShapeRadius=12.0
fADOF_SmootheningAmount=4.0
fADOF_BokehIntensity=0.2
iADOF_BokehMode=2
iADOF_ShapeVertices=6
```

Parameter rules:

- Use the exact uniform spelling from the FX source. An unknown parameter name may be ignored.
- Boolean values normally use `0` or `1`.
- Integer values should be written as integers.
- Vector values use comma-separated components, such as `0.5,0.5`.
- Change one or two parameters at a time. This makes it easier to identify which setting caused an unwanted result or a performance increase.

The full example is [MHGU_Build2_ADOF_HUD_Protection.ini](examples/MHGU_Build2_ADOF_HUD_Protection.ini). The parameter names above are declared in the upstream [qUINT_dof.fx source](https://github.com/martymcmodding/qUINT/blob/master/Shaders/qUINT_dof.fx). Different versions of an effect may add, remove or rename parameters; use the source file that is actually installed in your Library as the final reference.

##### 4. Handle duplicate FX filenames

Two shader collections can both contain a file such as `Clarity.fx` or `DOF.fx`, but their contents may differ. A filename-only reference can therefore be ambiguous.

Prefer an explicit package-relative reference:

```ini
Techniques=Clarity@MyPack/Effects/Clarity.fx
TechniqueSorting=Clarity@MyPack/Effects/Clarity.fx
```

Use the path reported by the installed Library. The resolver rejects absolute paths and `..` traversal. When two sources remain equally suitable, the runtime reports the reference as ambiguous instead of choosing an arbitrary file.

##### 5. Use preprocessor definitions only for compile-time options

Some shaders use compile-time macros rather than ordinary uniform parameters. They are written inside the matching FX section:

```ini
[SomeEffect.fx]
PreprocessorDefinitions=QUALITY_LEVEL=2,ENABLE_FEATURE=1
```

Macro names and allowed values must come from the shader's source or documentation. A preprocessor definition is not interchangeable with a uniform value.

##### 6. Import, enable and validate one technique at a time

1. Import the complete shader-pack ZIP into **Library**.
2. Search the Library for the expected `.fx` file and confirm its package folder.
3. Import the preset `.ini` into **Presets**.
4. Check each technique status and enable only the first technique.
5. Select the **ReShade** renderer.
6. Enter gameplay and enable **Detailed Log** to check source resolution, compilation, loaded/skipped counts and actual frame execution.
7. Adjust the INI values, then re-import/update the preset and test again.
8. Add the next technique only after the first one is known to work.

Technique status is not the same as frame execution:

| Status | Meaning |
| --- | --- |
| `AVAILABLE` | The source and required dependencies were found and accepted by the FX front end. Vulkan pipeline creation and actual execution can still fail. |
| `MISSING` | The effect source, include, texture or unambiguous path could not be resolved. |
| `UNSUPPORTED` | The available source could not be accepted by the current FX parser/compiler. |

The app can inspect INI parameter values, but it is not a full live editor for arbitrary ReShade uniforms or preset variables. Technique toggles update the selected preset's enabled technique list.

#### Build 2 HUD protection: complete setup and verification

The **Graphics & Audio → ReShade does not affect the HUD** option is separate from renderer selection and is **off by default**. For a valid test:

1. Select **ReShade** as the active renderer. **Built-in** is only an unshaded comparison.
2. Import the shader pack and preset, then enable the intended techniques.
3. Enable **ReShade does not affect the HUD**.
4. Disable **FSR** and the **PS1 colour filter**.
5. Disable frame generation and HDR10 presentation while validating the native ReShade renderer.
6. Enable **Detailed Log** and test in a gameplay scene.

Build 2 learns the scene-colour image H from a completed presentation frame. On a later frame it identifies the first HUD draw, ends the current game render pass, pairs H with the captured scene depth D when the preset requires depth, executes ReShade, and copies the processed output back into H. The game then resumes rendering and draws the HUD after that copy.

The depth candidate is inspected without consuming the ordinary presentation candidate while pre-HUD pairing/resolving is still being checked. Once ReShade execution starts, the same frame is not run again at swapchain presentation. This avoids advancing FRAMECOUNT and persistent textures such as ADOF autofocus history twice in one frame.

A frame that logs `[reshade] pre-HUD applied` has completed the pre-HUD output copy. **For a depth preset, this line alone does not prove the depth effect executed.** Also check that depth was paired/available and the depth-technique summary reports at least one executed technique.

If H is not yet learned, render-target dimensions/format change, depth cannot be paired or resolved, an MSAA view is unsupported, or the first-HUD heuristic cannot be used safely before execution starts, the frame may fall back to the ordinary present path. That fallback image may already contain HUD/UI and is not a protected frame. If ReShade execution has already started but an effect or output copy then fails, the frame is not replayed at present; that frame may miss the effect rather than advancing temporal state twice.

The pre-HUD operation occurs before the game's final brightness/gamma presentation draw. Its final colour can therefore differ from a frame that used the normal present fallback. First-HUD detection is a render-state heuristic, not semantic UI tagging or pixel-accurate HUD segmentation.

##### Build 2 example presets

| Example | Use |
| --- | --- |
| [Build 2 Full Purple](examples/MHGU_Build2_HUD_Protection_Full_Purple.ini) | Colour-only diagnostic. The scene is strongly purple while later HUD draws should keep their original colours. Use this to confirm the pre-HUD placement visually. It is not a gameplay colour grade. |
| [Build 2 qUINT ADOF](examples/MHGU_Build2_ADOF_HUD_Protection.ini) | Depth-dependent test using one ADOF technique. Requires the qUINT shader source and its includes in Library under the path used by the INI, or adjust the path to match your installation. |
| [MHGU ReWild SDR v2](examples/MHGU_ReWild_SDR_v2.ini) | Larger eight-technique multi-pass colour/obscurance stack. It is not a lightweight baseline and does not serve as the dedicated ADOF test. |

##### Depth-dependent effects and capture availability

Colour-only techniques—such as many colour correction, contrast, LUT, bloom and sharpening effects—do not need scene depth. Depth-dependent effects such as ADOF/DOF, MXAO/SSAO and depth haze bind a depth sampler and use scene depth to calculate blur, occlusion or distance.

The runtime only marks the preset as needing depth when a compiled pass actually binds a depth sampler. A name such as “DOF” or “AO” is not by itself proof of depth use. Check the runtime log.

Depth availability may differ between gameplay, menus, loading screens and cutscenes. If usable depth is absent, the runtime skips the depth-dependent technique and can continue with colour-only techniques. It does not create fake depth. A captured depth image also does not, by itself, prove that every sampled value, depth linearization or effect reconstruction is visually correct.

##### Detailed Log: what to look for

| Log record | What it tells you |
| --- | --- |
| `library inventory` / `library snapshot manifest` | Installed FX/include/texture counts, duplicate groups and missing dependencies. |
| `preset source selection` | The exact FX source selected for a technique, including ambiguous or invalid references. |
| `preset technique skipped during resolution` | A missing source, include, texture or other dependency. |
| `effect group rollback` / `technique skipped` | FX compilation failure or a technique isolated after a group compile failed. |
| `Vulkan preset ready` / `runtime ready` | Loaded/skipped techniques, pass count, target bytes, internal scale and depth requirement. |
| `[reshade] H found` | A scene-colour image suitable for a later pre-HUD attempt was learned. |
| `[reshade] first HUD draw` | The draw selected by the first-HUD heuristic. |
| `[reshade] pre-HUD depth paired` | The scene colour/depth pair was accepted; inspect extent, format, mip/layer, samples and convention. |
| `[shader][reshade] scene DEPTH is available` | A depth image was available to the ReShade execution. |
| `[shader][reshade][detail] depth technique summary` | Total, executed, skipped and failed depth-dependent techniques. |
| `[reshade] pre-HUD applied` | The processed colour output was copied back into H before the HUD draw. |
| `[reshade] pre-HUD fallback to present` | Pre-HUD processing was not completed. Read the reason; the frame may use the ordinary path. |
| `technique execution rollback` | A pass failed and that technique's output was reverted. |
| `memory budget reached` | ReShade target allocation reached the renderer's memory safety limit. |

For a successful ADOF protection test, look for all of these on the same test run: a successful pre-HUD depth pair, `depth_available=1`, a depth-technique summary with `executed` greater than zero, and `[reshade] pre-HUD applied`. Exact counts depend on the selected preset. If only the Full Purple colour test is active, no depth pair is required.

##### Troubleshooting

| Symptom | First checks |
| --- | --- |
| No visual change | Confirm ReShade—not Built-in/GLSL—is selected; enable at least one technique; inspect loaded/skipped counts and executed passes. |
| Technique is `MISSING` | Confirm the ZIP was imported, folders were preserved, and the effect/include/texture path matches Library. |
| Duplicate/ambiguous effect | Change the INI reference to an explicit package-relative path after `@`. |
| Technique is `UNSUPPORTED` or compile fails | The source may use syntax or Vulkan/FX features not implemented by this Android runtime. Disable only that technique and retry. |
| ADOF/DOF is skipped | Inspect `depth capture status`, the depth pair log and the depth-technique summary. Test in gameplay, not only in menus. |
| HUD changes colour or becomes blurred | Check whether that frame logged `pre-HUD applied` or fell back to present. `AVAILABLE` is not proof of HUD protection. |
| Some frames are protected and others are not | H learning, resolution/format changes, scene depth availability or first-HUD detection may be causing per-frame fallback. Read the fallback reason. |
| A technique executes but its image is wrong | Verify the effect's own depth assumptions, parameter values, UV orientation and source version. Pass execution is not visual validation. |
| Stutter or memory fallback | Let the first compile finish, then inspect target bytes/internal scale. Reduce the number of active techniques before testing more. |

Share the complete log after reproducing a problem. Include the selected preset, shader-pack name, scene type, render scale, FPS cap and GPU/driver. A screenshot helps distinguish incorrect effect appearance from a HUD-protection fallback.

##### Performance and compatibility limits

The ReShade renderer is a **partial native Vulkan implementation**, not full desktop ReShade compatibility. It supports multiple graphics passes, intermediate render targets, multiple render targets, per-target blend state, sRGB output and stencil handling, plus a limited compute path. Storage buffers, 3D images, formatless storage images, unsupported atomics, same-pass sampled/storage aliases and other unimplemented FX/Vulkan features are not supported. Windows injector hooks and desktop add-on DLLs are not used.

ReShade render-target memory has a **256 MiB aggregate safety budget**. Under memory pressure, an attempt with no usable techniques may retry at smaller internal target scales: 100%, 75%, 67%, 50%, 40% and 33%. If some techniques have already loaded, those techniques are retained and further allocations stop for that attempt. The budget includes an implementation reserve and is not a measurement of total physical GPU memory.

Large libraries increase scan work. The first activation can hitch while sources are scanned, effects are compiled, Vulkan pipelines are created and textures are uploaded. Multiple blur, bloom, ambient-light and AO passes can be expensive on mobile GPUs. Begin with one technique, add effects gradually and measure after the initial compile has completed. Do not raise the memory safety budget simply to force a large preset to load.

For additional implementation notes and deeper diagnostics, see [docs/USER_RESHADE_GUIDE.md](docs/USER_RESHADE_GUIDE.md). The complete practical steps above remain directly in this root README.
 

### MHGU ReWild SDR v2 preset

[**MHGU ReWild SDR v2 preset**](examples/MHGU_ReWild_SDR_v2.ini) adapts the eight techniques enabled by the user-provided `MH_Wilds ReWild SDR v2.ini`: AmbientLight, CAS, qUINT Lightroom, ContrastStretch, FakeHDR, PD80 Bloom, FGFX Large Scale Perceptual Obscurance/Irradiance and PD80 Color Gradients. The source INI's much larger `TechniqueSorting=` list is not copied as active effects; only its eight `Techniques=` entries are enabled.

The preset uses package-qualified paths from the user's installed `fx shader.zip` collection. GShade effects use the `gshade-shaders/Shaders/` subfolder, while Lightroom resolves specifically to `qUINT-master/Shaders/qUINT_lightroom.fx`; this avoids duplicate-basename ambiguity.

The source parameters are retained. The only runtime-specific substitutions are static values for source annotations that the Android runtime does not animate yet: AmbientLight's `AL_t` ping-pong value is fixed at zero, and the `frametime` values are fixed at **16.666667 ms** for a 60 FPS target. Those timing values do not follow a changed FPS cap automatically. The original Bloom quality macro (`BLOOM_QUALITY_0_TO_2=1`) and LSPO auto-gain disable macro are preserved.

This is a visual-style port, not a lightweight preset. AmbientLight, FGFX LSPO and PD80 Bloom use multi-pass processing; it avoids the extreme MXAO IDGAF sample preset but has not yet been benchmarked against it on-device. The preset intentionally does not enable MXAO, ADOF, WatchDogs Tonemapping or Clarity.

### MXAO development: depth, FRAMECOUNT and FOV

The `reshade-development` branch now includes the runtime integration work for the iMMERSE `MartysMods_MXAO.fx` path:

- **FRAMECOUNT:** scalar 32-bit `bool`, `int`, `uint` and `float` uniforms annotated with `source="framecount"` are registered by reflected metadata. The counter is staged once per ReShade presentation before the single transient Vulkan uniform upload. This supports the frame-parity branch used by MXAO Half Rate.
- **Projection FOV:** Automatic `_MARTYSMODS_GLOBAL_FOV` is derived from the effective vertical FOV recorded by `camera_fovy()`, after the app's projection changes. It is expressed in degrees; it is not calculated as a guessed `60 × Display.FOV` multiplier. A per-effect or root `PreprocessorDefinitions` value can override it.
- **Depth diagnostics:** Detailed Log records the paired scene colour/depth extents, Vulkan format, aspect, samples, mip/layer and capture source. A `captured` status proves that a depth image was bound, not that every sampled depth value or reconstructed world-space normal is correct.

The uploaded MHGU ReShade test log for app build **1.0.1.4 (19)** recorded a 4/4-pass MXAO Full Rate execution (including two compute passes), one registered FRAMECOUNT uniform, a captured 1816×836 depth input and `output_active=1`. With `Display.FOV=1.45`, the automatic MXAO macro was logged as **58.000 degrees**. These records confirm that the runtime path executed in that test scene; they do not establish correct depth reconstruction in every scene or HUD separation.

The user subsequently confirmed that the MXAO MAX/IDGAF test produces a clearly visible effect, but with a substantial performance cost. The ReWild example above is an alternative colour/obscurance stack; its performance must also be measured because it contains several multi-pass effects.

Keep the depth limitation explicit: the current work does not replace the depth-capture pairing heuristic or add a separate depth prepass, and it does not split the ReShade colour image into world and HUD layers. Do not interpret pass execution, a `captured` status or a plausible ADOF result as proof that MXAO depth linearization and normal reconstruction are universally correct.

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

The repository-root `VERSION` file supplies the app's visible version and Android `versionName`. `VERSION_CODE` supplies the Android package version code and must increase for a published update. Current source values: **1.0.1.5** and version code **20**.

## Known limitations

- The runtime targets MHGU 1.4.0; game data and cheat compatibility are version-specific.
- Vulkan support and optional graphics features depend on the device and driver.
- Forge 2.0.0 support is a selected API baseline, not full compatibility with every plugin.
- Lag compensation applies only to eligible large-monster hit reports in native Local Play. It does not cover all weapon damage sources or crossplay.
- The Wilds-style HUD port is currently partial: the validated large-monster health-bar renderer and its HUD-editor layout are implemented. Hunter health/stamina and timer, party HP/status, sharpness and weapon gauges, Hunter Arts, item-bar styling, gathering/centre notices, subtitles and the Wilds minimap remain unimplemented until their game data or draw-call sources are validated.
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
