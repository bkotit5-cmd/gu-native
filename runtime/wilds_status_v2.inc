// Wilds status look v2: braided HP, straight stamina, plain clock. No frame, no panel.
// #include in runtime/hunt_overlay.cpp just above room_of's "struct Room".
void wilds2_status_draw(ImDrawList *dl, const HunterHud &v, const Pic &p, float w, float h, uint64_t now) {
    float box[4];
    if (!v.valid || !dl || !part_box(HP_BARS, p, w, h, box)) return;
    const float u = p.h / 720.0f * hud_global();
    // Coordinates are the game's 720p units; the bars part's default corner is (100, 13).
    auto X = [&](float gx) { return box[0] + (gx - 100.0f) * u; };
    auto Y = [&](float gy) { return box[1] + (gy - 13.0f) * u; };
    const float PT = 3.43f, X0 = 90.0f, BASE = X0 + 100 * PT, MOST = X0 + 150 * PT, S = .31f;
    const float t = (float)((double)(now % 62831853071ull) / 1e8);
    auto strand = [&](float a, float b, float y, float amp, float phase, ImU32 c, float thick) {
        if (b - a < 1.0f) return;
        ImVec2 pt[65];
        for (int i = 0; i <= 64; i++) {
            const float x = a + (b - a) * i / 64.0f;
            pt[i] = ImVec2(X(x), Y(y + amp * std::sin(x * .075f - t * .35f + phase)));
        }
        dl->AddPolyline(pt, 65, c, std::max(1.0f, thick * u), ImDrawFlags_None);
    };
    auto line = [&](float a, float b, float y, ImU32 c, float thick) {
        dl->AddLine(ImVec2(X(a), Y(y)), ImVec2(X(b), Y(y)), c, std::max(1.0f, thick * u));
    };
    // src rect placed so that its source point (cx, cy) lands on game point (gx, gy)
    auto art = [&](int sx, int sy, int sw, int sh, float cx, float cy, float gx, float gy, float s) {
        const ImVec2 a(X(gx) - (cx - sx) * s * u, Y(gy) - (cy - sy) * s * u);
        wilds_hud_atlas_draw_region(dl, WHA_FRAMES, sx, sy, sw, sh, a, ImVec2(a.x + sw * s * u, a.y + sh * s * u));
    };
    const float hp = (float)std::clamp(v.hp, 0, 150), red = (float)std::clamp(v.recoverable_hp, 0, 150 - (int)hp);
    const float st = (float)std::clamp(v.stamina, 0, 150);
    const float hx = X0 + hp * PT, sx = X0 + st * PT;
    float hit = 0.0f;
    if (v.hit_ns && now >= v.hit_ns && now - v.hit_ns < HUNTER_HIT_WAVE_NS)
        hit = 1.0f - (float)(now - v.hit_ns) / (float)HUNTER_HIT_WAVE_NS;

    dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    for (float y : {22.0f, 53.0f}) {  // thin guide, and the dim track past 100
        line(X0, BASE, y + .8f, IM_COL32(0, 0, 0, 110), 2.0f);
        line(X0, BASE, y, IM_COL32(190, 190, 175, 130), 1.0f);
        line(BASE + 20, MOST, y + .8f, IM_COL32(0, 0, 0, 150), 2.6f);
        line(BASE + 20, MOST, y, IM_COL32(150, 150, 135, 170), 1.0f);
        art(259, 9, 55, 60, 262, 39, BASE - 2, y, S);
        art(259, 9, 55, 60, 262, 39, MOST - 2, y, .18f);
    }
    // HP: two green strands crossing each other over a dark shadow
    const bool low = hp <= 33;
    const ImU32 g1 = low ? IM_COL32(240, 130, 50, 255) : IM_COL32(95, 225, 90, 255);
    const ImU32 g2 = low ? IM_COL32(215, 80, 40, 255) : IM_COL32(50, 165, 75, 255);
    const float amp = 2.6f + 5.0f * hit;
    strand(X0, hx, 23.0f, amp, 0.0f, IM_COL32(0, 0, 0, 120), 4.0f);
    strand(X0, hx, 22.0f, amp, 3.14159f, g2, 2.0f);
    strand(X0, hx, 22.0f, amp, 0.0f, g1, 2.4f);
    if (red > 0) {
        strand(hx, hx + red * PT, 22.0f, 1.2f + 7.0f * hit, t, IM_COL32(215, 50, 40, 255), 3.0f);
        strand(hx, hx + red * PT, 22.0f, 1.0f + 5.0f * hit, -t, IM_COL32(255, 120, 70, 200), 1.4f);
    }
    if (v.heal_amount > 0 && v.heal_ns && now >= v.heal_ns && now - v.heal_ns < 650000000ull)
        strand(std::max(X0, hx - v.heal_amount * PT), hx, 22.0f, 1.0f, 0.0f, IM_COL32(235, 245, 235, 220), 3.0f);
    if (hp > 0) art(326, 11, 20, 132, 340, 77, hx, 22.0f, .17f);
    // Stamina: thin straight gold, red when low
    const ImU32 sc = st > 25 ? IM_COL32(238, 176, 40, 255) : IM_COL32(232, 70, 40, 255);
    line(X0, sx, 54.0f, IM_COL32(0, 0, 0, 130), 3.6f);
    if (st > 0) {
        line(X0, sx, 53.0f, sc, 3.0f);
        line(X0 + (sx - X0) * .5f, sx, 52.3f, IM_COL32(255, 228, 120, 220), 1.2f);
        art(326, 11, 20, 132, 340, 77, sx, 53.0f, .12f);
    }
    art(3, 0, 119, 107, 76, 63, 74.0f, 22.0f, S);
    art(128, 7, 119, 115, 203, 56, 74.0f, 53.0f, S);

    if (v.quest_timer_valid) {
        const int s = (std::max(0, v.quest_ticks) + 59) / 60;
        char text[24];
        std::snprintf(text, sizeof text, "%02d:%02d", s / 60, s % 60);
        ImFont *font = ImGui::GetFont();
        const float size = std::max(10.0f, 11.0f * u);
        const ImVec2 sz = font->CalcTextSizeA(size, 1e6f, 0.0f, text);
        const ImVec2 at(std::max(p.x0 + 2.0f, X(32.0f) - sz.x * .5f), Y(39.0f) - sz.y * .5f);
        outlined(dl, font, size, at, IM_COL32(245, 240, 225, 255), 255, text, std::max(1.0f, size * .07f));
    }
    dl->PopClipRect();
}
