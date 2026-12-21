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
// The current monster bar rectangle, used by the built-in Move HUD editor.
bool huntbars_editor_rect(float display_w, float display_h, float rect[4]);
#ifdef __cplusplus
}
#endif
