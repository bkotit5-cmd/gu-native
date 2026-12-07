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

**No extracted image or atlas from the reference APK is copied into this branch.**
The initial renderer uses original procedural shapes and lines only.

## HUD features identified from native strings and code paths

The binary contains explicit configuration names, debug labels, and descriptions for
these components:

| Component | Evidence / behaviour described in the binary | Port status |
|---|---|---|
| Hunter health and stamina | Wavy health and stamina strands, recoverable HP, heal fill, low-health shake, hit-wave flare, low/empty stamina colour and flash | Not ported; HP/stamina source offsets still need validation |
| Quest timer | Remaining quest time shown as digits in place of the game's clock | Not ported |
| Party list | Larger hunter names, dark outline, animated green HP strand, health marker and full-health track | Not ported; original party HUD draw data needs analysis |
| Status ailments | Poison/fire read from the party status icon; cold was explicitly not recognised yet | Not ported |
| Sharpness | Blade-like gauge, coloured moving fill, drop marker/chevrons, sharpening flash | Not ported |
| Weapon gauges | Long Sword spirit and Dual Blades demon gauge | Not ported |
| Valor gauges | Separate Great Sword / Dual Blades treatment | Not ported |
| Hunter Arts | Art name and thin gauge that glows when ready | Not ported |
| Item bar | Dark brown panel, cream rules and curls, selected-item highlight, animated lime selection treatment | Not ported |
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

The existing code does **not** expose a validated hunter HP/stamina reader in the same
way it exposes monster HP. `runtime/hle/presence.c` provides player name, HR, weapon
type, and zone, but not the hunter's health and stamina values. The reference APK's
debug description says its test panel reads HP, red HP, stamina and time; the actual
field offsets and update semantics have not yet been recovered with enough confidence
to reuse them.

For party health, the binary description specifically says that the wavy lines are
derived from the game's own party bars. This points toward intercepting or reconstructing
the existing HUD draw data instead of assuming a player HP field offset.

## Implementation in this branch

The first isolated slice is **Experimental thin monster bars**.

- New INI setting: `[Hunting Aids] ExperimentalMonsterBars = Off`.
- New live setting: `config_live_experimental_monster_bars()`.
- Default: Off. Existing HUD appearance and the existing `MonsterHealthBars` option
  remain unchanged unless explicitly enabled.
- When enabled, the HLE already uses the established large-monster HP/name data path.
- A procedural panel, animated wave line, HP endpoint and text are drawn in the
  existing overlay pass.
- The alternate renderer takes precedence over the existing monster-bar appearance
  while enabled.
- No new game-memory address, image asset, texture file, mod asset or game-state write
  is introduced by this first slice.

The setting is intentionally separate from `MonsterHealthBars`. It can display the
alternate renderer on its own; turning it off restores the current behaviour.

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

## Validation status

- APK archive and ELF inspected statically.
- Four embedded PNG payloads extracted and visually inspected in the analysis workspace.
- No APK code has been run.
- The new branch code has not yet been compiled or tested on a device.
- The user has not requested a build; no CI workflow has been triggered.

## Branch and asset boundary

This work is isolated on `feature/wilds-style-hud`, based on commit
`6bc1d0c9bd5940a1ebf6e6258e039fadd6e40259`. The MoveSync branch is not modified.

The repository is public. This branch is therefore publicly viewable even though the
user does not intend to release an app with this feature. To avoid redistributing
third-party material, reference APK artwork and extracted atlases are intentionally
excluded. The implementation in this branch is an original procedural renderer, not a
copy of the reference artwork.
