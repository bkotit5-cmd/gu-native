#pragma once
#include "imgui.h"

enum WildsHudAtlas { WHA_ICONS=0, WHA_FRAMES=1, WHA_BLADE_MASKS=2, WHA_WEAPON_GAUGES=3, WHA_COUNT=4 };

bool wilds_hud_atlas_load(int atlas);
bool wilds_hud_atlas_ready(int atlas);
bool wilds_hud_atlas_draw_region(ImDrawList *draw_list, int atlas,
                                 int src_x, int src_y, int src_w, int src_h,
                                 ImVec2 dst_min, ImVec2 dst_max,
                                 ImU32 tint = IM_COL32(255,255,255,255));
bool wilds_hud_atlas_draw_nine_slice(ImDrawList *draw_list, int atlas,
                                    int src_x, int src_y, int src_w, int src_h,
                                    ImVec2 dst_min, ImVec2 dst_max,
                                    float border_px, ImU32 tint = IM_COL32(255,255,255,255));
void wilds_hud_atlas_release();
