# ReShade user guide — Android / Vulkan

This guide covers importing shader packs, building and tuning ReShade INI presets, enabling depth effects, and keeping the MHGU HUD outside the ReShade pass. The Android implementation uses the project's native ReShade FX compiler and Vulkan renderer; it does **not** inject the Windows ReShade DLL or load desktop add-on DLLs.

**HUD protection status:** Build 2 moves ReShade execution to the scene's pre-HUD point. On a frame logged as `[reshade] pre-HUD applied`, the ReShade output has been copied before the game draws the HUD. For a depth preset, also confirm a successful depth pair and at least one executed depth technique; otherwise colour-only parts of the preset may be the only effects applied. Read the [Build 2 section](#build-2-pre-hud-protection-for-colour-and-depth-dependent-effects) for prerequisites and fallback behaviour.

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

### Export a selected preset

1. Open **Settings → Shader → ReShade → Presets**.
2. Select the preset to export. Its name appears above the technique list.
3. Choose **Export selected ReShade preset (.ini)** and select a destination and filename in Android's document picker or the desktop save dialog.

Export creates a copy of the selected INI, including its current `Techniques=` toggles. It does not bundle the referenced `.fx`, `.fxh`, include or texture assets; those library files must be copied separately when moving a preset to another installation. Keep their package-relative folders intact so effect references continue to resolve.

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

**HUD/UI handling:** Build 2 adds an optional pre-HUD ReShade execution path for both colour-only and depth-dependent effects. When the frame completes this route and logs `[reshade] pre-HUD applied`, the game draws the HUD after the processed scene image, so ReShade has not processed those later HUD draws. If the pre-HUD route cannot safely pair the scene colour/depth inputs or cannot reach execution, that frame can use the original present-time path; in that fallback, the final image may already contain HUD/UI. Use the log—not the preset's `AVAILABLE` status alone—to confirm protected frames. The rectangle-based HUD mask remains a separate, approximate feature for the custom GLSL renderer.

### Build 2: pre-HUD protection for colour and depth-dependent effects

The **Graphics & Audio → HUD Protect** setting (**Graphics.ReShadeHUDProtect**, retained as the INI key for backwards compatibility) enables the Build 2 pre-HUD ReShade path. It is **off by default**. This setting currently applies to ReShade only; custom GLSL shaders still run at presentation time and include the HUD. GLSL pre-HUD support is a separate planned task. Select **ReShade** as the active renderer; the Built-in renderer is only an unshaded comparison and does not run ReShade techniques.

For the protected route, keep **FSR off** and the **PS1 colour filter off**. Also keep frame generation and HDR10 presentation disabled while validating ReShade because those presentation paths bypass the native ReShade executor. The selected preset must have at least one successfully compiled, enabled technique. Depth effects additionally need a valid scene-depth attachment for the current frame and scene.

#### What Build 2 does

The game renders the 3D scene into a colour image (`H`) and a scene depth attachment (`D`). HUD sprites are drawn into H later. Build 2 uses the render-order boundary before the first HUD draw:

1. The renderer learns the scene-colour image H from a completed presentation and reuses it on a subsequent frame. The first frame while H is being learned can use the ordinary presentation fallback.
2. At the draw selected by the first-HUD heuristic, the runtime ends the active game render pass so the scene colour is ready for sampling.
3. It pairs H with a saved scene-colour/depth candidate. The pre-HUD lookup is non-consuming: it does not take ownership away from the ordinary presentation capture while pairing or depth resolving is still uncertain.
4. When the pair is valid, ReShade executes against H and the captured scene depth D. This allows effects that actually bind the scene-depth sampler—such as qUINT ADOF/DOF and compatible MXAO effects—to run before the HUD draw.
5. The processed colour is copied back into H. The game resumes rendering with the existing colour contents, then draws the HUD on top of the processed scene.
6. Once ReShade execution has started, the same frame is not replayed at swapchain presentation. This prevents FRAMECOUNT and persistent effect textures, including ADOF autofocus history, from advancing twice in one game frame.

A successful `[reshade] pre-HUD applied` record is the positive result: the processed image was copied back before the HUD draw. A successful depth-pair record plus an executed depth technique confirms that the depth-dependent part of the preset also ran.

#### Fallback behaviour and what the log means

Build 2 preserves the original present-time route as a safety fallback when it fails before ReShade execution can start—for example, when H is not yet learned, the render size or format changes, the depth candidate cannot be paired, a depth resolve/MSAA view is unsupported, or the first-HUD draw cannot be safely used. The normal present-time image can already contain HUD/UI, so **a fallback frame is not a protected frame**. Look for the fallback reason and wait for subsequent frames to report `pre-HUD applied`.

There is one deliberate exception: if ReShade execution has already started but a technique or the output copy then fails, the same frame is not run again at present. Replaying would update FRAMECOUNT and persistent textures twice. That frame can miss the intended ReShade result; the renderer chooses temporal-state correctness over a second execution.

First-HUD detection is based on render-state and texture-use heuristics, not a semantic UI tag. It is designed around the current game's render sequence, but it is not pixel-level HUD segmentation and cannot promise identical behaviour for every game scene, render-target change or future game update.

The pre-HUD pass happens before the game's final brightness/gamma presentation draw. The ordinary fallback retains the original presentation order. Therefore a protected frame and a fallback frame can differ slightly in final colour treatment even with the same preset.

#### Enable and validate HUD protection

1. Import the shader pack and all required includes/textures into **Shader → ReShade → Library**. Preserve the ZIP's internal folders.
2. Import the preset INI into **Shader → ReShade → Presets** and enable the intended techniques.
3. Select the **ReShade** renderer in the renderer selector.
4. Open **Graphics & Audio** and enable **HUD Protect**.
5. Turn **FSR off** and turn the **PS1 colour filter off**. Disable frame generation and HDR10 while testing.
6. Enable **Detailed Log**, enter the same gameplay scene for each comparison, and confirm the log records the successful pre-HUD route.
7. For a depth preset, verify all three: a depth pair, a depth technique executed, and `pre-HUD applied`.

Use the included examples:

- [Build 2 Full Purple — colour-only diagnostic](../examples/MHGU_Build2_HUD_Protection_Full_Purple.ini) makes the scene strongly purple so the difference between scene and HUD is immediately visible. It is a diagnostic preset, not a gameplay colour grade. The older [Build 1-named copy](../examples/MHGU_Build1_HUD_Protection_Full_Purple.ini) is retained for compatibility and is functionally the same colour-only test.
- [Build 2 qUINT ADOF — depth/HUD test](../examples/MHGU_Build2_ADOF_HUD_Protection.ini) is a one-technique starting point. It expects the qUINT package to be installed under `qUINT-master/Shaders/`; adjust the package path after `@` if your library folder differs.
- [MHGU ReWild SDR v2](../examples/MHGU_ReWild_SDR_v2.ini) is a larger multi-pass colour/obscurance style preset, not a lightweight baseline and not an ADOF test.

#### Build 2 diagnostics

Enable **Detailed Log** before reproducing the issue. These records are the useful checkpoints:

| Log record | Meaning |
| --- | --- |
| `[reshade] H found` | A suitable render-size scene-colour image was learned from a previous presentation. |
| `[reshade] first HUD draw` | The draw selected by the first-HUD heuristic for this frame. |
| `[reshade] pre-HUD depth paired` | H was paired with a scene-depth candidate; the record includes extent, mip/layer, sample count and inferred depth convention. |
| `[shader][reshade] scene DEPTH is available` | ReShade received a depth image for the current execution. |
| `[shader][reshade][detail] depth technique summary` | Number of depth-dependent techniques executed, skipped and failed. |
| `[reshade] pre-HUD applied` | ReShade output was copied into H before the HUD draw. This is the positive HUD-protection result. |
| `[reshade] pre-HUD fallback to present` | The pre-HUD route was not used. Read the reason; that frame may process the HUD in the ordinary present path. |
| present replay skipped after execution started | The executor already began, so the frame is not executed a second time. This is not the same as a normal pre-execution fallback. |

For a depth test, a useful result includes `depth_available=1` and at least one depth technique in the summary with `executed` greater than zero, followed by `pre-HUD applied`. Exact counts depend on the preset. `AVAILABLE` only means source/dependency checks passed; it does not prove a Vulkan pass ran.

A Built-in renderer log is not a ReShade test. It is expected to have no active ReShade runtime. Select the ReShade renderer and check the loaded/skipped technique counts before judging the screenshot.

### Create a ReShade preset from scratch

A preset is an INI configuration; it is **not** the FX shader source or a shader pack. The INI enables techniques and stores parameter values. The actual `.fx` file, its `.fxh` includes and any external textures must already be present in the Library.

#### 1. Install the effect source first

Import the shader-pack ZIP into **Shader → ReShade → Library**. Keep its folder hierarchy intact. For example, if the library contains:

```text
shaders/library/
└── qUINT-master/
    └── Shaders/
        ├── qUINT_dof.fx
        └── qUINT_common.fxh
```

then the preset can reference the effect using the package-relative path `qUINT-master/Shaders/qUINT_dof.fx`. The name after `@` must match the installed library folder and file path; it is not a URL and should not be replaced with a guessed path.

#### 2. Start with one technique

Use the exact technique name declared by the FX source, followed by `@` and the package-relative path:

```ini
Techniques=ADOF@qUINT-master/Shaders/qUINT_dof.fx
TechniqueSorting=ADOF@qUINT-master/Shaders/qUINT_dof.fx
```

- `Techniques=` is the active effect list. Only techniques listed here are enabled by the preset.
- `TechniqueSorting=` controls the order presented to the runtime/UI. It can list optional techniques without enabling them.
- Keep both lists identical while creating the first test preset. Add a second technique only after the first one works by itself.
- Put multiple active techniques on one comma-separated line. Preserve the technique name exactly as it appears in the FX file.

#### 3. Add parameters under the FX filename section

Uniform values belong in a section named after the source filename, including its extension:

```ini
[qUINT_dof.fx]
bADOF_AutofocusEnable=1
fADOF_AutofocusCenter=0.5,0.5
fADOF_AutofocusRadius=0.6
fADOF_AutofocusSpeed=0.1
fADOF_RenderResolutionMult=0.5
fADOF_ShapeRadius=12.0
fADOF_SmootheningAmount=4.0
fADOF_BokehIntensity=0.2
iADOF_BokehMode=2
iADOF_ShapeVertices=6
```

The parameter spelling and value type must match the FX source. A boolean is usually `0` or `1`; vector parameters use comma-separated components; integers should not be written as decimal values. A setting with the wrong name may simply be ignored by the effect. The ADOF technique and uniform names in this example are defined by the upstream [qUINT qUINT_dof.fx source](https://github.com/martymcmodding/qUINT/blob/master/Shaders/qUINT_dof.fx). The sample above is also available as [MHGU_Build2_ADOF_HUD_Protection.ini](../examples/MHGU_Build2_ADOF_HUD_Protection.ini).

#### 4. Use package-qualified paths when names collide

If multiple packs include the same FX filename or technique name, do not rely on a basename-only reference. Qualify the effect as:

```ini
Techniques=Clarity@MyPack/Effects/Clarity.fx
TechniqueSorting=Clarity@MyPack/Effects/Clarity.fx
```

Use the package-relative path shown by the installed Library. The resolver rejects absolute paths and `..` traversal, and reports equally suitable duplicate matches as ambiguous instead of silently choosing one.

#### 5. Add preprocessor definitions only when the effect requires them

Some effects use compile-time macros rather than ordinary uniforms. Put the definition in the corresponding effect section:

```ini
[SomeEffect.fx]
PreprocessorDefinitions=QUALITY_LEVEL=2,ENABLE_FEATURE=1
```

Use the macro names and valid values from that shader's own source or documentation. A macro is not the same as a numeric uniform; changing the wrong one does not change the intended setting.

#### 6. Import, enable and verify

Save the INI as UTF-8, import it through **Presets**, select it, and review every technique status. Enable only the first technique, enter gameplay, and check Detailed Log for source selection, compile/load outcome and frame execution. Then adjust parameters in the INI, re-import or update the selected preset as supported by the UI, and repeat. Technique toggles in the Presets view update the selected INI's enabled-technique list.

Do not activate a long `TechniqueSorting=` catalogue just because it appears in a downloaded preset. ReShade presets often include optional effects that are not meant to be active together.

### Choosing colour-only versus depth-dependent effects

Colour-only effects sample the scene colour and do not require scene depth. Examples include many colour correction, contrast, LUT, bloom and sharpening techniques. Depth-dependent effects bind the scene-depth sampler and reconstruct or compare scene distance. Examples include qUINT ADOF/DOF, MXAO/SSAO, depth haze and some screen-space effects.

An effect's marketing name does not establish its depth requirement. The runtime sets `needs_depth` when a compiled pass actually binds a depth sampler. The definitive check is the runtime log and the depth-technique summary.

For a first preset, use one colour-only technique to establish that the shader pack and INI path are correct. Then test one depth technique with HUD protection enabled. Only after both tests pass should you add bloom, sharpening, tonemapping, ambient light or additional depth effects.

Depth availability can vary between gameplay, menus, cutscenes and loading screens. When valid depth is missing, the runtime skips only depth-dependent techniques and continues with colour-only techniques. It does not invent or substitute fake depth values.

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
