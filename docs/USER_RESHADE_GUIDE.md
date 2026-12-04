# ReShade user guide

This guide covers the Android ReShade workflow in MHGU Recomp. The Android implementation uses the project's native ReShade FX compiler and Vulkan renderer; it does **not** inject the Windows ReShade DLL or load desktop add-on DLLs.

## Start here: the simple workflow

There are **three separate things** to set up:

| Item | What it is | Example |
| --- | --- | --- |
| **Shader pack** | The actual effect source files. Without these files, an INI cannot run the effects. | A ZIP containing `.fx`, `.fxh` and texture files |
| **Preset** | An INI file that chooses effects and stores their settings. It usually does not include the effect source files. | `MHGU_ReShade_Brighter3_MXAO_Build2.ini` |
| **Renderer** | The graphics path the game uses for the selected effects. | Select **ReShade**, not Built-in or GLSL |

### First-time setup

1. Open **Settings → Shader → ReShade → Library** and import the shader-pack ZIP.
2. Keep the ZIP's original folder structure. Do not flatten folders or move individual FX files around.
3. Open **Presets** and import the matching `.ini` file.
4. Check each effect's status. Fix `MISSING` or `UNSUPPORTED` entries before testing.
5. Select the preset and make sure the active renderer is **ReShade**.
6. Enter gameplay and check that the effect actually appears. A preset being selected does not automatically mean every effect loaded or executed.

**Important:** the ZIP and INI do different jobs. Importing only an INI does not install the shaders it refers to. Importing only a ZIP installs the shader files but does not choose which effects should run.

### What the status labels mean

- **AVAILABLE** — the effect source and its required files were found, and the FX parser accepted it. The Vulkan renderer may still fail later when creating or executing its passes.
- **MISSING** — the effect source, an include file, a texture, or an unambiguous file path could not be found.
- **UNSUPPORTED** — the current Android FX parser/compiler cannot accept that source.
- **Loaded / executed in the runtime log** — stronger evidence that the effect reached the renderer. You still need to check the image to confirm that it looks correct.

### Example 1: an obvious colour-only test (Build 1)

Use the included [Full Purple test preset](../examples/MHGU_Build1_HUD_Protection_Full_Purple.ini).

1. Import the shader ZIP that contains `gshade-shaders/Shaders/ColorMatrix.fx`.
2. Import `MHGU_Build1_HUD_Protection_Full_Purple.ini`.
3. Select **ReShade** as the renderer.
4. Turn on **Graphics & Audio → ReShade does not affect the HUD**.
5. Keep FSR and the PS1 colour filter off for this test.
6. Enter gameplay.

**Expected image:** the 3D world should receive a strong purple tint, while HUD elements drawn after the detected HUD boundary should keep their original colours. This is a visual test of the colour-only Build 1 path; it is not a test of depth effects.

### Example 2: test MXAO depth handling (Build 2)

Start with **MXAO only**. Do not enable ADOF at the same time for the first test. This makes it easier to tell whether the depth path itself is working.

A minimal preset selection looks like this:

```ini
Techniques=MXAO@qUINT-master/Shaders/qUINT_mxao.fx
TechniqueSorting=MXAO@qUINT-master/Shaders/qUINT_mxao.fx

[TECHNIQUES]
MXAO@qUINT-master/Shaders/qUINT_mxao.fx=true
```

This example assumes the imported library contains the exact file `qUINT-master/Shaders/qUINT_mxao.fx`. Keep any MXAO parameter section from your own preset; this example only shows how to select the effect and its source file.

1. Import the shader pack containing that qUINT MXAO file, then import your MXAO INI.
2. Disable every other technique, especially ADOF, for the first test.
3. Select **ReShade** and enable **ReShade does not affect the HUD**.
4. Keep FSR and the PS1 colour filter off. Enable **Detailed Log** before testing.
5. Test in a normal gameplay area with visible geometry. Menus and loading screens may not provide usable scene depth.
6. Check the depth records below, then inspect the image with the map, gauges, icons, text and prompts visible.

**Expected log sequence:** look for `inference=forward_z_candidate`, then `depth capture status` with `source=pre-hud-tracked-scene-pair`, then `pre-HUD depth ready`, followed by `[reshade] pre-HUD applied`. The exact records can depend on the scene and driver.

**Expected image:** MXAO should create local contact shading around nearby geometry, not a uniform black layer over the whole screen. HUD elements should remain visually unaffected when the first-HUD boundary is detected correctly. The log proves which path ran; only the screenshot can confirm the visual result.

### Quick troubleshooting

| What you see | What to check next |
| --- | --- |
| No effect appears | Confirm the renderer is **ReShade**, the intended preset is selected, and at least one technique is loaded and executed. |
| `MISSING` | Check that the ZIP was imported and that the INI path after `@` matches the installed package folders. |
| `UNSUPPORTED` | Disable that one effect and test a simpler shader. The source may use a feature not implemented by the Android renderer. |
| MXAO is skipped | Check `depth capture status` and its rejection reason. Try a gameplay scene rather than a menu. |
| MXAO darkens most of the screen | Do not immediately lower its strength. First verify depth pairing, depth orientation, FOV and the visual reconstruction. |
| The HUD is also affected | Check whether the pre-HUD depth path reached `pre-HUD depth ready` and `pre-HUD applied`, or fell back to normal presentation. |

For a useful bug report, keep one preset selected, reproduce the issue in one scene, and share the log using **System → Share log**. Include the preset name and say whether the test used colour-only effects or depth effects.

---

## What the ReShade tab does

Open **Settings → Shader → ReShade**. The tab has separate preset and library views:

- **Presets** stores imported INI files, shows their techniques and status, and lets you enable or disable techniques.
- **Library** indexes installed FX effects, include files and supported texture assets. Search can match filenames, package folders and declared technique names.

Renderer selection is separate from the visible subtab. Selecting a ReShade effect or preset activates ReShade and disables custom GLSL. Selecting GLSL switches back to GLSL. **Use built-in renderer** disables both custom renderers without deleting their saved selections.

Relevant selection files under the app's shader home include:

| File | Purpose |
| --- | --- |
| `active_system.txt` | Active renderer: `builtin`, `glsl` or `reshade` |
| `active_reshade_kind.txt` | Whether the ReShade selection is a direct FX effect or an INI preset |
| `active_preset.txt` | Last selected ReShade preset |
| `reshade_active.txt` | Last selected direct FX effect |

## Import a shader pack

1. Open **Settings → Shader → ReShade → Library** and choose the ZIP import action.
2. Select the shader-pack ZIP in Android's file picker.
3. Let the importer extract and validate the package. Do not rename or flatten its internal folders.
4. Open Library and search for one or more expected FX files to confirm that the package was indexed.
5. Import the preset INI separately when the pack does not contain exactly one root-level ReShade preset.

The expanded package is installed under the app's ReShade library, at `shaders/library/<pack-name>/`. Relative folders are preserved. A nested archive such as `download/main.zip` is expanded under a matching `download/main/` subfolder; its contents are not merged into the parent folder. This keeps source-relative includes and texture paths intact and helps prevent collisions between shader collections.

The Android ZIP importer accepts ReShade shader and support files such as `.fx`, `.fxh`, `.h`, `.hpp`, `.inc`, `.hlsl`, `.glslinc`, supported image/texture formats, `.ini`, and text documentation. It does not install executables, shared libraries, desktop add-on DLLs, fonts or unrelated binary files.

Import safety limits are enforced during nested extraction:

- Maximum 8,192 expanded entries.
- Maximum 32 MiB for one expanded file.
- Maximum 512 MiB total expanded input.
- Maximum nested ZIP depth of 3.
- Absolute paths, path traversal, case-insensitive duplicate paths, unreadable files and empty retained assets are rejected.

The importer uses a staging directory, validates that extracted files can be read back, then moves the package into its final library folder. If a replacement package fails final validation, the previous package is restored where possible. Import success means the assets passed archive/file validation; it does **not** mean every shader is compatible with the Android Vulkan runtime.

If a ZIP contains exactly one root-level INI with a ReShade `Techniques=` setting, that preset is copied to the preset folder and selected automatically. Desktop runtime configuration files such as `GShade.ini` are not treated as ReShade presets. If there is no root-level preset or more than one candidate, the current preset selection is retained; import the intended INI separately.

## Import and select a preset

A ReShade INI is a configuration file, not a shader pack. It contains technique selections and parameter values, but normally does not contain the source files required by those techniques.

1. Import the shader pack first.
2. Import the intended `.ini` using the preset import action.
3. Open the selected preset in the Presets view.
4. Review the status of each technique. Resolve missing effects, includes or textures before expecting that technique to run.
5. Select the preset and then check the runtime log after entering a scene.

The preset resolver reads `Techniques`, `TechniqueSorting`, `EffectSearchPaths`, `TextureSearchPaths` and effect parameter sections. Presets remain under `shaders/presets/`; effect sources remain under `shaders/library/`.

### Techniques versus TechniqueSorting

- `Techniques=` determines which techniques are enabled for the preset.
- `TechniqueSorting=` controls their order in the preset/UI. It can contain optional or unavailable techniques that are not enabled.
- A missing name that appears only in `TechniqueSorting` does not by itself activate that effect or cause the renderer to compile it.
- A technique enabled by `Techniques=` must resolve to a usable FX source and its dependencies before it can be compiled.

Do not try to make every entry in a large `TechniqueSorting` list active. Start with the techniques that the preset actually enables.

### Resolve duplicate shader filenames

Different shader collections can contain different files with the same basename, for example multiple versions of `Clarity.fx` or `DOF.fx`. The library scan reports duplicate filename and technique groups; a filename match alone is not a guarantee that the intended source was selected.

For an unambiguous source, qualify the technique with a package-relative path after `@`:

```ini
Techniques=Clarity@MyShaderPack/Effects/Clarity.fx
TechniqueSorting=Clarity@MyShaderPack/Effects/Clarity.fx
```

Use the path as it appears beneath the installed library package, with forward slashes. The resolver accepts a package-relative path suffix, normalizes path separators and rejects absolute paths or `..` traversal. If a basename-only reference matches multiple equally suitable sources, the technique is marked ambiguous instead of silently choosing one. Prefer an explicit path whenever a library contains duplicate basenames.

### Technique status

| Status | Meaning |
| --- | --- |
| `AVAILABLE` | The FX source declares the requested technique, required dependencies were found, and the ReShade FX front end accepted the source. This is not proof that Vulkan pipeline creation or frame execution will succeed. |
| `MISSING` | The source, an include, a required texture, or an unambiguous source reference could not be resolved. |
| `UNSUPPORTED` | The discovered source could not be accepted by the current FX parser/compiler. |

The status view is a source/dependency check. Final compatibility is established only when the Vulkan renderer successfully creates and executes the technique's passes.

Technique toggles update the selected INI's `Techniques=` selection. INI parameter sections are available for inspection, but arbitrary ReShade uniforms and preset variables are not exposed as fully editable live controls. Removing a saved preset removes its INI, not the installed FX sources or textures.

## Current Android Vulkan runtime

The ReShade renderer is a **partial Android implementation**, not desktop ReShade compatibility. It includes a multi-pass Vulkan executor with supported graphics passes, intermediate render targets, multiple render targets, per-target blend state, sRGB output and stencil handling. A limited compute path supports selected typed 1D/2D storage images, sampled images, uniform-buffer bindings, bounded dispatch and selected atomics.

Important unsupported cases include storage buffers, 3D images, formatless storage images, unsupported atomics, same-pass sampled/storage aliases and other FX/Vulkan features not implemented by the runtime. HDR10 and frame-generation presentation bypass this ReShade executor. Windows injector hooks and add-on DLLs are not used by the Android app.

### Partial technique loading

Enabled techniques are compiled in groups by FX source where possible. If a group compile fails for a non-memory reason, the runtime rolls back the resources created by that attempt and isolates the techniques one at a time. An unsupported or broken technique can therefore be skipped while other techniques from the same preset remain loaded.

At execution time, passes are processed in technique order. If a technique's pass fails, the runtime reverts that technique's output to the colour image that entered that technique and continues with later techniques. A skipped technique may therefore leave part of the intended visual stack unapplied; check the log's loaded/skipped counts rather than assuming that an active INI entry ran.

If no enabled technique can be compiled, the preset falls back to the original game presentation. If all enabled techniques are skipped, there is no ReShade output to display.

### DEPTH-dependent effects

Scene DEPTH is requested only when a compiled pass actually binds a depth sampler. During presentation, the runtime first polls the active GLSL selection and refreshes the ReShade preset/effect runtime. It then evaluates the current renderer's depth requirement. This ordering prevents a newly selected preset from being missed because the previous runtime still reported `needs_depth=0`. The capture keeps the pre-FSR/PS1 game scene-colour handle for pairing, even though the final presentation image may be a different texture.

The Vulkan capture path first checks the current colour/depth attachment pair and can retain a candidate pair from a qualifying full-picture, depth-tested draw when the game changes render-target state before presentation. Exact colour/backend identity is preferred; a same-presentation extent fallback is also available for post-process copies. An extent match is only a pairing heuristic, not proof that the candidate contains valid world depth. The capture must still be validated against the actual depth values, mip/layer, sample count, FSR mapping and scene content on the device.

Depth availability is scene- and driver-dependent. Menus, loading screens, cutscenes and gameplay may not expose the same usable depth attachment. When scene depth is unavailable, the runtime skips only techniques whose passes require depth and continues with colour-only techniques. It does not fabricate depth data. MXAO, screen-space ambient occlusion, depth of field, depth haze and similar effects may therefore be skipped in scenes where a valid depth pair is unavailable.

**HUD/UI handling:** the normal ReShade presentation path still processes the final game colour image, which can already contain HUD/UI draws. Build 1 adds pre-HUD processing for colour-only effects; Build 2 extends that path to scene-depth effects when a strictly paired and validated depth image is available. Both stages use a first-HUD draw heuristic, not independent UI-layer capture or pixel-accurate HUD segmentation. The rectangle-based HUD mask remains part of the separate custom GLSL presentation path and is only an approximate bounds mask. A depth effect that falls back to normal presentation can still process HUD pixels.

### Build 1: pre-HUD protection for colour-only effects

The optional **Graphics & Audio → ReShade does not affect the HUD** setting (**Graphics.ReShadeHUDProtect**) enables the first pre-HUD implementation. It is **off by default**. To use it, the active renderer must be **ReShade**; choosing **Built-in** is useful for an unshaded comparison but cannot run a ReShade preset.

Build 1 is gated off while FSR or the PS1 colour filter is active. With both disabled, the runtime learns H from the previous presentation frame. H must be the render-size, GPU-owned colour image sampled by the draw that targets the presented colour image. It is intentionally learned at presentation and reused only on a later frame, so the first frame after enabling the option or after an H change can fall back while a new candidate is learned.

On a later frame, the runtime examines draws targeting H and heuristically identifies the first HUD draw. The Build 1 path then:

1. Ends the current game render pass so the scene image is ready for ReShade.
2. Polls the selected ReShade preset against H and verifies that it has active techniques.
3. In Build 1, rejects the pre-HUD route if the selected runtime needs scene depth.
4. Executes the colour-only ReShade stack on H.
5. Copies the resulting colour image back into H, invalidates stale MSAA contents and resumes the next game render pass with the existing colour loaded rather than cleared.
6. Marks the frame as already processed so the ordinary swapchain-present path does not execute the same ReShade stack a second time.

This keeps later HUD draws outside the pre-HUD colour transform when the detected draw is the actual beginning of the HUD. The detection is based on render-state and texture-use heuristics, not a semantic UI tag. A false or missed detection is possible; treat the visual check as mandatory.

#### Build 1 scope and prerequisites

- Use only **colour-only techniques** that do not bind scene depth. The included [Full Purple test preset](../examples/MHGU_Build1_HUD_Protection_Full_Purple.ini) uses one ColorMatrix technique and is intended to make the result obvious.
- Import the matching **fx shader.zip** package first, preserving its folder tree, then import the example INI. It references **ColorMatrix@gshade-shaders/Shaders/ColorMatrix.fx** through a package-relative path.
- Select the **ReShade** renderer, enable **ReShade does not affect the HUD**, and keep FSR and the PS1 colour filter disabled during this test.
- The sample preset should tint the 3D scene purple while later HUD draws retain their untransformed game colours. This is an expected test outcome, not a claim of visual validation on every device or driver.
- If any active effect requires scene depth, Build 1 deliberately leaves that frame on the normal present-time ReShade path. Build 2 adds a separate guarded depth path; see below. A depth-dependent effect that cannot meet Build 2's checks still falls back to normal presentation and may process the HUD.
- If H cannot be learned, its dimensions or formats change, the first HUD draw cannot be identified, no ReShade technique is active, the effect fails, or copying the output back to H is unsupported, the implementation falls back to ordinary presentation. It does not fabricate H or depth data.

#### Build 1 diagnostics

With **Detailed Log** enabled, use these records to assess a test:

| Record | Interpretation |
| --- | --- |
| **[reshade] H found image=... size=...** | A candidate H image was learned at presentation. The record is emitted when the learned image or its dimensions/format change. |
| **[reshade] first HUD draw frame=...** | The draw selected by the first-HUD heuristic. It is logged for each attempted frame. |
| **[reshade] pre-HUD applied (WxH, draw N)** | ReShade ran before the HUD draw and the output copy back to H succeeded. This is the positive Build 1 result. |
| **[reshade] pre-HUD fallback to present: ...** | The pre-HUD route was not used; inspect the reason in the message. |
| **[reshade] pre-HUD copy failed: ...** | The ReShade output could not be copied back to H; the frame remains on the fallback route. |

A log captured with the **Built-in** renderer is not a ReShade HUD-protection test: the built-in selection has no active ReShade runtime, so the expected result is no active ReShade techniques. For a valid test, use the ReShade renderer, verify the selected ColorMatrix technique is enabled and loaded, and look for **pre-HUD applied**. **AVAILABLE** only confirms source/dependency parsing; it does not prove frame execution.

When testing, keep a single preset selected for the capture and note any preset changes. For a clean comparison, capture one run with HUD protection off and another with it on, using the same scene, preset, render scale and frame-rate limit. Confirm visually that the 3D scene is purple while the HUD is not. If the scene is purple but the HUD is also purple, the log must be checked for a pre-HUD fallback rather than assuming the HUD-detection path succeeded.

### Build 2: pre-HUD protection for scene-depth effects

Build 2 extends the same opt-in setting and first-HUD boundary to ReShade techniques that sample scene DEPTH. It does not create a synthetic depth buffer or select an arbitrary depth image by resolution. It uses the depth candidate retained from a qualifying full-picture, depth-tested scene draw in the current guest frame.

Before running a depth-dependent preset on H, the runtime polls the selected ReShade configuration against H, then requires all of the following:

- The current scene-colour candidate is H itself or has the same Vulkan backend image identity. A merely same-sized but unrelated colour target is rejected.
- The colour candidate is the base 2D image (mip 0, layer 0), and its extent matches H. FSR-scaled and unsupported subview pairs are rejected.
- The paired depth attachment has a valid depth aspect and image, a sampleable Vulkan format, an in-range mip/layer and an extent matching H.
- The current frame has a full-view depth clear of approximately 1.0, a LESS/LESS_EQUAL depth comparison and the standard 0..1 viewport depth range. This verifies the forward-Z convention expected by the current ReShade depth preprocessor. If that evidence is missing or ambiguous, Build 2 does not pass depth to the effect.
- For MSAA, the matching multisample companion and a supported depth resolve format must be present. Unsupported sample counts, subviews or resolve formats fall back rather than reusing stale depth.

When these checks pass, the existing Vulkan depth resolve path makes the paired depth image sampleable, ReShade executes on H before the first detected HUD draw, and the colour output is copied back to H. The candidate pair is deliberately retained so `backend_present` can independently perform its normal presentation-time capture if needed.

When any depth check fails, Build 2 skips the pre-HUD attempt for that frame and leaves the normal presentation path intact. This is a safety fallback, not HUD protection: the normal presentation path can still apply the depth effect to HUD/UI pixels. The runtime does not fabricate depth or silently substitute a different attachment. FSR and the PS1 colour filter remain excluded by the existing HUD-protection gate.

#### Build 2 test procedure

1. Keep FSR and the PS1 colour filter off, enable **ReShade does not affect the HUD**, and select a single depth-dependent technique such as MXAO or a depth-based DOF effect. Avoid stacking multiple depth effects during the first validation.
2. Enable **Detailed Log** and test in a scene with stable 3D geometry. Allow one frame for H to be learned after changing renderer or preset.
3. Confirm `depth convention sample` reports `inference=forward_z_candidate`, then look for `depth capture status=... source=pre-hud-tracked-scene-pair` and `pre-HUD depth ready`.
4. Confirm `[reshade] pre-HUD applied` occurs with the depth technique actually loaded and executed. A `depth capture status` with a `pre_hud_*` rejection reason means the effect was not moved before the HUD; it should fall back to presentation.
5. Compare the same scene with HUD Protect off/on. Inspect several HUD categories separately (map, gauges, icons, text, prompts) because the first-HUD heuristic is not a per-pixel HUD mask.

Build 2 remains experimental until the device log and visual comparison confirm correct depth orientation, stable MXAO/DOF output, no depth flicker/black halos, and no HUD contamination. `pre-HUD applied` proves the path executed and copied its output; it does not by itself prove every HUD element was excluded or that every depth effect is visually correct.

The uploaded **HD UI v4** package was also inspected at the ARC-entry level (it contains packed game resources, not loose PNG files). Its `eng/arc/quest_eng.arc` index includes `HD_hud00_BM_NOMIP`, `HD_hud_icon_BM_MQ_NOMIP`, `HD_hud01_BM_NOMIP`, `HD_hud02_BM_NOMIP`, `hud0` through `hud17_barrel`, `map_icon` and `HD_map_icon_GSM_NOMIP`. `eng/arc/resident_eng.arc` includes `HD_window_BM_MQ_NOMIP`, `HD_cmn_icon_GSM_NOMIP`, `HD_custom_pnl2_BM_NOMIP`, `HD_cmn_micon00/01_BM_MQ_NOMIP`, `HD_questCounter_BM_NOMIP` and the common `window_*` resources. These names establish which source assets are UI-related; they do **not** by themselves identify a live Vulkan texture object or prove that a draw is exclusively HUD.

With Detailed Log enabled, `[vk-texbind]` records the first occurrence of each unique sampled-texture / shader / render-target / view combination (up to 768 records per process). Each record includes the NVN texture debug ID, guest storage address, optional debug label, descriptor-pool texture and sampler slots, view mip/layer selection, shader stage and code address, backend image properties, sampler state, current colour/depth attachments, depth test/write and blend state. `HUD-name-candidate` / `UI-name-candidate` are hints from an actual NVN debug label only. A blank label is explicitly reported as `no-debug-label`; the trace does not invent a filename from an ARC entry. The trace is observational only: it does not suppress draws or change render output.

The first frame after a depth-reading ReShade runtime becomes active also arms a bounded `[vk-pass-order]` capture; it is flushed at the following presentation boundary. It records at most 192 passes from that one guest frame, including their order, attachment IDs and dimensions, draw-state counts, up to four fragment-shader code addresses and up to six fragment-stage sampled texture IDs per pass. Counts above the stored samples are represented as 5+ shaders and 7+ textures. This is a one-shot diagnostic per app process, not an automatic HUD classifier. `models_hint` is a renderer/MSAA hint only and must not be treated as a world/UI label. Match pass texture IDs against `[vk-texbind]` and `[vk-texlabel]` before drawing conclusions.

## MHGU ReWild SDR v2 adaptation

The repository example `examples/MHGU_ReWild_SDR_v2.ini` adapts the eight techniques enabled by the user-provided `MH_Wilds ReWild SDR v2.ini`. It does not activate the source preset's long optional `TechniqueSorting=` catalogue.

### Enabled effect stack

| Effect | Package-qualified source | Purpose in the source preset |
| --- | --- | --- |
| AmbientLight | `gshade-shaders/Shaders/AmbientLight.fx` | Multi-pass ambient light, adaptive response and dirt contribution |
| ContrastAdaptiveSharpen | `gshade-shaders/Shaders/CAS.fx` | Contrast-adaptive sharpening |
| Lightroom | `qUINT-master/Shaders/qUINT_lightroom.fx` | Global and per-colour grading, shadow/highlight curves and vignette controls |
| ContrastStretch | `gshade-shaders/Shaders/ContrastStretch.fx` | Multi-range contrast shaping |
| FakeHDR | `gshade-shaders/Shaders/FakeHDR.fx` | Local HDR-style contrast |
| prod80_02_Bloom | `gshade-shaders/Shaders/PD80_02_Bloom.fx` | Bloom and luminance adaptation |
| FGFXLSPOIrr | `gshade-shaders/Shaders/FGFXLargeScalePerceptualObscuranceIrradiance.fx` | Large-scale perceptual obscurance/irradiance shading |
| prod80_04_ColorGradient | `gshade-shaders/Shaders/PD80_04_Color_Gradients.fx` | Separate shadow and highlight colour gradients |

The paths are suffixes beneath the uploaded `fx shader.zip` package's internal `fx shader/` directory. Lightroom is explicitly resolved from `qUINT-master`; GShade paths are explicit because some of the same effect basenames also exist in other installed collections. Preserve the ZIP's nested folders when importing it. The exact eight FX files and their direct include dependencies were present in the user's uploaded shader archive when this example was prepared.

### Android-specific source-annotation substitutions

The current runtime updates scalar `source="framecount"` uniforms, but it does not yet animate ReShade `source="frametime"` or `source="pingpong"` annotations. The example therefore applies the following static compatibility values:

| Effect uniform | Preset value | Meaning |
| --- | ---: | --- |
| `AmbientLight.fx: AL_t` | `0,0` | Holds the ping-pong input at zero; AmbientLight's time-varying component is not animated |
| `PD80_02_Bloom.fx: frametime` | `16.666667` | Fixed 60 FPS frame duration in milliseconds for bloom's luminance adaptation |
| `FGFXLargeScalePerceptualObscuranceIrradiance.fx: FrameTime` | `16.666667` | Fixed time input for the effect's time-derived noise seed |
| `PD80_04_Color_Gradients.fx: Frametime` | `16.666667` | Fixed 60 FPS frame duration in milliseconds for its luminance adaptation |

These are explicit static overrides, not dynamic timing support. The example matches the 60 FPS setting in the supplied MHGU test configuration. When using a different frame cap, update each `frametime`/`FrameTime` value to approximately `1000 / target_FPS` milliseconds. The original preset's `BLOOM_QUALITY_0_TO_2=1` and `LSPOIRR_AUTO_GAIN_ENABLED=0` definitions are retained; disabling LSPO auto gain also avoids activating its optional frame-time-dependent history path.

### Performance and validation

This preset is not a lite profile. AmbientLight has repeated blur/illumination work, FGFX LSPO contains a large multi-pass chain, and PD80 Bloom also has multiple passes. It avoids the 320-sample MXAO IDGAF path, but there is no on-device benchmark yet showing that the complete ReWild stack is faster on a given GPU.

For a controlled first test:

1. Import the user's `fx shader.zip` package while preserving its folder structure.
2. Import `examples/MHGU_ReWild_SDR_v2.ini` as a preset.
3. Confirm that all eight techniques resolve to the package-qualified files rather than another duplicate basename.
4. Check Detailed Log for the loaded/skipped technique counts, actual pass count, target bytes, internal scale and first-frame execution result.
5. Compare frame pacing after the initial compile hitch, in the same gameplay area and at the same render scale/FPS cap used for the MXAO test.

The example intentionally does not enable MXAO, ADOF, WatchDogs Tonemapping or Clarity; its obscurance component is FGFX LSPO. The new INI has been generated from the supplied source values and checked against the ZIP's source files/includes, but it has not yet been compiled or visually validated on-device. Treat the first game test as validation, not as a guaranteed drop-in reproduction of Monster Hunter Wilds rendering.

## MXAO diagnosis: FRAMECOUNT and camera FOV

This section documents the ReShade runtime implementation on the `reshade-development` branch. The user-provided MHGU build log for app version `1.0.1.4 (19)` confirms that the MXAO Full Rate preset loaded and executed all four passes, registered its FRAMECOUNT uniform, and ran with a captured 1816×836 depth input. The log also records automatic MXAO FOV at 58.000 degrees for `Display.FOV=1.45`. This verifies that the runtime path executed in that test scene, not that depth reconstruction is correct in every scene.

### Why ADOF can work while MXAO is incorrect

ADOF and MXAO both consume scene depth, but they do not use it in the same way. ADOF can produce plausible focus/blur using its depth sampling and focus logic while MXAO can still produce incorrect full-screen darkening if its reconstructed view positions or surface normals do not match the actual camera projection and depth image.

A log line such as `depth=captured` or `depth input ready` confirms that the runtime bound a depth image with a depth aspect. It does not prove that the selected image contains the correct same-frame world depth for the presented colour, or that depth linearization, UV orientation, projection FOV, mip/layer and normal reconstruction all match the game. Intermittent `no_depth_attachment` remains a separate capture-availability problem; it should not be confused with a bad depth value when an image is bound.

### Half Rate and FRAMECOUNT

The iMMERSE MXAO source declares a uniform using `source="framecount"` and uses frame parity when `SHADING_RATE=1` to alternate its half-resolution sampling pattern.

The runtime now exposes the uniform's `source` annotation and registers scalar `bool`, `int`, `uint`, and `float` uniforms tagged `source="framecount"`. The CPU shadow storage is updated once at the ReShade presentation boundary, before one transient Vulkan copy is made for all passes. The counter starts at zero and advances once for each executed game presentation. Boolean parity follows ReShade: even values are true and odd values are false; integer/unsigned values use the upstream unsigned frame value modulo `UINT_MAX`, and float receives that value converted to float. A bounded summary is logged periodically, not per frame.

For a low-confounder diagnostic, run MXAO alone with:

```ini
[MartysMods_MXAO.fx]
SHADING_RATE=0
```

Full Rate removes the alternating checkerboard dependency and is useful for isolating depth/reconstruction issues. The runtime now registers generic scalar `source="framecount"` uniforms and stages their values once per ReShade presentation before the transient Vulkan uniform upload. In the supplied build log, `FRAMECOUNT` was registered and the first update at frame zero was recorded; the log also showed 4/4 MXAO passes executing. To validate Half Rate's temporal parity on a later test, check the sampled frame-count summaries across multiple intervals and compare a stationary camera view for flicker. Full Rate may cost more GPU time and is not, by itself, proof that depth reconstruction is correct.

### MXAO FOV: automatic projection value and manual INI override

The iMMERSE camera include `mmx_camera.fxh` defines:

```hlsl
#ifndef _MARTYSMODS_GLOBAL_FOV
 #define _MARTYSMODS_GLOBAL_FOV 60.0
#endif
```

This is a compile-time macro used by MXAO's camera reconstruction. It is not an ordinary uniform, so changing an effect parameter with the same-looking name is not equivalent to changing the macro.

The app's `Display.FOV` setting affects the game's projection path through `camera_fovy()`, including aspect-ratio handling. The intended Automatic mode must derive the effective FOV from the projection actually used by the game; do not simply multiply 60 degrees by the app's FOV factor. Camera distance and FOV are distinct: a camera-distance adjustment that only translates the camera must not be interpreted as a projection-FOV change.

The intended Manual Override is a per-effect preprocessor definition in the preset, for example:

```ini
[MartysMods_MXAO.fx]
PreprocessorDefinitions=_MARTYSMODS_GLOBAL_FOV=75.0
```

The value `75.0` is only an illustration in degrees, not a recommended value for MHGU. The runtime now parses root and per-effect `PreprocessorDefinitions` separately and passes the resolved macro list to the FX preprocessor before source parsing. These values are not sent to the numeric-uniform setter.

The implemented selection order is:
1. Effect-specific preset definitions, such as `[MartysMods_MXAO.fx]`.
2. Root preset definitions, applied to effects when no more-specific value exists.
3. Automatic effective projection FOV for MXAO when no manual `_MARTYSMODS_GLOBAL_FOV` is defined.
4. The shader's own default for non-MXAO effects or when no automatic macro is applicable.

The same effect/root definitions and Automatic macro logic are used for preset validation and runtime compilation. The preset resolver's generation participates in the runtime key, and the rounded Automatic FOV value is also hashed so an actual projection-FOV change recompiles MXAO only when needed. Detailed Log reports the effective macro and its source on compile/selection changes.

### MXAO isolation checklist

1. Select the ReShade renderer and load a test preset with MXAO as the only enabled technique.
2. Verify the exact package-relative effect source resolves to `iMMERSE-main/Shaders/MartysMods_MXAO.fx`.
3. Begin with `SHADING_RATE=0` to isolate temporal Half Rate behaviour.
4. Check the depth status and pairing diagnostics, including colour/depth extents, format, mip/layer, sample count and any FSR mapping.
5. Inspect the scene with static geometry and a clear contact-shadow case. AO should remain local to nearby geometry rather than darkening the whole image.
6. Compare `SHADING_RATE=0` and `SHADING_RATE=1` and confirm the frame-count source advances once per game presentation with an alternating parity pattern.
7. Test Automatic FOV at more than one app FOV setting and confirm the logged macro reflects the effective projection. Then test the manual INI override and confirm it takes precedence.
8. Re-enable ADOF and other techniques only after MXAO is independently correct.

Do not use lower AO strength/radius as a substitute for fixing incorrect depth, projection or frame-count inputs. Do not treat a successful FX compile or executed pass count as visual validation. The current code change does not alter the depth-capture selection algorithm, forward-Z policy, UV orientation, DOF, FXAA, FSR or ReWild. Detailed Log now pairs the ReShade input colour extent with depth extent and retains format, aspect, samples, mip and layer metadata. The correct MXAO positions/normals and local AO appearance remain visual-validation requirements, not claims inferred from a `captured` status.

### Render-target memory and retries

ReShade render-target allocations are guarded by a **256 MiB aggregate safety budget**. The estimate includes actual mip dimensions and a reserve for implementation-specific allocation overhead; it is not a reading of total physical GPU memory.

The runtime tries lower internal ReShade target scales when a memory-pressure failure prevents any usable pass from being retained. The scale sequence is 100%, 75%, 67%, 50%, 40% and 33%. If at least one technique has already loaded when the budget is reached, the runtime keeps those successful techniques and stops making further allocations for the remaining techniques in that attempt. If no technique survives, memory-pressure retries may be scheduled after the outstanding Vulkan submission retires and deferred allocations are collected. If no scale succeeds, the renderer uses the original game image.

Screen-relative ReShade targets are scaled together; fixed-size LUTs and lookup/noise textures are not treated as screen-sized targets. Lower internal target scale can reduce memory use but may soften or change the appearance of effects.

### Performance expectations

The first preset load can cause a temporary hitch while the runtime scans sources, preprocesses/compiles effects, creates Vulkan pipelines, decodes textures and uploads resources. Large libraries increase scan work; many active passes and large render targets increase memory and GPU work. Do not judge performance from the first frame alone.

For initial testing:

- Enable only a small number of techniques.
- Add depth effects such as MXAO or DOF after confirming scene-depth capture.
- Avoid stacking multiple DOF, sharpen or tonemap effects until the basic preset is stable.
- Treat the ReWild SDR v2 example as a multi-pass stack, not a lightweight preset; AmbientLight, FGFX LSPO and PD80 Bloom account for substantial work even though MXAO is not enabled.
- Watch the loaded/skipped technique counts, actual pass count, target bytes, internal scale and depth status in Detailed Log.
- If a preset hits the memory budget, remove or disable heavy effects before raising limits. Do not raise the fixed safety budget just to force a preset to load.

## Detailed Log and troubleshooting

Enable **Detailed Log** in Settings before importing the pack or selecting the preset. Importing/altering shader assets invalidates the library scan and causes a fresh scan. Enabling Detailed Log after a completed scan reports the cached manifest summary; it does not automatically rescan the entire library solely to repeat diagnostics.

Useful ReShade log records include:

| Log record | What to check |
| --- | --- |
| `library inventory` / `library snapshot manifest` | Library root, FX/include/texture counts, duplicate filename groups, missing dependencies and scan duration |
| `preset source selection` | Selected FX path, whether the reference was resolved, ambiguous or invalid |
| `preset technique skipped during resolution` | Missing/unsupported source, include or texture reason |
| `effect group rollback` / `technique skipped` | FX compile failure and the technique isolated or skipped |
| `Vulkan preset ready` / `runtime ready` | Enabled, loaded and skipped techniques, pass count, texture count, target bytes, internal scale and depth requirement |
| `depth capture status` | Whether scene depth was captured, source pairing and rejection reason |
| `depth candidate rejected` | Presented image, candidate colour/depth extents, formats, mip/layer, pass sample count and FSR mapping when same-frame pairing fails |
| `[vk-texbind]` | First-seen texture descriptor bindings: NVN debug ID/address/label, shader stage/code, pool slots, view, sampler, render-target attachments and depth/blend state (bounded, event-based) |
| `[vk-texlabel]` | NVN texture debug-label changes, with texture ID, storage address, dimensions, format and target |
| `[vk-pass-order]` | A one-shot chronology of the next guest frame after the first presentation that needs scene depth: ordered render passes, target IDs/extents, fragment shader code addresses, sampled texture IDs, draw counts, depth-test/write, blend and scissor counts. Capped at 192 passes and emitted once per process; it observes the command stream but does not classify or move UI draws |
| `technique skipped for missing depth` | Depth-dependent technique skipped while other techniques can continue |
| `technique execution rollback` | Pass failure and the technique whose output was discarded |
| `memory budget reached` | Technique that hit the budget, retained techniques and whether a lower-scale retry is scheduled |

A practical diagnosis sequence:

1. **No visual change:** check that the renderer is set to ReShade, that at least one technique loaded, and that the log reports a frame with executed passes and active output.
2. **Technique says MISSING:** inspect the selected FX path, include path and texture path. For duplicate names, change the INI reference to an explicit package-relative path.
3. **Technique says UNSUPPORTED or compile fails:** the FX source may use syntax or features outside the current Android implementation. Try disabling only that technique.
4. **Depth effect is skipped:** inspect `depth capture status`. A status such as `no_depth_attachment`, `color_not_paired`, `depth_mapping_failed` or an MSAA rejection means the effect has no usable scene-depth input for that frame.
5. **Memory budget is reached:** inspect target bytes and the internal scale. Disable high-cost techniques or reduce their render scale/quality settings.
6. **Game stutters during initial activation:** inspect scan time, compile messages, texture decode/upload and pipeline creation; compare subsequent frames after initialization.

Share the complete log through **System → Share log** after reproducing the issue. Include the selected preset name, shader pack name, scene (menu/gameplay/cutscene), device/GPU driver and approximate point in the log. A preset marked AVAILABLE is not considered visually validated until its passes execute and alter the presented frame.

## User-provided shader sources

Shader libraries and presets are user-provided. The app does not bundle third-party shader packs. Keep package folders and upstream license/credit files intact, and follow each shader author's terms. The Android importer does not install desktop ReShade DLL add-ons or Windows injectors. Users should import their own shader sources and presets.
