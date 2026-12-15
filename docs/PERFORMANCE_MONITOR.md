# Performance Monitor

The **Application > Performance Monitor** toggle is independent of **Detailed Log** and **MoveSync Log**.

When enabled with Detailed Log off:
- The Vulkan execution thread samples frame intervals and renderer counters in short internal windows.
- One `[perf-monitor] 30s` line is written every 30 seconds with FPS, frame-time percentiles, renderer CPU time, CPU-side GPU wait time, upload time, draw/pass counts, shader/pipeline builds, vertex-cache traffic, and copied image data. GPU wait is time the CPU spends waiting for a submission/fence; it is not the GPU's execution duration.
- Android records busiest-thread CPU work in a separate 30-second summary.
- Android thermal status/headroom, battery temperature, and readable CPU/GPU clocks are sampled once per minute on the existing low-priority performance worker.

When Detailed Log is on, its richer renderer diagnostics take precedence and the compact `[perf-monitor]` renderer summary is suppressed. Performance Monitor does not enable per-frame `[hitch]` tracing, per-texture diagnostics, mod/plugin profiling, or Detailed Log event tracing.

The setting is saved in `mhgurecomp.ini` as:

```ini
[Application]
PerformanceMonitor = Off
```

Default: Off. Enable it when collecting a normal-game performance log; keep Detailed Log off unless investigating a specific subsystem or error. `gpuprof` is a separate one-frame capture and requires Detailed Log to be active.

Note: a device or Android kernel may deny access to some clock sysfs nodes. Unavailable frequencies are reported as `?`, not inferred.


## GPU execution-time profiling

To request a one-shot capture, enable Detailed Log and append a line containing `gpuprof` to the file named by the `MHGU_CONTROL` environment variable while the game is running. The host-control parser ignores this command while Detailed Log is off. The resulting `[gpuprof]` entries are written through the Detailed Log channel, never the always-on normal log.

The Vulkan renderer also contains a separate one-frame GPU timestamp profiler requested through the `MHGU_CONTROL` command `gpuprof`. It marks guest render-pass boundaries, selected internal operations such as resolves, MSAA expansion, PS1 colour conversion and FSR1, and now each ReShade graphics/compute pass with its technique/pass name. The device/window rendering path can also add a pass marker. Results are written as `[gpuprof]` lines for the captured frame.

This is not the same as the 30-second Performance Monitor. The timestamp path reads query results with `VK_QUERY_RESULT_WAIT_BIT`, so it may wait for the profiled frame's GPU work to complete and perturb that one frame. Use it only for targeted pass breakdowns, not as a normal FPS/thermal baseline. The source now marks ReShade graphics and compute passes individually; a real capture is still required to confirm labels and timings on the target driver. The separate non-ReShade GLSL path still needs independent coverage verification.
