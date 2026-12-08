# Experimental HUD Style Research

This document records the static reverse-engineering findings from the user-provided
`MHGW-test-v1.0.1.apk` and the staged, clean-room implementation in this branch.

The APK was inspected without executing it. The extracted artwork is retained only in
the analysis workspace; no APK, extracted image, atlas, font, or other third-party asset
is included in this repository.

## APK inventory

| Property | Finding |
|---|---|
| APK name | `MHGW-test-v1.0.1.apk` |
| Package | `com.mhgw.wilds2map` |
| Display name | `MHGW 2-Map` |
| Version | `1.0.1` |
| APK size | 33,128,182 bytes |
| Native library | `lib/arm64-v8a/libmain.so` |
| Native library size | 37,815,904 bytes |
| DEX | Approximately 391 KiB |
| Native architecture | AArch64 / ARM64 |

The primary HUD implementation is native. The DEX layer is comparatively small; the
large renderer, game-memory integration, and embedded visual data live in
`libmain.so`.

The APK has a different package identity and signing certificate from the upstream
Khorne build. That confirms it is a rebranded or re-signed build, but does not by itself
establish what changes were made or whether the APK is trustworthy.

The APK is substantially larger than the upstream 1.0.1 release asset. The size delta
must not be attributed entirely to the HUD: the native binary also contains renderer
code, shader data, strings, and other changes.

## Embedded visual assets

Four valid PNG payloads were located inside `libmain.so`. They are not separate files
under the APK's `assets/` directory.

| Embedded offset | Dimensions | Approx. payload | Visual contents |
|---|---:|---:|---|
| `0x19329e4` | 1024 × 512 | 251 KiB | Numerals and small area, gathering, and item symbols |
| `0x19713a0` | 512 × 512 | 128 KiB | Ornamental emblems, diamond frame, blade-like rules, brown and green UI panels |
| `0x19909d4` | 512 × 1024 | 46 KiB | Alpha/mask shapes, curved wave-like silhouettes and soft masks |
| `0x199c498` | 512 × 512 | 133 KiB | Orange/red impact arcs, ornate gauge motif, and several colored gauge or orb elements |

The native code loads these payloads from constant memory through SDL's in-memory IO
and image-surface loading functions. This is evidence of embedded runtime textures, not
a loose texture directory. The four PNG payloads total roughly 559 KiB; they explain
only a small portion of the APK's size increase.

The four extracted atlas PNGs are present in `private_assets/wilds_hud/` on `hud-hud`. `native/build_native.sh` embeds them into `runtime/wilds_hud_atlas_embedded.inc` before compilation. The Hunter HUD uses these atlas textures through the branch's ImGui/SDL texture path; procedural fallbacks remain for a build without the atlas bundle.

## HUD features identified from native strings and code paths

The binary contains explicit configuration names, debug labels, and descriptions for
these components:

| Component | Evidence / behaviour described in the binary | Port status |
|---|---|---|
| Hunter health and stamina | Wavy health and stamina strands, recoverable HP, heal fill, low-health shake, hit-wave flare, low/empty stamina colour and flash | Ported to `HunterHUD`; in-game scale validation still required |
| Quest timer | Remaining quest time shown as digits in place of the game's clock | Ported in HunterHUD from live sQuest ticks |
| Party list | Larger hunter names, dark outline, animated green HP strand, health marker and full-health track | Not ported; original party HUD draw data needs analysis |
| Status ailments | Poison/fire read from the party status icon; cold was explicitly not recognised yet | Not ported |
| Sharpness | Blade-like gauge, coloured moving fill, drop marker/chevrons, sharpening flash | Not ported |
| Weapon gauges | Long Sword spirit and Dual Blades demon gauge | Not ported |
| Valor gauges | Separate Great Sword / Dual Blades treatment | Not ported |
| Hunter Arts | Art name and thin gauge that glows when ready | Not ported |
| Item bar | Dark brown panel, cream rules and curls, selected-item highlight, animated lime selection treatment | Pouch frame and selected-slot atlas frame ported; native item data/text/input retained |
| Overhead item icon | Hexagonal rim and soft yellow/green glow while holding the item button | Not ported |
| Gathering notices | Item icon frame, name/quantity layout, animated yellow/lime entrance | Not ported |
| Centre notices | Dark strip, gold rules and diamond emblem; red treatment for fainting | Not ported |
| Subtitles | Palico/village/menu dialogue rendered as centred subtitles; Yes/No prompts remain in the old box | Not ported |
| Minimap | Round Wilds-style map and gathering list; explicitly experimental and Misty Peaks-only | Not ported |
| Debug views | HUDTestDebug raw-value panel and versioned draw/part dump diagnostics | Not ported |

Notable native debug labels include:

- `HUDTestDebug`
- `MHGU HUD Wilds v18 notice-text dump`
- `MHGU HUD Wilds v19 overhead-region pieces`
- `MHGU HUD Wilds v23 centre-popup dump`
- `MHGU HUD Wilds v32 part dump`

The binary also contains the credit string `Wilds HUD mod: Aiis & G`. The feature
descriptions and credits are treated as research evidence only; they are not permission
to redistribute the artwork or copied implementation.

## Relevant existing renderer architecture

The supplied APK's `huntaids_frame` disassembly recovers three 16-bit fields read through `weapon_hunter()`: offsets `+0x13D6`, `+0x13D8`, and `+0x13DA`. The APK's `HUDTestDebug` help labels the raw values as HP, red HP, and stamina. The port uses those hunter fields—not the monster status block—and validates them against the GU 0..150 range before publishing them to the overlay.

The current `gu-native` branch already has three useful foundations:

1. `runtime/hle/huntaids.c` reads large-monster HP, maximum HP, current zone and
   localized monster name from validated game structures. It publishes these through
   `HuntView`.
2. `runtime/hunt_overlay.cpp` draws the monster overlay with Dear ImGui over the
   presented game image. It already handles display aspect, clipping, placement,
   resizing, and avoiding the HUD/FPS plate.
3. `runtime/hud_parts.h` and `runtime/nvn/vulkan/exec.c` classify and reposition
   original HUD draw pieces. This is the foundation for later work on the actual hunter
   HUD rather than placing an unrelated static picture over the screen.

`runtime/hle/presence.c` still provides identity, HR, weapon type, and zone only. The new `HunterHUD` reader is separate: it calls the already validated `weapon_hunter()` helper, reads the three status halfwords recovered from the reference APK, and derives hit/heal timing from per-frame HP changes. The data reader and overlay integration are newly implemented in this branch. The Hunter HUD now uses selected regions from all four extracted atlases through the shared texture loader; the APK's native implementation code is not copied.

For party health, the binary description specifically says that the wavy lines are
derived from the game's own party bars. This points toward intercepting or reconstructing
the existing HUD draw data instead of assuming a player HP field offset.

## Implementation in this branch

The isolated slices are **Experimental thin monster bars** and **HunterHUD**. Their controls are available under **Graphics & Audio > Advanced** alongside the other settings retained from removed internal pages. HunterHUD reads and renders the local hunter's HP, recoverable red HP, stamina, heal flash, and damage hit-wave, now skinned with the four extracted atlas textures.

- New INI setting: `[Hunting Aids] ExperimentalMonsterBars = Off`.
- New live setting: `config_live_experimental_monster_bars()`.
- Default: Off. Existing HUD appearance and the existing `MonsterHealthBars` option
  remain unchanged unless explicitly enabled.
- When enabled, the HLE already uses the established large-monster HP/name data path.
- A procedural panel, animated wave line, HP endpoint and text are drawn in the
  existing overlay pass.
- The alternate renderer takes precedence over the existing monster-bar appearance
  while enabled.
- Classic and Wilds-style bars share the same position and size fields in the HUD
  layout. The touch-layout editor now recognises either toggle, so Wilds-style bars
  remain movable/resizable even when the classic bar toggle is off.
- The Wilds-style panel and end-cap emblem both have procedural fallbacks. The optional
  atlas path is used only when the private atlas bundle is supplied locally.
- No new game-memory address, image asset, texture file, mod asset or game-state write
  is introduced by this first slice.

The setting is intentionally separate from `MonsterHealthBars`. It can display the
alternate renderer on its own; turning it off restores the current behaviour.

## Additional reference feature identifiers

The reference APK also contains these HUD-related configuration identifiers in its
native string table:

`hunt.wbarlen`, `hunt.wsub`, `hunt.wsharp2`, `hunt.wparty`,
`hunt.wparty2`, `hunt.wilds`, `hunt.wnqty`, `hunt.wmap`,
`hunt.wstempty`, `hunt.wail`, `hunt.wnotice2`, `hunt.wmapzoom`,
`hunt.warts`, `hunt.wpartyhp`, `hunt.wstray`, `hunt.wpaint`,
`hunt.wcombat`, `hunt.whitwave`, `hunt.witems`, `hunt.wpopup`,
`hunt.wnotice`, `hunt.wnframe`, `hunt.wgather`, `hunt.wgauge`,
`hunt.wsharp`, `hunt.wgsvalor`, `hunt.witems2`, and `hunt.wwave2`.

These identifiers confirm that the reference build exposed more independent HUD
options than the current port. Their exact runtime data dependencies and draw-hook
conditions still need to be traced before equivalent settings are added here; adding
unwired toggles would create controls that appear to work but do nothing.

## Current UI placement and procedural fallback

All settings whose old internal pages are not present in the active menu have been
moved into **Graphics & Audio > Advanced**, while retaining their existing INI keys
and reset callbacks: Gathering, Quest Rewards, Comforts, Gameplay/Bonus Content,
Monster Health multipliers, and Hunting Aids. The removed Colour page is deliberately
not reintroduced.

The alternate monster renderer is labelled **Wilds-style monster health bars**.
Its frame and left emblem have procedural fallbacks. The Hunter HUD is also atlas-backed:
atlas 0 supplies its HP/stamina emblems, atlas 1 supplies the status-panel frame, atlas 2
supplies the tinted moving blade slash during a hit, and atlas 3 supplies impact arcs and
the low-stamina warning glow. All four atlas textures load lazily and retain procedural
fallbacks when a private build does not contain the PNG bundle.

## Capturing the next HUD trace

The in-game **Graphics & Audio > Advanced > Capture HUD trace** action requests the
existing one-frame `hudtrace` diagnostic and closes the settings page before the next
game frame. The resulting `log.txt` record includes HUD layers and quad positions,
draw/program information, viewport, scissor and texture state. Capture it while a quest
is active to map the remaining player-status, party, item, weapon-gauge and notice
pieces. The trace is diagnostic data only; it does not modify game memory.

## Next reverse-engineering stages

1. Recover the reference APK's hunter HP, recoverable HP, stamina, and timer readers.
   Validate pointer chains and ranges before using any offsets.
2. Trace the original party/status draw commands, then determine whether the party list
   can be replaced while retaining player/Palico ordering and the game's HP values.
3. Trace the renderer's item-bar, gathering-notice, subtitle, sharpness and weapon-gauge
   paths. Keep each component independently toggleable during development.
4. Implement an experimental HUD master switch only after the component data sources
   and the rules for hiding the original pieces are validated.
5. Profile the added draw work on Android, including 60/90 FPS and lower-end GPUs.

## Hunter HUD port details

- INI switch: `[Hunting Aids] HunterHUD = Off`; the visible control is under **Graphics & Audio > Advanced > Hunting aids**.
- Enabling it suppresses the original `HP_BARS` group and suppresses `HP_CLOCK` only while a validated live quest countdown is available. Weapon gauges, party plates, map, item bar and Hunter Arts remain native.
- The Hunter status overlay is anchored to `HP_BARS`, so it follows the existing HUD move/size/hidden editor state. It draws atlas-framed HP/stamina rows, atlas emblems, a travelling green HP strand, persistent red recoverable HP, transient grey heal fill, low-health shake, a damage-proportional hit-wave with a moving tinted blade mask and atlas impact arc, and an orange/red stamina strand with atlas low-stamina glow and an empty-state flash. When a valid in-quest countdown is available, the original `HP_CLOCK` group is hidden and an atlas-framed `MM:SS` timer is drawn in its existing HUD layout region.
- The reader is game-thread only and `HuntView` carries a snapshot to the renderer. `MHGU_HUNTER_HUD_LOG=1` logs raw values when they change for device-side validation.
- The current normalization ceiling is 150 for HP and stamina. The exact live scales with quests, meals and other modifiers still need device-side calibration before claiming pixel-perfect parity.

## Validation status

- APK archive and ELF inspected statically.
- Four embedded PNG payloads extracted and visually inspected in the analysis workspace.
- No APK code has been run.
- Source inspection confirms that either the classic or Wilds-style monster-bar setting activates the existing monster-data path and shared HUD-editor rectangle.
- The HunterHUD reader, atlas renderer, quest countdown, Advanced-page switch, live config publish, and original HP/stamina plus valid-clock draw suppression are implemented in this branch. The item-pouch atlas frame/selected-slot overlay is independently toggleable as `WildsItemBar`; native item icons, text, quantities and controls remain native. The additions have not yet been compiled or tested on a device.
- The user has not requested a build; no CI workflow has been triggered.

## Branch and asset boundary

This work is isolated on `hud-hud`, based on commit
`6bc1d0c9bd5940a1ebf6e6258e039fadd6e40259`. The MoveSync branch is not modified.

The repository is public. This branch is therefore publicly viewable even though the
user does not intend to release an app with this feature. To avoid redistributing
third-party material, reference APK artwork and extracted atlases are intentionally
excluded. The implementation in this branch is an original procedural renderer, not a
copy of the reference artwork.

## Confirmed asset loading and GPU upload path

The ARM64 disassembly contains four separate lazy-load paths for the four embedded PNGs.
Each loader has its own loaded/failed flags and a cached texture pointer; it does not parse
or upload the PNG on every frame.

| Atlas | Embedded address | PNG byte length | Validated dimensions | Loader call site |
|---|---:|---:|---:|---:|
| Icon and numeral atlas | `0x019329e4` | `0x3d536` (251,190) | 1024 × 512 | `0x1e29f2c` |
| Frame / panel atlas | `0x019713a0` | `0x1f5af` (128,431) | 512 × 512 | `0x1e50cf8` |
| Blade / alpha-mask atlas | `0x019909d4` | `0xb4ef` (46,319) | 512 × 1024 | `0x1e407f0` |
| Weapon-gauge effects atlas | `0x0199c498` | `0x2095b` (133,467) | 512 × 512 | `0x1e6c634` |

The call sites show this sequence:

1. Pass the pointer to the PNG bytes and its exact byte length to
   `SDL_IOFromConstMem`.
2. Decode the in-memory stream with `SDL_LoadSurface_IO`.
3. Convert the decoded surface to the app's 32-bit RGBA-compatible pixel format with
   `SDL_ConvertSurface`.
4. Destroy the original decoded surface and verify the converted width and height against
   the atlas-specific dimensions above. A dimension mismatch marks that atlas load as
   failed; it is not treated as a valid texture.
5. Allocate the app's texture-data object, create its pixel buffer for the surface's
   width and height, then copy each row from the SDL surface into the tightly packed
   four-byte-per-pixel buffer.
6. Destroy the temporary SDL surface, pass the ImGui texture data through the app's
   texture-creation/registration helper, and retain the resulting texture pointer in
   static state.
7. The drawing path selects rectangles from the atlas and submits textured quads with
   UV coordinates. It does not draw the whole atlas as a single picture.

This matches the current port's supported texture route in
`runtime/touch.cpp`: `SDL_LoadSurface_IO` → `SDL_ConvertSurface(...,
SDL_PIXELFORMAT_RGBA32)` → `IM_NEW(ImTextureData)` → `Create(ImTextureFormat_RGBA32,
w, h)` → row-wise pixel copy → `ImGui::RegisterUserTexture` → drawing through
`ImDrawList::AddImage(t->GetTexRef(), ...)`.

The port already has the matching retirement mechanism:
`overlay_retire_texture` defers destruction until render snapshots and frames in flight
no longer reference a user texture. A Wilds atlas implementation should use that lifecycle
rather than directly deleting a registered texture.

### Atlas content and safe sprite selection

The PNGs were inspected on a dark checker/composite background so their transparent
pixels and alpha-only portions are visible.

- Atlas 0 contains the numbered glyphs and small colored game symbols. It is suitable
  for item/gather icons and the numeral glyphs only where the original region mapping
  confirms the intended sprite.
- Atlas 1 contains UI framing: decorative emblems, a diamond frame, thin rules, and
  brown/green panels. Several of its ornaments are split into separate alpha components,
  so the sprite manifest must allow a sprite to use a rectangular region containing
  multiple separated components.
- Atlas 2 is predominantly white/alpha mask artwork with several blade-shaped and
  curved variants. It is not an ordinary colored icon atlas; its intended use depends on
  draw tint, clipping, fill direction, and the exact UV region. The reference build uses
  it as part of animated HUD geometry, not as a full-screen image.
- Atlas 3 contains warm red/orange curved gauge effects, a blade/weapon-gauge motif,
  and smaller coloured orb-like parts. The reference binary has time-varying geometry
  and thresholds around its renderer, so preserving the alpha channel and using the
  intended atlas regions matters.

The four atlas PNG payloads total 559,407 bytes. They account for only a small portion of
the APK's size delta. The native code, shader and pipeline data, other libraries, and
other bundled files account for the remainder.

### Porting rules

- Keep these four textures separate. Do not combine them into one mega-atlas; their
  coordinate systems and transparency semantics differ.
- Keep all source rectangles in pixel coordinates in a manifest, then derive normalized
  UVs from the actual texture dimensions at draw time. This avoids hardcoding UV values
  that silently become wrong after an atlas is repacked.
- Use `GetTexRef()` plus `AddImage` / `AddImageQuad` in the overlay background draw
  list. Use per-draw tint/alpha for mask-only or monochrome sprites.
- For animated bars and gauges, keep state (phase, fill, damage/recovery) separate from
  texture upload. Advance animation values per frame and render only the required quad
  regions.
- Load each atlas lazily once, retain it while the feature is enabled, and retire it
  through `overlay_retire_texture` during shutdown or explicit unloading.
- Do not attempt to read these assets from a game's RomFS path. In the reference APK
  they are compiled into `libmain.so` as in-memory PNG byte arrays and loaded from
  constant memory.

### Public/private asset boundary

The four source atlas PNGs are present under `private_assets/wilds_hud/` on `hud-hud`. The native build script reads that folder and generates the ignored `runtime/wilds_hud_atlas_embedded.inc` before compilation. The MoveSync branch is not modified.

## Atlas-backed renderer added to this branch

The experimental monster-bar renderer now has an atlas texture path in addition to its
procedural fallback.

- `runtime/wilds_hud_atlas.cpp` is the shared atlas loader and sprite renderer.
- `runtime/wilds_hud_atlas.h` defines the four atlas indices and the pixel-rectangle /
  nine-slice drawing functions.
- `runtime/hunt_overlay.cpp` uses atlas 1's green panel for a healthy monster bar and
  its brown panel for a low-health or out-of-zone bar. The diamond frame is drawn as a
  small left-end ornament.
- The green panel is the atlas rectangle `(358,327)-(472,441)`; the brown panel is
  `(229,329)-(339,439)`; the diamond frame is `(5,161)-(157,313)`. These are pixel
  rectangles in atlas 1 (512 × 512), not normalized UV coordinates.
- The nine-slice renderer preserves the panel's corners and stretches its centre so
  the panel can fit a wide HP bar without distorting the corner ornaments.
- If the embedded asset include is absent, the texture loader reports that once and the
  existing procedural panel renderer remains active. No missing-file crash or game-data
  write is introduced.

### Private asset bundle build path

The four original PNG files are expected in a source-only folder (outside Android's packaged assets) at:

```text
private_assets/wilds_hud/
  atlas_0_icons_numerals.png
  atlas_1_frames_panels.png
  atlas_2_blade_masks.png
  atlas_3_weapon_gauges.png
```

Before native compilation, `native/build_native.sh` checks that all four files exist
and calls `tools/embed_wilds_hud_atlases.py`. The script validates the PNG signature,
IHDR dimensions and size bounds, then emits
`runtime/wilds_hud_atlas_embedded.inc`. That generated include contains the exact PNG
bytes as static C++ arrays. It is ignored by Git and is regenerated for each build from
the private PNG inputs.

The runtime loader follows the reference app's sequence: in-memory SDL stream, PNG
surface decode, RGBA32 conversion, exact dimension validation, row-wise copy into
`ImTextureData`, user-texture registration, and lazy reuse. The overlay's deferred
retirement API is used when textures are released, avoiding immediate destruction
while the render snapshot or frames in flight might still reference them.

The loader currently uploads an atlas only when a renderer first requests it. The HunterHUD
path requests atlas 0 for its status emblems, atlas 1 for the nine-slice panel, atlas 2
for the transient hit slash, and atlas 3 for impact/low-stamina effects. The monster-bar
path also requests atlas 1. Each requested texture is cached after its first upload, so
PNG decoding and GPU registration are not repeated every frame.

### Why the PNGs are not in this public branch

The source repository is public. The four PNGs are therefore supplied separately in
the atlas ZIP, not committed to this branch. Deleting a public branch later cannot
guarantee deletion of objects already fetched, forked or cached. The PNGs should be
copied to the private repository before they are added to its
`private_assets/wilds_hud/` folder. The source and build integration in
this branch are ready for that private asset bundle.


## Hunter HUD atlas integration update

The Hunter HUD renderer now consumes all four atlas textures when the relevant state is visible:

- **Atlas 0 — icons/numerals:** small reference emblems beside the HP and stamina labels.
- **Atlas 1 — frames/panels:** nine-sliced green panel at normal health and brown panel at low health.
- **Atlas 2 — blade masks:** a tinted blade-shaped slash that travels across the HP strand during the hit-wave window.
- **Atlas 3 — weapon gauges:** severity-selected orange/red impact arcs during a hit and a pulsing warm arc at low stamina.

The four source PNGs are present in `private_assets/wilds_hud/` on this branch. The build script embeds them into `runtime/wilds_hud_atlas_embedded.inc`; the texture loader uploads each atlas lazily and caches it. This source update was not compiled or run here; device-side visual fit and GPU cost still require the user's build/test pass.


## Quest timer and item pouch box port

- The quest timer reads the active `sQuest` pointer at `main + 0x0188AD90`, validates phase `+0x50 == 2`, and reads remaining ticks at `+0x1C`. Ticks are 1/60-second units; the display rounds up to the next second. The original `HP_CLOCK` group is suppressed only while HunterHUD is enabled and the timer snapshot is valid; otherwise the game's clock remains visible.
- The item pouch reads the local hunter's selected slot at `+0x3298`, turn animation flags at `+0x253C`, and expanded-bar bit at `+0x2770`. Atlas 1 supplies the dark brown pouch frame, lime selected-slot frame, and (when expanded) a dark lower band with the cream rule and two knot ornaments. The game's item icons, names, quantities, selection logic, item-use logic and touch controls remain in the native draw/input path.
- New setting: `[Hunting Aids] WildsItemBar = Off`. The pouch frame can be enabled independently of HunterHUD. `HunterHUD = On` also replaces the in-quest clock when its live countdown is valid.
- This source update has not been compiled or tested on a device in this session.
