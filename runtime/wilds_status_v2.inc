// Wilds status v4: layout and waves measured from the original MHGW v1.0.2.1 screenshots.
// Needs #include "wilds_extra.h" at the top of hunt_overlay.cpp. Set to 0 after calibrating stamina.
#define WILDS_STATUS_DEBUG 1
void wilds2_status_draw(ImDrawList *dl, const HunterHud &v, const Pic &p, float w, float h, uint64_t now) {
    float box[4];
    if (!v.valid || !dl || !wilds_bars_recent(now) || !part_box(HP_BARS, p, w, h, box)) return;
    const WildsExtra x = wilds_extra_get();
    const float u = p.h / 720.0f * hud_global();
    auto P = [&](float gx, float gy) { return ImVec2(box[0] + (gx - 100.0f) * u, box[1] + (gy - 13.0f) * u); };
    const float EX = 42.0f, EY = 30.0f, X0 = EX + 17.0f, LEN = 633.0f, X1 = X0 + LEN, YS = EY + 38.0f;
    const float t = (float)((double)(now % 62831853071ull) / 1e9);
    auto noise = [](float i) { const float s = std::sin(i * 12.9898f) * 43758.5f; return s - std::floor(s); };
    auto line = [&](float a, float b, float y, ImU32 c, float thick) {
        if (b > a) dl->AddLine(P(a, y), P(b, y), c, std::max(1.0f, thick * u));
    };
    auto art = [&](int sx, int sy, int sw, int sh, float cx, float cy, float gx, float gy, float s) {
        const ImVec2 o = P(gx, gy), a(o.x - (cx - sx) * s * u, o.y - (cy - sy) * s * u);
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, sx, sy, sw, sh, a, ImVec2(a.x + sw * s * u, a.y + sh * s * u));
    };
    // One helical strand; the two strands of a pair are in antiphase and cross each other.
    auto strand = [&](float a, float b, float y, float amp, float k, float ph, float beat, ImU32 c, float thick) {
        if (b - a < 1.0f) return;
        const int n = std::clamp((int)((b - a) * 0.9f), 8, 220);
        ImVec2 pt[221];
        for (int i = 0; i <= n; i++) {
            const float gx = a + (b - a) * i / n;
            const float env = 1.0f - beat * (.5f - .5f * std::sin(gx * .021f + ph * .13f));
            pt[i] = P(gx, y + amp * env * std::sin(gx * k + ph));
        }
        dl->AddPolyline(pt, n + 1, c, std::max(1.0f, thick * u), ImDrawFlags_None);
    };
    const int mhp = std::clamp(v.max_hp, 1, 150);
    const int hp = std::clamp(v.hp, 0, mhp), rec = std::clamp(v.recoverable_hp, 0, mhp - hp);
    const float hpf = (float)hp / mhp, redf = (float)rec / mhp;
    const float stf = std::clamp((float)v.stamina / 150.0f, 0.0f, 1.0f);  // fixed 150-point track
    const float hx = X0 + LEN * hpf, rx = hx + LEN * redf, sx = X0 + LEN * stf;
    float hit = 0.0f;
    if (v.hit_ns && now >= v.hit_ns && now - v.hit_ns < HUNTER_HIT_WAVE_NS)
        hit = 1.0f - (float)(now - v.hit_ns) / (float)HUNTER_HIT_WAVE_NS;
    const bool low = hpf <= .34f, stress = hit > 0.0f || x.draining;

    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    for (float y : {EY, YS}) {  // thin grey track and its end ornament
        line(X0, X1, y + .6f, IM_COL32(0, 0, 0, 120), 1.6f);
        line(X0, X1, y, IM_COL32(150, 150, 140, 190), .9f);
        art(259, 9, 55, 60, 262, 39, X1 + 3.0f, y, .31f);
    }
    line(X0 + LEN * .5f, X0 + LEN * .5f + .1f, EY, IM_COL32(225, 180, 70, 255), 1.0f);
    dl->AddLine(P(X0 + LEN * .5f, EY - 4.0f), P(X0 + LEN * .5f, EY + 4.0f), IM_COL32(225, 180, 70, 255), std::max(1.0f, 1.3f * u));
    if (low)  // faint red waves drifting over the empty track
        for (int k = 0; k < 2; k++)
            strand(std::max(rx, X0), X1 - 6.0f, EY, 3.0f, .035f, t * 1.5f + k * 3.14159f, .3f, IM_COL32(200, 50, 50, 110), .8f);

    // HP strands: wide slow helix when healthy; short, tall waves when low or being hurt
    const float m = low ? 1.0f : hit;
    const float k = .055f + (.38f - .055f) * m, amp = 3.4f + (7.5f - 3.4f) * m + 2.5f * hit;
    const float ph = -t * (3.0f + 9.0f * m) - 8.0f * hit;
    const bool blink = ((int)(t * 7.0f) & 1) != 0;
    ImU32 c1 = IM_COL32(95, 225, 90, 255), c2 = IM_COL32(40, 150, 65, 255);
    if (low) c1 = IM_COL32(210, 215, 70, 255), c2 = IM_COL32(150, 150, 35, 255);
    if (low && stress) c1 = IM_COL32(235, 45, 40, 255), c2 = blink ? IM_COL32(95, 225, 90, 255) : IM_COL32(150, 25, 25, 255);
    else if (stress) c1 = blink ? IM_COL32(255, 120, 60, 255) : c1;
    strand(X0, hx, EY + .7f, amp, k, ph, low ? .15f : .55f, IM_COL32(0, 0, 0, 110), 3.2f);
    strand(X0, hx, EY, amp, k, ph + 3.14159f, low ? .15f : .55f, c2, 1.5f);
    strand(X0, hx, EY, amp, k, ph, low ? .15f : .55f, c1, 1.9f);
    if (rx > hx + 1.0f) {  // recoverable HP: bright red band with a pointed tip
        const float th = 3.4f, tip = std::min(14.0f, rx - hx);
        const ImVec2 band[5] = {P(hx, EY - th), P(rx - tip, EY - th), P(rx, EY), P(rx - tip, EY + th), P(hx, EY + th)};
        dl->AddConvexPolyFilled(band, 5, IM_COL32(235, 55, 50, 255));
        line(hx, rx - tip * .5f, EY - th * .35f, IM_COL32(255, 175, 160, 200), 1.1f);
    }
    if (hp > 0 && hp < mhp) art(326, 11, 20, 132, 340, 77, hx, EY, .17f);

    // Stamina: thick gold band, rough edge, fading in from the emblem
    if (stf > 0.0f) {
        const bool lowst = stf * 150 <= 37.5f;
        const float ramp = std::min(sx, X0 + LEN * .2f);
        for (int i = 0; i < 8; i++) {  // fade in from the emblem
            const float a = X0 + (ramp - X0) * i / 8, f = (i + 1) / 8.0f;
            line(a, a + (ramp - X0) / 8 + .6f, YS,
                 lowst ? IM_COL32(235, 70, 40, (int)(70 + 185 * f)) : IM_COL32((int)(170 + 70 * f), (int)(95 + 90 * f), 25, (int)(60 + 195 * f)), 3.2f);
        }
        line(ramp, sx, YS, lowst ? IM_COL32(235, 70, 40, 255) : IM_COL32(240, 185, 45, 255), 3.2f);
        const int n = std::clamp((int)((sx - X0) * .5f), 6, 200);  // rough, glowing edge
        ImVec2 top[201], bot[201];
        for (int i = 0; i <= n; i++) {
            const float gx = X0 + (sx - X0) * i / n;
            top[i] = P(gx, YS - 1.7f - .9f * noise((float)i));
            bot[i] = P(gx, YS + 1.7f + .9f * noise((float)i + 99.0f));
        }
        const ImU32 rim = lowst ? IM_COL32(255, 120, 80, 150) : IM_COL32(255, 215, 90, 150);
        dl->AddPolyline(top, n + 1, rim, std::max(1.0f, .9f * u), ImDrawFlags_None);
        dl->AddPolyline(bot, n + 1, rim, std::max(1.0f, .9f * u), ImDrawFlags_None);
        line(X0 + (sx - X0) * .25f, sx, YS - .3f, IM_COL32(255, 232, 130, 200), 1.0f);
        if (stf < .999f) art(326, 11, 20, 132, 340, 77, sx, YS, .12f);
    }
    art(3, 0, 119, 107, 76, 63, EX, EY, .31f);
    art(128, 7, 119, 115, 203, 56, EX, YS, .31f);

    // Sharpness: blade with a rounded tip, metal grain, cream spine, hilt and a cyan "drops next" mark
    if (wilds_sharp_ok() && x.sharp_max > 0) {
        static const ImU32 COL[7] = {IM_COL32(215, 50, 45, 255),  IM_COL32(235, 125, 40, 255),
                                     IM_COL32(235, 205, 50, 255), IM_COL32(95, 195, 60, 255),
                                     IM_COL32(60, 125, 235, 255), IM_COL32(235, 235, 240, 255),
                                     IM_COL32(185, 100, 235, 255)};
        int c = 0;
        while (c < 6 && x.sharp_cur > x.th[c]) c++;
        const float L = EX + 16.0f, R = EX + 130.0f, T = EY + 70.0f, B = T + 13.0f;
        const float fx = L + (R - L) * std::clamp((float)x.sharp_cur / x.sharp_max, 0.0f, 1.0f);
        const ImVec2 blade[6] = {P(L, T), P(R, T), P(R, B - 4.5f), P(R - 2.5f, B - 1.2f), P(R - 7.0f, B), P(L, B)};
        dl->AddConvexPolyFilled(blade, 6, IM_COL32(34, 30, 28, 215));
        dl->PushClipRect(P(L, T), P(fx, B + 1.0f), true);
        dl->AddConvexPolyFilled(blade, 6, COL[c]);
        for (int i = 0; i < 26; i++) {  // metal grain
            const float a = L + (R - L) * noise(i * 1.7f), len = 6.0f + 18.0f * noise(i * 3.1f);
            const float yy = T + 1.5f + (B - T - 3.0f) * noise(i * 5.3f);
            line(a, a + len, yy, noise(i * 2.3f) > .5f ? IM_COL32(255, 255, 255, 70) : IM_COL32(0, 0, 0, 45), 1.6f);
        }
        line(L, R, B - 1.4f, IM_COL32(0, 0, 0, 70), 2.2f);
        dl->PopClipRect();
        dl->AddPolyline(blade, 6, IM_COL32(25, 22, 20, 230), std::max(1.0f, 1.0f * u), ImDrawFlags_Closed);
        line(L - 3.0f, R + 3.0f, T - .2f, IM_COL32(235, 224, 198, 255), 1.7f);
        art(170, 157, 105, 78, 272, 175, L, T, .2f);
        if (c > 0 && x.th[c - 1] > 0) {
            const float mx = L + (R - L) * (float)x.th[c - 1] / x.sharp_max;
            dl->AddLine(P(mx, T - 1.0f), P(mx, B + 3.0f), IM_COL32(80, 195, 255, 255), std::max(1.5f, 1.3f * u));
        }
    }

    if (v.quest_timer_valid) {
        const int s = (std::max(0, v.quest_ticks) + 59) / 60;
        char text[24];
        std::snprintf(text, sizeof text, "%02d:%02d", s / 60, s % 60);
        ImFont *font = ImGui::GetFont();
        const float size = std::max(10.0f, 11.0f * u);
        const ImVec2 sz = font->CalcTextSizeA(size, 1e6f, 0.0f, text), o = P(EX - 52.0f, EY + 20.0f);
        outlined(dl, font, size, ImVec2(std::max(p.x0 + 2.0f, o.x - sz.x * .5f), o.y - sz.y * .5f),
                 IM_COL32(245, 240, 225, 255), 255, text, std::max(1.0f, size * .07f));
    }
#if WILDS_STATUS_DEBUG
    {
        char dbg[96];
        std::snprintf(dbg, sizeof dbg, "13e0=%.2f 13e4=%.2f 13d8=%d 13da=%d st=%d/%d", x.s0, x.s1, x.a, x.b, v.stamina, v.max_stamina);
        const ImVec2 o = P(EX, EY + 100.0f);
        dl->AddText(ImGui::GetFont(), std::max(10.0f, 9.0f * u), o, IM_COL32(255, 255, 80, 255), dbg);
    }
#endif
    dl->PopClipRect();
}