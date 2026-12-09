// Included from runtime/hle/huntaids.c after its existing C/system headers and helpers.
#include "../wilds_extra.h"
static WildsExtra g_wx;
static atomic_ullong g_wx_seen, g_wx_sharp, g_wx_status;

WildsExtra wilds_extra_get(void) { return g_wx; }
void wilds_bars_seen(void) { atomic_store(&g_wx_seen, plat_now_ns()); }
int wilds_bars_recent(uint64_t now) {
    const uint64_t seen = atomic_load(&g_wx_seen);
    return seen && (now < seen || now - seen < 500000000ull);
}
int wilds_sharp_ok(void) {
    const uint64_t seen = atomic_load(&g_wx_sharp), now = plat_now_ns();
    return seen && now >= seen && now - seen < 500000000ull;
}
int wilds_status_ok(void) {
    const uint64_t seen = atomic_load(&g_wx_status), now = plat_now_ns();
    return seen && now >= seen && now - seen < 500000000ull;
}

static uint8_t *ws_file(const char *rpath, size_t *size) {
    const char *path = romfs_host_path(rpath);
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 8 && n < (4 << 20) ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) free(d), d = NULL;
    fclose(f);
    if (d) *size = (size_t)n;
    return d;
}

// weaponNNLevelData: u32 count at +4; record +4 id, +5 level, +6 kireaji row.
// kireajiData.kad: u32 count at +4; rows of 7 u16 cumulative thresholds (red..purple).
static bool ws_thresholds(int type, int id, int level, uint16_t out[7]) {
    char path[96];
    snprintf(path, sizeof path, "nativeNX/table/weapon%02dLevelData.w%02dd", type, type);
    size_t ln = 0, kn = 0;
    uint8_t *lv = ws_file(path, &ln), *kad = ws_file("nativeNX/table/kireajiData.kad", &kn);
    bool ok = false;
    uint32_t count = 0, rows = 0;
    if (lv && kad) memcpy(&count, lv + 4, 4), memcpy(&rows, kad + 4, 4);
    if (count && rows && (ln - 8) % count == 0 && (ln - 8) / count >= 15 && kn == 8 + (size_t)rows * 14) {
        const size_t stride = (ln - 8) / count;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *r = lv + 8 + i * stride;
            if (r[4] != id || r[5] != level) continue;
            if (r[6] < rows) {
                memcpy(out, kad + 8 + (size_t)r[6] * 14, 14);
                ok = true;
                for (int c = 0; c < 7; c++) ok = ok && out[c] <= 1000 && (c == 0 || out[c] >= out[c - 1]);
            }
            break;
        }
    }
    free(lv), free(kad);
    return ok;
}

static float ws_float(uint32_t a) { const uint32_t u = LD32(a); float f; memcpy(&f, &u, 4); return f; }

static void wilds_extra_read(HunterHud *h, uint64_t now) {
    if (!config_live_hunter_hud()) {
        if (h) h->valid = false;
        g_wx.draining = g_wx.cold = 0;
        atomic_store(&g_wx_status, 0);
        atomic_store(&g_wx_sharp, 0);
        return;
    }
    const uint32_t hunter = weapon_hunter();
    if (!h || !sane(hunter)) {
        if (h) h->valid = false;
        atomic_store(&g_wx_status, 0);
        atomic_store(&g_wx_sharp, 0);
        return;
    }

    // Candidate reverse-engineered fields: log raw values before using them.
    const int hp = (int)LD16(hunter + 0x13d6);
    const int a = (int)LD16(hunter + 0x13d8);
    const int b = (int)LD16(hunter + 0x13da);
    const int max_hp = a > b ? a : b;
    const int red_total = a < b ? a : b;
    const float s0 = ws_float(hunter + 0x13e0);
    const float s1 = ws_float(hunter + 0x13e4);
    const float smax = s0 > s1 ? s0 : s1;
    const float scur = s0 < s1 ? s0 : s1;
    g_wx.s0 = s0, g_wx.s1 = s1, g_wx.a = a, g_wx.b = b;

    if (g_hunter_status_log < 0)
        g_hunter_status_log = getenv("MHGU_HUNTER_HUD_LOG") && atoi(getenv("MHGU_HUNTER_HUD_LOG")) > 0;
    static uint64_t last_raw_log;
    const uint32_t sp = LD32(G_SPLAYER);
    const uint32_t wpn = LD32(hunter + 0x13c4);
    const uint32_t type = sane(wpn) ? LD32(wpn + 0x14c) : UINT32_MAX;
    const uint16_t player_bits = sane(sp) ? LD16(sp + 0x98) : UINT16_MAX;
    const uint16_t player_id = sane(sp) ? LD16(sp + 0x9a) : UINT16_MAX;
    const uint32_t sharp_cur = LD32(hunter + 0x2774);
    const uint32_t sharp_max = LD32(hunter + 0x2778);
    if (g_hunter_status_log &&
        (!last_raw_log || now < last_raw_log || now - last_raw_log >= 2000000000ull)) {
        LOG("[hunt/hud] raw hunter=%08x hp@13d6=%d hpA@13d8=%d hpB@13da=%d stamina@13e0=%.5f stamina@13e4=%.5f sPlayer=%08x playerBits=%04x playerId=%u weapon=%08x type=%u sharp=%u/%u\n",
            hunter, hp, a, b, s0, s1, sp, (unsigned)player_bits, (unsigned)player_id, wpn, type, sharp_cur, sharp_max);
        last_raw_log = now;
    }

    // Strict bounds keep an unverified pointer from hiding the native HUD.
    const bool hp_ok = max_hp > 0 && max_hp <= HUNTER_STATUS_MAX && hp >= 0 && hp <= max_hp &&
                       red_total >= 0 && red_total <= max_hp;
    const bool stamina_ok = isfinite(s0) && isfinite(s1) && smax > 1.0f && smax <= 1000000.0f &&
                            scur >= 0.0f && scur <= smax;
    if (!hp_ok || !stamina_ok) {
        h->valid = false;
        atomic_store(&g_wx_status, 0);
    } else {
        const int stamina_points = (smax >= 25.0f && smax <= 150.0f) ? (int)(smax + .5f) : HUNTER_STATUS_MAX;
        h->hp = hp;
        h->max_hp = max_hp;
        h->recoverable_hp = red_total > hp ? red_total - hp : 0;
        h->max_stamina = stamina_points;
        h->stamina = (int)(scur / smax * (float)stamina_points + .5f);
        if (h->stamina > h->max_stamina) h->stamina = h->max_stamina;
        h->valid = true;
        atomic_store(&g_wx_status, now);
    }

    // Cold remains a provisional stamina-capacity heuristic; no proved environment flag is available yet.
    static uint32_t who;
    static float last_smax;
    static uint64_t cold_ns;
    if (who != hunter) who = hunter, last_smax = smax, cold_ns = 0;
    if (isfinite(smax) && smax > 1.0f) {
        if (smax < last_smax - .01f) cold_ns = now;
        if (smax > last_smax + .01f) cold_ns = 0;
        last_smax = smax;
    }
    g_wx.cold = cold_ns && now >= cold_ns && now - cold_ns < 20000000000ull;
    // Small-HP-loss "heat" caused poison false positives; disable until a real game flag is proven.
    g_wx.draining = 0;

    if (!sane(sp) || !sane(wpn)) {
        atomic_store(&g_wx_sharp, 0);
        return;
    }
    if (!(type <= 3 || type == 7 || type == 11) || sharp_max < 10 || sharp_max > 1000 || sharp_cur > sharp_max) {
        atomic_store(&g_wx_sharp, 0);
        return;
    }
    if ((player_bits & 0x1f) != type + 7 || !player_id || player_id > 255) {
        atomic_store(&g_wx_sharp, 0);
        return;
    }
    static int key = -1;
    static bool ok;
    static uint16_t th[7];
    const int level = (int)((player_bits >> 5) & 0x7f) + 1;
    const int k = (int)(type << 16 | player_id << 8) | level;
    if (k != key) key = k, ok = ws_thresholds((int)type, (int)player_id, level, th);
    if (!ok) {
        atomic_store(&g_wx_sharp, 0);
        return;
    }
    memcpy(g_wx.th, th, sizeof th);
    g_wx.sharp_cur = (int)sharp_cur;
    g_wx.sharp_max = (int)sharp_max;
    atomic_store(&g_wx_sharp, now);
}
