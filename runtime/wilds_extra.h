#pragma once
#include <stdint.h>
typedef struct { int sharp_cur, sharp_max; uint16_t th[7]; int draining, cold; float s0, s1; int a, b; } WildsExtra;
#ifdef __cplusplus
extern "C" {
#endif
WildsExtra wilds_extra_get(void);
void wilds_bars_seen(void);              // exec.c: the game drew its own bars
int wilds_bars_recent(uint64_t now);
int wilds_sharp_ok(void);
int wilds_status_ok(void);
#ifdef __cplusplus
}
#endif