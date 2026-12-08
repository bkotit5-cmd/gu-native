// The hunting aids' drawing (runtime/hunt_aids.h): the damage numbers over the monsters and the monsters' health bars at
// the top (MH4U for Android's, the same look), on the overlay's background list (over the game's picture, under the
// touch controls and the menus), after the FPS plate. The overlay is drawn over each picture presented, the game's and frame generation's made ones alike,
// after the upscaler: none of them ever samples it.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "hud_parts.h"
#include "config.h"
#include "hunt_aids.h"
#include "imgui.h"
#include "logwriter.h"
#include "perfstats.h"
#include "touch.h"
#include "wilds_hud_atlas.h"

extern "C" uint64_t plat_now_ns(void);

namespace {

// The numbers: one size for all (Dear ImGui bakes the font at each size it is asked for: a size that changed every frame
// would bake glyphs every frame), of the screen's height by [Hunting Aids] DamageNumberSize (0 Medium, the default, 1
// Small, 2 Large: MH4U for Android's three), and a colour by DamageNumberColour, always with a dark outline
constexpr float SIZES[] = {.075f, .04f, .10f};
constexpr ImU32 COLOURS[] = {IM_COL32(255, 255, 255, 0), IM_COL32(255, 214, 40, 0), IM_COL32(255, 80, 64, 0),
                             IM_COL32(110, 200, 255, 0), IM_COL32(110, 230, 110, 0)};
constexpr float RISE = .08f;     // how far a number rises while it shows, of the screen's height (eased: fast at first)
constexpr float FADE = .6f;      // it fades from 60% of its time on
constexpr float JITTER = .006f;  // numbers at one place: up to 4 steps of this (of the width) apart, by their id

// The bars: MH4U for Android's, the same in every measure and colour (its app_native/hunt_bars.cpp; the owner: "identical
// to the 4U's"), of the game's picture's height where MH4U's are of its top screen's: a plate 46% long and 3% tall, one
// under the other, a third of a plate apart; the plate the FPS counter's (wine, a black edge, red and moss rules at the
// top and bottom), a groove in it the health fills in the FPS counter's green (over half), gold (over a quarter) or red,
// the numbers ("1234 / 2546") in ink at its right end; a monster in another zone of the map fainter. The monster's name
// (the owner's, both ports alike) at its left end in the numbers' ink and size, the groove between them, the name
// shortened with an ellipsis when it would take more than kName of the room left of the numbers
constexpr float kLength = .46f;
constexpr float kShortest = .32f;  // shorter than this beside the hunter's bars, they go under them
constexpr float kHeight = .03f;
constexpr float kMargin = .02f;    // from the top and right edges, and from the HUD's parts they keep clear of
constexpr float kGap = .3f;        // between two plates, of a plate's height
constexpr float kAway = .55f;      // a monster in another zone of the map
constexpr float kText = .64f;      // the numbers, of a plate's height
constexpr float kNumbers = 4.4f;   // the room they take at the plate's right end, of a plate's height
constexpr float kName = .45f;      // the most of the room left of the numbers a name takes (the groove keeps the rest)
constexpr ImU32 kWine = IM_COL32(50, 25, 24, 255), kRule = IM_COL32(176, 34, 30, 255), kMoss = IM_COL32(80, 142, 54, 255),
                kDeep = IM_COL32(28, 20, 15, 255), kInk = IM_COL32(244, 232, 200, 255),
                kGood = IM_COL32(132, 204, 96, 255), kGold = IM_COL32(222, 186, 96, 255),
                kBad = IM_COL32(236, 84, 64, 255);

ImU32 alpha_of(ImU32 c, float a) {
    return (c & 0x00ffffffu) | ((ImU32)std::clamp(((c >> 24) & 0xff) * a, 0.f, 255.f) << 24);
}

// A name in at most `most` pixels at `size`: whole, or cut at a character (UTF-8) with an ellipsis ("..." where the font
// has no U+2026); its width (0: no name, or not even one letter fits)
float fit_name(ImFont *font, float size, const char *in, float most, char *out, size_t cap) {
    out[0] = 0;
    if (!in || !*in || most <= 0) return 0;
    float w = font->CalcTextSizeA(size, 1e9f, 0, in).x;
    if (w <= most) {
        std::snprintf(out, cap, "%s", in);
        return w;
    }
    const char *dots = font->IsGlyphInFont(0x2026) ? "\xE2\x80\xA6" : "...";
    for (size_t n = std::strlen(in); n > 0;) {
        do n--; while (n > 0 && (in[n] & 0xC0) == 0x80);  // (back a whole character)
        size_t k = n;
        while (k > 0 && in[k - 1] == ' ') k--;  // (no space before the ellipsis)
        if (!k) break;
        char t[64];
        std::snprintf(t, sizeof t, "%.*s%s", (int)std::min(k, sizeof t - 8), in, dots);
        w = font->CalcTextSizeA(size, 1e9f, 0, t).x;
        if (w <= most) {
            std::snprintf(out, cap, "%s", t);
            return w;
        }
    }
    return 0;
}

// The game's picture in the window (touch.cpp's picture(): as wide as it fits in its own shape, centred)
struct Pic {
    float x0, y0, w, h;
};
Pic picture(float w, float h) {
    float a = g_render_aspect > 0 ? g_render_aspect : w / h, pw = w, ph = w / a;
    if (ph > h) ph = h, pw = h * a;
    return {(w - pw) * .5f, (h - ph) * .5f, pw, ph};
}

void outlined(ImDrawList *dl, ImFont *font, float size, ImVec2 at, ImU32 colour, int alpha, const char *text, float o) {
    static const float DX[8] = {-1, 0, 1, -1, 1, -1, 0, 1}, DY[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    for (int k = 0; k < 8; ++k)
        dl->AddText(font, size, ImVec2(at.x + DX[k] * o, at.y + DY[k] * o), IM_COL32(0, 0, 0, alpha * 3 / 4), text);
    dl->AddText(font, size, at, (colour & 0x00ffffffu) | IM_COL32(0, 0, 0, alpha), text);
}

void numbers(ImDrawList *dl, const HuntView &v, const Pic &p, float h, uint64_t now) {
    ImFont *font = ImGui::GetFont();
    const float size = std::max(8.0f, std::floor(SIZES[std::clamp(v.number_size, 0, 2)] * h + .5f));
    const ImU32 colour = COLOURS[std::clamp(v.number_colour, 0, 4)];
    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    for (int i = 0; i < v.nnum; i++) {
        const HuntNumber &n = v.num[i];
        float t = (float)((double)(now - n.born_ns) / (double)HUNT_NUMBER_NS);
        if (!n.shown || t > 1 || now < n.born_ns) continue;
        const float rise = RISE * h * (1 - (1 - t) * (1 - t));
        const float jitter = (float)((int)(n.id * 37u % 9u) - 4) * JITTER * p.w;
        char text[16];
        std::snprintf(text, sizeof text, "%d", n.value);
        const ImVec2 sz = font->CalcTextSizeA(size, 1e9f, 0, text);
        const ImVec2 at(p.x0 + n.x * p.w + jitter - sz.x * .5f, p.y0 + n.y * p.h - rise - sz.y * .5f);
        const int a = (int)(255 * std::clamp(t < FADE ? 1 : 1 - (t - FADE) / (1 - FADE), 0.f, 1.f));
        outlined(dl, font, size, at, colour, a, text, std::max(1.f, size * .07f));
    }
    dl->PopClipRect();
}

// Where the bars were drawn last (display pixels: their plates' block) and when: the editors' frame for them
// (hunt_bars_rect)
std::atomic<float> g_rect[4];
std::atomic<uint64_t> g_rect_ns{0};

// A part of the game's HUD where it was drawn last (display pixels: touch_hud_zone, its art and a margin), else where the
// HUD puts it (hud_parts.h hud_box, with the player's moves); false while it is hidden
bool part_box(int part, const Pic &p, float w, float h, float r[4]) {
    if (touch_hud_zone(part, w, h, r)) return true;
    int prof = g_hud_prof_now;
    if (prof < 0 || prof >= HUD_PROFILES) prof = g_touch_hud ? HUD_TOUCH : HUD_PLAIN;
    if (g_hud_hidden[prof][part]) return false;
    float b[4];
    hud_box(part, prof, g_hud_arts_top, b);
    r[0] = p.x0 + b[0] * p.w / 1280.0f, r[1] = p.y0 + b[1] * p.h / 720.0f;
    r[2] = p.x0 + b[2] * p.w / 1280.0f, r[3] = p.y0 + b[3] * p.h / 720.0f;
    return true;
}

// Wilds-style hunter status. Game memory is sampled in huntaids.c; this is presentation-only.
// The reference HUD uses two long status strands, not a boxed HP/ST panel.
// Atlas 1 supplies the green health emblem and gold stamina diamond seen in the APK screenshot.
void hunter_hud_draw(ImDrawList *dl, const HunterHud &v, const Pic &p, float w, float h, uint64_t now) {
    if (!v.valid || !dl) return;
    float box[4];
    if (!part_box(HP_BARS, p, w, h, box)) return;

    const float unit = p.h / 720.0f;
    const float icon = 29.0f * unit;
    const float left = box[0] + 1.0f * unit;
    const float top = box[1] + 1.0f * unit;
    const float row_gap = 28.0f * unit;
    const float health_y = top + icon * .50f;
    const float stamina_y = top + row_gap + icon * .50f;
    const float line_x = left + icon + 7.0f * unit;
    const float line_right = std::min(p.x0 + p.w - 9.0f * unit, box[2] - 1.0f * unit);
    const float line_w = std::max(48.0f * unit, line_right - line_x);
    const float health = std::clamp((float)v.hp / (float)std::max(1, v.max_hp), 0.0f, 1.0f);
    const float recoverable = std::clamp((float)v.recoverable_hp / (float)std::max(1, v.max_hp),
                                          0.0f, 1.0f - health);
    const float stamina = std::clamp((float)v.stamina / (float)std::max(1, v.max_stamina), 0.0f, 1.0f);
    const float wave_amp = 2.0f * unit;
    const float track_thickness = std::max(1.15f, 1.35f * unit);
    const float fill_thickness = std::max(1.65f, 2.0f * unit);
    const ImU32 track = IM_COL32(29, 31, 28, 205);
    const ImU32 green = health > .22f ? IM_COL32(75, 222, 92, 255) : IM_COL32(229, 79, 56, 255);
    const ImU32 red = IM_COL32(234, 66, 58, 245);
    const ImU32 gold = IM_COL32(224, 175, 64, 255);
    const float low_shake = health <= .20f && v.hp > 0
        ? (float)std::sin((double)now / 12500000.0) * (1.0f - health / .20f) * 1.3f * unit
        : 0.0f;
    const float hx = line_x + low_shake;

    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    // Exact atlas emblems: circular green status emblem and gold diamond stamina emblem.
    wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 0, 0, 128, 128,
        ImVec2(left, health_y - icon * .5f), ImVec2(left + icon, health_y + icon * .5f),
        IM_COL32(255, 255, 255, 255));
    wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 128, 0, 128, 128,
        ImVec2(left, stamina_y - icon * .5f), ImVec2(left + icon, stamina_y + icon * .5f),
        IM_COL32(255, 255, 255, 255));

    // Health strand: dark hairline track, travelling green wave, then recoverable red HP.
    dl->AddLine(ImVec2(hx, health_y), ImVec2(line_right, health_y), track, track_thickness);
    const float health_end = hx + line_w * health;
    const float red_end = std::min(line_right, health_end + line_w * recoverable);
    auto draw_wave = [&](float x0, float x1, ImU32 colour, float phase, float thickness) {
        if (x1 <= x0 + .5f) return;
        constexpr int N = 64;
        ImVec2 points[N + 1];
        for (int i = 0; i <= N; ++i) {
            const float t = (float)i / (float)N;
            const float x = x0 + (x1 - x0) * t;
            const float envelope = .60f + .40f * std::sin(t * 3.14159265f);
            const float y = health_y + wave_amp * envelope *
                (.72f * std::sin(phase + t * 15.0f) + .28f * std::sin(phase * .63f - t * 8.0f));
            points[i] = ImVec2(x, y);
        }
        dl->AddPolyline(points, N + 1, colour, thickness, ImDrawFlags_None);
    };
    const float phase = (float)((double)now / 165000000.0);
    if (health > 0.f) draw_wave(hx, health_end, green, phase, fill_thickness);
    if (recoverable > 0.f) draw_wave(health_end, red_end, red, phase + 1.8f, fill_thickness);

    // A fine gold blade at the live HP edge matches the reference's small vertical terminal.
    if (health > 0.f) {
        const float cap_w = 7.0f * unit, cap_h = 25.0f * unit;
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 321, 0, 28, 128,
            ImVec2(health_end - cap_w * .5f, health_y - cap_h * .5f),
            ImVec2(health_end + cap_w * .5f, health_y + cap_h * .5f),
            alpha_of(IM_COL32(224, 190, 95, 255), .90f));
    }

    // Damage wave: the APK's hit spike is a brief crest on the health strand, not a card effect.
    if (v.hit_damage > 0 && v.hit_ns && now >= v.hit_ns && now - v.hit_ns < HUNTER_HIT_WAVE_NS) {
        const float t = (float)(now - v.hit_ns) / (float)HUNTER_HIT_WAVE_NS;
        const float strength = (1.0f - t) * std::clamp((float)v.hit_damage / 24.0f, .18f, 1.0f);
        const float start = std::clamp(health_end, hx, line_right);
        const float span = std::max(22.0f * unit, std::min(line_w * .18f, 92.0f * unit));
        ImVec2 spikes[33];
        for (int i = 0; i < 33; ++i) {
            const float q = (float)i / 32.0f;
            const float crest = std::sin(q * 3.14159265f);
            const float tooth = (i & 1) ? .22f : 1.0f;
            spikes[i] = ImVec2(start + span * q,
                health_y - wave_amp * (1.0f + 5.0f * crest * tooth) * strength);
        }
        dl->AddPolyline(spikes, 33, alpha_of(IM_COL32(250, 86, 53, 255), strength),
                        std::max(1.2f, fill_thickness * .8f), ImDrawFlags_None);
        const float slash_w = std::min(span * .92f, 138.0f * unit);
        const float slash_h = slash_w * (96.0f / 450.0f);
        wilds_hud_atlas_draw_region(dl, WHA_BLADE_MASKS, 26, 29, 450, 96,
            ImVec2(start, health_y - slash_h * .5f),
            ImVec2(start + slash_w, health_y + slash_h * .5f),
            alpha_of(IM_COL32(255, 185, 112, 255), strength * .55f));
    }

    // Stamina strand: straight and gold; turns orange then red near empty, with a short red-out flash.
    const float sx = line_x;
    const float stamina_end = sx + line_w * stamina;
    dl->AddLine(ImVec2(sx, stamina_y), ImVec2(line_right, stamina_y), track, track_thickness);
    if (stamina > 0.f) {
        const ImU32 stamina_colour = stamina <= .12f ? IM_COL32(232, 76, 49, 255)
                                      : stamina <= .25f ? IM_COL32(232, 128, 43, 255) : gold;
        dl->AddLine(ImVec2(sx, stamina_y), ImVec2(stamina_end, stamina_y), stamina_colour, fill_thickness);
        // Atlas 1's narrow gold terminal, scaled to the thin Wilds strand.
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 321, 0, 28, 128,
            ImVec2(stamina_end - 3.2f * unit, stamina_y - 11.0f * unit),
            ImVec2(stamina_end + 3.2f * unit, stamina_y + 11.0f * unit),
            IM_COL32(230, 190, 100, 235));
    } else {
        const float flash = .40f + .60f * (.5f + .5f * std::sin((double)now / 78000000.0));
        dl->AddLine(ImVec2(sx, stamina_y), ImVec2(line_right, stamina_y),
                    alpha_of(IM_COL32(240, 54, 42, 255), flash), fill_thickness);
    }

    // Heal fill: grey travels from the former HP edge to the new value and fades out.
    if (v.heal_amount > 0 && v.heal_ns && now >= v.heal_ns && now - v.heal_ns < 650000000ull) {
        const float fade = 1.0f - (float)(now - v.heal_ns) / 650000000.0f;
        const float old_health = std::clamp((float)(v.hp - v.heal_amount) / (float)std::max(1, v.max_hp), 0.f, health);
        const float x0 = hx + line_w * old_health, x1 = hx + line_w * health;
        if (x1 > x0) dl->AddLine(ImVec2(x0, health_y), ImVec2(x1, health_y),
            alpha_of(IM_COL32(214, 218, 216, 255), fade), fill_thickness + 1.0f);
    }
    dl->PopClipRect();
}

// The reference clock is a small plain time readout at the left of the two status strands.
void quest_timer_draw(ImDrawList *dl, const HunterHud &v, const Pic &p, float w, float h) {
    if (!v.quest_timer_valid || !dl) return;
    float box[4];
    if (!part_box(HP_CLOCK, p, w, h, box)) return;
    const int ticks = std::clamp(v.quest_ticks, 0, 24 * 60 * 60 * 60);
    const int total_seconds = (ticks + 59) / 60;
    char text[24];
    std::snprintf(text, sizeof text, "%02d:%02d", total_seconds / 60, total_seconds % 60);
    ImFont *font = ImGui::GetFont();
    const float unit = p.h / 720.0f;
    const float size = std::max(9.0f, 11.0f * unit);
    const ImVec2 at(box[0] + 5.0f * unit, box[1] + 18.0f * unit);
    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    outlined(dl, font, size, at, IM_COL32(238, 236, 222, 245), 245, text, std::max(.8f, .9f * unit));
    dl->PopClipRect();
}

// The item pouch is a single small framed slot at the right end of HP_ITEMS, not a frame
// around the entire wide touch/input region. Native button prompts and the item name remain visible.
void wilds_itembar_draw(ImDrawList *dl, const ItemBarHud &v, const Pic &p, float w, float h, uint64_t now) {
    if (!v.valid || !dl) return;
    float box[4];
    if (!part_box(HP_ITEMS, p, w, h, box)) return;
    const float unit = p.h / 720.0f;
    const float size = std::min(43.0f * unit, (box[3] - box[1]) * .42f);
    // In the reference image the pouch tile sits near the right edge, above the item-name text.
    const float x = box[0] + (box[2] - box[0]) * .70f;
    const float y = box[1] + (box[3] - box[1]) * .20f;
    const ImVec2 p0(x, y), p1(x + size, y + size);
    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);

    const bool has_item = v.selected_slot >= 0 && v.selected_slot < 0x28;
    if (has_item) {
        const float pulse = v.turn_flags ? .84f + .16f * (float)std::sin((double)now / 92000000.0) : 1.0f;
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 358, 327, 114, 114, p0, p1,
                                    alpha_of(IM_COL32(255, 255, 255, 255), pulse));
    } else {
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 229, 329, 110, 110, p0, p1,
                                    IM_COL32(255, 255, 255, 248));
    }

    // The open pouch v2 adds the cream rule and knot tips below the selected tile.
    if (v.expanded) {
        const float ornament_h = std::max(6.5f, 10.0f * unit);
        const float knot_w = ornament_h * (30.0f / 21.0f);
        const float line_w = std::min(size * 2.0f, 212.0f * unit);
        const float whole = knot_w * 2.0f + line_w;
        const float gx = p0.x + (size - whole) * .5f;
        const float gy = p1.y + 2.0f * unit;
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 1, 452, 30, 21,
            ImVec2(gx, gy), ImVec2(gx + knot_w, gy + ornament_h), IM_COL32(255, 255, 255, 238));
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 1, 329, 212, 18,
            ImVec2(gx + knot_w, gy + ornament_h * .18f),
            ImVec2(gx + knot_w + line_w, gy + ornament_h * .82f), IM_COL32(255, 255, 255, 238));
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, 34, 452, 30, 21,
            ImVec2(gx + knot_w + line_w, gy), ImVec2(gx + whole, gy + ornament_h),
            IM_COL32(255, 255, 255, 238));
    }
    dl->PopClipRect();
}

// Where the HUD leaves room for the bars at their own place (MH4U's hunt_bars_room, for MHGU's HUD): they end left of the
// target camera, in the top right corner (MH4U's: under the parts in the corner; here the minimap sits under the camera),
// and start after the hunter's health and stamina, or go under them
struct Room {
    float right, left, under;
};
Room room_of(const Pic &p, float w, float h) {
    const float m = kMargin * p.h;
    Room r{p.x0 + p.w - m, p.x0, p.y0};
    float z[4];
    if (part_box(HP_TARGET, p, w, h, z) && z[1] < p.y0 + .34f * p.h && z[0] > p.x0 + .5f * p.w)
        r.right = std::min(r.right, z[0] - m);
    if (part_box(HP_BARS, p, w, h, z) && z[1] < p.y0 + .34f * p.h) r.left = z[2], r.under = z[3];
    return r;
}

// The bars (MH4U's hunt_bars_layout and hunt_bars_draw): at their own place, from the top, the right end left of the
// target camera, as long as they fit after the hunter's bars (under them at full length when that leaves less than
// kShortest), under the FPS plate if it is over them; placed in an editor (touch_bars_place: their top middle, the
// screen's fractions), there at full length, kept on the picture; times the editors' size
void bars(ImDrawList *dl, const HuntView &v, const Pic &p, float w, float h, uint64_t now) {
    float px, py, k;
    touch_bars_place(&px, &py, &k);
    k = std::clamp(k, .5f, 2.f);
    const float bh = std::max(5.f, std::floor(kHeight * k * p.h + .5f)), m = kMargin * p.h;
    const float gap = std::max(2.f, std::floor(kGap * bh + .5f)), length = kLength * k * p.h;
    const float n = (float)v.nbar, block = n * bh + std::max(0.f, n - 1) * gap;
    float x, y, bw;
    if (px < 0 || py < 0) {
        const Room r = room_of(p, w, h);
        bw = std::min(length, r.right - std::max(r.left + m, p.x0 + m));
        y = p.y0 + m;
        if (bw < kShortest * k * p.h) {  // (no room beside the hunter's bars: under them)
            bw = std::min(length, r.right - (p.x0 + m));
            y = std::max(y, r.under + m);
        }
        x = r.right - bw;
        float f[4];  // (the FPS plate at the top over them: under it)
        if (perfstats_rect(f) && f[0] < x + bw && f[2] > x && f[1] < p.y0 + .2f * p.h && f[3] > y) y = f[3] + m * .5f;
    } else {
        bw = std::min(length, p.w);
        x = std::clamp(px * w - bw * .5f, p.x0, std::max(p.x0, p.x0 + p.w - bw));
        y = std::clamp(py * h, p.y0, std::max(p.y0, p.y0 + p.h - block));
    }
    y = std::floor(y);
    g_rect[0] = x, g_rect[1] = y, g_rect[2] = x + bw, g_rect[3] = y + block, g_rect_ns = now;
    const float l = std::max(1.f, std::floor(bh * .09f + .5f)), pad = std::max(2.f, std::floor(bh * .25f));
    const float text = std::max(6.f, std::floor(kText * bh)), groove = std::max(2.f, std::floor(bh * .36f));
    const float numbers = std::min(kNumbers * bh, bw * .55f);
    ImFont *font = ImGui::GetFont();
    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    for (int i = 0; i < v.nbar; i++, y += bh + gap) {
        const HuntBar &b = v.bar[i];
        const float a = b.here ? 1.f : kAway, fill = b.max > 0 ? std::clamp((float)b.hp / (float)b.max, 0.f, 1.f) : 0.f;
        const ImU32 colour = fill > .5f ? kGood : fill > .25f ? kGold : kBad;
        const ImVec2 p0(x, y), p1(x + bw, y + bh);
        // the plate (the FPS counter's, perfstats.cpp: wine, a black edge, red and moss rules at the top and bottom)
        dl->AddRectFilled(p0, p1, alpha_of(kWine, a * .9f));
        dl->AddRect(p0, p1, alpha_of(IM_COL32(0, 0, 0, 255), a), 0.f, 0, l);
        dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + l), alpha_of(kRule, a));
        dl->AddRectFilled(ImVec2(p0.x, p0.y + l), ImVec2(p1.x, p0.y + l * 1.7f), alpha_of(kMoss, a));
        dl->AddRectFilled(ImVec2(p0.x, p1.y - l * 1.7f), ImVec2(p1.x, p1.y - l), alpha_of(kMoss, a));
        dl->AddRectFilled(ImVec2(p0.x, p1.y - l), p1, alpha_of(kRule, a));
        // the name at the left (shortened to its room), then the groove and the health in it
        const float room = std::max(4.f, bw - numbers - 2 * pad);
        char name[64];
        const float nw = fit_name(font, text, b.name, kName * room, name, sizeof name);
        const float tw = std::max(4.f, room - (nw > 0 ? nw + pad : 0.f));
        const ImVec2 t0(x + pad + (nw > 0 ? nw + pad : 0.f), y + std::floor((bh - groove) * .5f)), t1(t0.x + tw, t0.y + groove);
        if (nw > 0) {
            const ImVec2 ns = font->CalcTextSizeA(text, 1e9f, 0, name);
            const ImVec2 at(x + pad, y + bh * .5f - ns.y * .5f);
            dl->AddText(font, text, ImVec2(at.x + text * .05f, at.y + text * .06f), alpha_of(IM_COL32(0, 0, 0, 200), a), name);
            dl->AddText(font, text, at, alpha_of(kInk, a), name);
        }
        dl->AddRectFilled(ImVec2(t0.x - l, t0.y - l), ImVec2(t1.x + l, t1.y + l), alpha_of(IM_COL32(0, 0, 0, 255), a * .8f));
        dl->AddRectFilled(t0, t1, alpha_of(kDeep, a));
        if (fill > 0) {
            const float fx = t0.x + tw * fill;
            dl->AddRectFilled(t0, ImVec2(fx, t1.y), alpha_of(colour, a));
            dl->AddRectFilled(t0, ImVec2(fx, t0.y + std::max(1.f, groove * .34f)), alpha_of(IM_COL32(255, 255, 255, 70), a));
        }
        // the numbers: ink on the plate, a shadow as the port's other texts
        char t[32];
        std::snprintf(t, sizeof t, "%d / %d", b.hp, b.max);
        const ImVec2 size = font->CalcTextSizeA(text, 1e9f, 0, t);
        const ImVec2 at(x + bw - pad - size.x, y + bh * .5f - size.y * .5f);
        dl->AddText(font, text, ImVec2(at.x + text * .05f, at.y + text * .06f), alpha_of(IM_COL32(0, 0, 0, 200), a), t);
        dl->AddText(font, text, at, alpha_of(kInk, a), t);
    }
    dl->PopClipRect();
}


// An original, procedural thin-wave treatment for large-monster health bars. It uses only HuntView data
// (monster HP, maximum HP, zone and name); it does not copy the reference APK's embedded textures.
void experimental_bars(ImDrawList *dl, const HuntView &v, const Pic &p, float w, float h, uint64_t now) {
    float px, py, k;
    touch_bars_place(&px, &py, &k);
    k = std::clamp(k, .5f, 2.f);
    const float bh = std::max(15.f, std::floor(.038f * k * p.h + .5f));
    const float gap = std::max(5.f, std::floor(.34f * bh));
    const float block = v.nbar * bh + std::max(0.f, (float)v.nbar - 1.f) * gap;
    const float margin = std::max(6.f, .018f * p.h);
    float x, y, bw;
    if (px < 0 || py < 0) {
        const Room r = room_of(p, w, h);
        bw = std::min(.46f * k * p.h, r.right - std::max(r.left + margin, p.x0 + margin));
        y = p.y0 + margin;
        if (bw < .32f * k * p.h) {
            bw = std::min(.46f * k * p.h, r.right - (p.x0 + margin));
            y = std::max(y, r.under + margin);
        }
        x = r.right - bw;
        float f[4];
        if (perfstats_rect(f) && f[0] < x + bw && f[2] > x && f[1] < p.y0 + .2f * p.h && f[3] > y)
            y = f[3] + margin * .5f;
    } else {
        bw = std::min(.46f * k * p.h, p.w);
        x = std::clamp(px * w - bw * .5f, p.x0, std::max(p.x0, p.x0 + p.w - bw));
        y = std::clamp(py * h, p.y0, std::max(p.y0, p.y0 + p.h - block));
    }
    y = std::floor(y);
    g_rect[0] = x, g_rect[1] = y, g_rect[2] = x + bw, g_rect[3] = y + block, g_rect_ns = now;

    ImFont *font = ImGui::GetFont();
    const float pad = std::max(6.f, bh * .30f);
    const float label_size = std::max(8.f, bh * .42f);
    const float value_size = std::max(8.f, bh * .34f);
    const float track_h = std::max(2.f, bh * .13f);
    const float track_y_offset = bh * .69f;
    const float amp = std::max(.7f, bh * .055f);
    const float seconds = (float)((double)now / 1e9);
    const ImU32 panel = IM_COL32(10, 14, 15, 220);
    const ImU32 panel_edge = IM_COL32(185, 157, 105, 215);
    const ImU32 track = IM_COL32(63, 70, 67, 235);
    const ImU32 bright = IM_COL32(189, 221, 156, 255);
    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    for (int i = 0; i < v.nbar; ++i, y += bh + gap) {
        const HuntBar &b = v.bar[i];
        const float a = b.here ? 1.f : .52f;
        const float fill = b.max > 0 ? std::clamp((float)b.hp / (float)b.max, 0.f, 1.f) : 0.f;
        const ImU32 hp_colour = fill > .5f ? IM_COL32(139, 207, 112, 255)
                               : fill > .25f ? IM_COL32(225, 185, 91, 255)
                                             : IM_COL32(222, 92, 71, 255);
        const ImVec2 p0(x, y), p1(x + bw, y + bh);
        const bool green_panel = fill > .5f && b.here;
        const bool atlas_panel = wilds_hud_atlas_draw_nine_slice(
            dl, WHA_FRAMES,
            green_panel ? 358 : 229, green_panel ? 327 : 329,
            green_panel ? 114 : 110, green_panel ? 114 : 110,
            p0, p1, 10.f, alpha_of(IM_COL32(255, 255, 255, 255), a));
        if (!atlas_panel) {
            const float rounding = bh * .35f;
            dl->AddRectFilled(p0, p1, alpha_of(panel, a), rounding);
            dl->AddRect(p0, p1, alpha_of(panel_edge, a), rounding, 0, std::max(1.f, bh * .035f));
            // Procedural fallback when the private atlas bundle is not present.
            dl->AddLine(ImVec2(x + rounding, y + 1.f), ImVec2(x + bw - rounding, y + 1.f),
                        alpha_of(IM_COL32(238, 224, 192, 155), a), 1.f);
            dl->AddLine(ImVec2(x + rounding, y + bh - 1.f), ImVec2(x + bw - rounding, y + bh - 1.f),
                        alpha_of(IM_COL32(111, 91, 62, 210), a), 1.f);
        }
        // Small diamond ornament from the frame atlas. Keep a procedural equivalent so a
        // public build without the private reference atlas still has a finished end-cap.
        const ImVec2 emblem_min(x + 2.f, y + 2.f), emblem_max(x + bh - 2.f, y + bh - 2.f);
        const bool atlas_emblem = wilds_hud_atlas_draw_region(
            dl, WHA_FRAMES, 5, 161, 152, 152, emblem_min, emblem_max,
            alpha_of(IM_COL32(255, 255, 255, 255), a));
        if (!atlas_emblem) {
            const ImVec2 c(x + bh * .50f, y + bh * .50f);
            const float rx = bh * .22f, ry = bh * .29f;
            const ImU32 gold = alpha_of(IM_COL32(218, 184, 121, 235), a);
            const ImU32 pale = alpha_of(IM_COL32(247, 229, 186, 225), a);
            const ImVec2 top(c.x, c.y - ry), right(c.x + rx, c.y);
            const ImVec2 bottom(c.x, c.y + ry), left(c.x - rx, c.y);
            dl->AddLine(top, right, gold, std::max(1.f, bh * .045f));
            dl->AddLine(right, bottom, gold, std::max(1.f, bh * .045f));
            dl->AddLine(bottom, left, gold, std::max(1.f, bh * .045f));
            dl->AddLine(left, top, gold, std::max(1.f, bh * .045f));
            dl->AddLine(ImVec2(c.x, top.y + bh * .055f), ImVec2(c.x, bottom.y - bh * .055f),
                        pale, std::max(.8f, bh * .025f));
            dl->AddCircleFilled(c, std::max(1.f, bh * .045f), pale);
        }

        const float value_width = std::min(bw * .25f, label_size * 5.4f);
        const float name_width = std::max(0.f, bw - 2.f * pad - value_width - pad);
        char name[64];
        const float nw = fit_name(font, label_size, b.name, name_width, name, sizeof name);
        if (nw > 0.f) {
            const ImVec2 ns = font->CalcTextSizeA(label_size, 1e9f, 0, name);
            const ImVec2 at(x + pad, y + bh * .20f - ns.y * .5f);
            dl->AddText(font, label_size, ImVec2(at.x + 1.f, at.y + 1.f),
                        alpha_of(IM_COL32(0, 0, 0, 220), a), name);
            dl->AddText(font, label_size, at, alpha_of(IM_COL32(241, 232, 210, 255), a), name);
        }
        char value[32];
        std::snprintf(value, sizeof value, "%d / %d", b.hp, b.max);
        const ImVec2 vs = font->CalcTextSizeA(value_size, 1e9f, 0, value);
        const ImVec2 vat(x + bw - pad - vs.x, y + bh * .16f);
        dl->AddText(font, value_size, ImVec2(vat.x + 1.f, vat.y + 1.f),
                    alpha_of(IM_COL32(0, 0, 0, 220), a), value);
        dl->AddText(font, value_size, vat, alpha_of(IM_COL32(225, 218, 198, 245), a), value);

        const float tx0 = x + pad, tx1 = x + bw - pad;
        const float ty = y + track_y_offset;
        dl->AddLine(ImVec2(tx0, ty), ImVec2(tx1, ty), alpha_of(track, a), track_h + 2.f);
        constexpr int POINTS = 48;
        ImVec2 points[POINTS + 1];
        const float phase = seconds * 2.1f + (float)i * 1.73f;
        // Walk each sine wave by its fixed angular increment. This keeps the same curve while
        // avoiding two transcendental calls for every point on every monster, every frame.
        const float step1 = 18.f / (float)POINTS, step2 = 7.f / (float)POINTS;
        const float sin_step1 = std::sin(step1), cos_step1 = std::cos(step1);
        const float sin_step2 = std::sin(step2), cos_step2 = std::cos(step2);
        float sin1 = std::sin(phase), cos1 = std::cos(phase);
        float sin2 = std::sin(-phase * .63f), cos2 = std::cos(-phase * .63f);
        for (int j = 0; j <= POINTS; ++j) {
            const float t = (float)j / (float)POINTS;
            const float wave = sin1 * amp + sin2 * amp * .38f;
            points[j] = ImVec2(tx0 + (tx1 - tx0) * t, ty + wave);
            const float next_sin1 = sin1 * cos_step1 + cos1 * sin_step1;
            cos1 = cos1 * cos_step1 - sin1 * sin_step1;
            sin1 = next_sin1;
            const float next_sin2 = sin2 * cos_step2 + cos2 * sin_step2;
            cos2 = cos2 * cos_step2 - sin2 * sin_step2;
            sin2 = next_sin2;
        }
        dl->AddPolyline(points, POINTS + 1, alpha_of(IM_COL32(19, 29, 24, 230), a),
                        track_h + 2.f, ImDrawFlags_None);
        if (fill > 0.f) {
            int last = std::clamp((int)std::lround(fill * POINTS), 1, POINTS);
            dl->AddPolyline(points, last + 1, alpha_of(hp_colour, a), track_h, ImDrawFlags_None);
            dl->AddCircleFilled(points[last], std::max(2.f, bh * .095f), alpha_of(bright, a));
        }
    }
    dl->PopClipRect();
}

// What there is to draw now: the game side's view, and in an editor (the touch layout editor, the HUD editor) with the
// bars on, a stand-in bar while no monster has one (MH4U's: 1900 / 2546), so they can be placed outside a quest
bool what(HuntView *v, bool *editing) {
    bool any = huntaids_view(v);
    *editing = (config_live_monster_bars() || config_live_experimental_monster_bars()) && touch_editor_open();
    if (!*editing) return any;
    if (!any) v->nnum = 0, v->nbar = 0;
    if (!v->nbar) {
        v->bar[0].hp = 1900, v->bar[0].max = 2546, v->bar[0].here = true, v->nbar = 1;
        std::snprintf(v->bar[0].name, sizeof v->bar[0].name, "%s", config_language() == 1 ? "Monstruo" : "Monster");
    }
    return true;
}

// What a frame draws, for MHGU_PERF_OVERLAY_REUSE: 0 nothing, ~0 numbers (they move every frame) or an editor, else a
// hash of the bars and their place
uint64_t g_drawn;
uint64_t key_of(bool any, bool editing, const HuntView &v, float w, float h) {
    if (!any || w <= 0 || h <= 0 || (!editing && touch_game_menu())) return 0;
    if (v.nnum || editing || v.hunter.valid || v.itembar.valid || (v.nbar && config_live_experimental_monster_bars())) return ~0ull;
    uint64_t k = 1469598103934665603ull;  // (FNV-1a)
    auto mix = [&k](const void *p, size_t n) {
        for (size_t i = 0; i < n; i++) k = (k ^ ((const unsigned char *)p)[i]) * 1099511628211ull;
    };
    float place[3];
    touch_bars_place(&place[0], &place[1], &place[2]);
    const bool experimental = config_live_experimental_monster_bars() != 0;
    mix(&w, sizeof w), mix(&h, sizeof h), mix(place, sizeof place), mix(&v.nbar, sizeof v.nbar),
        mix(&experimental, sizeof experimental);
    for (int i = 0; i < v.nbar; i++)
        mix(&v.bar[i].hp, sizeof(int)), mix(&v.bar[i].max, sizeof(int)), mix(&v.bar[i].here, 1),
            mix(v.bar[i].name, std::strlen(v.bar[i].name));
    return k == 0 || k == ~0ull ? 1 : k;
}

}  // namespace

extern "C" bool hunt_overlay_unchanged(float w, float h) {
    HuntView v;
    bool editing, any = what(&v, &editing);
    uint64_t k = key_of(any, editing, v, w, h);
    return k != ~0ull && k == g_drawn;
}

extern "C" void hunt_overlay_draw(float w, float h) {
    HuntView v;
    bool editing, any = what(&v, &editing);
    g_drawn = key_of(any, editing, v, w, h);
    if (!g_drawn) return;
    const Pic p = picture(w, h);
    const uint64_t now = plat_now_ns();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();  // (under the touch controls and the menus, as the FPS plate)
    if (v.nbar) {
        if (config_live_experimental_monster_bars()) experimental_bars(dl, v, p, w, h, now);
        else bars(dl, v, p, w, h, now);
    }
    if (v.nnum) numbers(dl, v, p, h, now);
    if (v.hunter.valid) {
        hunter_hud_draw(dl, v.hunter, p, w, h, now);
        quest_timer_draw(dl, v.hunter, p, w, h);
    }
    if (v.itembar.valid) wilds_itembar_draw(dl, v.itembar, p, w, h, now);
    static int cost = -1;  // ((debug) MHGU_HUNT_COST=1: this drawing's time too, every 10 s, as huntaids.c's step)
    if (cost < 0) cost = getenv("MHGU_HUNT_COST") && atoi(getenv("MHGU_HUNT_COST")) > 0;
    if (cost) {
        static uint64_t sum, most, since, frames;
        uint64_t t = plat_now_ns() - now;
        sum += t, frames++, most = std::max(most, t);
        if (!since) since = now;
        if (now - since >= 10000000000ull) {
            rt_logf("[hunt] drawing: %.2f us a frame drawn on average, %.1f at most (%llu frames, %d numbers, %d bars now)\n",
                    sum / 1e3 / (double)frames, most / 1e3, (unsigned long long)frames, v.nnum, v.nbar);
            sum = most = frames = 0, since = now;
        }
    }
}

extern "C" bool hunt_bars_rect(float r[4]) {
    uint64_t at = g_rect_ns.load();
    if (!at || plat_now_ns() - at > 400000000ull) return false;
    for (int i = 0; i < 4; i++) r[i] = g_rect[i].load();
    return true;
}
