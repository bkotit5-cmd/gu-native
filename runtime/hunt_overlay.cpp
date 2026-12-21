// Monster health bars in the visual language of the supplied Wilds HUD mod.
// Uses GU Native's normal overlay frame and HUD placement, not a separate game UI path.
// Wilds' native GUI objects and .pak resources are specific to Wilds and cannot be loaded by MHGU.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "hud_parts.h"
#include "hunt_bars.h"
#include "imgui.h"
#include "perfstats.h"
#include "touch.h"

namespace {
constexpr float BAR_LENGTH = 0.46f;  // the normal hunting-aid width, as a fraction of the game's picture height
constexpr float BAR_HEIGHT = 0.075f; // large enough for the Wilds-style name, gauge and health figures
constexpr float BAR_GAP = 0.018f;
constexpr float BAR_MARGIN = 0.018f;
constexpr float BAR_MIN_ROOM = 0.32f;

struct Picture { float x, y, w, h; };
struct Room { float right, left, under; };

Picture picture(float display_w, float display_h) {
    const float aspect = g_render_aspect > 0.0f ? g_render_aspect : display_w / display_h;
    float w = display_w, h = display_w / aspect;
    if (h > display_h) { h = display_h; w = display_h * aspect; }
    return {(display_w - w) * 0.5f, (display_h - h) * 0.5f, w, h};
}

ImU32 with_alpha(ImU32 color, float opacity) {
    const unsigned a = (unsigned)std::clamp(((color >> 24) & 0xffu) * opacity, 0.0f, 255.0f);
    return (color & 0x00ffffffu) | (a << 24);
}

float fit_name(ImFont *font, float size, const char *source, float room, char *out, size_t capacity) {
    out[0] = 0;
    if (!source || !*source || room <= 0.0f) return 0.0f;
    float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, source).x;
    if (width <= room) { std::snprintf(out, capacity, "%s", source); return width; }
    const char *ellipsis = font->IsGlyphInFont(0x2026) ? "\xe2\x80\xa6" : "...";
    for (size_t n = std::strlen(source); n > 0;) {
        do { --n; } while (n > 0 && (static_cast<unsigned char>(source[n]) & 0xc0u) == 0x80u);
        size_t end = n;
        while (end > 0 && source[end - 1] == ' ') --end;
        if (!end) break;
        char candidate[96];
        std::snprintf(candidate, sizeof candidate, "%.*s%s",
                      (int)std::min(end, sizeof candidate - 8), source, ellipsis);
        width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, candidate).x;
        if (width <= room) { std::snprintf(out, capacity, "%s", candidate); return width; }
    }
    return 0.0f;
}

bool part_box(int part, const Picture &pic, float display_w, float display_h, float rect[4]) {
    // Prefer the HUD pieces the renderer actually saw in recent frames.
    if (touch_hud_zone(part, display_w, display_h, rect)) return true;

    // Before a piece has been seen, use the same layout calculation as the HUD editor.
    int profile = g_hud_prof_now;
    if (profile < 0 || profile >= HUD_PROFILES) profile = g_touch_hud ? HUD_TOUCH : HUD_PLAIN;
    if (g_hud_hidden[profile][part]) return false;

    float box[4];
    hud_box(part, profile, g_hud_arts_top, box);
    rect[0] = pic.x + box[0] * pic.w / 1280.0f;
    rect[1] = pic.y + box[1] * pic.h / 720.0f;
    rect[2] = pic.x + box[2] * pic.w / 1280.0f;
    rect[3] = pic.y + box[3] * pic.h / 720.0f;
    return true;
}

Room available_room(const Picture &pic, float display_w, float display_h) {
    const float margin = BAR_MARGIN * pic.h;
    Room room{pic.x + pic.w - margin, pic.x, pic.y};
    float rect[4];

    // Keep the right edge left of the target camera when it occupies the upper-right corner.
    if (part_box(HP_TARGET, pic, display_w, display_h, rect) &&
        rect[1] < pic.y + 0.34f * pic.h && rect[0] > pic.x + 0.5f * pic.w)
        room.right = std::min(room.right, rect[0] - margin);

    // Start after the hunter's own HP/stamina bars, or put monster bars below them.
    if (part_box(HP_BARS, pic, display_w, display_h, rect) &&
        rect[1] < pic.y + 0.34f * pic.h) {
        room.left = rect[2];
        room.under = rect[3];
    }
    return room;
}

void draw_emblem(ImDrawList *draw, float cx, float cy, float radius, float opacity) {
    const ImU32 dark = with_alpha(IM_COL32(5, 35, 48, 255), opacity);
    const ImU32 rim = with_alpha(IM_COL32(220, 185, 107, 255), opacity);
    const ImU32 inner = with_alpha(IM_COL32(55, 157, 159, 255), opacity);
    const ImU32 mark = with_alpha(IM_COL32(255, 211, 241, 255), opacity);
    draw->AddCircleFilled(ImVec2(cx, cy), radius, dark, 32);
    draw->AddCircle(ImVec2(cx, cy), radius, rim, 32, std::max(1.0f, radius * 0.08f));
    draw->AddCircle(ImVec2(cx, cy), radius * 0.78f, inner, 32, std::max(1.0f, radius * 0.06f));
    // Three tapered claw marks stand in for Wilds' monster portrait badge.
    const float s = radius * 0.46f;
    draw->AddLine(ImVec2(cx - s, cy + s * 0.62f), ImVec2(cx - s * 0.18f, cy - s * 0.65f), mark,
                  std::max(1.5f, radius * 0.11f));
    draw->AddLine(ImVec2(cx - s * 0.12f, cy + s * 0.68f), ImVec2(cx + s * 0.42f, cy - s * 0.70f), mark,
                  std::max(1.5f, radius * 0.11f));
    draw->AddLine(ImVec2(cx + s * 0.56f, cy + s * 0.55f), ImVec2(cx + s * 0.78f, cy - s * 0.35f), rim,
                  std::max(1.2f, radius * 0.08f));
}

void draw_panel(ImDrawList *draw, const HuntBar &bar, const Picture &pic,
                float panel_x, float panel_y, float panel_w, float panel_h) {
    const float opacity = bar.here ? 1.0f : 0.58f;
    const float radius = std::max(2.0f, panel_h * 0.045f);
    const ImVec2 p0(panel_x, panel_y), p1(panel_x + panel_w, panel_y + panel_h);

    const ImU32 tl = with_alpha(IM_COL32(17, 100, 101, 214), opacity);
    const ImU32 tr = with_alpha(IM_COL32(8, 69, 78, 210), opacity);
    const ImU32 br = with_alpha(IM_COL32(4, 47, 60, 220), opacity);
    const ImU32 bl = with_alpha(IM_COL32(12, 80, 85, 220), opacity);
    draw->AddRectFilledMultiColor(p0, p1, tl, tr, br, bl);
    draw->AddRect(p0, p1, with_alpha(IM_COL32(0, 18, 25, 245), opacity), radius, 0, 1.5f);
    draw->AddRect(ImVec2(p0.x + 2.0f, p0.y + 2.0f), ImVec2(p1.x - 2.0f, p1.y - 2.0f),
                  with_alpha(IM_COL32(74, 174, 164, 110), opacity), radius * 0.8f, 0, 1.0f);

    // Fine teal grain and a restrained upper rule reproduce the Wilds panel's textured feel.
    draw->PushClipRect(p0, p1, true);
    const float hatch_step = std::max(12.0f, panel_h * 0.23f);
    for (float sx = panel_x - panel_h; sx < panel_x + panel_w; sx += hatch_step) {
        draw->AddLine(ImVec2(sx, panel_y + panel_h), ImVec2(sx + panel_h * 0.65f, panel_y),
                      with_alpha(IM_COL32(114, 210, 195, 17), opacity), 1.0f);
    }
    draw->AddLine(ImVec2(panel_x + panel_w * 0.015f, panel_y + panel_h * 0.15f),
                  ImVec2(panel_x + panel_w * 0.985f, panel_y + panel_h * 0.15f),
                  with_alpha(IM_COL32(111, 196, 179, 32), opacity), 1.0f);
    draw->PopClipRect();

    const float emblem_cx = panel_x + panel_w * 0.095f;
    const float emblem_cy = panel_y + panel_h * 0.49f;
    draw_emblem(draw, emblem_cx, emblem_cy, panel_h * 0.31f, opacity);

    ImFont *font = ImGui::GetFont();
    const float name_size = std::max(7.0f, panel_h * 0.205f);
    const float name_x = panel_x + panel_w * 0.19f;
    const float name_y = panel_y + panel_h * 0.12f;
    char fitted[64];
    const float name_room = panel_w * 0.56f;
    fit_name(font, name_size, bar.name[0] ? bar.name : "Monster", name_room, fitted, sizeof fitted);
    draw->AddText(font, name_size, ImVec2(name_x + 1.0f, name_y + 1.5f),
                  with_alpha(IM_COL32(0, 13, 20, 220), opacity), fitted);
    draw->AddText(font, name_size, ImVec2(name_x, name_y),
                  with_alpha(IM_COL32(250, 246, 236, 255), opacity), fitted);

    const float gauge_x = panel_x + panel_w * 0.19f;
    const float gauge_w = panel_w * 0.49f;
    const float gauge_y = panel_y + panel_h * 0.62f;
    const float gauge_h = std::max(2.0f, panel_h * 0.065f);
    const float fill = bar.max > 0 ? std::clamp((float)bar.hp / (float)bar.max, 0.0f, 1.0f) : 0.0f;
    const float fill_w = gauge_w * fill;
    const ImVec2 track0(gauge_x, gauge_y), track1(gauge_x + gauge_w, gauge_y + gauge_h);

    // Dark recess and pink bloom under the bright, fine Wilds-style health ribbon.
    draw->AddRectFilled(ImVec2(track0.x - gauge_h * 1.8f, track0.y - gauge_h * 1.7f),
                        ImVec2(track1.x + gauge_h * 1.8f, track1.y + gauge_h * 1.7f),
                        with_alpha(IM_COL32(0, 13, 20, 132), opacity), gauge_h * 1.3f);
    draw->AddRectFilled(ImVec2(track0.x, track0.y - gauge_h * 0.9f),
                        ImVec2(track1.x, track1.y + gauge_h * 0.9f),
                        with_alpha(IM_COL32(255, 92, 208, 35), opacity), gauge_h);
    draw->AddRectFilled(track0, track1, with_alpha(IM_COL32(5, 29, 35, 235), opacity), gauge_h * 0.5f);
    if (fill_w > 1.0f) {
        const ImVec2 fill0(track0.x, track0.y), fill1(track0.x + fill_w, track1.y);
        draw->AddRectFilled(ImVec2(fill0.x, fill0.y - gauge_h * 0.45f),
                            ImVec2(fill1.x, fill1.y + gauge_h * 0.45f),
                            with_alpha(IM_COL32(255, 74, 205, 65), opacity), gauge_h);
        draw->AddRectFilledMultiColor(fill0, fill1,
            with_alpha(IM_COL32(255, 220, 249, 255), opacity),
            with_alpha(IM_COL32(255, 181, 238, 255), opacity),
            with_alpha(IM_COL32(223, 91, 202, 255), opacity),
            with_alpha(IM_COL32(255, 142, 225, 255), opacity));
        draw->AddLine(ImVec2(fill0.x, fill0.y + 0.5f), ImVec2(fill1.x, fill0.y + 0.5f),
                      with_alpha(IM_COL32(255, 246, 255, 210), opacity), std::max(1.0f, gauge_h * 0.20f));
    }

    // Moving endpoint and the small arrow/leaf ornaments.
    const float marker_x = gauge_x + fill_w;
    const float marker_h = panel_h * 0.34f;
    draw->AddLine(ImVec2(marker_x, gauge_y - marker_h * 0.5f),
                  ImVec2(marker_x, gauge_y + gauge_h + marker_h * 0.5f),
                  with_alpha(IM_COL32(255, 106, 219, 255), opacity), std::max(1.5f, gauge_h * 0.45f));
    draw->AddTriangleFilled(ImVec2(marker_x, gauge_y - marker_h * 0.5f),
                            ImVec2(marker_x - marker_h * 0.12f, gauge_y - marker_h * 0.26f),
                            ImVec2(marker_x + marker_h * 0.12f, gauge_y - marker_h * 0.26f),
                            with_alpha(IM_COL32(255, 204, 246, 255), opacity));
    const float ornament = std::max(2.0f, panel_h * 0.055f);
    const ImU32 ornament_color = with_alpha(IM_COL32(222, 215, 171, 235), opacity);
    draw->AddLine(ImVec2(gauge_x - ornament * 2.2f, gauge_y + gauge_h * 0.5f),
                  ImVec2(gauge_x - ornament * 0.45f, gauge_y + gauge_h * 0.5f),
                  ornament_color, std::max(1.0f, ornament * 0.20f));
    draw->AddTriangleFilled(ImVec2(gauge_x - ornament * 0.5f, gauge_y + gauge_h * 0.5f),
                            ImVec2(gauge_x - ornament * 1.5f, gauge_y - ornament * 0.55f),
                            ImVec2(gauge_x - ornament * 1.5f, gauge_y + gauge_h + ornament * 0.55f),
                            ornament_color);
    draw->AddLine(ImVec2(gauge_x + gauge_w + ornament * 0.45f, gauge_y + gauge_h * 0.5f),
                  ImVec2(gauge_x + gauge_w + ornament * 2.2f, gauge_y + gauge_h * 0.5f),
                  ornament_color, std::max(1.0f, ornament * 0.20f));
    draw->AddTriangleFilled(ImVec2(gauge_x + gauge_w + ornament * 0.5f, gauge_y + gauge_h * 0.5f),
                            ImVec2(gauge_x + gauge_w + ornament * 1.5f, gauge_y - ornament * 0.55f),
                            ImVec2(gauge_x + gauge_w + ornament * 1.5f, gauge_y + gauge_h + ornament * 0.55f),
                            ornament_color);

    char percent[24], raw[40];
    std::snprintf(percent, sizeof percent, "%.2f%%", fill * 100.0f);
    std::snprintf(raw, sizeof raw, "%d / %d", bar.hp, bar.max);
    const float value_size = std::max(7.0f, panel_h * 0.225f);
    const float value_right = panel_x + panel_w * 0.97f;
    const float value_y = panel_y + panel_h * 0.17f;
    const ImVec2 percent_size = font->CalcTextSizeA(value_size, FLT_MAX, 0.0f, percent);
    const ImVec2 percent_at(value_right - percent_size.x, value_y);
    draw->AddText(font, value_size, ImVec2(percent_at.x + 1.0f, percent_at.y + 1.5f),
                  with_alpha(IM_COL32(0, 13, 20, 225), opacity), percent);
    draw->AddText(font, value_size, percent_at,
                  with_alpha(IM_COL32(255, 247, 241, 255), opacity), percent);

    const float raw_size = std::max(6.0f, panel_h * 0.105f);
    const ImVec2 raw_extent = font->CalcTextSizeA(raw_size, FLT_MAX, 0.0f, raw);
    const ImVec2 raw_at(value_right - raw_extent.x, panel_y + panel_h * 0.72f);
    draw->AddText(font, raw_size, ImVec2(raw_at.x + 1.0f, raw_at.y + 1.0f),
                  with_alpha(IM_COL32(0, 13, 20, 220), opacity), raw);
    draw->AddText(font, raw_size, raw_at,
                  with_alpha(IM_COL32(190, 226, 215, 255), opacity), raw);

    (void)pic;
}

} // namespace

extern "C" void huntbars_draw(float display_w, float display_h) {
    if (display_w <= 0.0f || display_h <= 0.0f) return;

    HuntBarsView view{};
    if (!huntbars_view(&view) || view.nbar <= 0) return;

    const Picture pic = picture(display_w, display_h);
    if (pic.w <= 0.0f || pic.h <= 0.0f) return;

    const Room room = available_room(pic, display_w, display_h);
    const float margin = BAR_MARGIN * pic.h;
    const float natural_w = BAR_LENGTH * pic.h;
    const float panel_h = std::max(7.0f, BAR_HEIGHT * pic.h);
    const float gap = std::max(2.0f, BAR_GAP * pic.h);
    const float block_h = view.nbar * panel_h + (view.nbar - 1) * gap;

    float panel_w = std::min(natural_w, room.right - std::max(room.left + margin, pic.x + margin));
    float y = pic.y + margin;

    // If the space beside the hunter's HP bar is too narrow, use a full-width row below it.
    if (panel_w < BAR_MIN_ROOM * pic.h) {
        panel_w = std::min(natural_w, pic.w - margin * 2.0f);
        y = std::max(y, room.under + margin);
    }
    panel_w = std::max(1.0f, panel_w);
    float x = std::clamp(room.right - panel_w, pic.x + margin, pic.x + pic.w - panel_w - margin);

    // Do not cover the optional FPS plate when it is at the top of the screen.
    float fps[4];
    if (perfstats_rect(fps) && fps[0] < x + panel_w && fps[2] > x &&
        fps[1] < pic.y + pic.h * 0.20f && fps[3] > y)
        y = fps[3] + margin * 0.5f;

    y = std::clamp(y, pic.y + margin, std::max(pic.y + margin, pic.y + pic.h - block_h - margin));
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < view.nbar && i < HUNT_BARS; ++i)
        draw_panel(draw, view.bar[i], pic, x, y + i * (panel_h + gap), panel_w, panel_h);
}
