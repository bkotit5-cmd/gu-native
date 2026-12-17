// Performance readout ([Performance] ShowStats, runtime/perfstats.cpp): the frame rate, the frame time and, on a phone,
// its temperature (on a PC, the GPU's; Full: lines on the GPU and the CPU), in a small plate at the top of the screen
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { PERF_HISTORY_MAX = 120 };
typedef struct {
    uint32_t elapsed_seconds;
    float fps_average, fps_min, fps_max;
    float frame_ms_average, frame_ms_peak, worst_frame_ms;
    int32_t battery_temp_tenths;
    int32_t thermal_status;
    float thermal_headroom;
    uint32_t app_ram_mb;
} PerfHistorySample;

#ifdef __cplusplus
extern "C" {
#endif

void perfstats_poll(void);              // host main thread: the phone's temperature, every 2 s while stats or monitoring is on
bool perfstats_history_active(void);    // Android Performance Monitor is on: sample in perfstats_tick even without the FPS plate
int perfstats_history_copy(PerfHistorySample *out, int capacity); // oldest to newest; Android's current app session
bool perfstats_visible(void);           // game thread (runtime/overlay.cpp): it is to be drawn this frame
void perfstats_tick(void);             // game thread, every frame it shows (the overlay built or its copy drawn again): the measures
void perfstats_draw(float w, float h);  // game thread, inside the overlay's ImGui frame (display size in pixels)
// (game thread, MHGU_PERF_OVERLAY_REUSE) the plate would draw what the overlay built last drew (a phone's; a PC: false), and
// its copy drawn again keeps it where it is (perfstats_bottom, perfstats_rect)
bool perfstats_same(float w, float h);
void perfstats_kept(void);
float perfstats_bottom(void);           // game thread: the plate's lower edge just drawn, in display pixels; 0: none shown
                                        // (or it is not at the top: moved in the layout editor)
// (any thread) the plate as last drawn, in display pixels: x0, y0, x1, y1; false while it isn't shown (the layout
// editor frames it to move it: runtime/touch.cpp)
bool perfstats_rect(float r[4]);

#ifdef __cplusplus
}
#endif
