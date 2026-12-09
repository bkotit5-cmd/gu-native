// Wilds status v3. Needs #include "wilds_extra.h" at the top of hunt_overlay.cpp.
void wilds2_status_draw(ImDrawList *dl, const HunterHud &v, const Pic &p, float w, float h, uint64_t now) {
    float box[4];
    if (!v.valid || !dl || !wilds_bars_recent(now) || !part_box(HP_BARS, p, w, h, box)) return;
    const WildsExtra x = wilds_extra_get();
    const float u = p.h / 720.0f * hud_global();
    auto P = [&](float gx, float gy) { return ImVec2(box[0] + (gx - 100.0f) * u, box[1] + (gy - 13.0f) * u); };
    const float PT = 3.43f, X0 = 90.0f, S = .31f;
    const float t = (float)((double)(now % 62831853071ull) / 1e9);
    auto wave = [&](float a, float b, float y, float amp, float freq, float phase, ImU32 c, float thick) {
        if (b - a < 1.0f) return;
        ImVec2 pt[97];
        for (int i = 0; i <= 96; i++) {
            const float gx = a + (b - a) * i / 96.0f;
            pt[i] = P(gx, y + amp * std::sin(gx * freq + phase));
        }
        dl->AddPolyline(pt, 97, c, std::max(1.0f, thick * u), ImDrawFlags_None);
    };
    auto line = [&](float a, float b, float y, ImU32 c, float thick) {
        if (b > a) dl->AddLine(P(a, y), P(b, y), c, std::max(1.0f, thick * u));
    };
    auto art = [&](int sx, int sy, int sw, int sh, float cx, float cy, float gx, float gy, float s) {
        const ImVec2 o = P(gx, gy), a(o.x - (cx - sx) * s * u, o.y - (cy - sy) * s * u);
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, sx, sy, sw, sh, a, ImVec2(a.x + sw * s * u, a.y + sh * s * u));
    };
    const int mhp = std::clamp(v.max_hp, 1, 150), mst = std::clamp(v.max_stamina, 1, 150);
    const int hp = std::clamp(v.hp, 0, mhp), st = std::clamp(v.stamina, 0, mst);
    const float end = X0 + mhp * PT, hx = X0 + hp * PT, send = X0 + mst * PT, sx = X0 + st * PT;
    float hit = 0.0f;
    if (v.hit_ns && now >= v.hit_ns && now - v.hit_ns < HUNTER_HIT_WAVE_NS)
        hit = 1.0f - (float)(now - v.hit_ns) / (float)HUNTER_HIT_WAVE_NS;

    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    line(X0, end, 22.8f, IM_COL32(0, 0, 0, 130), 2.2f);
    line(X0, end, 22.0f, IM_COL32(190, 190, 175, 140), 1.0f);
    line(X0, send, 53.8f, IM_COL32(0, 0, 0, 130), 2.2f);
    line(X0, send, 53.0f, IM_COL32(190, 190, 175, 140), 1.0f);
    art(259, 9, 55, 60, 262, 39, end - 2, 22.0f, S);
    art(259, 9, 55, 60, 262, 39, send - 2, 53.0f, S);

    // HP: green; yellow when low, red when dying (bigger and faster); orange while draining
    const bool dying = hp * 5 <= mhp, low = hp * 5 <= mhp * 2;
    const ImU32 c1 = dying ? IM_COL32(255, 60, 45, 255) : low ? IM_COL32(255, 215, 50, 255)
                     : x.draining ? IM_COL32(255, 140, 40, 255) : IM_COL32(95, 225, 90, 255);
    const ImU32 c2 = dying ? IM_COL32(180, 25, 20, 255) : low ? IM_COL32(215, 145, 25, 255)
                     : x.draining ? IM_COL32(210, 70, 25, 255) : IM_COL32(50, 165, 75, 255);
    const float amp = (dying ? 7.0f : low ? 5.0f : 2.6f) + 12.0f * hit;
    const float freq = .075f + .09f * hit, move = -t * (dying ? 9.0f : low ? 6.0f : 3.5f) - 14.0f * hit;
    wave(X0, hx, 23.0f, amp, freq, move, IM_COL32(0, 0, 0, 120), 4.0f);
    wave(X0, hx, 22.0f, amp, freq, move + 3.14159f, c2, 2.0f);
    wave(X0, hx, 22.0f, amp, freq, move, c1, 2.6f);
    const float rx = std::min(end, hx + std::max(0, v.recoverable_hp) * PT);
    wave(hx, rx, 22.0f, 1.5f + 11.0f * hit, .2f, t * 12.0f, IM_COL32(220, 45, 35, 255), 3.0f);
    if (x.draining)  // heat shimmer over the strand
        wave(X0, hx, 17.0f, 3.0f, .23f, -t * 11.0f, IM_COL32(255, 120, 30, 150), 1.6f);
    if (hp > 0 && hp < mhp) art(326, 11, 20, 132, 340, 77, hx, 22.0f, .17f);

    // Stamina: gold; icy blue in the cold, red when low
    const ImU32 sc = st * 4 <= mst ? IM_COL32(232, 70, 40, 255)
                     : x.cold ? IM_COL32(120, 205, 255, 255) : IM_COL32(238, 176, 40, 255);
    line(X0, sx, 53.0f, sc, 3.2f);
    if (x.cold) wave(X0, send, 53.0f, 3.5f, .3f, t * 2.0f, IM_COL32(190, 235, 255, 150), 1.2f);
    if (st > 0 && st < mst) art(326, 11, 20, 132, 340, 77, sx, 53.0f, .12f);
    art(3, 0, 119, 107, 76, 63, 74.0f, 22.0f, S);
    art(128, 7, 119, 115, 203, 56, 74.0f, 53.0f, S);

    // Sharpness: slim blade with a pointed end, cream rim, pin on the left
    if (wilds_sharp_ok() && x.sharp_max > 0) {
        static const ImU32 COL[7] = {IM_COL32(215, 50, 45, 255),  IM_COL32(235, 125, 40, 255),
                                     IM_COL32(235, 205, 50, 255), IM_COL32(95, 195, 60, 255),
                                     IM_COL32(60, 125, 235, 255), IM_COL32(240, 240, 240, 255),
                                     IM_COL32(185, 100, 235, 255)};
        int c = 0;
        while (c < 6 && x.sharp_cur > x.th[c]) c++;
        const float L = 94.0f, R = 182.0f, T = 74.0f, B = 86.0f;
        const ImVec2 blade[5] = {P(L, T), P(R, T), P(R - 4, B - 3), P(R - 11, B), P(L, B)};
        dl->AddConvexPolyFilled(blade, 5, IM_COL32(28, 22, 16, 200));
        dl->PushClipRect(P(L, T), P(L + (R - L) * x.sharp_cur / x.sharp_max, B), true);
        dl->AddConvexPolyFilled(blade, 5, COL[c]);
        line(L, R, T + 3.0f, IM_COL32(255, 255, 255, 90), 2.0f);
        dl->PopClipRect();
        dl->AddPolyline(blade, 5, IM_COL32(232, 220, 190, 255), std::max(1.0f, 1.4f * u), ImDrawFlags_Closed);
        line(80.0f, L, 80.0f, IM_COL32(232, 220, 190, 255), 1.5f);
        dl->AddCircleFilled(P(80.0f, 80.0f), 2.5f * u, IM_COL32(232, 220, 190, 255));
    }

    if (v.quest_timer_valid) {
        const int s = (std::max(0, v.quest_ticks) + 59) / 60;
        char text[24];
        std::snprintf(text, sizeof text, "%02d:%02d", s / 60, s % 60);
        ImFont *font = ImGui::GetFont();
        const float size = std::max(10.0f, 11.0f * u);
        const ImVec2 sz = font->CalcTextSizeA(size, 1e6f, 0.0f, text), o = P(32.0f, 39.0f);
        outlined(dl, font, size, ImVec2(std::max(p.x0 + 2.0f, o.x - sz.x * .5f), o.y - sz.y * .5f),
                 IM_COL32(245, 240, 225, 255), 255, text, std::max(1.0f, size * .07f));
    }
    dl->PopClipRect();
}