# Performance Monitor

The **Application > Performance Monitor** toggle is independent of **Detailed Log**. For normal performance measurements, keep Detailed Log off: Detailed Log intentionally enables much richer diagnostics and can reduce FPS.

When Performance Monitor is enabled with Detailed Log off:

- One \`[perf-monitor] 30s\` renderer line is written every 30 seconds. It includes FPS and frame-time percentiles, renderer CPU time, CPU-side GPU wait, sampled GPU command-buffer time, upload time, draw/pass/skip counts, shader/pipeline builds, shader-worker job durations split into Maxwell translation, GLSL/SPIR-V program builds, and Vulkan pipeline builds, vertex-cache traffic, copied image data, and submission out-of-memory retries.
- GPU timestamp sampling is sparse: one renderer command buffer is sampled every 120 presented frames. The query pool is created once, the two timestamps are recorded only for that sample, and results are read after the associated submission sequence has completed. The readback does not use \`VK_QUERY_RESULT_WAIT_BIT\`; Performance Monitor never waits for the GPU to obtain a timestamp. A sample may be missed if its query slot is still in flight or the driver does not return a usable result.
- The GPU figure is the measured duration between the top and bottom timestamps of that sampled command buffer. It is not a per-pass breakdown, a GPU-utilization percentage, or a guarantee of the entire frame's GPU time. \`GPU wait\` remains a separate CPU-side wait metric.
- Android records busiest-thread CPU work and per-thread average/maximum CPU time in a separate 30-second summary.
- Android writes a RAM/thermal line every 60 seconds from the existing low-priority memory worker. RAM includes process RSS and its anonymous/file/shared breakdown plus system-available memory. Vulkan resource memory is reported from lightweight counters for images (including decoded BC images), vertex cache and staging. This path deliberately does not scan \`/proc/self/maps\` or calculate a full VMA allocation report; those heavier diagnostics remain in Detailed Log.
- Android thermal status/headroom, battery temperature, and readable CPU/GPU clocks are sampled on the existing low-priority performance worker.
- Android keeps a 30-second history sample containing average/min/max FPS, average frame time, peak frame gap, battery temperature, Android thermal status/headroom, and app resident RAM. Open **System > Thermal history** to view trend sparklines and the eight most recent samples. The in-memory ring holds up to 120 samples (about 60 minutes) and resets when the app process restarts.
- Stability indicators include frame-time percentiles and long gaps, CPU-side GPU wait, skipped draws, shader/pipeline build activity, OOM submission retries, and the existing Performance Monitor GPU-stall warnings. These are diagnostic signals; they do not by themselves prevent a crash or prove its root cause.

The history's temperature is the **battery sensor**, not a direct SoC temperature. Android thermal status and headroom are indicators of thermal pressure; they do not prove that a CPU or GPU clock was throttled. If a device denies access to a sensor, clock or memory value, that value is shown as unavailable.

The setting is saved in \`mhgurecomp.ini\` as:

\`\`\`ini
[Application]
PerformanceMonitor = Off
ModLogging = Off
\`\`\`

Default: both Off. Enable Performance Monitor for normal-game performance summaries; keep **Mod Logging** Off to omit Forge and guest/plugin diagnostic lines. Mod Logging appears directly below Performance Monitor in the Application settings and filters `[forge]`, `[guest]`, `[plugin-perf]`, and `[forge-fs]` from both `log.txt` and Android logcat. It only filters recording; plugin code and hooks keep running. The toggle takes effect on the next log line without a restart. Enable Mod Logging temporarily when a mod issue needs diagnosis. Keep Detailed Log off unless investigating a specific subsystem or error. Performance Monitor's GPU timestamps are asynchronous and sparse, but they still add a small amount of instrumentation work. A zero-overhead guarantee requires a target-device benchmark.

## Runtime optimization notes

- The ReShade executor no longer issues two redundant whole-resource barriers: the mipmap generator relies on the caller's completed-write barrier, and graphics-pass entry relies on the pass-entry/output-preparation barriers. Per-mip barriers and compute/render-pass completion barriers remain in place.
- The guest draw path already skips redundant graphics-pipeline, descriptor-set, index-buffer and vertex-buffer binds through its state cache. Draw commands themselves remain separate because their guest state and resources can differ; merging them without a proven compatibility key would risk changing rendering.
- The decoded CPU texture cache retains its 64 MiB default budget, 16 MiB per-entry limit, 256-entry cap and memory-pressure purge. Lookup now uses 256 hash buckets with an LRU list, and each cached result uses one contiguous allocation rather than separate metadata and pixel allocations.
- Staging and vertex-cache reclamation remain pressure-aware. Their budgets were not reduced because the available-memory samples did not show sustained host-memory pressure.

These are source-level optimizations. They have not been compiled or measured on the target Mali device in this revision, so no FPS gain or zero-regression guarantee is claimed.

## Separate one-shot GPU pass profiler

To request a one-shot capture, enable Detailed Log and append a line containing \`gpuprof\` to the file named by the \`MHGU_CONTROL\` environment variable while the game is running. The host-control parser ignores this command while Detailed Log is off. The resulting \`[gpuprof]\` entries are written through the Detailed Log channel, never the always-on normal log.

The one-frame profiler marks guest render-pass boundaries, selected internal operations such as resolves, MSAA expansion, PS1 colour conversion and FSR1, and ReShade graphics/compute passes with technique/pass names. It can also mark the device/window rendering pass.

This is not the 30-second Performance Monitor. The one-shot profiler reads query results with \`VK_QUERY_RESULT_WAIT_BIT\`, so it may wait for the profiled frame's GPU work to complete and perturb that frame. Use it only for targeted pass breakdowns, not as a normal FPS/thermal baseline. The non-ReShade GLSL path still needs independent pass-coverage verification.
