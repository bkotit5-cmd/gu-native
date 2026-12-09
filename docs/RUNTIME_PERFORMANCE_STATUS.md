# Runtime Performance Optimization — Status and Validation

**Snapshot:** 10 December 2026  
**Repository:** `bkotit5-cmd/gu-native`  
**Branch:** `feature/runtime-performance-optimization`  
**Package:** `com.abc.mhgu.recomp`

This records source inspection and changes present on this branch. Source edits, source checks, builds and runtime tests are separate validation stages. Code changes alone do not establish a fix.

## Branch and commits

The branch retains the two earlier texture-lifecycle commits, in order:

- `49f67cd2e4bc5e31af6355a7a4b0a0b4fb8e0a65` — Fix stale NVN texture descriptor slot retention.
- `f490d10d7f70341bef8d0638846909afd0889d76` — Limit texture lifecycle metadata to Detailed Log.

Additional commits in parent order:

- `234d57f045c76b38fb310ae1ebf50015c838ea25` — Guard Vulkan texture bindings against finalized descriptors.
- `1137a14c2727bcaf2e3d64f7f154069852f3554b` — Respect MoveSync Log for fingerprint detail output.
- `7a07bbddb604e35c363e41c5d009d2e59f7356a8` — Keep texture allocator failures in the normal log.
- `48851acfe581464378f7133d4b02dad279d23122` — Log rejected stale and duplicate MoveSync packets.
- `466052d2318ccb0c75e3a498ad9247dfdb3fa6ef` — Preserve unknown descriptors during full texture slot sweep.
- `0c21fec83c9ec6a4aac4c38cfa897033cf56bf11` — Document runtime optimization status and validation gaps (documentation-only snapshot).

Latest runtime-source head represented by this audit: `466052d2318ccb0c75e3a498ad9247dfdb3fa6ef`; the subsequent `0c21fec` commit only adds status documentation, README links and log-prefix documentation. No other branch or `main` was changed.

## Priority 0 — black world, texture mismatch, descriptor lifetime and allocator failure

### Available Windows evidence

The uploaded Windows log and screenshot show a black/dark game world while the hunter, HUD and minimap remain visible. The log contains repeated `type mismatch: want 3 have 1` records for a 640×360×1 image with target 1. In the same session, around the one-hour mark, the game texture allocator reports `ALLOC_RETURN failed: bitmap allocator returned slot 0`, followed by an access violation at `0xffffffffffffffff`.

The Vulkan view path uses a 1×1 black dummy view when the shader-requested view type does not match the image view type. This can explain black output for an affected binding. It does **not** establish why the shader requested a cube view for a 2D image, or prove all black-world events have the same cause. The first available mismatch predates complete descriptor lifecycle capture, so its exact pool-slot/generation history is missing.

No matching new Android log was present in the inspected Library or `important` folder. The Windows session is evidence of failure, not proof that a later source change fixed it.

### Source changes now present

- `NvnTexEntry` has a sequence counter for coherent publication of pointer, generation ID and view.
- Descriptor registration and Vulkan renderer/finalize access use the existing backend texture-table lock.
- Texture finalization holds that lock while marking the generation dead, destroying the backend resource and freeing the host object.
- Renderer lookups validate the independent texture-liveness table before dereferencing descriptor pointers. Confirmed-finalized or unverified entries are not dereferenced; the existing black dummy fallback is used and a bounded `[vk] skipped texture descriptor` warning records handle, stage, pool slot and generation ID.
- A thread-local positive lookup cache uses a global liveness epoch to avoid repeated liveness-table scans for unchanged live bindings.
- The allocator live-slot sweep now examines the full 8,192-bit bitmap, not just 64 candidates. Only confirmed liveness result `0` is reusable; live and unknown/in-progress entries are conservatively preserved.
- Failed texture-slot allocation now emits a bounded `[texslots:error]` warning in the normal log, including bitmap occupancy, cursor, preserved candidates, requested texture address and thread.

These changes improve source-level lifetime protection and diagnosis. The black-world issue, Windows allocator failure and crash remain **unresolved pending post-change builds and runtime tests** on Android/Mali and Windows/Intel UHD.

## Diagnostic switches

The settings/source audit confirms the UI order:

1. Detailed Log
2. Performance Monitor
3. MoveSync Log

The three stored settings are separate. Performance Monitor has its own 30-second summary path when Detailed Log is off; richer Detailed Log renderer output takes precedence when Detailed Log is on. MoveSync Log is independent of Detailed Log, defaults to Off, and supports the `MHGU_LOG_MOVESYNC=1` override.

Two diagnostic gaps were addressed:
- Per-mod fingerprint components and aggregate fingerprint output now follow MoveSync Log. Errors that prevent fingerprint scanning or hook installation remain in the normal log.
- Packets rejected as stale-applied, duplicate-pending or older-than-pending now produce a rate-limited `REJECT` record when MoveSync Log is active.

The settings matrix has been checked against source/config/UI wiring only. It has not been exercised as a runtime test across all combinations.

## Roadmap status

| Area | Source status found | Validation still required |
|---|---|---|
| A. CPU texture decoding | BC1–BC7 CPU decoder; up to three auxiliary workers for large BC jobs; aligned BC output writes directly to final storage. ASTC LDR writes full blocks directly and clips edge blocks through a temporary block buffer. | Android/Mali and Windows benchmarks for small/large textures, CPU load, temporary RAM and area-transition stutter. |
| B. Texture upload | Band-based texture work, staging copy and upload-worker paths exist; dynamic texture change detection hashes data before copying. | Upload size/frequency, staging reuse, synchronization stalls, frame-time spikes and bandwidth on both targets. |
| C. Shader compilation | SPIR-V disk cache and per-thread shader compiler exist; shader/pipeline queue node reuse and synchronization changes are present. | Cold/warm area entry, repeated shader/pipeline builds, cache invalidation and multi-thread stress. |
| D. GPU rendering / Mali | Vulkan renderer and pass diagnostics exist. No comprehensive Mali-G720 per-pass, fragment or bandwidth profile was available. | GPU utilization, pass timestamps, submission/sync cost at fixed 30/60/90/120 FPS without changing visual settings. |
| E. Vulkan memory allocation | Texture descriptor generation/lifetime guard and serialized finalization are in source. | Android/Windows long-session allocation/free, fragmentation, resource reuse, GPU memory growth, UAF and leak checks. |
| F. ASTC / BC6H / BC7 | GPU compute decode is explicitly BC1–BC5 only. BC6H and BC7 remain CPU-decoded. ASTC is CPU LDR decode. | Verify output/visual equivalence, fallback frequency, CPU/GPU costs and memory on Mali and Intel UHD. |
| G. ReShade / GLSL | ReShade and GLSL paths and pass diagnostics exist. | Per-technique/pass timing, extra render-target/depth cost, copy/sync costs and same-scene comparison. Do not alter user presets. |
| H. Thermal / FPS stability | Android performance-monitor and thermal sampling code exists; this work has not changed FPS or thermal policy. | Cold-to-hot sessions, thermal throttling, frame-time percentiles and stable 30/60/90/120 FPS runs. |
| I. Memory pressure / long session | Decoded texture cache and RAM-pressure cleanup exist; texture lifetime diagnostics have been strengthened. | Android/Windows sessions over one hour, process/GPU memory trends, cleanup, allocator exhaustion and corruption checks. |

## Additional verification

### Texture hash equivalence

An isolated C regression harness compared the previous and optimized `hash_full()` loop bodies on identical input buffers across 170 sizes, including short inputs, 32/64-byte boundaries, larger inputs and non-aligned sizes. Result: **170 sizes passed, zero hash mismatches**.

This is output-equivalence evidence for those harness cases. It is not an application build, speed benchmark, cross-compiler proof or ARM/Mali runtime benchmark.

### BC / ASTC path boundaries

- GPU BC compute explicitly accepts BC1–BC5 only.
- BC6H and BC7 remain on the CPU decoder.
- ASTC remains on the CPU LDR decoder in the inspected path.
- A compute fast path is not proof of better performance on every GPU or texture size.

### MoveSync

The source contains protocol-3 handshake/fingerprint checks, a hook on the common hunter motion function, capture of motion ID/starting frame/playback rate/action state, outgoing/incoming sequence handling, and apply/skip/wait paths. Fingerprint mismatch prevents compatibility. Mods that bypass the common motion function or change bones, pose, IK or their own animation runtime may need an adapter.

MoveSync is **not runtime-verified**. It requires two devices with the same build and mod/dependency versions, testing both directions: attack, dodge, charge, healing, starting frame/rate, action-state mismatch, packet loss/latency, retransmission, stale packets, fingerprint match/mismatch and MoveSync disabled. The result must be the correct modded animation on the remote hunter—not merely successful TX/RX logs.

## Build and runtime validation ledger

| Validation | Status |
|---|---|
| Branch and required commit history | Repository check passed |
| Static review of changed descriptor/allocator/log paths | Performed; compilation not established |
| Isolated C hash equivalence harness | 170/170 tested sizes passed |
| Android debug build | Not run |
| Windows build | Not run |
| GitHub Actions | Not run |
| Poco X8 Pro / Mali-G720 MC8 runtime after these commits | Not run |
| Windows Intel UHD runtime after these commits | Not run; existing log/screenshot reviewed |
| More-than-one-hour Android and Windows stability after changes | Not verified |
| Two-device MoveSync animation test | Not run |
| 30/60/90/120 FPS thermal/frame-time matrix | Not run |
| GPU per-pass / ReShade / GLSL profiling | Not run |

No build or GitHub Actions workflow was started. No render scale, resolution, MSAA, FXAA, FSR, ReShade, GLSL or user graphics preset was changed.

## Next validation order

1. Build Android and Windows when explicitly authorized; resolve compile/link errors before runtime tests.
2. Reproduce black-world/type mismatch and capture lifecycle diagnostics from before resource loading through failure.
3. Re-test slot allocation and descriptor lifetime under allocation pressure and over-one-hour sessions on both platforms.
4. Verify all Detailed Log / Performance Monitor / MoveSync Log combinations in a fresh session.
5. Run two-device MoveSync tests and verify visible remote animation correctness.
6. Benchmark texture decode/upload and cold/warm shader/pipeline paths.
7. Profile Mali GPU and ReShade/GLSL passes at fixed user-selected settings.
8. Run thermal, memory-pressure and long-session checks at 30/60/90/120 FPS.

Update this ledger only when corresponding build, log, benchmark or runtime evidence exists.
