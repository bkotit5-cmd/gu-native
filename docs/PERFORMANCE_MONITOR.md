# Performance Monitor

The **Application > Performance Monitor** toggle is independent of **Detailed Log** and **MoveSync Log**.

When enabled with Detailed Log off:
- The Vulkan execution thread samples frame intervals and renderer counters in short internal windows.
- One `[perf-monitor] 30s` line is written every 30 seconds with FPS, frame-time percentiles, renderer CPU time, GPU wait time, upload time, draw/pass counts, shader/pipeline builds, vertex-cache traffic, and copied image data.
- Android records busiest-thread CPU work in a separate 30-second summary.
- Android thermal status/headroom, battery temperature, and readable CPU/GPU clocks are sampled once per minute on the existing low-priority performance worker.

When Detailed Log is on, its richer renderer diagnostics take precedence and the compact `[perf-monitor]` renderer summary is suppressed. Performance Monitor does not enable per-frame `[hitch]` tracing, per-texture diagnostics, mod/plugin profiling, or Detailed Log event tracing.

The setting is saved in `mhgurecomp.ini` as:

```ini
[Application]
PerformanceMonitor = Off
```

Default: Off. Enable it when collecting a normal-game performance log; keep Detailed Log off unless investigating a specific subsystem or error.

Note: a device or Android kernel may deny access to some clock sysfs nodes. Unavailable frequencies are reported as `?`, not inferred.
