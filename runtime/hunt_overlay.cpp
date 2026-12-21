// Monster health bar, name and percentage.
// The geometry keeps Khorne's original 46%-length / 3%-height proportions; the pink line,
// damage trail, end ornaments and label placement come from the supplied Claude version.
// Drawn entirely with ImDrawList: no PNG, PAK texture, monster icon or status icon is loaded.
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
// Original Khorne proportions: 46% of the picture height long, 3% tall.
constexpr float BAR_LENGTH = 0.46f;
constexpr float BAR_BODY_H = 0.03f;
constexpr float BAR_LABEL_LEFT = 28.0f / 525.0f;
constexpr float BAR_GAP = 0.30f;       // of the original plate height
constexpr float BAR_MARGIN = 0.02f;    // of the picture height
constexpr float BAR_MIN_ROOM = 0.32f;  // Khorne's shortest width before moving below hunter HP
constexpr float BAR_AWAY_OPACITY = 0.55f;
constexpr float BAR_TEXT_SIZE = 0.64f; // of the original plate height
constexpr float BAR_LABEL_GAP = 0.30f; // of the original plate height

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
    // Khorne's plate height and typography, with the Claude layout's name-above / percent-below arrangement.
    out.body_h = std::max(5.0f, BAR_BODY_H * pic.h * scale);
    const float label_h = std::max(6.0f, BAR_TEXT_SIZE * out.body_h);
    const float label_gap = std::max(2.0f, BAR_LABEL_GAP * out.body_h);
    out.group_h = label_h * 2.0f + out.body_h + label_gap * 2.0f;
    out.gap = std::max(2.0f, BAR_GAP * out.body_h);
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

// Jejak damage: bagian putih di belakang isi yang menyusul HP setelah jeda singkat.
struct Trail { char name[48]; int max; float value, seen; double hold; };
Trail g_trail[HUNT_BARS];

float trail_value(int slot, const HuntBar &bar, float hp) {
    Trail &t = g_trail[slot];
    const double now = ImGui::GetTime();
    if (t.max != bar.max || std::strncmp(t.name, bar.name, sizeof t.name) != 0 || hp > t.value) {
        std::snprintf(t.name, sizeof t.name, "%s", bar.name);
        t.max = bar.max;
        t.value = t.seen = hp;
        t.hold = now;
    }
    if (hp < t.seen) t.hold = now + 0.6; // kena damage: tahan dulu jejaknya
    t.seen = hp;
    if (now > t.hold) t.value = std::max(hp, t.value - ImGui::GetIO().DeltaTime * 0.25f);
    return t.value;
}

// Garis horizontal membulat; tebal diukur dari titik tengah cy.
void draw_strip(ImDrawList *draw, float x0, float x1, float cy, float thick, ImU32 color, float opacity) {
    if (x1 - x0 < 0.5f) return;
    draw->AddRectFilled(ImVec2(x0, cy - thick * 0.5f), ImVec2(x1, cy + thick * 0.5f),
                        with_alpha(color, opacity), thick * 0.5f);
}

void draw_diamond(ImDrawList *draw, float x, float cy, float half_w, float half_h, ImU32 color, float opacity) {
    draw->AddQuadFilled(ImVec2(x, cy - half_h), ImVec2(x + half_w, cy), ImVec2(x, cy + half_h),
                        ImVec2(x - half_w, cy), with_alpha(color, opacity));
}

// Hiasan ujung; dir = -1 untuk kiri, +1 untuk kanan (x = tepi bar).
void draw_cap(ImDrawList *draw, float x, float cy, float u, float dir, float opacity) {
    const ImU32 color = with_alpha(IM_COL32(226, 220, 190, 235), opacity);
    const float t = std::max(1.0f, 1.5f * u);
    const auto at = [&](float dx, float dy) { return ImVec2(x + dir * dx * u, cy + dy * u); };
    draw->AddQuad(at(1, 0), at(5, -4), at(9, 0), at(5, 4), color, t);
    draw->AddLine(at(8, -3), at(13, -8), color, t);
    draw->AddLine(at(13, -8), at(20, -8.5f), color, t);
    draw->AddLine(at(8, 3), at(13, 8), color, t);
    draw->AddLine(at(13, 8), at(20, 8.5f), color, t);
    draw->AddLine(at(9, 0), at(22, 0), color, t);
}

void draw_bar(ImDrawList *draw, ImFont *font, const HuntBar &bar, int slot,
              const BarLayout &layout, float panel_x, float group_y) {
    const float opacity = bar.here ? 1.0f : BAR_AWAY_OPACITY;
    const float unit = layout.pic.h * layout.scale / CANVAS_H;
    const float w = layout.panel_w;
    const float h = layout.body_h;
    const float label_size = std::max(6.0f, BAR_TEXT_SIZE * h);
    const float label_gap = std::max(2.0f, BAR_LABEL_GAP * h);
    const float bar_y = group_y + label_size + label_gap;
    const float cy = bar_y + h * 0.5f;

    const float hp = bar.max > 0 ? std::clamp((float)bar.hp / (float)bar.max, 0.0f, 1.0f) : 0.0f;
    const float trail = trail_value(slot, bar, hp);
    const float end_x = panel_x + w * hp;

    // Thin luminous Wilds-style line, scaled to Khorne's original 3%-of-picture plate height.
    draw_strip(draw, panel_x - 2.0f * unit, panel_x + w + 2.0f * unit, cy,
               h, IM_COL32(0, 10, 14, 70), opacity);
    draw_strip(draw, panel_x, panel_x + w, cy, h * 0.62f,
               IM_COL32(8, 20, 24, 190), opacity);
    // Damage trail remains behind the current HP fill and holds for 0.6 seconds.
    draw_strip(draw, panel_x, panel_x + w * trail, cy, h * 0.42f,
               IM_COL32(205, 210, 210, 235), opacity);
    if (hp > 0.0f) {
        draw_strip(draw, panel_x - 2.0f * unit, end_x, cy, h,
                   IM_COL32(255, 90, 210, 55), opacity);
        draw_strip(draw, panel_x, end_x, cy, h * 0.62f,
                   IM_COL32(213, 112, 196, 255), opacity);
        draw_strip(draw, panel_x, end_x, cy, h * 0.30f,
                   IM_COL32(255, 190, 240, 255), opacity);
        draw_strip(draw, panel_x, end_x, cy, std::max(1.0f, h * 0.12f),
                   IM_COL32(255, 242, 252, 255), opacity);
        draw_diamond(draw, end_x, cy, 3.5f * unit, h * 1.12f,
                     IM_COL32(255, 90, 215, 70), opacity);
        draw_diamond(draw, end_x, cy, 2.0f * unit, h * 1.08f,
                     IM_COL32(255, 160, 235, 255), opacity);
        draw_diamond(draw, end_x, cy, 0.9f * unit, h * 0.78f,
                     IM_COL32(255, 245, 253, 255), opacity);
    }
    draw_cap(draw, panel_x, cy, unit, -1.0f, opacity);
    draw_cap(draw, panel_x + w, cy, unit, 1.0f, opacity);

    char fitted[64];
    fit_name(font, label_size, bar.name[0] ? bar.name : "Monster", w * 0.88f, fitted, sizeof fitted);
    const float name_x = panel_x - w * BAR_LABEL_LEFT;
    draw_text_shadow(draw, font, label_size, ImVec2(name_x, group_y),
                     IM_COL32(247, 247, 244, 255), opacity, fitted);

    char percent[24];
    std::snprintf(percent, sizeof percent, "%.2f %%", hp * 100.0f);
    const ImVec2 extent = font->CalcTextSizeA(label_size, FLT_MAX, 0.0f, percent);
    const float value_right = panel_x + w - 8.0f * unit;
    draw_text_shadow(draw, font, label_size,
                     ImVec2(value_right - extent.x, bar_y + h + label_gap),
                     IM_COL32(255, 250, 255, 255), opacity, percent);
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
        draw_bar(draw, font, view.bar[i], i, layout, layout.x,
                 layout.y + i * (layout.group_h + layout.gap));
}
