# Changelog

## 1.2 — 2026-12-24

### Hunt HUD
- Added the native in-hunt monster health-bar overlay with monster names and health percentages.
- Added per-monster hunt tracking and embedded bar artwork; the HUD is drawn through the native ImGui overlay.

### Runtime, performance and multiplayer
- Includes the accumulated runtime, Vulkan rendering, Android performance-monitoring and settings improvements from `next-hud-gg`.
- Includes Local Play networking updates and the part-sync subsystem.
- Removes the legacy MoveSync subsystem and its documentation.

### Build and validation
- App version updated to 1.2 (Android versionCode 21).
- Debug/release APK builds and on-device validation have not been run for this version. GitHub Actions workflows remain manual.

## 1.0.1.5 — 2026-12-04

### ReShade Build 2 and HUD protection

- Added the opt-in pre-HUD ReShade path for both colour-only and depth-dependent effects.
- Added scene-depth pairing for pre-HUD execution so compatible depth effects, including ADOF/DOF, can run before later HUD draws.
- Kept the pre-HUD depth lookup non-consuming until the colour/depth pair is validated, preserving the normal presentation fallback when pre-HUD setup cannot start.
- Prevented a second ReShade execution at presentation after the pre-HUD executor has started, avoiding duplicate FRAMECOUNT and persistent effect-state updates in the same frame.
- Added diagnostics for pre-HUD depth pairing, depth-technique execution/skips/failures, and pre-HUD fallback reasons.
- Added Full Purple and qUINT ADOF HUD-protection example presets and expanded the root README and ReShade user guide with preset-authoring and troubleshooting instructions.

### Compatibility notes

- HUD protection remains opt-in and is off by default.
- The pre-HUD path requires FSR and the PS1 colour filter to be disabled. Frame generation and HDR10 presentation bypass the native ReShade executor and should remain disabled while validating this path.
- If pre-HUD setup fails before ReShade execution starts, that frame may use the ordinary present-time path, where the presented image can already contain the HUD.
- Depth-dependent effects still require a valid scene-depth attachment; unavailable depth causes those techniques to be skipped rather than supplied with fabricated depth.

### Build and validation

- Version metadata updated to 1.0.1.5 (versionCode 20).
- APK release build and on-device validation are pending; this version bump did not trigger a GitHub Actions build.

## 1.0.1.4 — 2026-11-27

### Memory layout and diagnostics

- Expanded the Forge plugin image region from 12 MiB to 50 MiB.
- Kept the existing 1 MiB trampoline region and 1 MiB Forge-stub region.
- Rebalanced the fixed guest address-space span before the game's heap: HLE Heap is now 26 MiB, with HEAP_BASE unchanged at 0x08000000.
- Derived the plugin, trampoline, stub and HLE boundaries from shared layout macros and added a compile-time minimum-size guard.
- Added plugin-region usage/free-space and HLE-heap startup usage logs.
- Improved the HLE heap-exhaustion message to report used capacity and configured limit.

### Build and validation

- Android Release build and on-device runtime validation have not yet been performed for this version.
