// Monster health bar, name and percentage.
// Layout and dimensions follow WildsHUD's MonsterHealth.lua NativeBar defaults.
// The WildsHUD.pak texture is the separate monster-status icon atlas, not the HP gauge;
// MonsterHealth.lua instead duplicates the game's live UI020003 gauge nodes. No status
// icons or screenshot/preview artwork are used by this MHGU renderer.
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
constexpr float CANVAS_H = 720.0f;
constexpr float BAR_LENGTH = 525.0f / CANVAS_H;
constexpr float BAR_BODY_H = 27.0f / CANVAS_H;
constexpr float BAR_GROUP_H = 91.0f / CANVAS_H; // name at -52; value anchor at +39; gauge is 0..27
constexpr float BAR_LABEL_LEFT = 28.0f / 525.0f; // Lua name anchor minus the group's 14-unit offset
constexpr float BAR_VALUE_RIGHT = 499.8f / 525.0f; // Lua value anchor plus group's 14-unit offset
constexpr float BAR_GAP = 0.018f;
constexpr float BAR_MARGIN = 0.018f;
constexpr float BAR_MIN_ROOM = 0.32f;

struct Picture { float x, y, w, h; };
struct Room { float right, left, under; };
struct BarLayout {
    Picture pic{};
    float x = 0.0f, y = 0.0f, panel_w = 0.0f;
    float group_h = 0.0f, body_h = 0.0f, gap = 0.0f, block_h = 0.0f, scale = 1.0f;
};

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

void draw_text_shadow(ImDrawList *draw, ImFont *font, float size, ImVec2 at,
                      ImU32 color, float opacity, const char *text) {
    const ImU32 shadow = with_alpha(IM_COL32(5, 8, 12, 220), opacity);
    draw->AddText(font, size, ImVec2(at.x + 1.0f, at.y + 1.2f), shadow, text);
    draw->AddText(font, size, at, with_alpha(color, opacity), text);
}

void fit_name(ImFont *font, float size, const char *source, float room, char *out, size_t capacity) {
    out[0] = 0;
    if (!source || !*source || room <= 0.0f) return;
    float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, source).x;
    if (width <= room) { std::snprintf(out, capacity, "%s", source); return; }
    const char *ellipsis = font->IsGlyphInFont(0x2026) ? "\xe2\x80\xa6" : "...";
    for (size_t n = std::strlen(source); n > 0;) {
        do { --n; } while (n > 0 && (static_cast<unsigned char>(source[n]) & 0xc0u) == 0x80u);
        size_t end = n;
        while (end > 0 && source[end - 1] == ' ') --end;
        if (!end) break;
        char candidate[96];
        std::snprintf(candidate, sizeof candidate, "%.*s%s",
                      (int)std::min(end, sizeof candidate - 8), source, ellipsis);
        if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, candidate).x <= room) {
            std::snprintf(out, capacity, "%s", candidate);
            return;
        }
    }
}

bool part_box(int part, const Picture &pic, float display_w, float display_h, float rect[4]) {
    if (touch_hud_zone(part, display_w, display_h, rect)) return true;
    int profile = g_hud_prof_now;
    if (profile < 0 || profile >= HUD_PROFILES) profile = g_touch_hud ? HUD_TOUCH : HUD_PLAIN;
    if (g_hud_hidden[profile][part]) return false;
    float box[4];
    hud_box(part, profile, g_hud_arts_top, box);
    rect[0] = pic.x + box[0] * pic.w / 1280.0f;
    rect[1] = pic.y + box[1] * pic.h / CANVAS_H;
    rect[2] = pic.x + box[2] * pic.w / 1280.0f;
    rect[3] = pic.y + box[3] * pic.h / CANVAS_H;
    return true;
}

Room available_room(const Picture &pic, float display_w, float display_h) {
    const float margin = BAR_MARGIN * pic.h;
    Room room{pic.x + pic.w - margin, pic.x, pic.y};
    float rect[4];

    // Do not cover the target-camera widget at the top right.
    if (part_box(HP_TARGET, pic, display_w, display_h, rect) &&
        rect[1] < pic.y + 0.34f * pic.h && rect[0] > pic.x + 0.5f * pic.w)
        room.right = std::min(room.right, rect[0] - margin);

    // Prefer the open space to the right of the hunter's own HP bars.
    if (part_box(HP_BARS, pic, display_w, display_h, rect) &&
        rect[1] < pic.y + 0.34f * pic.h) {
        room.left = rect[2];
        room.under = rect[3];
    }
    return room;
}

BarLayout bar_layout(float display_w, float display_h, int count) {
    BarLayout out{};
    if (display_w <= 0.0f || display_h <= 0.0f) return out;
    out.pic = picture(display_w, display_h);
    const Picture &pic = out.pic;
    if (pic.w <= 0.0f || pic.h <= 0.0f) return out;

    float custom_x = -1.0f, custom_y = -1.0f, scale = 1.0f;
    touch_bars_place(&custom_x, &custom_y, &scale);
    scale = std::clamp(scale, 0.5f, 2.0f);
    out.scale = scale;

    const float margin = BAR_MARGIN * pic.h;
    const float natural_w = std::min(BAR_LENGTH * pic.h * scale, std::max(1.0f, pic.w - margin * 2.0f));
    out.body_h = BAR_BODY_H * pic.h * scale;
    out.group_h = BAR_GROUP_H * pic.h * scale;
    out.gap = std::max(2.0f, BAR_GAP * pic.h * scale);
    count = std::clamp(count, 1, HUNT_BARS);
    out.block_h = count * out.group_h + (count - 1) * out.gap;

    if (custom_x >= 0.0f && custom_y >= 0.0f) {
        out.panel_w = natural_w;
        // The draggable rectangle includes the name, which begins 28 native units left of the fill.
        out.x = pic.x + std::clamp(custom_x, 0.0f, 1.0f) * pic.w - out.panel_w * (1.0f - BAR_LABEL_LEFT) * 0.5f;
        out.y = pic.y + std::clamp(custom_y, 0.0f, 1.0f) * pic.h - out.block_h * 0.5f;
    } else {
        const Room room = available_room(pic, display_w, display_h);
        const float label_overhang = natural_w * BAR_LABEL_LEFT;
        const float minimum_left = std::max(room.left + margin, pic.x + margin) + label_overhang;
        out.panel_w = std::min(natural_w, room.right - minimum_left);
        out.y = pic.y + margin;
        if (out.panel_w < BAR_MIN_ROOM * pic.h * scale) {
            out.panel_w = natural_w;
            out.y = std::max(out.y, room.under + margin);
        }
        out.panel_w = std::max(1.0f, out.panel_w);
        out.x = std::clamp(room.right - out.panel_w,
                           pic.x + margin + out.panel_w * BAR_LABEL_LEFT,
                           std::max(pic.x + margin + out.panel_w * BAR_LABEL_LEFT,
                                    pic.x + pic.w - out.panel_w - margin));
        float fps[4];
        const float left = out.x - out.panel_w * BAR_LABEL_LEFT;
        if (perfstats_rect(fps) && fps[0] < out.x + out.panel_w && fps[2] > left &&
            fps[1] < pic.y + pic.h * 0.20f && fps[3] > out.y)
            out.y = fps[3] + margin * 0.5f;
    }

    const float left = out.x - out.panel_w * BAR_LABEL_LEFT;
    const float right = out.x + out.panel_w;
    const float max_left = pic.x + margin;
    const float max_right = pic.x + pic.w - margin;
    if (right - left <= max_right - max_left)
        out.x = std::clamp(out.x, max_left + out.panel_w * BAR_LABEL_LEFT,
                          max_left + (max_right - max_left) - out.panel_w * (1.0f - BAR_LABEL_LEFT));
    out.y = std::clamp(out.y, pic.y + margin,
                       std::max(pic.y + margin, pic.y + pic.h - out.block_h - margin));
    return out;
}

void draw_bar(ImDrawList *draw, ImFont *font, const HuntBar &bar,
              const BarLayout &layout, float panel_x, float group_y) {
    const float opacity = bar.here ? 1.0f : 0.62f;
    const float w = layout.panel_w;
    const float h = layout.body_h;
    const float base_y = group_y + (52.0f / 91.0f) * layout.group_h;
    const float back_x = panel_x - w * (7.0f / 525.0f);
    const float back_w = w * (538.0f / 525.0f);
    const float radius = std::max(1.0f, h * 0.13f);
    const ImVec2 back0(back_x, base_y);
    const ImVec2 back1(back_x + back_w, base_y + h);

    // WildsHUD's native gauge has a translucent dark base, then a two-colour material fill.
    draw->AddRectFilled(back0, back1, with_alpha(IM_COL32(28, 28, 34, 160), opacity), radius);
    draw->AddRect(back0, back1, with_alpha(IM_COL32(220, 221, 226, 92), opacity), radius, 0,
                  std::max(1.0f, h * 0.035f));

    const float hp = bar.max > 0 ? std::clamp((float)bar.hp / (float)bar.max, 0.0f, 1.0f) : 0.0f;
    const float fill_w = w * hp;
    if (fill_w > 1.0f) {
        const ImVec2 fill0(panel_x, base_y + h * 0.055f);
        const ImVec2 fill1(panel_x + fill_w, base_y + h * 0.945f);
        const ImU32 pink_light = with_alpha(IM_COL32(255, 189, 243, 255), opacity); // MonsterHealth.lua Pink light
        const ImU32 pink_base = with_alpha(IM_COL32(213, 126, 202, 255), opacity);  // MonsterHealth.lua Pink base
        draw->AddRectFilledMultiColor(fill0, fill1, pink_light, pink_light, pink_base, pink_base);
        draw->AddLine(ImVec2(fill0.x + radius, fill0.y + 1.0f),
                      ImVec2(std::max(fill0.x + radius, fill1.x - radius), fill0.y + 1.0f),
                      with_alpha(IM_COL32(255, 240, 252, 150), opacity), std::max(1.0f, h * 0.045f));
        const float end_x = std::min(panel_x + fill_w, panel_x + w);
        draw->AddLine(ImVec2(end_x, base_y + h * 0.08f), ImVec2(end_x, base_y + h * 0.92f),
                      with_alpha(IM_COL32(255, 222, 248, 220), opacity), std::max(1.0f, h * 0.045f));
    }

    const float name_size = std::max(7.0f, (20.0f / CANVAS_H) * layout.pic.h * layout.scale);
    const float name_x = panel_x - w * BAR_LABEL_LEFT;
    const float name_y = group_y;
    char fitted[64];
    fit_name(font, name_size, bar.name[0] ? bar.name : "Monster", w * 0.88f, fitted, sizeof fitted);
    draw_text_shadow(draw, font, name_size, ImVec2(name_x, name_y),
                     IM_COL32(247, 247, 244, 255), opacity, fitted);

    // WildsHUD.lua's default HP value is Percent, placed inside the right end of the gauge.
    char percent[24];
    std::snprintf(percent, sizeof percent, "%.2f %%", hp * 100.0f);
    const float value_size = std::max(6.0f, (16.0f / CANVAS_H) * layout.pic.h * layout.scale);
    const ImVec2 extent = font->CalcTextSizeA(value_size, FLT_MAX, 0.0f, percent);
    const ImVec2 at(panel_x + w * BAR_VALUE_RIGHT - extent.x,
                    group_y + layout.group_h - value_size);
    draw_text_shadow(draw, font, value_size, at, IM_COL32(255, 250, 255, 255), opacity, percent);
}

bool editor_preview(HuntBarsView *view) {
    if (huntbars_view(view) && view->nbar > 0) return true;
    if (!touch_editor_open() || !config_live_monster_bars()) return false;
    view->nbar = 1;
    view->bar[0].hp = 1900;
    view->bar[0].max = 2546;
    view->bar[0].here = false;
    std::snprintf(view->bar[0].name, sizeof view->bar[0].name, "Monster");
    return true;
}
} // namespace

extern "C" bool huntbars_editor_rect(float display_w, float display_h, float rect[4]) {
    if (!rect || display_w <= 0.0f || display_h <= 0.0f || !config_live_monster_bars()) return false;
    HuntBarsView view{};
    const int count = huntbars_view(&view) && view.nbar > 0 ? view.nbar : 1;
    const BarLayout layout = bar_layout(display_w, display_h, count);
    if (layout.panel_w <= 0.0f || layout.group_h <= 0.0f || layout.block_h <= 0.0f) return false;
    rect[0] = layout.x - layout.panel_w * BAR_LABEL_LEFT;
    rect[1] = layout.y;
    rect[2] = layout.x + layout.panel_w;
    rect[3] = layout.y + layout.block_h;
    return true;
}

extern "C" void huntbars_draw(float display_w, float display_h) {
    if (display_w <= 0.0f || display_h <= 0.0f) return;
    HuntBarsView view{};
    if (!editor_preview(&view) || view.nbar <= 0) return;

    const BarLayout layout = bar_layout(display_w, display_h, view.nbar);
    if (layout.panel_w <= 0.0f || layout.group_h <= 0.0f) return;

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    ImFont *font = ImGui::GetFont();
    for (int i = 0; i < view.nbar && i < HUNT_BARS; ++i)
        draw_bar(draw, font, view.bar[i], layout, layout.x,
                 layout.y + i * (layout.group_h + layout.gap));
}
