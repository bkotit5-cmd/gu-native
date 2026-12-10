# Logging Guide

This guide explains what the Android app writes to its shared \`log.txt\`, what remains available with **Detailed Log off**, and what additional diagnostics are collected when **Detailed Log is on**.

## 1. Two layers of logging

The app uses two complementary layers:

- **Normal log** is always active. It records the session's important state transitions, startup information, effective settings, load results, important operational failures and fatal conditions. Nonfatal runtime-optimization diagnostics—such as texture descriptor mismatch/skip details, allocator-slot failure context and GPU pass timings—are routed to Detailed Log instead.
- **Detailed Log** is opt-in and off by default. It adds sampled subsystem summaries and event-level traces for diagnosing performance, rendering, texture, input, audio and multiplayer problems. It does not replace the normal log.

Detailed Log is a logging switch, not a graphics or performance feature. It does not enable FSR, ReShade, BC texture decoding, write-watch or another subsystem by itself. It also does not change allocator decisions, descriptor-cache behavior or renderer return values.

The exact records depend on the active device, driver, renderer, game scene and enabled features. A subsystem that is not active may have no entries in a session.

MoveSync has its own **MoveSync Log** switch by design. Packet/fingerprint diagnostics are opt-in through that separate switch (or `MHGU_LOG_MOVESYNC=1`) and do not turn on Detailed Log. The local fingerprint's component breakdown is cached at startup, including each loaded Forge NRO filename and hash, so turning MoveSync Log on later prints the cached hashes without rescanning mod files during gameplay. Unsupported peer protocol versions are reported once per peer session rather than once per HELLO packet. This is a separate, explicit diagnostic channel—not an always-on normal-log trace. Fatal application/renderer errors continue to use the normal log regardless of diagnostic switches.

## 2. Normal log: what remains available

The following information remains in \`log.txt\` when Detailed Log is disabled.

| Category | Normal-log contents |
| --- | --- |
| **App and session** | App/runtime version, session-relative timestamps, startup milestones and important Android/device identification. |
| **Device and Vulkan startup** | Vulkan instance/device/driver initialization, required capability checks, selected device information and important initialization failures. |
| **Effective configuration** | Settings that differ from defaults, important effective renderer/configuration choices and configuration changes made during the session. The log also states whether Detailed Log was enabled. |
| **Game files and loading** | Game-file verification outcomes, loader/module initialization, mod and plugin load results, and important file-open or content-loading failures. |
| **Graphics failures** | Important Vulkan submission/device-loss messages, shader translation or pipeline failures, unsupported operations and other renderer errors. |
| **Texture errors** | Fatal texture creation/upload failures and fatal renderer errors remain in the normal log. Nonfatal texture-view/type mismatch context, skipped stale/unverified descriptor warnings and texture descriptor allocator-slot diagnostics are emitted only with Detailed Log. |
| **Controls and devices** | Controller connection/removal and selection, unmapped controller warnings, important Android input setup failures, gyro state changes and touch/control setup errors. Normal logging does not dump every button or axis sample. |
| **Audio availability** | Audio renderer/device initialization and output-open failures, plus important audio lifecycle errors. High-volume voice/mix traces and periodic audio profiling are detailed diagnostics. |
| **Multiplayer state** | Host/client network creation and destruction, room join/leave/refusal, hub discovery/connection status, UDP/TCP fallback and crossplay state changes. |
| **System operations** | Important import, save, verification and file-operation results or errors, plus fatal/crash information when available. |

Normal logging is intended to answer questions such as: *Did the app start? Which renderer/device was selected? Did the game or mod load? Did the controller connect? Was a room joined? What important warning or error occurred?*

It is not intended to record every frame, button transition, network packet, texture operation or audio voice update.

## 3. Detailed Log: additional diagnostic data

Enable Detailed Log when investigating a problem. The following categories are routed to the detailed layer.

| Subsystem | Additional information recorded |
| --- | --- |
| **RAM, memory and Android performance** | Sampled resident/process memory and memory-map information, system memory context, frame-work timing, ADPF/performance-hint activity, efficient-core decisions and related performance summaries. Error-side memory context is also available when the detailed layer is enabled. |
| **Renderer and frame timing** | Periodic renderer summaries, frame-interval distributions (including p50/p90/p99, longest interval and slow-frame counts), Vulkan interval counters, CPU-side GPU wait time, draw/dispatch activity, upload activity and supported GPU timestamp profiling. The one-frame `[gpuprof]` capture is available only while Detailed Log is enabled. |
| **Texture and BC/ASTC handling** | Texture hashing/write-watch activity, upload and decode profiling, BC1–BC5 compute-decoder path, CPU fallback reasons and timings, per-mip information, compressed/output byte totals, ASTC CPU-decode interval summaries, other CPU fallback details and decoded CPU-cache hit/miss/eviction statistics. BC GPU timings appear only when the queue supports timestamps. |
| **NVN texture/sampler slots** | Allocation/free counts, lock contention and wait information, slot-preservation summaries, descriptor registration and resource-liveness observations. |
| **Texture slot lifecycle trace** | Exact guest pool and slot-index correlation for allocation, descriptor registration/overwrite, texture finalization, free and reclaim events. Records include event sequence, uptime, bitmap state, descriptor/resource pointers and texture metadata where known. |
| **FSR and upscaler internals** | FSR initialization and capability decisions, selected upscaler, render/output extents, per-frame path selection, history resets, camera/object motion-vector checks, animated-surface work, screenshot/reward handling and fallback reasons. |
| **ReShade internals** | Preset/effect and texture resolution, shader/pass/technique metadata, scene colour/depth binding, resource allocation, stencil/target state, external texture decode/upload, dispatch configuration and detailed failure reasons. |
| **Audio and audio renderer** | Requested Android sample-frame hint and actual device period, queue target/latency, mixed-frame and queue statistics, audio trace summaries, renderer/voice/mix/splitter profiling and selected internal timing checks. |
| **Input, touch and controller detail** | Aggregated emulated-HID changes, menu-pad/d-pad routing, detailed controller button/axis reports, Android input-loop polling summaries, controller dispatch and focus/gyro diagnostic events. |
| **Multiplayer and room telemetry** | LDN packet/throughput summaries, crossplay backend state and event-level RPC/chat diagnostics. Some crossplay detail records can include the outgoing chat speaker and text; review the log before sharing it publicly. |
| **Asset and file profiling** | Where enabled by the corresponding profiler, main-RomFS open/read summaries, source labels (base game/mod), read counts, bytes and accumulated/longest open/read times. Failed guest file opens can include the guest-visible virtual path, mode and error code—not the host-private app path. |
| **Runtime performance profilers** | Detailed JIT/dispatch/Forge-plugin measurements, frame-hitch and high-FPS attack-window summaries, and other subsystem counters when the relevant profiler and feature are active. |
| **Native Local Play lag compensation** | Reports queued/applied/discarded, queue pressure, malformed-report counts, validation/trust checks and owner/peer readiness decisions. |
| **Android input/import/save diagnostics** | Detailed input activity and event-based import-picker, save-journal or file-operation diagnostics where those paths emit detailed records. |

### Sampling and event timing

Not every Detailed Log entry is emitted at the same interval:

- Most periodic subsystem summaries use a window of roughly **10 seconds**.
- The Vulkan interval summary is approximately **2 seconds**.
- The Android input-loop summary is approximately **60 seconds**.
- Emulated HID state changes are aggregated over roughly **1 second** and are emitted only when changes occurred.
- Audio includes longer-window totals (for example, a 60-second summary) as well as event-driven trace records.
- Allocation, error, state-change and resource-lifecycle records are event-driven rather than periodic.

Some records appear only while a subsystem is active. Missing records do not automatically mean a subsystem is broken; the feature may not have been used during that interval, or the device may not expose the capability being measured.

## 4. Texture Slot Mismatch: collecting a useful trace

The compact texture-view mismatch is visible in the normal log. The more useful evidence is the Detailed Log lifecycle trace.

For a complete trace:

1. Enable **Detailed Log before launching/loading the game resources**. For a hunt-related reproduction, enable it before entering the hunt.
2. Reproduce the texture issue until the mismatch occurs.
3. Use **Share log** from the app's System page and preserve the lines around the mismatch, including earlier \`[texslot-life]\` records.
4. Include the approximate time, scene and steps that triggered the issue.

Important lifecycle event names:

| Event | Meaning |
| --- | --- |
| \`CREATE\` | A texture resource was created and assigned a diagnostic texture ID. |
| \`REGISTER\` | A descriptor entry was registered for a guest pool and slot. The record includes the resource identity and texture metadata when available. |
| \`descriptor overwrite observation\` | The descriptor entry changed. An overwrite by itself does **not** prove that two live resources collided. |
| \`ALLOC_RETURN\` | The slot allocator returned a slot; the record captures the relevant bitmap bit state. |
| \`FINALIZE\` | A texture was finalized; the trace records its identity and whether liveness could be determined. |
| \`FREE_BEGIN\` / \`FREE_RETURN\` | The free path began and returned, with the slot bitmap state and known registration/finalization context. |
| \`RECLAIM\` | The existing keep-live path observed a bit transition while preserving a descriptor entry under its current rule. |

When comparing records, correlate **the same pool and exact slot index**, then follow the event sequence and bitmap transitions. A prior-live flag, a descriptor overwrite, matching aggregate counts or a range of slot numbers is context—not proof of a collision.

**Capture timing matters:** lifecycle history created before Detailed Log was enabled may be incomplete. The log explicitly reports when lifecycle capture starts and warns that earlier objects/registrations may not have history. A trace enabled only after the game or hunt has loaded may therefore be insufficient to prove the slot's earlier history.

The Detailed Log lifecycle trace itself remains observational: it records existing lifecycle and bitmap state without changing allocator output or descriptor allocation. A nonfatal texture allocator failure is now recorded as a bounded `[texslots:error]` warning only when Detailed Log is active. It includes bitmap occupancy, search cursor, number of live slots preserved, requested texture address and thread; it is evidence for investigation, not proof that descriptor exhaustion is the root cause. If the failure later causes a fatal application or renderer error, that fatal condition remains in the normal log. The live-slot sweep now examines the full 8,192-bit texture bitmap and treats unknown/in-progress descriptor entries as occupied; a null pointer snapshot alone is no longer taken as proof that a slot can be reused. Separately, the renderer validates descriptor generation/liveness before dereferencing a texture entry; see the safety note below.

### Renderer descriptor-lifetime safety

The Vulkan command path reads texture descriptors under the same backend lock used by descriptor registration and texture finalization. Finalization keeps that lock from marking the texture dead through backend-resource destruction and freeing the host object. Descriptor fields (texture pointer, generation ID and view) are published as one sequence so lock-free allocator auditing can reject an update in progress.

Before a Vulkan draw dereferences a registered texture, it checks the descriptor generation against the independent texture-liveness table. A confirmed-finalized or unverified entry is not dereferenced; the renderer binds its existing 1×1 black dummy view and emits a bounded `[vk] skipped texture descriptor` diagnostic only with Detailed Log enabled. The texture type-mismatch trace is also Detailed Log-only. A small thread-local positive cache is invalidated by a global liveness epoch when texture state changes, avoiding a full liveness-table lookup on repeated binds.

This is a use-after-finalize safety guard, not proof that the black-world issue is fixed. It does not reinterpret a 2D image as a cubemap, repair a wrong shader handle, or solve bitmap allocator exhaustion. For example, `want=3 have=1` denotes a cube texture requested by the shader but a 2D Vulkan image view supplied by the descriptor; the cause of that mismatch still needs a complete trace from before the hunt loads.

**Validation status:** source-level change only. Android/Mali and Windows runtime tests, long-session stability, descriptor exhaustion and black-world reproduction remain required. No build is implied by this documentation.

## 5. What Detailed Log does not guarantee

- It does not guarantee that every subsystem produced data during the session.
- It does not make an unsupported Vulkan capability available.
- It does not force BC textures onto the GPU compute path or change the game's texture format.
- It does not prove that a shader, depth capture or HUD-protection path is visually correct merely because setup/pass records exist.
- It is not a benchmark by itself. Compare repeatable scenes and actual frame/CPU/GPU measurements rather than treating a single counter as a performance conclusion.
- It cannot reconstruct lifecycle events that occurred before its capture was enabled.

## 6. Privacy and log sharing

Review \`log.txt\` before posting it publicly. Depending on the session, normal or detailed records can include device/app version information, guest-visible file paths, controller/device names, room/player names, network addresses, and—when crossplay chat tracing is active—outgoing chat text. Detailed records can also expose internal resource pointers, dimensions, formats and timing data.

The diagnostic code is designed not to print credentials or host-private app filesystem paths. Nevertheless, treat a full session log as diagnostic data rather than as a public-safe report.

## 7. Recommended report contents

When submitting a bug report, include:

- App version/build and Android device/GPU driver information.
- Whether Detailed Log was enabled, and whether it was enabled before the game/hunt loaded.
- Exact reproduction steps and approximate session time.
- The complete \`log.txt\`, not only the final error line.
- Whether the issue is repeatable and whether it occurs with the same renderer/mods/settings.

For texture-slot mismatch, retain the earliest \`[texslot-life]\` records from startup through the mismatch. For performance problems, include a repeatable scene and note the selected frame-rate/render-scale/upscaler settings.
