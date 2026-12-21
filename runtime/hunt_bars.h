#pragma once
#include <stdbool.h>
#define HUNT_BARS 5
typedef struct { int hp; int max; bool here; char name[48]; } HuntBar;
typedef struct { int nbar; HuntBar bar[HUNT_BARS]; } HuntBarsView;
#ifdef __cplusplus
extern "C" {
#endif
void huntbars_frame(void);
bool huntbars_view(HuntBarsView *out);
bool huntbars_any(void);
void huntbars_draw(float display_w, float display_h);
#ifdef __cplusplus
}
#endif
