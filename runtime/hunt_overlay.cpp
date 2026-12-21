// Monster health bar, name and percentage.
// The geometry keeps Khorne's original 46%-length / 3%-height proportions; the pink line,
// damage trail, end ornaments and label placement come from the supplied Claude version.
// The six authored PNG layers are embedded and uploaded as ImGui textures; no preview or monster/status icon is used.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>

#include <SDL3/SDL.h>

#include "imgui_internal.h"
#include "config.h"
#include "hud_parts.h"
#include "hunt_bars.h"
#include "imgui.h"
#include "perfstats.h"
#include "touch.h"

namespace {
const char kBarTrackPng[] =
#include "hunt_overlay_assets/bar_track.inc"
const char kBarFillPng[] =
#include "hunt_overlay_assets/bar_fill.inc"
const char kBarTrailPng[] =
#include "hunt_overlay_assets/bar_trail.inc"
const char kBarTipPng[] =
#include "hunt_overlay_assets/bar_tip.inc"
const char kBarCapLeftPng[] =
#include "hunt_overlay_assets/cap_left.inc"
const char kBarCapRightPng[] =
#include "hunt_overlay_assets/cap_right.inc"

struct BarTextures {
    ImTextureData *track = nullptr;
    ImTextureData *fill = nullptr;
    ImTextureData *trail = nullptr;
    ImTextureData *tip = nullptr;
    ImTextureData *cap_left = nullptr;
    ImTextureData *cap_right = nullptr;
    bool initialized = false;
};
BarTextures g_bar_textures;

ImU32 with_alpha(ImU32 color, float opacity);

bool decode_base64(const char *encoded, std::vector<uint8_t> &bytes) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!encoded) return false;
    uint32_t accumulator = 0;
    int bits = -8;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(encoded); *p; ++p) {
        if (*p == '=') break;
        const char *found = std::strchr(alphabet, (int)*p);
        if (!found) continue;
        accumulator = (accumulator << 6) | (uint32_t)(found - alphabet);
        bits += 6;
        if (bits >= 0) {
            bytes.push_back((uint8_t)((accumulator >> bits) & 0xffu));
            bits -= 8;
        }
    }
    return !bytes.empty();
}

ImTextureData *load_embedded_png(const char *encoded) {
    std::vector<uint8_t> bytes;
    if (!decode_base64(encoded, bytes)) return nullptr;
    SDL_IOStream *io = SDL_IOFromConstMem(bytes.data(), bytes.size());
    if (!io) return nullptr;
    SDL_Surface *source = SDL_LoadSurface_IO(io, true);
    if (!source) return nullptr;
    SDL_Surface *rgba = SDL_ConvertSurface(source, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(source);
    if (!rgba) return nullptr;

    ImTextureData *texture = IM_NEW(ImTextureData)();
    texture->Create(ImTextureFormat_RGBA32, rgba->w, rgba->h);
    texture->UseColors = true;
    for (int y = 0; y < rgba->h; ++y) {
        std::memcpy(texture->Pixels + (size_t)y * (size_t)rgba->w * 4u,
                    (const uint8_t *)rgba->pixels + (size_t)y * (size_t)rgba->pitch,
                    (size_t)rgba->w * 4u);
    }
    SDL_DestroySurface(rgba);
    ImGui::RegisterUserTexture(texture);
    return texture;
}

void ensure_bar_textures() {
    if (g_bar_textures.initialized) return;
    g_bar_textures.initialized = true;
    // The six authored PNG layers from the user's ZIP. preview.png is not loaded.
    g_bar_textures.track = load_embedded_png(kBarTrackPng);
    g_bar_textures.fill = load_embedded_png(kBarFillPng);
    g_bar_textures.trail = load_embedded_png(kBarTrailPng);
    g_bar_textures.tip = load_embedded_png(kBarTipPng);
    g_bar_textures.cap_left = load_embedded_png(kBarCapLeftPng);
    g_bar_textures.cap_right = load_embedded_png(kBarCapRightPng);
}

void add_bar_image(ImDrawList *draw, ImTextureData *texture, ImVec2 p0, ImVec2 p1,
                   float opacity, ImVec2 uv0 = ImVec2(0, 0), ImVec2 uv1 = ImVec2(1, 1)) {
    if (!texture || p1.x <= p0.x || p1.y <= p0.y) return;
    draw->AddImage(texture->GetTexRef(), p0, p1, uv0, uv1,
                   with_alpha(IM_COL32(255, 255, 255, 255), opacity));
}

constexpr float CANVAS_H = 720.0f;
// Original Khorne proportions: 46% of the picture height long, 3% tall.
constexpr float BAR_LENGTH = 0.46f;
constexpr float BAR_BODY_H = 0.03f;
constexpr float BAR_CAP_ANCHOR = 39.0f / 1050.0f; // cap PNG diamond centre from its left edge
constexpr float BAR_GAP = 0.30f;       // of the original plate height
constexpr float BAR_MARGIN = 0.02f;    // of the picture height
constexpr float BAR_MIN_ROOM = 0.32f;  // Khorne's shortest width before moving below hunter HP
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
    const float cap_extra = natural_w * BAR_CAP_ANCHOR;
    out.panel_w = natural_w;
    out.body_h = std::max(5.0f, BAR_BODY_H * pic.h * scale);
    const float label_h = std::max(6.0f, BAR_TEXT_SIZE * out.body_h);
    const float label_gap = std::max(2.0f, BAR_LABEL_GAP * out.body_h);
    out.group_h = label_h * 2.0f + out.body_h + label_gap * 2.0f;
    out.gap = std::max(2.0f, BAR_GAP * out.body_h);
    count = std::clamp(count, 1, HUNT_BARS);
    out.block_h = count * out.group_h + (count - 1) * out.gap;

    const float min_x = pic.x + margin + cap_extra;
    const float max_x = pic.x + pic.w - margin - cap_extra - out.panel_w;
    if (custom_x >= 0.0f && custom_y >= 0.0f) {
        // Move HUD stores the visual centre; the cap PNGs extend equally at both ends.
        out.x = pic.x + std::clamp(custom_x, 0.0f, 1.0f) * pic.w - out.panel_w * 0.5f;
        out.x = std::clamp(out.x, min_x, std::max(min_x, max_x));
        out.y = pic.y + std::clamp(custom_y, 0.0f, 1.0f) * pic.h - out.block_h * 0.5f;
    } else {
        const Room room = available_room(pic, display_w, display_h);
        const float left_limit = std::max(room.left + margin, pic.x + margin) + cap_extra;
        const float right_limit = room.right - margin - cap_extra;
        out.panel_w = std::min(natural_w, right_limit - left_limit);
        out.y = pic.y + margin;
        if (out.panel_w < BAR_MIN_ROOM * pic.h * scale) {
            // Khorne's fallback: move below the hunter's HP area, still respecting the target-camera edge.
            out.panel_w = std::max(1.0f, std::min(natural_w, right_limit - min_x));
            out.y = std::max(out.y, room.under + margin);
            out.x = std::max(min_x, right_limit - out.panel_w);
        } else {
            out.panel_w = std::max(1.0f, out.panel_w);
            out.x = right_limit - out.panel_w;
        }
        float fps[4];
        const float left = out.x - out.panel_w * BAR_CAP_ANCHOR;
        const float right = out.x + out.panel_w + out.panel_w * BAR_CAP_ANCHOR;
        if (perfstats_rect(fps) && fps[0] < right && fps[2] > left &&
            fps[1] < pic.y + pic.h * 0.20f && fps[3] > out.y)
            out.y = fps[3] + margin * 0.5f;
    }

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
void draw_bar(ImDrawList *draw, ImFont *font, const HuntBar &bar, int slot,
              const BarLayout &layout, float panel_x, float group_y, float hud_opacity) {
    ensure_bar_textures();
    const float opacity = std::clamp(hud_opacity, 0.05f, 1.0f);
    const float w = layout.panel_w;
    const float h = layout.body_h;
    const float unit = w / 1050.0f;
    const float label_size = std::max(6.0f, BAR_TEXT_SIZE * h);
    const float label_gap = std::max(2.0f, BAR_LABEL_GAP * h);
    const float bar_y = group_y + label_size + label_gap;
    const float cy = bar_y + h * 0.5f;

    const float hp = bar.max > 0 ? std::clamp((float)bar.hp / (float)bar.max, 0.0f, 1.0f) : 0.0f;
    const float trail = std::clamp(trail_value(slot, bar, hp), hp, 1.0f);
    const float end_x = panel_x + w * hp;

    // Use the authored PNG layers in order; UV cropping follows the live HP fraction.
    add_bar_image(draw, g_bar_textures.track, ImVec2(panel_x, bar_y),
                  ImVec2(panel_x + w, bar_y + h), opacity);
    if (trail > hp + 0.0001f) {
        add_bar_image(draw, g_bar_textures.trail,
                      ImVec2(panel_x + w * hp, bar_y), ImVec2(panel_x + w * trail, bar_y + h),
                      opacity, ImVec2(hp, 0), ImVec2(trail, 1));
    }
    if (hp > 0.0f) {
        add_bar_image(draw, g_bar_textures.fill, ImVec2(panel_x, bar_y),
                      ImVec2(end_x, bar_y + h), opacity, ImVec2(0, 0), ImVec2(hp, 1));
        const float tip_w = 48.0f * unit, tip_h = 108.0f * unit;
        add_bar_image(draw, g_bar_textures.tip,
                      ImVec2(end_x - tip_w * 0.5f, cy - tip_h * 0.5f),
                      ImVec2(end_x + tip_w * 0.5f, cy + tip_h * 0.5f), opacity);
    }

    // The cap diamonds align with the track edge and each cap's ornament extends outwards.
    const float cap_h = 56.0f * unit;
    add_bar_image(draw, g_bar_textures.cap_left,
                  ImVec2(panel_x - 39.0f * unit, cy - cap_h * 0.5f),
                  ImVec2(panel_x + 9.0f * unit, cy + cap_h * 0.5f), opacity);
    add_bar_image(draw, g_bar_textures.cap_right,
                  ImVec2(panel_x + w - 9.0f * unit, cy - cap_h * 0.5f),
                  ImVec2(panel_x + w + 39.0f * unit, cy + cap_h * 0.5f), opacity);

    char fitted[64];
    fit_name(font, label_size, bar.name[0] ? bar.name : "Monster", w * 0.88f, fitted, sizeof fitted);
    draw_text_shadow(draw, font, label_size, ImVec2(panel_x + 10.0f * unit, group_y),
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
    const float cap_extra = layout.panel_w * BAR_CAP_ANCHOR;
    rect[0] = layout.x - cap_extra;
    rect[1] = layout.y;
    rect[2] = layout.x + layout.panel_w + cap_extra;
    rect[3] = layout.y + layout.block_h;
    return true;
}

extern "C" void huntbars_draw(float display_w, float display_h) {
    if (display_w <= 0.0f || display_h <= 0.0f) return;
    HuntBarsView view{};
    if (!editor_preview(&view) || view.nbar <= 0) return;

    int profile = g_hud_prof_now;
    if (profile < 0 || profile >= HUD_PROFILES) profile = g_touch_hud ? HUD_TOUCH : HUD_PLAIN;
    // Treat the monster bars as part of the game's HP-bars HUD group: hide and fade them with that group.
    if (g_hud_hidden[profile][HP_BARS]) return;
    float hud_opacity = g_hud_alpha[profile][HP_BARS];
    if (!std::isfinite(hud_opacity)) hud_opacity = 1.0f;
    hud_opacity = std::clamp(hud_opacity, 0.05f, 1.0f);

    const BarLayout layout = bar_layout(display_w, display_h, view.nbar);
    if (layout.panel_w <= 0.0f || layout.group_h <= 0.0f) return;

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    ImFont *font = ImGui::GetFont();
    for (int i = 0; i < view.nbar && i < HUNT_BARS; ++i)
        draw_bar(draw, font, view.bar[i], i, layout, layout.x,
                 layout.y + i * (layout.group_h + layout.gap), hud_opacity);
}
