// Monster health bars in the supplied WildsHUD visual style.
// The panel material is reconstructed from WildsHUD.png; the gauge frame comes from WildsHUD.pak.
// Wilds' Lua script clones private GUI nodes, which are not standalone resources available to MHGU.
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "hud_parts.h"
#include "hunt_bars.h"
#include "imgui.h"
#include "perfstats.h"
#include "touch.h"
#include "wilds_hud_art.h"

namespace {
constexpr float BAR_LENGTH = 0.46f;
constexpr float BAR_HEIGHT = 0.075f;
constexpr float BAR_GAP = 0.018f;
constexpr float BAR_MARGIN = 0.018f;
constexpr float BAR_MIN_ROOM = 0.32f;

struct Picture { float x, y, w, h; };
struct Room { float right, left, under; };
struct BarLayout {
    Picture pic{};
    float x = 0.0f, y = 0.0f, panel_w = 0.0f, panel_h = 0.0f, gap = 0.0f, block_h = 0.0f;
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
    if (touch_hud_zone(part, display_w, display_h, rect)) return true;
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

int base64_value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

size_t decode_base64(const char *src, uint8_t *dst, size_t capacity) {
    size_t written = 0;
    unsigned value = 0;
    int bits = -8;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(src); *p; ++p) {
        if (*p == '=') break;
        const int v = base64_value(*p);
        if (v < 0) continue;
        value = (value << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 0) {
            if (written < capacity) dst[written++] = (uint8_t)((value >> bits) & 0xffu);
            bits -= 8;
        }
    }
    return written;
}

ImTextureData *wilds_texture_data() {
    static ImGuiContext *registered_context = nullptr;
    static ImTextureData *texture = nullptr;
    ImGuiContext *context = ImGui::GetCurrentContext();
    if (!context) return nullptr;
    if (!texture) {
        texture = new ImTextureData();
        texture->Create(ImTextureFormat_RGBA32, wilds_hud_art::TEXTURE_W, wilds_hud_art::TEXTURE_H);
        auto *pixels = static_cast<uint8_t *>(texture->GetPixels());
        std::array<uint8_t, wilds_hud_art::PANEL_W * wilds_hud_art::PANEL_H / 2> panel_data{};
        std::array<uint8_t, wilds_hud_art::GAUGE_W * wilds_hud_art::GAUGE_H / 2> gauge_data{};
        const size_t panel_size = decode_base64(wilds_hud_art::PANEL_INDEX_B64, panel_data.data(), panel_data.size());
        const size_t gauge_size = decode_base64(wilds_hud_art::GAUGE_ALPHA_B64, gauge_data.data(), gauge_data.size());
        if (panel_size != panel_data.size() || gauge_size != gauge_data.size()) {
            delete texture;
            texture = nullptr;
            return nullptr;
        }
        std::memset(pixels, 0, texture->GetSizeInBytes());
        for (int y = 0; y < wilds_hud_art::PANEL_H; ++y) {
            for (int x = 0; x < wilds_hud_art::PANEL_W; ++x) {
                const int i = y * wilds_hud_art::PANEL_W + x;
                const uint8_t packed = panel_data[(size_t)i / 2];
                const uint8_t index = (i & 1) ? (packed >> 4) : (packed & 0x0f);
                const uint8_t *c = wilds_hud_art::PANEL_PALETTE[index];
                uint8_t *d = pixels + ((size_t)y * wilds_hud_art::TEXTURE_W + x) * 4;
                d[0] = c[0]; d[1] = c[1]; d[2] = c[2]; d[3] = 255;
            }
        }
        for (int y = 0; y < wilds_hud_art::GAUGE_H; ++y) {
            for (int x = 0; x < wilds_hud_art::GAUGE_W; ++x) {
                const int i = y * wilds_hud_art::GAUGE_W + x;
                const uint8_t packed = gauge_data[(size_t)i / 2];
                const uint8_t alpha4 = (i & 1) ? (packed >> 4) : (packed & 0x0f);
                uint8_t *d = pixels + ((size_t)(wilds_hud_art::GAUGE_Y + y) * wilds_hud_art::TEXTURE_W + x) * 4;
                d[0] = d[1] = d[2] = 255;
                d[3] = (uint8_t)(alpha4 * 17);
            }
        }
        texture->SetStatus(ImTextureStatus_WantCreate);
    }
    if (registered_context != context) {
        ImGui::GetPlatformIO().Textures.push_back(texture);
        registered_context = context;
    }
    if (texture->Status == ImTextureStatus_Destroyed)
        texture->SetStatus(ImTextureStatus_WantCreate);
    return texture;
}

Room available_room(const Picture &pic, float display_w, float display_h) {
    const float margin = BAR_MARGIN * pic.h;
    Room room{pic.x + pic.w - margin, pic.x, pic.y};
    float rect[4];

    if (part_box(HP_TARGET, pic, display_w, display_h, rect) &&
        rect[1] < pic.y + 0.34f * pic.h && rect[0] > pic.x + 0.5f * pic.w)
        room.right = std::min(room.right, rect[0] - margin);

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

    const float margin = BAR_MARGIN * pic.h;
    const float natural_w = std::min(BAR_LENGTH * pic.h * scale, std::max(1.0f, pic.w - margin * 2.0f));
    out.panel_h = std::min(BAR_HEIGHT * pic.h * scale, std::max(1.0f, pic.h - margin * 2.0f));
    out.gap = std::max(2.0f, BAR_GAP * pic.h * scale);
    count = std::clamp(count, 1, HUNT_BARS);
    out.block_h = count * out.panel_h + (count - 1) * out.gap;

    if (custom_x >= 0.0f && custom_y >= 0.0f) {
        out.panel_w = natural_w;
        out.x = pic.x + std::clamp(custom_x, 0.0f, 1.0f) * pic.w - out.panel_w * 0.5f;
        out.y = pic.y + std::clamp(custom_y, 0.0f, 1.0f) * pic.h - out.block_h * 0.5f;
    } else {
        const Room room = available_room(pic, display_w, display_h);
        out.panel_w = std::min(natural_w, room.right - std::max(room.left + margin, pic.x + margin));
        out.y = pic.y + margin;
        if (out.panel_w < BAR_MIN_ROOM * pic.h * scale) {
            out.panel_w = natural_w;
            out.y = std::max(out.y, room.under + margin);
        }
        out.panel_w = std::max(1.0f, out.panel_w);
        out.x = std::clamp(room.right - out.panel_w, pic.x + margin, pic.x + pic.w - out.panel_w - margin);
        float fps[4];
        if (perfstats_rect(fps) && fps[0] < out.x + out.panel_w && fps[2] > out.x &&
            fps[1] < pic.y + pic.h * 0.20f && fps[3] > out.y)
            out.y = fps[3] + margin * 0.5f;
    }

    out.x = std::clamp(out.x, pic.x + margin, std::max(pic.x + margin, pic.x + pic.w - out.panel_w - margin));
    out.y = std::clamp(out.y, pic.y + margin, std::max(pic.y + margin, pic.y + pic.h - out.block_h - margin));
    return out;
}

void draw_panel(ImDrawList *draw, ImTextureRef texture, const HuntBar &bar,
                const BarLayout &layout, float panel_x, float panel_y) {
    const float opacity = bar.here ? 1.0f : 0.62f;
    const float panel_w = layout.panel_w, panel_h = layout.panel_h;
    const ImVec2 p0(panel_x, panel_y), p1(panel_x + panel_w, panel_y + panel_h);

    draw->AddImage(texture, p0, p1,
                   ImVec2(0.0f, 0.0f), ImVec2(1.0f, (float)wilds_hud_art::PANEL_H / wilds_hud_art::TEXTURE_H),
                   with_alpha(IM_COL32(255, 255, 255, 255), opacity));
    draw->AddRect(p0, p1, with_alpha(IM_COL32(5, 38, 43, 205), opacity), 2.0f, 0, std::max(1.0f, panel_h * 0.012f));

    ImFont *font = ImGui::GetFont();
    const float name_size = std::max(7.0f, panel_h * 0.205f);
    const float name_x = panel_x + panel_w * 0.075f;
    const float name_y = panel_y + panel_h * 0.10f;
    char fitted[64];
    fit_name(font, name_size, bar.name[0] ? bar.name : "Monster", panel_w * 0.62f, fitted, sizeof fitted);
    draw->AddText(font, name_size, ImVec2(name_x + 1.0f, name_y + 1.3f),
                  with_alpha(IM_COL32(0, 14, 19, 225), opacity), fitted);
    draw->AddText(font, name_size, ImVec2(name_x, name_y),
                  with_alpha(IM_COL32(247, 247, 238, 255), opacity), fitted);

    const float gauge_x = panel_x + panel_w * 0.075f;
    const float gauge_w = panel_w * 0.62f;
    const float gauge_y = panel_y + panel_h * 0.68f;
    const float gauge_h = std::max(2.0f, panel_h * 0.055f);
    const float fill = bar.max > 0 ? std::clamp((float)bar.hp / (float)bar.max, 0.0f, 1.0f) : 0.0f;
    const float fill_w = gauge_w * fill;
    const ImVec2 track0(gauge_x, gauge_y), track1(gauge_x + gauge_w, gauge_y + gauge_h);

    draw->AddRectFilled(ImVec2(track0.x, track0.y), ImVec2(track1.x, track1.y),
                        with_alpha(IM_COL32(9, 28, 34, 205), opacity), gauge_h * 0.5f);
    if (fill_w > 1.0f) {
        const ImVec2 fill0(track0.x, track0.y), fill1(track0.x + fill_w, track1.y);
        draw->AddRectFilled(ImVec2(fill0.x, fill0.y - gauge_h * 0.65f),
                            ImVec2(fill1.x, fill1.y + gauge_h * 0.65f),
                            with_alpha(IM_COL32(255, 77, 194, 56), opacity), gauge_h);
        draw->AddRectFilledMultiColor(fill0, fill1,
            with_alpha(IM_COL32(255, 225, 249, 255), opacity),
            with_alpha(IM_COL32(255, 177, 236, 255), opacity),
            with_alpha(IM_COL32(223, 91, 202, 255), opacity),
            with_alpha(IM_COL32(255, 144, 225, 255), opacity));
        draw->AddLine(ImVec2(fill0.x, fill0.y + 0.5f), ImVec2(fill1.x, fill0.y + 0.5f),
                      with_alpha(IM_COL32(255, 247, 255, 205), opacity), std::max(1.0f, gauge_h * 0.18f));
    }

    const ImVec2 uv0(0.0f, (float)wilds_hud_art::GAUGE_Y / wilds_hud_art::TEXTURE_H);
    const ImVec2 uv1((float)wilds_hud_art::GAUGE_W / wilds_hud_art::TEXTURE_W,
                     (float)(wilds_hud_art::GAUGE_Y + wilds_hud_art::GAUGE_H) / wilds_hud_art::TEXTURE_H);
    const float badge_w = panel_h * 1.22f;
    const float badge_h = badge_w * (float)wilds_hud_art::GAUGE_H / (float)wilds_hud_art::GAUGE_W;
    const float badge_x = panel_x + panel_w * 0.76f;
    const float badge_y = panel_y + panel_h * 0.08f;
    draw->AddImage(texture, ImVec2(badge_x, badge_y), ImVec2(badge_x + badge_w, badge_y + badge_h),
                   uv0, uv1, with_alpha(IM_COL32(255, 220, 244, 245), opacity));

    const float marker_x = gauge_x + fill_w;
    const float marker_h = panel_h * 0.27f;
    draw->AddLine(ImVec2(marker_x, gauge_y - marker_h * 0.45f),
                  ImVec2(marker_x, gauge_y + gauge_h + marker_h * 0.45f),
                  with_alpha(IM_COL32(255, 115, 221, 255), opacity), std::max(1.2f, gauge_h * 0.35f));
    draw->AddTriangleFilled(ImVec2(marker_x, gauge_y - marker_h * 0.5f),
                            ImVec2(marker_x - marker_h * 0.11f, gauge_y - marker_h * 0.25f),
                            ImVec2(marker_x + marker_h * 0.11f, gauge_y - marker_h * 0.25f),
                            with_alpha(IM_COL32(255, 220, 247, 255), opacity));

    char percent[24], raw[40];
    std::snprintf(percent, sizeof percent, "%.2f%%", fill * 100.0f);
    std::snprintf(raw, sizeof raw, "%d / %d", bar.hp, bar.max);
    const float value_size = std::max(7.0f, panel_h * 0.19f);
    const ImVec2 percent_size = font->CalcTextSizeA(value_size, FLT_MAX, 0.0f, percent);
    const ImVec2 percent_at(badge_x + (badge_w - percent_size.x) * 0.5f,
                            badge_y + (badge_h - value_size) * 0.5f);
    draw->AddText(font, value_size, ImVec2(percent_at.x + 1.0f, percent_at.y + 1.3f),
                  with_alpha(IM_COL32(0, 14, 19, 225), opacity), percent);
    draw->AddText(font, value_size, percent_at,
                  with_alpha(IM_COL32(255, 248, 243, 255), opacity), percent);

    const float raw_size = std::max(6.0f, panel_h * 0.105f);
    const ImVec2 raw_extent = font->CalcTextSizeA(raw_size, FLT_MAX, 0.0f, raw);
    const float value_right = panel_x + panel_w * 0.94f;
    const ImVec2 raw_at(value_right - raw_extent.x, panel_y + panel_h * 0.70f);
    draw->AddText(font, raw_size, ImVec2(raw_at.x + 1.0f, raw_at.y + 1.0f),
                  with_alpha(IM_COL32(0, 14, 19, 215), opacity), raw);
    draw->AddText(font, raw_size, raw_at,
                  with_alpha(IM_COL32(194, 224, 217, 255), opacity), raw);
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
    int count = huntbars_view(&view) && view.nbar > 0 ? view.nbar : 1;
    const BarLayout layout = bar_layout(display_w, display_h, count);
    if (layout.panel_w <= 0.0f || layout.panel_h <= 0.0f || layout.block_h <= 0.0f) return false;
    rect[0] = layout.x;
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
    if (layout.panel_w <= 0.0f || layout.panel_h <= 0.0f) return;

    ImTextureData *data = wilds_texture_data();
    if (!data) return;
    const ImTextureRef texture = data->GetTexRef();
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < view.nbar && i < HUNT_BARS; ++i)
        draw_panel(draw, texture, view.bar[i], layout, layout.x,
                   layout.y + i * (layout.panel_h + layout.gap));
}
