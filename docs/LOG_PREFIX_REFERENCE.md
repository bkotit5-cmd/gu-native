# Log Prefix Reference

This is a quick reference for prefixes commonly found in \`log.txt\`. A prefix is a subsystem label, **not** a universal log level: the same prefix can have normal status/error lines and Detailed Log-only profiling lines.

Legend:

- **Normal** — important status or failure records remain when Detailed Log is off.
- **Detailed** — emitted through the opt-in detailed logger.
- **Mixed** — both normal and detailed records use this prefix.
- **On demand** — appears only when a developer/debug action or the corresponding feature is invoked.

## App, settings and performance

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[app]\` | Normal | App/runtime identity, build and session startup context. |
| \`[diag]\` | Normal | Diagnostic state, including whether Detailed Log is enabled. |
| \`[settings]\` | Normal | Effective settings and settings that differ from defaults. |
| \`[perf]\` | Mixed | Performance configuration/status in normal logging; sampled frame, Android performance-hint and subsystem profiling in Detailed Log. |
| \`[mem]\` | Detailed | Process memory maps, resident-memory snapshots and memory context collected for profiling/error diagnosis. |

## Vulkan, shaders and textures

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[vk]\` | Mixed | Vulkan device/renderer status and important failures; Detailed Log adds interval, capability, texture/BC and resource diagnostics. |
| \`[compute]\` | Normal / event | Compute-shader translation and pipeline failures or capability problems. |
| \`[shader]\` | Mixed | Shader selection, translation/compilation and important renderer state; ReShade/FSR internals are detailed diagnostics. |
| \`[shader][reshade]\` | Detailed | ReShade resource, target, pass, technique, depth, external-texture and execution diagnostics. |
| \`[fsr]\` | Detailed | FSR/upscaler setup, frame routing, motion vectors, history, fallbacks and related profiling. |
| \`[tex]\` | Mixed / Detailed | Fatal or important texture backend errors remain normal; nonfatal view-type mismatch context and ASTC CPU-decode interval summaries are Detailed Log-only. |
| \`[tex-cache]\` | Detailed | CPU-decoded texture cache configuration and hit/miss/eviction/resident-memory summaries. |
| `[texslots:error]` | Detailed | Nonfatal texture descriptor allocation failures with bitmap occupancy and search-cursor context. Fatal application/renderer errors remain in the normal log. |
| \`[texslots]\` | Detailed | NVN descriptor-slot allocation/free summaries, lock contention and slot-preservation information. |
| \`[texslot-life]\` | Detailed | Per-event texture-slot lifecycle history: create/register/overwrite/finalize/allocate/free/reclaim. |
| `[movesync]` | Detailed / MoveSync Log | Nonfatal setup/fingerprint status uses Detailed Log when active; packet, handshake, TX/RX, wait, apply and rejection traces use the separate MoveSync Log opt-in (`MHGU_LOG_MOVESYNC=1` override). With both switches Off, these diagnostics do not enter the always-on normal log. |
| \`[vk-texlabel]\` | Detailed | Texture resource labels and identifying metadata when labels change. |
| \`[vk-texbind]\` | Detailed | Bounded texture-binding trace used to investigate descriptor and shader resource bindings. |
| \`[ww]\` | Detailed | Texture write-watch verification, reported/missed page writes and hash-check results. |

## Audio

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[audio]\` | Mixed | Important audio device/stream status or errors; Detailed Log adds device-period, queue and output statistics. |
| \`[atrace]\` | Detailed | Audio trace activity, update gaps, buffer/sample counts and timing summaries. |
| \`[audren]\` | Mixed | Audio renderer/voice/mix/splitter details. Internal profiling is gated by Detailed Log; important initialization failures remain normal. |
| \`[audout]\` | Mixed / event | Audio output lifecycle and command records; high-volume internal output tracing depends on the diagnostic path. |

## Input, touch and text entry

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[input]\` | Mixed | Controller and input setup/status; Detailed Log adds HID, d-pad/menu-pad routing and polling summaries. |
| \`[control]\` | Normal / on demand | Touch/control mapping, scripted input and relevant control errors. |
| \`[paddebug]\` | Detailed | Per-button and per-axis controller diagnostics. |
| \`[gyro]\` | Normal | Gyro aiming enabled/disabled state. |
| \`[textinput]\` | Detailed | Text-entry and Android keyboard diagnostic events. |

## Multiplayer

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[ldn]\` | Mixed | Room/host/client/hub/crossplay state and important network errors; Detailed Log adds packet and backend telemetry. |
| \`[xplay]\` | Mixed | Crossplay state and important send errors; Detailed Log adds RPC and outgoing chat trace details. |

## HUD, capture and profiling

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[hud]\` | On demand / Mixed | HUD draw/layout and pass information when a HUD trace or related diagnostic is active. |
| \`[dump]\` | On demand | Render-pass/texture dump diagnostics when a capture/dump action is requested. |
| \`[gpuprof]\` | Detailed / on demand | One-frame GPU timestamp profile for Vulkan guest passes, selected internal operations and ReShade graphics/compute technique passes; request is accepted only while Detailed Log is enabled. |
| \`[vk-pass-order]\` | On demand / Detailed | One-frame Vulkan pass-order trace when that trace is armed or Detailed Log capture requests it. |

## Runtime and developer diagnostics

| Prefix | Layer | Meaning |
| --- | --- | --- |
| \`[watch]\` | On demand | Function/watch instrumentation requested by a developer or debug command. |
| \`[readwatch]\` | On demand | Read-watch instrumentation and lookup results. |
| \`[memsave]\` | On demand | Guest-memory save/dump operation and its result. |
| \`[find]\` | On demand | Result of an explicit memory-search command. |
| \`[poke]\` | On demand | Result of an explicit guest-memory write command. |
| \`[plpos]\` | On demand | Player-position diagnostic requested through a debug command. |

## Reading a log correctly

1. Start with the first \`[app]\`, \`[diag]\` and \`[settings]\` lines to identify the build, session and effective configuration.
2. Read normal warnings/errors around the time the issue occurred.
3. With Detailed Log enabled, use the subsystem prefix to find surrounding samples and event traces—not just the final error line.
4. Remember that the same prefix may contain both normal and detailed records. For example, \`[ldn]\` connection state is normal, while its packet telemetry is detailed.
5. Timestamps are session-relative. Use the nearest timestamp and event sequence to correlate subsystems.

For the full distinction between normal and Detailed Log, sampling intervals, privacy considerations and texture-slot lifecycle interpretation, see [Logging Guide](LOGGING_GUIDE.md).
