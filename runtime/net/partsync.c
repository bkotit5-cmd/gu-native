// Multiplayer: a large monster's part breaks reach the other games when they happen.
// Native Local Play only; crossplay deliberately keeps the original game's behavior.
// Set MHGU_NO_PARTSYNC=1 to disable this feature, or MHGU_LOG_PARTSYNC=1 for event logs.
//
// The original game sends part-break state with netEmAction when a monster starts a new action.
// A break during a long knockdown / trap / stagger can therefore appear on other games late.
// Here the monster owner sends the same packed part state as soon as a break count increases.
// Other games apply it through the monster's own vtable slot 0x428, from the collision update.
// This does not resend netEmAction or restart the monster's current action.
//
// HitSync also hooks FN_EN_APPLY. PartSync wraps that hook with fnhook_set_outer(), then
// calls fnhook_call_next(): HitSync still applies the per-hit report before the game's native
// monster update, and PartSync observes the final part counters after that update.

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../config.h"
#include "../diag.h"
#include "net.h"

// Game data (main, v1.4.0; runtime addresses)
#define FN_EN_APPLY   0x297ddcu   // (monster): this update's hits into its HP, parts, KO, on the owner
#define FN_COLLISION  0x36b15cu   // collision manager update: every game, every update
#define G_SENEMY      0x1a51fe0u  // sEnemy *: +0x1c: the 10 live enemies of the loaded zone
#define G_MEMBER      0x1a8ca48u  // +0x30: the local player's slot
#define EN_INFO       0x1428u     // monster: status block pointer
#define EN_RUNS       0x7420u     // monster: u8, this game runs it
#define EN_OWNER      0x7424u     // monster: u8, the slot of the game that runs it
#define EN_DTBASE     0x75ecu     // monster: dtbase; +0x68: 10-byte part entries, s16 sever HP at +6
#define INFO_ID       0x1b6u      // u16 network id: large monsters below 10000
#define INFO_PARTS    0x3bcu      // 12-byte part records: breaks, severs, flinch HP, sever HP
#define VT_PARTS      0x428u      // monster vtable: (monster, const u16 pack[10])
#define ZAKO_FIRST    10000u
#define N_PARTS       8
#define N_SEVER       2

#define MAGIC         0xE8u       // F_AUX: PartSync (HitSync is 0xE7)
enum { M_PARTS };
#define PENDING       8
#define STALE_NS      5000000000ull

typedef struct {
    uint8_t magic, kind, slot, pad;
    uint16_t id, seq;
    uint16_t pack[N_PARTS + N_SEVER];  // as netEmAction: dmPack[8] and spPack[2]
} Msg;

static bool g_off, g_log_override;
static bool g_was_active;
static uint32_t g_buf;            // guest copy of a pack for VT_PARTS
static uint16_t g_seq;

// Break counts last seen on the game's thread, keyed by the live enemy object.
static struct { uint32_t en; uint16_t id; uint8_t n[N_PARTS]; } g_seen[PENDING];

// Network packs waiting for the matching monster's next collision update.
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { Msg m; uint64_t at; bool used; } g_in[PENDING];
static volatile int g_nin;
static uint64_t pm_sent, pm_received, pm_applied, pm_dropped, pm_ignored, pm_replaced, pm_queue_full;
static uint64_t pm_queue_wait_count, pm_queue_wait_ns, pm_queue_wait_max;
static int pm_queue_peak;

static void partsync_pm_count(uint64_t *counter, uint64_t value) {
    if (diag_monitoring_enabled()) __atomic_fetch_add(counter, value, __ATOMIC_RELAXED);
}
static void partsync_pm_max(uint64_t *counter, uint64_t value) {
    if (!diag_monitoring_enabled()) return;
    uint64_t old = __atomic_load_n(counter, __ATOMIC_RELAXED);
    while (value > old && !__atomic_compare_exchange_n(counter, &old, value, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}
static void partsync_pm_peak(int value) {
    if (!diag_monitoring_enabled()) return;
    int old = __atomic_load_n(&pm_queue_peak, __ATOMIC_RELAXED);
    while (value > old && !__atomic_compare_exchange_n(&pm_queue_peak, &old, value, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}
static void partsync_monitor_tick(bool on) {
    if (!diag_monitoring_enabled()) return;
    static uint64_t next;
    uint64_t now = plat_now_ns();
    uint64_t window_ns = (diag_detailed_log_enabled() ? 10ull : 30ull) * 1000000000ull;
    if (now < next) return;
    next = now + window_ns;
    uint64_t sent = __atomic_exchange_n(&pm_sent, 0, __ATOMIC_RELAXED);
    uint64_t received = __atomic_exchange_n(&pm_received, 0, __ATOMIC_RELAXED);
    uint64_t applied = __atomic_exchange_n(&pm_applied, 0, __ATOMIC_RELAXED);
    uint64_t dropped = __atomic_exchange_n(&pm_dropped, 0, __ATOMIC_RELAXED);
    uint64_t ignored = __atomic_exchange_n(&pm_ignored, 0, __ATOMIC_RELAXED);
    uint64_t replaced = __atomic_exchange_n(&pm_replaced, 0, __ATOMIC_RELAXED);
    uint64_t full = __atomic_exchange_n(&pm_queue_full, 0, __ATOMIC_RELAXED);
    uint64_t waits = __atomic_exchange_n(&pm_queue_wait_count, 0, __ATOMIC_RELAXED);
    uint64_t wait_ns = __atomic_exchange_n(&pm_queue_wait_ns, 0, __ATOMIC_RELAXED);
    uint64_t wait_max = __atomic_exchange_n(&pm_queue_wait_max, 0, __ATOMIC_RELAXED);
    int peak = __atomic_exchange_n(&pm_queue_peak, 0, __ATOMIC_RELAXED);
    int queued = __atomic_load_n(&g_nin, __ATOMIC_ACQUIRE);
    if (!on && !sent && !received && !applied && !dropped && !ignored && !replaced && !full && !waits && !queued) return;
    diag_log_monitor_or_detail("[partsync] %u s: active=%s queue=%d (peak %d), sent/received/applied=%llu/%llu/%llu, "
                               "dropped/ignored=%llu/%llu, replaced/full=%llu/%llu, apply queue delay avg/max=%.2f/%.2f ms\n",
                               (unsigned)(window_ns / 1000000000ull), on ? "yes" : "no", queued, peak,
                               (unsigned long long)sent, (unsigned long long)received, (unsigned long long)applied,
                               (unsigned long long)dropped, (unsigned long long)ignored,
                               (unsigned long long)replaced, (unsigned long long)full,
                               waits ? wait_ns / 1e6 / waits : 0.0, wait_max / 1e6);
}

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

#define PARTSYNC_LOG(...) do { \
    if (diag_detailed_log_enabled()) diag_log_detail(__VA_ARGS__); \
    else if (g_log_override) LOG(__VA_ARGS__); \
} while (0)

// Like HitSync, PartSync is intentionally limited to the port's native Local Play transport.
static bool active(void) { return !g_off && config_live_part_sync() && ldn_net_up() && !ldn_crossplay(); }

static int local_slot(void) {
    uint32_t mem = LD32(G_MEMBER);
    int s = sane(mem) ? (int)LD32(mem + 0x30) : -1;
    return s >= 0 && s < 4 ? s : -1;
}

static uint32_t rec(uint32_t info, int i) { return info + INFO_PARTS + 12u * (uint32_t)i; }

// The packed parts as netEmAction sends them: every part's break count and flinch HP,
// then sever count / HP for the first two parts whose data says they can be severed.
static void pack_parts(uint32_t en, uint32_t info, uint16_t *pack) {
    memset(pack, 0, (N_PARTS + N_SEVER) * sizeof *pack);
    uint32_t dt = LD32(en + EN_DTBASE), tab = sane(dt) ? LD32(dt + 0x68) : 0;
    int k = 0;
    for (int i = 0; i < N_PARTS; i++) {
        uint32_t r = rec(info, i);
        pack[i] = (uint16_t)(LD8(r) << 12 | (LD16(r + 2) & 0xfffu));
        if (k < N_SEVER && sane(tab & ~3u) && (int16_t)LD16(tab + 10u * (uint32_t)i + 6u) >= 1)
            pack[N_PARTS + k++] = (uint16_t)(LD8(r + 1) << 12 | (LD16(r + 4) & 0xfffu));
    }
}

// The game running the monster: broadcast a complete state when any break counter increases.
static void check_breaks(uint32_t en, uint32_t info, uint16_t id) {
    int free_at = -1, i = 0;
    for (; i < PENDING; i++) {
        if (g_seen[i].en == en) break;
        if (!g_seen[i].en && free_at < 0) free_at = i;
    }

    uint8_t n[N_PARTS];
    for (int p = 0; p < N_PARTS; p++) n[p] = LD8(rec(info, p));

    if (i == PENDING || g_seen[i].id != id) {
        if (i == PENDING) i = free_at >= 0 ? free_at : (int)(id % PENDING);
        g_seen[i].en = en;
        g_seen[i].id = id;
        memcpy(g_seen[i].n, n, sizeof n);
        return;
    }

    bool more = false;
    for (int p = 0; p < N_PARTS; p++) more |= n[p] > g_seen[i].n[p];
    memcpy(g_seen[i].n, n, sizeof n);
    if (!more || !LD8(en + EN_RUNS)) return;

    int me = local_slot();
    if (me < 0) return;

    Msg m = {MAGIC, M_PARTS, (uint8_t)me, 0, id, ++g_seq, {0}};
    pack_parts(en, info, m.pack);
    ldn_send_aux(&m, sizeof m);
    partsync_pm_count(&pm_sent, 1);

    PARTSYNC_LOG("[partsync] %u sent: monster %u, breaks %u %u %u %u %u %u %u %u\n",
                 m.seq, id, n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7]);
}

// A game that does not own the monster: apply a waiting pack through the monster's own break function.
static void take_pack(Cpu *c, uint32_t en, uint32_t info, uint16_t id) {
    Msg m;
    bool got = false;
    uint64_t queued_at = 0;
    uint64_t now = plat_now_ns();

    pthread_mutex_lock(&g_lock);
    int left = 0;
    for (int i = 0; i < PENDING; i++) {
        if (!g_in[i].used) continue;
        if (now - g_in[i].at > STALE_NS) {
            g_in[i].used = false;
            partsync_pm_count(&pm_dropped, 1);
            PARTSYNC_LOG("[partsync] %u from slot %u dropped: monster %u not in this zone\n",
                         g_in[i].m.seq, g_in[i].m.slot, g_in[i].m.id);
            continue;
        }
        if (g_in[i].m.id == id) {
            m = g_in[i].m;
            got = true;
            queued_at = g_in[i].at;
            g_in[i].used = false;
            continue;
        }
        left++;
    }
    __atomic_store_n(&g_nin, left, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    if (!got) return;
    if (queued_at && now >= queued_at) {
        uint64_t waited = now - queued_at;
        partsync_pm_count(&pm_queue_wait_count, 1);
        partsync_pm_count(&pm_queue_wait_ns, waited);
        partsync_pm_max(&pm_queue_wait_max, waited);
    }

    uint8_t owner = LD8(en + EN_OWNER);
    if (owner < 4 && owner != m.slot) {
        partsync_pm_count(&pm_dropped, 1);
        PARTSYNC_LOG("[partsync] %u from slot %u dropped: monster %u is run by slot %u\n",
                     m.seq, m.slot, id, owner);
        return;
    }

    bool more = false;
    for (int p = 0; p < N_PARTS; p++)
        more |= (m.pack[p] >> 12) > LD8(rec(info, p));
    if (!more) {
        partsync_pm_count(&pm_ignored, 1);
        PARTSYNC_LOG("[partsync] %u from slot %u: monster %u already has these breaks\n", m.seq, m.slot, id);
        return;
    }

    uint32_t vt = LD32(en);
    uint32_t fn = vt >= 0x200000u && !(vt & 3u) ? LD32(vt + VT_PARTS) : 0;
    if (!fn) {
        partsync_pm_count(&pm_dropped, 1);
        PARTSYNC_LOG("[partsync] %u from slot %u dropped: monster %u has no part vtable (%08x)\n",
                     m.seq, m.slot, id, vt);
        return;
    }

    memcpy(G2H(g_buf), m.pack, sizeof m.pack);
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    __typeof__(c->v) v = c->v;
    c->r[0] = en;
    c->r[1] = g_buf;
    guest_call(c, fn);
    memcpy(c->r, saved, sizeof saved);
    c->v = v;

    uint8_t n[N_PARTS];
    for (int p = 0; p < N_PARTS; p++) n[p] = LD8(rec(info, p));
    partsync_pm_count(&pm_applied, 1);
    PARTSYNC_LOG("[partsync] %u from slot %u applied: monster %u, breaks now %u %u %u %u %u %u %u %u\n",
                 m.seq, m.slot, id, n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7]);
}

// The owner checks after HitSync and the native game have consumed the current update's hit fields.
static void en_apply(Cpu *c) {
    uint32_t en = c->r[0];
    uint32_t info = sane(en) ? LD32(en + EN_INFO) : 0;
    uint16_t id = sane(info) ? LD16(info + INFO_ID) : 0xffffu;
    bool on = id < ZAKO_FIRST && active();

    fnhook_call_next(c, FN_EN_APPLY);
    if (on) check_breaks(en, info, id);
}

// Other games apply waiting packs from the collision update: FN_EN_APPLY is only reached for monsters this game owns.
static void collision(Cpu *c) {
    bool on = active();
    if (!on && g_was_active) {
        int cleared = __atomic_load_n(&g_nin, __ATOMIC_ACQUIRE);
        partsync_pm_count(&pm_dropped, (uint64_t)(cleared > 0 ? cleared : 0));
        pthread_mutex_lock(&g_lock);
        memset(g_in, 0, sizeof g_in);
        __atomic_store_n(&g_nin, 0, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g_lock);
    }
    g_was_active = on;
    if (__atomic_load_n(&g_nin, __ATOMIC_ACQUIRE) && on) {
        uint32_t sen = LD32(G_SENEMY);
        for (int k = 0; sane(sen) && k < 10 && __atomic_load_n(&g_nin, __ATOMIC_ACQUIRE); k++) {
            uint32_t en = LD32(sen + 0x1c + 4u * (uint32_t)k);
            uint32_t info = sane(en) ? LD32(en + EN_INFO) : 0;
            if (!sane(info) || LD8(en + EN_RUNS)) continue;
            uint16_t id = LD16(info + INFO_ID);
            if (id < ZAKO_FIRST) take_pack(c, en, info, id);
        }
        if (__atomic_load_n(&g_nin, __ATOMIC_ACQUIRE))
            take_pack(c, 0, 0, 0xffffu);  // clear only packs that have gone stale
    }
    fnhook_call_next(c, FN_COLLISION);
    partsync_monitor_tick(on);
}

// Return true only for a valid PartSync message, so the host relays only validated 0xE8 packets.
bool partsync_aux_received(const void *data, uint32_t len) {
    const uint8_t *b = data;
    if (!b || len < sizeof(Msg) || !active() || b[0] != MAGIC || b[1] != M_PARTS) return false;

    Msg m;
    memcpy(&m, data, sizeof m);
    if (m.magic != MAGIC || m.kind != M_PARTS || m.pad != 0 ||
        m.slot > 3 || m.id >= ZAKO_FIRST || (int)m.slot == local_slot())
        return false;

    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_lock);
    int at = -1, oldest = 0;
    bool replace_same = false, queue_overflow = false;
    for (int i = 0; i < PENDING; i++) {
        if (g_in[i].used && g_in[i].m.id == m.id) {
            at = i;  // a newer full-state pack replaces the pending pack for this monster
            replace_same = true;
            break;
        }
        if (!g_in[i].used && at < 0) at = i;
        if (g_in[i].at < g_in[oldest].at) oldest = i;
    }
    if (at < 0) { at = oldest; queue_overflow = true; }
    if (replace_same || queue_overflow) partsync_pm_count(&pm_replaced, 1);
    if (queue_overflow) {
        partsync_pm_count(&pm_queue_full, 1);
        partsync_pm_count(&pm_dropped, 1);
    }

    g_in[at].m = m;
    g_in[at].at = now;
    g_in[at].used = true;

    int n = 0;
    for (int i = 0; i < PENDING; i++) n += g_in[i].used;
    __atomic_store_n(&g_nin, n, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_lock);
    partsync_pm_count(&pm_received, 1);
    partsync_pm_peak(n);
    PARTSYNC_LOG("[partsync] %u from slot %u received: monster %u\n", m.seq, m.slot, m.id);
    return true;
}

void partsync_init(void) {
    const char *e = getenv("MHGU_NO_PARTSYNC");
    g_off = e && *e && atoi(e);
    e = getenv("MHGU_LOG_PARTSYNC");
    g_log_override = e && *e && atoi(e);

    if (g_off) {
        LOG("[partsync] off (MHGU_NO_PARTSYNC)\n");
        return;
    }

    g_buf = hle_alloc(32);
    if (!g_buf) {
        g_off = true;
        LOG("[partsync] off: could not allocate the guest pack buffer\n");
        return;
    }

    bool apply_hook = fnhook_set_outer(FN_EN_APPLY, hle_register("partsync:apply", en_apply));
    bool collision_hook = fnhook_set_outer(FN_COLLISION, hle_register("partsync:collision", collision));
    if (!apply_hook || !collision_hook) {
        // Both hooks are required. Fail closed rather than sending packs that peers cannot apply.
        g_off = true;
        LOG("[partsync] off: hook installation failed (apply=%d collision=%d)\n", apply_hook, collision_hook);
        return;
    }

    PARTSYNC_LOG("[partsync] ready (native Local Play only); Part Sync setting is %s\n",
                 config_live_part_sync() ? "on" : "off");
}
