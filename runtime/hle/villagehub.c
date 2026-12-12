// Village quests at the Hub's and the Hunters' Pub's quest counter (ini [Village Quests] VillageQuestsInHub), so they
// can be played together: L / R in the counter's rank menu or star menu switches between the Hub's quests and the
// Village quests.
//
// Quest numbers: group * 10000 + star * 100 + index (group 0 Village, 1 Hub, 2 Arena, 3 Village training, 4 Special
// Permit...). A counter's quests come from sQuestSelector: when an area loads, a job (main 0x5b7cf8) walks every quest
// of quest\quest_group (village\common.arc) through the filter 0x5b8090(list, quest, counter type) and loads the data
// of those it takes; categories (one per star, Training, Urgent...) are filled from that (0x5b85d8, 0x5bb318) and the
// counter UI (uUIQuestCounter) gets them through 0x5bc96c(selector, slot), which maps slots to categories by a table
// per counter type. The counter type is the area type, sGameControl +0x4c: 0 Hub, 1..6 the villages (all Village
// quests are pooled: one category row for all), 7 the G-rank Hunters' Pub. The counter UI also reads it to lay out its
// menus (which ranks, which stars: a village has Low 1-6 and High 7-10 stars, the Hub Low 1-3, High 4-7 and G).
// In Village mode, all of these see a village while the area is the Hub or the Pub: the filter gets the village
// counter type (the list job runs on a worker thread, so the type is passed, not the area changed), and the others
// run with +0x4c reading 1 for their duration (the game thread; the counter UI only in its menus, see
// as_village_menu). Quests are then accepted, posted and departed on as at the Hub's counter; the game loads a Village
// quest anywhere (its data is in its own arc, quest\q<number>).
// The switch: the list job runs again (as at the area's loading; ~0.4 s the first time, then a few ms) and the UI goes
// back to its first state, which lays out the menu anew. Only in the rank menu (UI state 1) and star menu (2): in the
// quest list L / R page through a quest's details.
//   MHGU_VQ_TRACE=1   log the filter's verdicts (once per counter type and quest group)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../config.h"
#include "../diag.h"
#include "../mods.h"
#include "../hle.h"
#include "../net/net.h"
#include "input.h"

// main v1.4.0, runtime addresses
#define FN_QUEST_FILTER   0x5b8090u   // (list, quest number, counter type) -> listed?
#define FN_CATEGORY_BUILD 0x5b85d8u   // sQuestSelector: categories from the list
#define FN_CATEGORY_FILL  0x5bb318u   // sQuestSelector: category contents
#define FN_CATEGORY_GET   0x5bc96cu   // (selector, slot) -> category
#define FN_UI_ROWS        0x983074u   // uUIQuestCounter: the star rows of a rank
#define FN_UI_UPDATE      0x981e34u   // uUIQuestCounter vtable slot 9
#define FN_UI_DRAW        0x981bb0u   // uUIQuestCounter vtable slot 18
#define FN_LIST_LOAD      0x5b7fd8u   // sQuestSelector: start the list job
#define FN_LIST_DONE      0x5b8070u   // sQuestSelector: the list job has finished
#define FN_CATEGORIES     0x5ba8fcu   // sQuestSelector: build the categories anew (at a stage's start)
#define FN_QUEST_LOOKUP   0x5ba50cu   // (selector, quest number) -> its rQuestData (DLC, loaded, or in the list)
#define FN_QUEST_UNLOCKED 0x74af8cu   // (quest number, 0xff, 0) -> unlocked in this save (the counters' check)
#define FN_RES_RELEASE    0xa87660u   // resource: drops an extra reference from a duplicate getResource
#define G_RESOURCES       0x2326a64u  // the resource manager * (vtable +0x30: getResource(dti, path, mode))
#define DTI_QUESTDATA     0x1a8ab98u  // rQuestData
#define DTI_ARCHIVE       0x2324df0u  // rArchive
#define RES_FLAGS         0x50u       // resource: bit 0 loaded
#define GC_LANGUAGE       0xa5u       // sGameControl: language
#define LANG_CHT          7
#define LANG_CHS          8
#define FN_SUPPLY_DELIVER 0x5ace14u
#define BOX_QUEST         0x4u
#define BOX_SLOTS         0xcu
#define BOX_IN            0xc0u
#define BOX_COUNT         40u
#define ITEM_MAP          0x6b3u
#define HUB_MAPS          3u
#define FN_SPAWN_UPDATE   0x5a08e8u
#define FN_SPAWN_RELEASE  0x5a3eccu
#define G_SNETWORK        0x1a843f0u
#define NET_IN_SESSION    0x63eu
#define G_SPLAYER         0x1a85b58u
#define PL_ZONE           0x1054u
#define SQ_STATE          0x50u
#define SQ_QUEST          0xe0u
#define SQ_SLOT_COND      0x1514u
#define SQ_SLOT_PARAM     0x151cu
#define EVENT_TABLE       0x17a06fcu
#define EVENT_COUNT       0x6bu
#define SEL_LIST          0x24u       // sQuestSelector: rQuestData *[LIST_MAX], +0x28 their number
#define SEL_COUNT         0x28u
#define LIST_MAX          0x360u
#define G_GAMECONTROL     0x1a8ca48u  // sGameControl *: +0x4c area type
#define G_SELECTOR        0x1a8ae38u  // sQuestSelector *
#define GC_AREA_TYPE      0x4cu
#define UI_STATE          0x3cu       // uUIQuestCounter: 1 rank menu, 2 star menu, 5 quest list
#define UI_RANK_MENU      1
#define UI_STAR_MENU      2
#define AREA_HUB          0
#define AREA_VILLAGE      1           // (any village: they share the Village quest categories)
#define AREA_PUB          7

static bool g_village;  // the counter shows Village quests
static int g_trace;

static bool hub_area(uint8_t a) { return a == AREA_HUB || a == AREA_PUB; }

// Keep hooks active while a Village list is still visible, even if the setting is changed live.
static bool village_active(void) { return g_village || g_config.village_in_hub; }

static uint32_t area_addr(void) {
    uint32_t gc = LD32(G_GAMECONTROL);
    return gc ? gc + GC_AREA_TYPE : 0;
}

// Runs the original with the area type reading Village, in Village mode while the area is the Hub or the Pub.
static void as_village(Cpu *c, uint32_t fn) {
    uint32_t a = area_addr();
    uint8_t was = a ? LD8(a) : 0xff;
    bool flip = g_village && hub_area(was);
    if (flip) ST8(a, AREA_VILLAGE);
    fnhook_call_original(c, fn);
    if (flip) ST8(a, was);
}

// Calls a guest function from inside a hook (the hooked call's registers are kept).
static uint32_t call4(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    guest_call(c, fn);
    uint32_t r = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return r;
}
static uint32_t call1(Cpu *c, uint32_t fn, uint32_t a0) { return call4(c, fn, a0, 0, 0, 0); }

// Village quests (and village training / Prowler ones) this save hasn't unlocked. A village's counter lists all
// Village quests of its star ranges and only hides the locked ones in its menus (FN_QUEST_UNLOCKED); joining a posted
// quest from the Quest Board asks the list alone. A village is never online, so the game has no check for joining a
// locked Village quest - in the Hub and Pub they are kept out of the list (and out of the on-demand load below), and
// the board refuses them as it refuses a quest one doesn't meet the requirements for.
static bool locked_village_quest(Cpu *c, uint32_t q) {
    uint32_t group = q / 10000 % 100;
    if (q > 999999 || (group != 0 && group != 3 && group != 10)) return false;
    return !(call4(c, FN_QUEST_UNLOCKED, q, 0xff, 0, 0) & 0xff);
}

static void quest_filter(Cpu *c) {
    uint32_t q = c->r[1], type = c->r[2];
    if (!village_active()) { fnhook_call_original(c, FN_QUEST_FILTER); return; }
    if (g_village && hub_area((uint8_t)type)) c->r[2] = AREA_VILLAGE;
    fnhook_call_original(c, FN_QUEST_FILTER);
    if ((c->r[0] & 1) && hub_area((uint8_t)type) && locked_village_quest(c, q)) c->r[0] = 0;
    if (g_trace) {
        static uint8_t seen[8][10][2];
        uint32_t ok = c->r[0] & 1, group = q / 10000 % 10;
        if (type < 8 && !seen[type][group][ok]) {
            seen[type][group][ok] = 1;
            LOG("[vqhub] filter: counter type %u%s, quest %07u (group %u): %s\n", type,
                g_village && hub_area((uint8_t)type) ? " as a village" : "", q, group, ok ? "listed" : "no");
        }
    }
}

// Category construction walks every quest number, not only quests that can appear in this save. Do not let those
// lookups trigger the on-demand resource loader below; only an actual quest-board lookup may extend the list.
static int g_in_categories;
static uint32_t g_skipped;
static void category_build(Cpu *c) {
    if (!g_in_categories) g_skipped = 0;
    g_in_categories++;
    as_village(c, FN_CATEGORY_BUILD);
    if (!--g_in_categories && g_trace && g_skipped)
        LOG("[vqhub] categories built: %u missing quest lookup(s) ignored\n", g_skipped);
}
static void category_fill(Cpu *c) { as_village(c, FN_CATEGORY_FILL); }
static void category_get(Cpu *c) { as_village(c, FN_CATEGORY_GET); }
static void ui_rows(Cpu *c) { as_village(c, FN_UI_ROWS); }

// The counter UI sees a village only while it lays out and shows the rank and star menus (states 0-2). In the quest
// list and while accepting (state 5) it stays the Hub's / Pub's, which posts the quest to the hub like any other.
static void as_village_menu(Cpu *c, uint32_t fn) {
    if (LD8(c->r[0] + UI_STATE) <= UI_STAR_MENU) as_village(c, fn);
    else fnhook_call_original(c, fn);
}
static void ui_draw(Cpu *c) { as_village_menu(c, FN_UI_DRAW); }

// A posted quest may belong to the other counter list. Add it only when its own list would include it for this
// save; otherwise repeated board lookups could append unrelated quests and fill the selector's 864-entry capacity.
static uint32_t g_path;  // (guest memory for the resource path)

// Chinese Village quest descriptions are stored in the Village quest archive rather than loose files.
// Hold it while a Hub/Pub counter displays Village quests; release it as soon as the hunter leaves.
static uint32_t g_vq_arc;
static bool g_reloading, g_list_stale, g_list_pending;
static void village_text(Cpu *c, bool want) {
    uint32_t gc = LD32(G_GAMECONTROL), mgr = LD32(G_RESOURCES);
    uint8_t lang = gc ? LD8(gc + GC_LANGUAGE) : 0;
    want = want && (lang == LANG_CHT || lang == LANG_CHS);
    if (want && !g_vq_arc && mgr) {
        uint64_t t0 = plat_now_ns();
        snprintf((char *)G2H(g_path), 64, "loc\\arc\\quest\\vq");
        g_vq_arc = call4(c, LD32(LD32(mgr) + 0x30), mgr, DTI_ARCHIVE, g_path, 2);
        while (g_vq_arc && !(LD32(g_vq_arc + RES_FLAGS) & 1) && plat_now_ns() - t0 < 5000000000ull)
            plat_sleep_until_ns(plat_now_ns() + 1000000);
        diag_log_detail("[vqhub] Village quest text bundle: %s (%.0f ms)\n",
            !g_vq_arc ? "not found" : LD32(g_vq_arc + RES_FLAGS) & 1 ? "loaded" : "still loading",
            (plat_now_ns() - t0) / 1e6);
    } else if (!want && g_vq_arc) {
        call1(c, FN_RES_RELEASE, g_vq_arc);
        g_vq_arc = 0;
    }
}
static void list_load(Cpu *c) {
    uint32_t a = area_addr();
    bool village = g_village && a && hub_area(LD8(a));
    village_text(c, village);
    if (!g_reloading) g_list_stale = village;
    fnhook_call_original(c, FN_LIST_LOAD);
}
void villagehub_tick(Cpu *c) {
    uint32_t a = area_addr();
    if (g_vq_arc && (!a || !hub_area(LD8(a)))) {
        village_text(c, false);
        diag_log_detail("[vqhub] Village quest text bundle released after leaving the Hub / Pub\n");
    }
}
// A Hub-posted Village quest has three extra Maps in the supply box for all hunters; delivery slots aren't displaced.
static void supply_deliver(Cpu *c) {
    uint32_t box = c->r[0];
    fnhook_call_original(c, FN_SUPPLY_DELIVER);
    uint32_t qd = box ? LD32(box + BOX_QUEST) : 0, q = qd ? LD32(qd + 8) : 0;
    if (!box || !village_active() || !hpscale_village_from_hub(q)) return;
    uint32_t added = 0;
    for (uint32_t i = BOX_COUNT; i-- > 0 && added < HUB_MAPS;) {
        uint32_t slot = box + BOX_SLOTS + 4 * i, in = box + BOX_IN + 4 * (i / 32);
        if (LD16(slot)) continue;
        ST16(slot, ITEM_MAP);
        ST16(slot + 2, 1);
        ST32(in, LD32(in) | (1u << (i % 32)));
        added++;
    }
    if (added) diag_log_detail("[vqhub] Village quest %07u: %u Map(s) added to the Hub supply box\n", q, added);
}
// Release monsters held for the intro demo once a hunter reaches the demo's event area in a Hub Village quest.
static bool g_demo_released;
static bool slots_wait_for_demo(uint32_t sq) {
    for (uint32_t i = 0; i < 5; i++) {
        uint32_t slot = sq + SQ_SLOT_COND + 12 * i;
        if (LD8(slot) == 4 && LD8(slot + 1) == 0 && LD32(sq + SQ_SLOT_PARAM + 12 * i) == 0) return true;
    }
    return false;
}
static void spawn_update(Cpu *c) {
    uint32_t sq = c->r[0], net = LD32(G_SNETWORK);
    if (sq && LD8(sq + SQ_STATE) != 2) g_demo_released = false;
    else if (sq && !g_demo_released && net && LD8(net + NET_IN_SESSION) &&
             hpscale_village_from_hub(LD32(sq + SQ_QUEST)) && slots_wait_for_demo(sq)) {
        uint32_t q = LD32(sq + SQ_QUEST), players = LD32(G_SPLAYER);
        for (uint32_t e = EVENT_TABLE; e < EVENT_TABLE + 12 * EVENT_COUNT && !g_demo_released; e += 12) {
            if (LD8(e) != 1 || LD32(e + 8) != q) continue;
            for (uint32_t k = 0; k < 4 && players; k++) {
                uint32_t p = LD32(players + 0x1c + 4 * k);
                if (!p || LD8(p + PL_ZONE) != LD8(e + 3)) continue;
                call4(c, FN_SPAWN_RELEASE, sq, 1, 0, 0);
                g_demo_released = true;
                diag_log_detail("[vqhub] Village quest %07u: demo-suppressed monsters released online (event %u, area %u)\n",
                    q, LD8(e + 1), LD8(e + 3));
                break;
            }
        }
    }
    fnhook_call_original(c, FN_SPAWN_UPDATE);
}



static bool village_group(uint32_t q) {
    uint32_t group = q / 10000 % 100;
    return group == 0 || group == 3 || group == 10 || group == 13;
}

// Check the original filter without our Hub->Village display substitution. Its save/rank test does not inspect the
// list pointer, so it can determine whether this quest belongs in the source list for the current save.
static bool listed_for_save(Cpu *c, uint32_t sel, uint32_t q, uint8_t area) {
    bool village = village_group(q);
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = sel;
    c->r[1] = q;
    c->r[2] = village ? AREA_VILLAGE : area;
    fnhook_call_original(c, FN_QUEST_FILTER);
    bool listed = (c->r[0] & 1) != 0;
    memcpy(c->r, saved, sizeof saved);
    return listed && !(village && locked_village_quest(c, q));
}

static void quest_lookup(Cpu *c) {
    uint32_t sel = c->r[0], q = c->r[1], args[2] = {c->r[0], c->r[1]};
    fnhook_call_original(c, FN_QUEST_LOOKUP);
    uint32_t a = area_addr();
    if (!c->r[0] && g_in_categories) g_skipped++;
    if (c->r[0] || g_in_categories || !village_active() || !sel || !q || q > 9999999 ||
        !a || !hub_area(LD8(a))) return;

    static uint32_t failed[16];  // a missing resource is requested every frame while the board is open
    for (int i = 0; i < 16; i++) if (failed[i] == q) return;

    if (!listed_for_save(c, sel, q, LD8(a))) {
        static uint32_t said[16];
        static int next_said;
        for (int i = 0; i < 16; i++) if (said[i] == q) return;
        said[next_said++ % 16] = q;
        LOG("[vqhub] quest %07u asked for but not loaded: %s\n", q,
            village_group(q) ? "Village quest not unlocked in this save" : "quest not in this save's Hub/Pub list");
        return;
    }

    // A list job may still be writing its entries. Let it finish before appending, or the same quest can be inserted
    // many times while the board asks for it on successive frames.
    if (!call1(c, FN_LIST_DONE, sel)) return;
    if (village_group(q)) village_text(c, true);
    uint32_t list = LD32(sel + SEL_LIST), n = LD32(sel + SEL_COUNT), mgr = LD32(G_RESOURCES);
    if (!list || n >= LIST_MAX || !mgr) return;

    snprintf((char *)G2H(g_path), 64, "loc\\quest\\questData\\questData_%07u", q);
    uint32_t res = call4(c, LD32(LD32(mgr) + 0x30), mgr, DTI_QUESTDATA, g_path, 2);
    if (!res) {
        static int next;
        failed[next++ % 16] = q;
        return;
    }

    // getResource can return the same resource before its first lookup is visible in the list. Drop the extra
    // reference instead of storing a duplicate pointer and leaking a resource reference.
    for (uint32_t i = 0; i < n; i++) {
        if (LD32(list + 4 * i) == res) {
            call1(c, FN_RES_RELEASE, res);
            return;
        }
    }

    ST32(list + 4 * n, res);
    ST32(sel + SEL_COUNT, n + 1);
    LOG("[vqhub] quest %07u added to the counter's list (posted in the hub)\n", q);
    c->r[0] = args[0], c->r[1] = args[1];
    fnhook_call_original(c, FN_QUEST_LOOKUP);
}

static void reload_list(Cpu *c) {
    uint32_t sel = LD32(G_SELECTOR);
    if (!sel) return;
    uint64_t t0 = plat_now_ns();
    g_reloading = true;
    g_list_stale = false;
    call1(c, FN_LIST_LOAD, sel);
    g_reloading = false;
    while (!call1(c, FN_LIST_DONE, sel) && plat_now_ns() - t0 < 5000000000ull)
        plat_sleep_until_ns(plat_now_ns() + 1000000);
    call1(c, FN_CATEGORIES, sel);
    g_list_pending = !call1(c, FN_LIST_DONE, sel);
    LOG("[vqhub] quest counter: %s quests, %u listed (loaded in %.0f ms)%s\n",
        g_village ? "Village" : "Hub", LD32(sel + SEL_COUNT), (plat_now_ns() - t0) / 1e6,
        g_list_pending ? ", still loading" : "");
}

static void ui_update(Cpu *c) {
    static uint64_t held;
    uint64_t b;
    int32_t sticks[4];
    input_get(&b, sticks);
    uint64_t pressed = b & ~held;
    held = b;
    uint32_t ui = c->r[0], a = area_addr();
    uint8_t st = LD8(ui + UI_STATE);
    // (crossplay: the emulators' games have no Village quests in the Hub, net.h; a list shown is put back to the Hub's)
    bool crossplay = ldn_crossplay_vanilla();
    uint32_t sel = LD32(G_SELECTOR);
    bool swap = a && hub_area(LD8(a)) && (st == UI_RANK_MENU || st == UI_STAR_MENU) &&
                ((!crossplay && (pressed & ((1ull << BTN_L) | (1ull << BTN_R)))) || (crossplay && g_village));
    if (swap) g_village = !g_village;
    if (a && hub_area(LD8(a)) && (st == UI_RANK_MENU || st == UI_STAR_MENU) && (swap || g_list_stale)) {
        reload_list(c);
        ST8(ui + UI_STATE, 0);
    } else if (g_list_pending && sel && call1(c, FN_LIST_DONE, sel)) {
        g_list_pending = false;
        call1(c, FN_CATEGORIES, sel);
        ST8(ui + UI_STATE, 0);
        diag_log_detail("[vqhub] quest counter: list finished loading, %u quests listed\n", LD32(sel + SEL_COUNT));
    }
    as_village_menu(c, FN_UI_UPDATE);
}

void villagehub_init(void) {
    g_trace = getenv("MHGU_VQ_TRACE") != NULL;
    if (!g_config.village_in_hub) return;
    g_path = hle_alloc(64);
    fnhook_set(FN_LIST_LOAD, hle_register("villagehub:list_load", list_load));
    fnhook_set(FN_SUPPLY_DELIVER, hle_register("villagehub:supply_deliver", supply_deliver));
    fnhook_set(FN_SPAWN_UPDATE, hle_register("villagehub:spawn_update", spawn_update));
    fnhook_set(FN_QUEST_FILTER, hle_register("villagehub:quest_filter", quest_filter));
    fnhook_set(FN_QUEST_LOOKUP, hle_register("villagehub:quest_lookup", quest_lookup));
    fnhook_set(FN_CATEGORY_BUILD, hle_register("villagehub:category_build", category_build));
    fnhook_set(FN_CATEGORY_FILL, hle_register("villagehub:category_fill", category_fill));
    fnhook_set(FN_CATEGORY_GET, hle_register("villagehub:category_get", category_get));
    fnhook_set(FN_UI_ROWS, hle_register("villagehub:ui_rows", ui_rows));
    fnhook_set(FN_UI_UPDATE, hle_register("villagehub:ui_update", ui_update));
    fnhook_set(FN_UI_DRAW, hle_register("villagehub:ui_draw", ui_draw));
}
