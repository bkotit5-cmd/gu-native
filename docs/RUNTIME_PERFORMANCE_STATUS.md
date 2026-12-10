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
- `db523632ff9da60e4b442cf33f31beac050b0a0b` — Clarify runtime and documentation snapshot commits.
- `0ff26f8de824a9eb404295bfaf3ed53dba572536` — Initial ASTC CPU worker implementation (its source line endings were subsequently restored).
- `e0e03fa271414ed365ff5cf1f02b4dc85dc6a9e0` — Restore ASTC source formatting while retaining worker implementation.
- `5d31ced10c68de1b3d74adb4725a45b8ebda88de` — Add portable ASTC worker dependencies.
- `8cbbee2896648e22c0ed76c05cc823cdab51a056` — Document ASTC decode worker memory policy.
- `bd1264bec6347085ce5aa8e8643578a944b82c54` — Update optimization status for parallel ASTC decoding.
- `65813619ed5c5a68748532551a14795fc992b3de` — Make ASTC worker override initialization thread-safe.
- `e2c4d19887c31196db7216c1beae823fe7715ee6` — Clarify CPU decode upload memory trade-off.
- `c72175a51c0eef257f8e83852588860c2294c964` — Record ASTC source review and outstanding validation.
- `677d9f8fe6ff9820ad305ba2cfc674033b2587b3` — Tidy ASTC worker configuration section.
- `64ccf800bb7ec6f2e733e256a8bad0a762d43510` — Clarify CPU decode upload memory trade-off comment.
- `835f8528280cf5600fa6dcbc4e2f3fbf5998217a` — Document CPU-side GPU wait and one-frame GPU profiler.
- `2bac2a7c0f19a4e86baf70c9e98688f181d60ac6` — Clarify ASTC guest capability versus native Vulkan fallback.
- `4c05041c6b69d9588d3b5623c41521a7e73bcd66` — Add per-technique ReShade GPU timestamp markers.
- `52b0e1ce4eaeda92ff260fcdc851388e62b03f98` — Instrument ReShade graphics and compute GPU pass timings.
- `6c97e9731ef8e5f9c0f9ae2c63c8c84a0846de4c` — Format GPU profiler marker reporting loop.
- `92b7d9299d890488715f0216a84f09c5f66cc2c1` — Document per-technique ReShade GPU timestamps.
- `c2f1902c6c15b6c037220714675bedcf5b0959d8` — Clarify ReShade pass labels in GPU profiler log reference.
- `978b641daf54a73493be9d37300162f8e7cade40` — Bind ReShade GPU timestamps to the executing command buffer.
- `825c41402561294dc856255ee02f743e76c0f029` — Pass the active command buffer to ReShade GPU markers.
- `ffb2213f1236605cdfd5410a83bdd81a7ee5c753` — Expand GPU profiler query capacity for ReShade pass pairs.
- `bc1233de3b80172a6c1c466789938631f1e9b1ca` — Document one-shot MHGU_CONTROL GPU profiler invocation.
- `920e6a0bb6bb6d2df26f19224cfb5741d27c87dc` — Name ASTC decode workers for performance diagnostics.
- `a8f27ba6bd153c8bb5657708a925aa690372172a` — Update ASTC worker diagnostics/status.
- `518ab12ed53416326b7fe948c1e7e12e651a815b` — Reserve paired query slots for ReShade pass timing.
- `fb61de176fe7a963c46fc2e11722b0c9d8b102f9` — Route nonfatal GPU profiler output to Detailed Log.
- `e11962ccc92d0f1e867c6943eb0e822c55cc4c20` — Route skipped stale texture descriptor warnings to Detailed Log.
- `233fc793169e32fa488fafe6718b40bef92e245c` — Route nonfatal texture slot allocation diagnostics to Detailed Log.
- `ed8f6b76fb302203495bc709d6935ddf4edc968e` — Route nonfatal texture view mismatch diagnostics to Detailed Log.
- `b64fc6b7d2a23d05f48a38730aba09326c6c169b` — Require Detailed Log before arming one-frame GPU profiling.
- `dbf1bbfad964addbf38bf809874a050a383a4287` — Add Detailed Log ASTC CPU decode interval metrics.
- `0020e808c486ed7d15dcc9ab874753811916d6eb` — Fix ASTC interval summary line termination.
- `590973011b520c629dcec469e75277b95d2c8d55` — Clarify Detailed Log routing for nonfatal optimization diagnostics.
- `439a30052d08a8a232f7baf154deacd1491a1d15` — Update log prefix levels for optimization diagnostics.
- `291e20bc9f4d8a4baf443e85b51e96cdaec5f3d2` — Document Detailed Log requirement for GPU timestamp profiling.
- `fb093db63d3d7230bfad825fa13eaf5ca8081e8f` — Clarify ASTC decode summary worker-pool metric.
- `185dec4f4e6c7c317532cbf30c2897d65146a9cc` — Route nonfatal MoveSync setup status through opt-in diagnostics.
- `1e26e1de8692901075b14df43460f06c38b92e8d` — Keep nonfatal MoveSync fingerprint errors out of default normal log.
- `692650545686c9d4876944b58190412165d6e02b` — Skip nonfatal allocator diagnostic work when Detailed Log is off.
- `731222912c86a1bf8c834ec9551a0729b078735b` — Cache per-mod MoveSync fingerprint components for later diagnostics.
- `6fbc8bb48b7d9b468f581e94afe7437e12b1d2a7` — Expose cached MoveSync fingerprint diagnostics.
- `1e40397f35f1530bbd9f064960ea57640a2fcabe` — Rate-limit MoveSync protocol mismatch diagnostics.
- `a407d6a2bf09eee26a911258a4f0f8619695fbf7` — Defer MoveSync peer diagnostics until logging is enabled.
- `c6b15f1e4f73c9fee29f6e4c573101c0b306f6e3` — Document MoveSync protocol rejection and cached diagnostics.
- `8a11ef1d458d758c87512d18b2cf19c2345de955` — Document cached MoveSync fingerprint logging.
- `97a066c4dcd8da85ae9563123ea90a026239f5ba` — Fingerprint all successfully loaded Forge NRO plugins for MoveSync.
- `5b71e7a6102e65e5989d3f69a0240edab562957f` — Preserve original Forge source line endings after the NRO fingerprint change.
- `3b061e92e1768ef8a890cc29a2063a7bdd3d7156` — Add the POSIX string declarations and record automatic NRO fingerprint validation status.

Latest runtime-source snapshot: `3b061e92e1768ef8a890cc29a2063a7bdd3d7156`. All modifications target only `feature/runtime-performance-optimization`; `main` and other branches remain untouched.

## Priority 0 — black world, texture mismatch, descriptor lifetime and allocator failure

### Available Windows evidence

The uploaded Windows log and screenshot show a black/dark game world while the hunter, HUD and minimap remain visible. The log contains repeated `type mismatch: want 3 have 1` records for a 640×360×1 image with target 1. In the same session, around the one-hour mark, the game texture allocator reports `ALLOC_RETURN failed: bitmap allocator returned slot 0`, followed by an access violation at `0xffffffffffffffff`.

The Vulkan view path uses a 1×1 black dummy view when the shader-requested view type does not match the image view type. This can explain black output for an affected binding. It does **not** establish why the shader requested a cube view for a 2D image, or prove all black-world events have the same cause. The first available mismatch predates complete descriptor lifecycle capture, so its exact pool-slot/generation history is missing.

No matching new Android log was present in the inspected Library or `important` folder. The Windows session is evidence of failure, not proof that a later source change fixed it.

### Source changes now present

- `NvnTexEntry` has a sequence counter for coherent publication of pointer, generation ID and view.
- Descriptor registration and Vulkan renderer/finalize access use the existing backend texture-table lock.
- Texture finalization holds that lock while marking the generation dead, destroying the backend resource and freeing the host object.
- Renderer lookups validate the independent texture-liveness table before dereferencing descriptor pointers. Confirmed-finalized or unverified entries are not dereferenced; the existing black dummy fallback is used and a bounded `[vk] skipped texture descriptor` diagnostic records handle, stage, pool slot and generation ID only when Detailed Log is enabled.
- A thread-local positive lookup cache uses a global liveness epoch to avoid repeated liveness-table scans for unchanged live bindings.
- The allocator live-slot sweep now examines the full 8,192-bit bitmap, not just 64 candidates. Only confirmed liveness result `0` is reusable; live and unknown/in-progress entries are conservatively preserved.
- Nonfatal texture-view/type mismatch context, skipped stale/unverified descriptor warnings and `[texslots:error]` allocator-slot failure context are all routed through `diag_log_detail()` and are suppressed when Detailed Log is Off. Bitmap occupancy and allocator context are not collected for that warning while Detailed Log is Off. Fatal renderer/application errors continue to use the normal log.

These changes improve source-level lifetime protection and diagnosis. The black-world issue, Windows allocator failure and crash remain **unresolved pending post-change builds and runtime tests** on Android/Mali and Windows/Intel UHD.

## Diagnostic switches

The settings/source audit confirms the UI order:

1. Detailed Log
2. Performance Monitor
3. MoveSync Log

The three stored settings are separate. Performance Monitor has its own 30-second summary path when Detailed Log is off; richer Detailed Log renderer output takes precedence when Detailed Log is on. The one-frame `gpuprof` request is ignored unless Detailed Log is active, and all `[gpuprof]` output uses the Detailed Log channel. MoveSync Log is intentionally independent of Detailed Log, defaults to Off, and supports the `MHGU_LOG_MOVESYNC=1` override.

MoveSync packet-level diagnostics (fingerprint components, packet rejection, TX/RX, wait/apply and handshake traces) remain a separate opt-in channel behind MoveSync Log. Nonfatal setup/fingerprint/hook status uses Detailed Log when it is active; with Detailed Log Off, those status messages appear only when MoveSync Log is explicitly enabled. With both switches Off, no nonfatal MoveSync diagnostic is written to the always-on normal log. Performance Monitor also remains its own opt-in source of 30-second performance summaries when Detailed Log is Off. These separate switches are retained rather than merged into Detailed Log.

The settings matrix has been checked against source/config/UI wiring only. It has not been exercised as a runtime test across all combinations.

## Roadmap status

| Area | Source status found | Validation still required |
|---|---|---|
| A. CPU texture decoding | BC1–BC7 CPU decoder; up to three auxiliary workers for large BC jobs; aligned BC output writes directly to final storage. ASTC LDR decode now uses up to three named auxiliary workers (`astc-0`..`astc-2`) plus the caller for images of at least 4,096 ASTC blocks. Workers claim two block rows and write full blocks directly to final output; clipped edge blocks use bounded stack scratch. A `[tex] ASTC CPU decode` interval summary records count, blocks, compressed/output bytes, average/max time and pool-path/caller-only calls every 60 seconds while Detailed Log is active. `MHGU_ASTC_SERIAL=1` disables the ASTC worker pool for comparison. | Android/Mali and Windows benchmarks for small/large textures, serial-vs-parallel pixel equivalence across all ASTC footprints and edge dimensions, CPU load, temporary RAM and area-transition stutter. |
| B. Texture upload | Band-based texture work, staging copy and upload-worker paths exist; dynamic texture change detection hashes data before copying. | Upload size/frequency, staging reuse, synchronization stalls, frame-time spikes and bandwidth on both targets. |
| C. Shader compilation | SPIR-V disk cache and per-thread shader compiler exist; shader/pipeline queue node reuse and synchronization changes are present. | Cold/warm area entry, repeated shader/pipeline builds, cache invalidation and multi-thread stress. |
| D. GPU rendering / Mali | A one-frame Vulkan timestamp profiler (`MHGU_CONTROL` `gpuprof`) marks render-pass boundaries, resolves, selected MSAA/PS1/FSR operations and a window-pass marker. The request and `[gpuprof]` results are Detailed Log-only. No target-device capture/profile was available. | Capture on Mali-G720 and Intel UHD, interpret pass timings alongside CPU wait and submission costs, then investigate GPU utilization/fill-rate/bandwidth at fixed 30/60/90/120 FPS without changing visual settings. |
| E. Vulkan memory allocation | Texture descriptor generation/lifetime guard and serialized finalization are in source. | Android/Windows long-session allocation/free, fragmentation, resource reuse, GPU memory growth, UAF and leak checks. |
| F. ASTC / BC6H / BC7 | GPU BC compute remains BC1–BC5 only. BC6H and BC7 remain CPU-decoded. ASTC remains CPU LDR decode, now parallelized for large images; this is not an ASTC GPU decoder and does not add ASTC HDR support. | Verify BC6H/BC7 and ASTC fallback pixel/visual equivalence, fallback frequency, CPU/GPU costs and memory on Mali and Intel UHD. |
| G. ReShade / GLSL | Source marks every executed ReShade graphics and compute pass with its technique/pass name in the one-frame Detailed Log-only `gpuprof` path. Compute markers are omitted if the device does not expose timestamp support for compute+graphics. The separate non-ReShade GLSL path is not yet instrumented/verified. | Collect actual captures; confirm the correct pass labels and query ordering, then measure extra render-target/depth cost, copy/sync costs and same-scene comparisons. Do not alter user presets. |
| H. Thermal / FPS stability | Android performance-monitor and thermal sampling code exists; this work has not changed FPS or thermal policy. | Cold-to-hot sessions, thermal throttling, frame-time percentiles and stable 30/60/90/120 FPS runs. |
| I. Memory pressure / long session | Decoded texture cache and RAM-pressure cleanup exist; texture lifetime diagnostics have been strengthened. | Android/Windows sessions over one hour, process/GPU memory trends, cleanup, allocator exhaustion and corruption checks. |

## Existing Vulkan GPU timestamp profiler

The source has a separate one-frame GPU timestamp profile request (`MHGU_CONTROL` command `gpuprof`). It places timestamps at guest render-pass ends and selected boundaries (resolve, MSAA expansion, PS1 15-bit colour, FSR1 and the device/window image). This branch adds paired begin/end timestamps around each ReShade graphics and compute pass; the silent begin point is used to measure that pass alone, and the end point prints a label containing its technique and pass name. Compute markers require `timestampComputeAndGraphics`. The query pool was increased from 256 to 512 entries to accommodate both timestamps for up to 128 ReShade passes plus guest/internal markers. ReShade begin/end markers reserve both slots before recording either, so a full query pool cannot emit an unmatched pass endpoint. Profiling remains bounded at 512 marks; excess markers are skipped rather than overrunning the query arrays. The profile prints `[gpuprof]` durations through `diag_log_detail()` only; `MHGU_CONTROL gpuprof` is ignored while Detailed Log is Off. This is distinct from Performance Monitor's `GPU wait`, which is CPU time inside a semaphore/fence wait, not actual GPU execution time. The profiler obtains results with `VK_QUERY_RESULT_WAIT_BIT`, so it can block for the captured frame and distort that frame's timing. Its query capacity is bounded at 512 timestamps. It should not be used to collect an unperturbed 30-second FPS/thermal baseline. The non-ReShade GLSL path has not been instrumented by this change.

## ASTC large-image CPU decode change

The software ASTC LDR decoder now shares independent block rows across a bounded persistent worker pool when an image contains at least 4,096 ASTC blocks. It uses up to three auxiliary workers plus the calling thread, claims two block rows at a time, and writes complete blocks directly to the final RGBA output. Only clipped right/bottom edge blocks use a small per-call stack buffer. Small images stay on the caller thread, and a concurrent decode that cannot acquire the pool runs on its own caller instead of waiting for the pool. Set `MHGU_ASTC_SERIAL=1` to force serial operation for A/B comparison.

The block decoder itself, format mapping, sRGB handling and error-block output were not changed. While Detailed Log is active, ASTC CPU decoding now contributes to a 60-second `[tex] ASTC CPU decode` summary with images, blocks, compressed/output volume, average/maximum decode duration and worker-pool-path versus caller-only counts. The summary is emitted only when further ASTC decode calls arrive after the 60-second window; it is not a per-frame log. Worker-override initialization uses `pthread_once` so concurrent first callers do not race while reading the environment setting. A guest-facing ASTC capability flag of `1` alone does not prove the underlying Vulkan driver can sample ASTC natively; confirm the actual route from Detailed Log (`[tex] ASTC CPU fallback`). This worker pool is active only when the Vulkan format path takes that CPU fallback, so it may be relevant on a driver without the required native sampling features (potentially the Windows/Intel UHD path), but it is not a guaranteed speedup on the Poco X8 Pro. This source-level implementation has not been compiled, pixel-compared against the serial path, or benchmarked on Android/Mali or Windows/Intel UHD. The worker threshold and row-chunk size therefore remain unvalidated tuning values, not proven performance wins.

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

**Latest uploaded test-log findings:** the Rise-like drinking plugin was loaded, and the local observer captured the modded motion IDs `2245` and `2243`. The network portion did not pass compatibility: the log reported a peer fingerprint mismatch (`c88f5987` vs `13f95a86`) and also contained peers sending protocol 2 to this protocol-3 build. The protocol-2 warning was repeated 1,557 times. No `TX`, `RX`, `APPLY`, `SKIP` or `WAIT` motion records were found in the uploaded log. This means local capture worked, but the captured session did not establish a compatible peer for motion exchange.

**Source follow-up now present:** per-mod fingerprint hashes/file counts/sizes are cached during startup and printed when MoveSync Log is enabled later, without rescanning the mod directory during gameplay. The local aggregate and peer fingerprint prefixes are 16 characters for comparison. Protocol mismatch output is limited to one record per peer slot/session nonce and is not marked as already logged while both diagnostic channels are Off; peer compatibility status is likewise emitted once when MoveSync Log is subsequently enabled. Protocol 3 remains intentionally incompatible with protocol 2, because their fingerprint rules differ. Every participant must use the same MHGU Recomp build before comparing mod fingerprints.

**Automatic Forge NRO fingerprinting now present:** Forge records the exact source path for every NRO that it successfully loads after RomFS layer/override resolution. MoveSync hashes the complete binary and filename for each loaded plugin automatically, in Forge's effective load order; the old three-plugin allowlist is removed. The diagnostic-only `rgs_probe.nro` remains excluded. `movesync.txt` is retained only for external sidecar motion assets and ExeFS patches. This is deliberately conservative: a different HUD, skin, or quality-of-life NRO can also reject a peer even when the moveset files themselves match. Plugin order is not rewritten by this change, so the fingerprint follows the loader's actual order. This is source-reviewed only and does not establish successful multiplayer synchronization.

MoveSync is still **not runtime-verified**. The next test requires two devices with the same protocol-3 build and identical move-affecting mod files/dependencies/load order, testing both directions: attack, dodge, charge, healing, starting frame/rate, action-state mismatch, packet loss/latency, retransmission, stale packets, fingerprint match/mismatch and MoveSync disabled. The result must be the correct modded animation on the remote hunter—not merely successful TX/RX logs.

## Build and runtime validation ledger

| Validation | Status |
|---|---|
| Branch and required commit history | Repository check passed |
| Static review of changed descriptor/allocator/log paths | Performed; compilation not established |
| Nonfatal optimization log-routing audit | Source call sites checked; renderer/allocator/profiler diagnostics use Detailed Log; MoveSync and Performance Monitor retain their separate opt-in toggles |
| MoveSync fingerprint follow-up | Cached diagnostics plus automatic SHA-256 hashing of every successfully loaded Forge NRO reviewed in source; sidecar/ExeFS manifest remains; not built or runtime-tested |
| ASTC worker-pool source review | Manual ownership, row partition and fallback-path review performed; compilation not established |
| Vulkan guest/pass timestamp profiler source path | Present in source; no target-device capture collected |
| ReShade graphics/compute pass timestamp markers | Added to source with explicit command-buffer association and 512-query capacity; no build or target-driver capture collected |
| ASTC serial-vs-parallel pixel equivalence | Not run |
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
6. Benchmark BC and ASTC texture decode/upload, including ASTC serial (`MHGU_ASTC_SERIAL=1`) versus parallel on every ASTC footprint and edge-size combinations, then cold/warm shader/pipeline paths.
7. Use the one-frame `gpuprof` capture for guest and per-ReShade-pass GPU timing on Mali/Intel UHD; separately instrument/verify the non-ReShade GLSL path, then compare at fixed user-selected settings.
8. Run thermal, memory-pressure and long-session checks at 30/60/90/120 FPS.

Update this ledger only when corresponding build, log, benchmark or runtime evidence exists.
