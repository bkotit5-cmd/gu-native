# User ReShade

The in-game **Settings → Shader** page has two subtabs: **GLSL** and **ReShade**. Switching subtabs changes the visible manager only; it does not change the active renderer.

ReShade uses preset INI files and shader effects written in ReShade FX (\`.fx\`). The Android implementation uses the project's native FX compiler and Vulkan renderer. It does **not** inject the Windows ReShade DLL or load desktop add-on DLLs.

## Renderer selection and importing

Renderer selection is stored separately from each system's remembered files:

| File | Purpose |
| --- | --- |
| \`shaders/active.txt\` | Last selected GLSL filename |
| \`shaders/reshade_active.txt\` | Last selected direct ReShade \`.fx\` effect |
| \`shaders/active_preset.txt\` | Last selected ReShade \`.ini\` preset |
| \`shaders/active_system.txt\` | Active renderer: \`builtin\`, \`glsl\` or \`reshade\` |
| \`shaders/active_reshade_kind.txt\` | Whether the ReShade selection is a direct FX effect or an INI preset |

The ReShade subtab can import three kinds of files:

- **Preset INI** — selects effects and stores their settings.
- **FX effect** — selects one individual \`.fx\` file directly.
- **Shader-pack ZIP** — installs a collection of effects, include files and supported textures.

A preset and a shader pack are different things. **The INI does not contain the shader source code.** The referenced \`.fx\` files, their \`.fxh\` include files and any required textures must be installed separately.

A shader pack is installed under \`shaders/library/<pack-name>/\`; preset INI files are stored under \`shaders/presets/\`. The importer preserves the ZIP's folder structure and expands nested ZIP files into matching subfolders. Do not flatten the archive or rename its internal folders, because effects may use relative paths to find their include files and textures.

The importer accepts ReShade source/support files and supported image textures. It does not install executables, shared libraries, Windows ReShade DLL add-ons, fonts or unrelated binary files. Unsafe paths, duplicate paths, unreadable/empty files and archives that exceed the import safety limits are rejected.

If a ZIP contains exactly one root-level INI with a ReShade \`Techniques=\` entry, the app can import and select that preset automatically. If the ZIP has no root-level preset or has multiple candidates, import the intended INI separately. Desktop runtime configuration files such as \`GShade.ini\` are not treated as presets.

## Switching and importing without restarting

The active renderer is stored in \`shaders/active_system.txt\` and checked by the presentation renderer on the next presented frame. No restart is required to switch between Built-in, GLSL and ReShade.

- Selecting a GLSL shader activates GLSL and disables ReShade.
- Selecting a ReShade effect or preset activates ReShade and disables GLSL.
- **Use built-in renderer** disables both custom renderers without deleting their remembered selections.

The app remembers the last GLSL file, direct ReShade effect and ReShade preset independently. Opening the ReShade subtab alone does not activate ReShade; select an effect or preset to change the active renderer.

## ReShade presets and techniques

A ReShade INI tells the app which effects to enable and which settings to use. The most important entries are:

| INI entry | Purpose |
| --- | --- |
| \`Techniques=\` | Lists the effects enabled by the preset. |
| \`TechniqueSorting=\` | Defines the effect order shown/used by the preset. It can also list effects that are not enabled. |
| \`EffectSearchPaths=\` | Lists locations in which effect source files can be resolved. |
| \`TextureSearchPaths=\` | Lists locations in which texture assets can be resolved. |
| \`[EffectName.fx]\` | Stores parameters and other settings for that effect. |

For example, this preset enables one MXAO technique and identifies its source file:

~~~ini
Techniques=MXAO@qUINT-master/Shaders/qUINT_mxao.fx
TechniqueSorting=MXAO@qUINT-master/Shaders/qUINT_mxao.fx

[TECHNIQUES]
MXAO@qUINT-master/Shaders/qUINT_mxao.fx=true
~~~

The path after \`@\` identifies the effect beneath the installed library folders. Use the path that matches the package you imported. This is especially important when two shader packs contain files with the same name, such as different versions of \`Clarity.fx\` or \`DOF.fx\`. A package-qualified path avoids selecting the wrong copy.

\`Techniques=\` determines what is enabled. An effect appearing only in \`TechniqueSorting=\` does **not** turn it on. The ReShade Presets view lets you inspect and toggle techniques; changing a toggle updates the preset's enabled-technique selection.

The app reads effect parameter sections from the INI, but arbitrary ReShade uniforms and preset variables are not currently exposed as fully editable live controls. Edit the INI values before importing/selecting the preset when you need to change a parameter that is not available in the UI.

### Effect status

| Status | Meaning |
| --- | --- |
| \`AVAILABLE\` | The effect source and required dependencies were found, and the FX parser accepted the source. Vulkan pipeline creation and execution can still fail later. |
| \`MISSING\` | The source, include, required texture or unambiguous source path could not be found. |
| \`UNSUPPORTED\` | The current Android FX parser/compiler cannot accept that effect source. |

\`AVAILABLE\` means the source passed the initial check; it does not prove that the effect ran in the game. Check the runtime log for loaded/skipped counts and executed passes, then confirm the visual result.

## Android ReShade FX and Vulkan support

The Android renderer is a **partial ReShade implementation**, not a drop-in copy of desktop ReShade. It supports a multi-pass graphics path with intermediate render targets, multiple render targets, per-target blend state, sRGB output and stencil handling. A limited compute path supports selected typed 1D/2D storage images, sampled images, uniform-buffer bindings, bounded dispatch and selected atomics.

Some desktop FX features are not implemented. Examples include storage buffers, 3D images, formatless storage images, unsupported atomics and same-pass sampled/storage aliases. HDR10 and frame-generation presentation bypass the current ReShade executor. A shader pack can therefore import successfully while one or more of its effects remain unsupported on this Android renderer.

The runtime attempts to load enabled techniques independently when a shared compile fails. This allows working effects to remain available even if another technique is unsupported. If a technique fails during execution, its partial output is discarded and later techniques may continue. If no enabled technique can run, the game uses its original presentation image.

For this reason, test a new preset with only one or two effects first. Add the remaining effects after confirming that the initial ones load and produce the expected image.

## Scene depth and depth-based effects

Effects such as MXAO, screen-space ambient occlusion and depth of field need scene depth. The renderer requests depth only when an enabled effect actually uses a depth sampler.

Depth is not guaranteed in every scene. Menus, loading screens, cutscenes and gameplay may expose different render targets. When a valid depth image is unavailable, depth-dependent effects can be skipped while colour-only effects continue to run. The app does not invent depth data or silently replace it with an unrelated image.

Depth availability is only the first requirement. The depth image must belong to the correct scene-colour render target, and its format, extent, mip/layer and sample count must be usable. An effect can receive a depth image and still look incorrect if its depth reconstruction, UV orientation or camera projection assumptions do not match the game.

### MXAO checks

For an initial MXAO test, disable other techniques and use Full Rate where the selected MXAO source supports it. For the iMMERSE MXAO source, this is selected with:

~~~ini
[MartysMods_MXAO.fx]
SHADING_RATE=0
~~~

Full Rate avoids the alternating half-resolution sampling pattern and helps isolate depth/reconstruction issues. It can cost more GPU time; it is a diagnostic setting, not automatically the best performance setting.

Some iMMERSE MXAO versions use the compile-time macro \`_MARTYSMODS_GLOBAL_FOV\`. The app can derive an Automatic effective projection FOV for that MXAO source. A manual per-effect override can be supplied in the INI:

~~~ini
[MartysMods_MXAO.fx]
PreprocessorDefinitions=_MARTYSMODS_GLOBAL_FOV=75.0
~~~

\`75.0\` is only an example in degrees, not a recommended MHGU value. The effect-specific definition takes priority over a root preset definition and Automatic FOV. This macro applies to the iMMERSE \`MartysMods_MXAO.fx\` source; it is not a universal setting for every MXAO implementation.

Do not try to fix full-screen blackening or unstable AO by immediately lowering the strength/radius. First check whether the correct scene depth is paired with the image and whether the effect's depth orientation, FOV and reconstruction are correct.

## Keeping ReShade effects off the HUD

Custom ReShade normally processes the game colour image at presentation, which may already contain HUD/UI pixels. The optional **Graphics & Audio → ReShade does not affect the HUD** setting enables pre-HUD processing. It is **off by default** and requires ReShade to be the active renderer.

The protection uses a first-HUD-draw heuristic. It is not a separate UI layer, a per-pixel HUD mask or a guarantee that every HUD element is detected. Keep FSR and the PS1 colour filter disabled while testing this feature.

- **Build 1 — colour-only effects:** runs effects that do not need scene depth before the detected HUD draw. Use a colour-only effect such as ColorMatrix for the first test.
- **Build 2 — depth effects:** can run depth-dependent effects before the detected HUD draw when a strictly paired and validated scene-depth image is available.

Build 2 checks that the scene-colour target is the same image as H (or has the same Vulkan backend image identity), uses the base 2D image view, matches the expected extent and is not an FSR-scaled target. It also checks that the depth attachment is sampleable and correctly paired. The current path requires evidence of forward-Z: a full-view clear near 1.0, LESS/LESS_EQUAL depth comparison and a 0..1 viewport depth range. Supported MSAA depth resolve conditions must also be met.

If any check fails, the pre-HUD depth path is rejected for that frame and ordinary presentation continues. This is a safe fallback, but the ordinary path may still process HUD/UI pixels. \`pre-HUD applied\` confirms that the pre-HUD processing and copy-back ran; it does not prove that every HUD item was excluded or that the effect's visual output is correct.

### HUD protection test

1. Select **ReShade** and import a preset with one effect enabled.
2. Enable **ReShade does not affect the HUD**.
3. Keep FSR and the PS1 colour filter off.
4. Enable **Detailed Log** and test in a normal gameplay scene.
5. Compare the same scene with HUD protection off and on. Check the map, gauges, icons, text and prompts separately.

For Build 1, the [Full Purple test preset](../examples/MHGU_Build1_HUD_Protection_Full_Purple.ini) makes the colour-only effect easy to see. Import the shader pack that contains \`gshade-shaders/Shaders/ColorMatrix.fx\` before importing the INI.

For Build 2, begin with **MXAO only**; do not combine it with ADOF for the first test. Look for \`inference=forward_z_candidate\`, \`depth capture status\` with \`source=pre-hud-tracked-scene-pair\`, \`pre-HUD depth ready\` and then \`[reshade] pre-HUD applied\`. These records can vary by scene/driver. A rejection or fallback means the depth effect was not moved ahead of the HUD for that frame.

Build 2 is experimental until device logs and screenshots confirm stable depth orientation, no flickering/black halos and acceptable HUD separation. If depth capture is rejected, do not interpret ordinary presentation as successful HUD protection.

## Example presets

The repository includes two example starting points:

- [Full Purple HUD Protection](../examples/MHGU_Build1_HUD_Protection_Full_Purple.ini) — a deliberately obvious colour-only test for Build 1.
- [MHGU ReWild SDR v2](../examples/MHGU_ReWild_SDR_v2.ini) — an eight-technique multi-pass preset adapted from the supplied source preset. It uses AmbientLight, CAS, Lightroom, ContrastStretch, FakeHDR, Bloom, FGFX LSPO and ColorGradient. It is **not** a lightweight preset and has not been validated on every device/GPU driver.

Import the shader package that contains the required FX files before selecting either preset. Preserve the package folders so the preset's package-qualified paths can resolve to the intended sources.

## Detailed Log and troubleshooting

Enable **Detailed Log** before importing a shader pack or selecting a preset. Importing/changing shader assets invalidates the library scan. Enabling Detailed Log after a completed scan reports the cached manifest summary; it does not rescan the entire library only to repeat the scan messages.

Useful records include:

| Log record | What it tells you |
| --- | --- |
| \`library inventory\` / \`library snapshot manifest\` | Library contents, FX/include/texture counts, duplicate names and scan result. |
| \`preset source selection\` | Which FX file was selected, or whether the source was missing/ambiguous. |
| \`preset technique skipped during resolution\` | A source, include or texture dependency could not be resolved. |
| \`Vulkan preset ready\` / \`runtime ready\` | Enabled/loaded/skipped technique counts, pass count, target memory and depth requirement. |
| \`depth capture status\` | Whether scene depth was captured and why a candidate was rejected. |
| \`depth convention sample\` | Evidence used to identify the current forward-Z depth convention. |
| \`pre-HUD depth ready\` | Build 2 accepted a paired depth image for pre-HUD processing. |
| \`[reshade] pre-HUD applied\` | ReShade ran before the detected HUD draw and copied the result back to H. |
| \`technique skipped for missing depth\` | A depth-dependent effect could not run for that frame. |
| \`technique execution rollback\` | An effect failed during execution and its partial output was discarded. |
| \`memory budget reached\` | The aggregate render-target memory safety budget prevented further allocations. |

Common checks:

- **No visual change:** verify the active renderer is ReShade, the intended preset is selected, and at least one technique is loaded and executed.
- **MISSING:** import the shader ZIP and check the source path after \`@\`, include paths and texture paths.
- **UNSUPPORTED or compile failure:** disable that technique and test a simpler effect; the source may use unsupported FX features.
- **MXAO/DOF skipped:** inspect \`depth capture status\` and test in gameplay rather than a menu.
- **HUD still affected:** check for \`pre-HUD depth ready\` and \`pre-HUD applied\`; a normal-presentation fallback can still affect the HUD.
- **Stutter on first activation:** the initial library scan, shader compilation, pipeline creation and texture upload can cause a temporary hitch. Compare performance after the preset has finished loading.

For a useful report, reproduce the issue in one scene with one preset selected, then share the complete log using **System → Share log**. Include the preset name, shader-pack name, whether the scene was a menu or gameplay, the device/GPU driver and what appeared incorrect in the image.

## User-provided shader sources

Shader packs and presets are user-provided; the app does not bundle third-party shader libraries. Keep the original package folders, license files and author credits intact, and follow each shader author's terms. Windows ReShade injectors and desktop add-on DLLs are not supported by the Android app.
