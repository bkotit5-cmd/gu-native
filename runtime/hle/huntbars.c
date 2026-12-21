// Monster health bars: read large-monster HP once per game frame.
// Unlike the other hunting aids, this code installs no damage hooks and writes no game memory.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../config.h"
#include "../hle.h"
#include "../romfs.h"
#include "../hunt_bars.h"
#define G_SENEMY 0x1a51fe0u
#define G_GAMECONTROL 0x1a8ca48u
#define G_SPLAYER 0x1a85b58u
#define G_SQUEST 0x1a8ad90u
#define MON_PAIRS 0x1797ea4u
#define MON_PAIR_COUNT 137
#define EN_INFO 0x1428u
#define EN_ZONE 0x1054u
#define EN_STATE 0x73e0u
#define EN_EM 0xb5f4u
#define EN_SMALL 0xb5f7u
#define EN_TAKES_PART 0xb5f9u
#define ST_HP 0x370u
#define ST_HP_MAX 0x374u
#define SLOTS 10
static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3u); }
typedef struct { char *data; char **str; int n; } Gmd;
static Gmd g_names;
static int g_names_lang = -1;
static void names_clear(void) {
    free(g_names.data); free(g_names.str); memset(&g_names, 0, sizeof g_names);
}
static bool gmd_load(Gmd *g, const char *rpath) {
    memset(g, 0, sizeof *g);
    const char *path = romfs_host_path(rpath);
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long size = ftell(f);
    if (size <= 0x30 || size >= (8 << 20) || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    char *data = malloc((size_t)size + 1);
    if (!data || fread(data, 1, (size_t)size, f) != (size_t)size || memcmp(data, "GMD", 4)) {
        free(data); fclose(f); return false;
    }
    fclose(f);
    uint32_t count = 0, bytes = 0;
    memcpy(&count, data + 0x18, 4); memcpy(&bytes, data + 0x20, 4);
    if (bytes > (uint32_t)size || count > 0x10000u) { free(data); return false; }
    char **strings = calloc(count ? count : 1, sizeof *strings);
    if (!strings) { free(data); return false; }
    char *p = data + size - bytes, *end = data + size;
    int n = 0;
    while (n < (int)count && p < end) {
        char *nul = memchr(p, 0, (size_t)(end - p));
        if (!nul) break;
        strings[n++] = p; p = nul + 1;
    }
    g->data = data; g->str = strings; g->n = n;
    return true;
}
static const char *monster_name(uint32_t en, int language) {
    static const char *const folders[] = {NULL, "eng", "fre", "spa", "ger", "ita"};
    if (language != g_names_lang) {
        names_clear(); g_names_lang = language;
        if (language >= 1 && language <= 5) {
            char path[96];
            snprintf(path, sizeof path, "nativeNX/%s/GUI/06_msg/monsterName_%s.gmd", folders[language], folders[language]);
            (void)gmd_load(&g_names, path);
        }
    }
    if (!g_names.str) return NULL;
    uint32_t id = (uint32_t)LD8(en + EN_EM) | ((uint32_t)LD8(en + EN_EM + 1) << 8) |
                  ((uint32_t)LD8(en + EN_SMALL) << 12);
    for (uint32_t i = 0; i < MON_PAIR_COUNT; i++) {
        if (LD32(MON_PAIRS + 8u * i) != id) continue;
        uint32_t index = LD32(MON_PAIRS + 8u * i + 4u);
        if (index < MON_PAIR_COUNT && index < (uint32_t)g_names.n) {
            const char *name = g_names.str[index]; return name && *name ? name : NULL;
        }
        return NULL;
    }
    return NULL;
}
#define SQ_STATE 0x50u       // sQuest: 2 = the hunt is active (the HUD/player can enter the hunt)
#define SQ_IN_HUNT 2u
static bool in_quest(void) {
    uint32_t gc = LD32(G_GAMECONTROL), sq = LD32(G_SQUEST);
    return sane(gc) && LD8(gc + 0x4c) == 0xff && sane(sq) &&
           LD8(sq + SQ_STATE) == SQ_IN_HUNT && sane(LD32(sq + 0xa4));
}
static bool large(uint32_t en) { return LD8(en + EN_SMALL) == 0 && LD8(en + EN_TAKES_PART) != 0; }
static bool down(uint32_t en, uint32_t info) {
    uint8_t state = LD8(en + EN_STATE);
    return (int32_t)LD32(info + ST_HP) <= 0 || state == 0x0b || state == 0x0e ||
           (state == 0x0c && LD8(en + EN_STATE + 1) == 0xff);
}
static int hunter_zone(void) {
    uint32_t gc = LD32(G_GAMECONTROL), sp = LD32(G_SPLAYER);
    uint32_t slot = sane(gc) ? LD32(gc + 0x30) : 9;
    uint32_t player = sane(sp) && slot < 4 ? LD32(sp + 0x1c + 4u * slot) : 0;
    return sane(player) ? (int)LD8(player + EN_ZONE) : -1;
}
typedef struct { uint32_t en; const char *name; int name_lang; } Slot;
static Slot g_slot[SLOTS];
static HuntBarsView g_view;
static bool g_any;
void huntbars_frame(void) {
    g_view.nbar = 0; g_any = false;
    if (!config_live_monster_bars() || !in_quest()) return;
    uint32_t gc = LD32(G_GAMECONTROL), enemies = LD32(G_SENEMY);
    int language = sane(gc) ? (int)LD8(gc + 0xa5) : 1;
    int zone = hunter_zone();
    if (!sane(enemies)) return;
    for (int i = 0; i < SLOTS && g_view.nbar < HUNT_BARS; i++) {
        uint32_t en = LD32(enemies + 0x1c + 4u * (uint32_t)i);
        uint32_t info = sane(en) ? LD32(en + EN_INFO) : 0;
        if (!sane(info) || !large(en)) {
            g_slot[i].en = 0; g_slot[i].name = NULL; g_slot[i].name_lang = -1; continue;
        }
        if (g_slot[i].en != en) {
            g_slot[i].en = en; g_slot[i].name = NULL; g_slot[i].name_lang = -1;
        }
        int hp = (int32_t)LD32(info + ST_HP), most = (int32_t)LD32(info + ST_HP_MAX);
        if (most <= 0 || down(en, info)) continue;
        HuntBar *bar = &g_view.bar[g_view.nbar++];
        bar->hp = hp; bar->max = most;
        bar->here = zone >= 0 && LD8(en + EN_ZONE) == (uint8_t)zone;
        if (g_slot[i].name_lang != language) {
            g_slot[i].name = monster_name(en, language); g_slot[i].name_lang = language;
        }
        snprintf(bar->name, sizeof bar->name, "%s", g_slot[i].name ? g_slot[i].name : "");
    }
    g_any = g_view.nbar != 0;
}
bool huntbars_view(HuntBarsView *out) {
    if (!out || !g_any) return false;
    *out = g_view; return true;
}
bool huntbars_any(void) { return g_any; }
