// Multiplayer visual moveset synchronization.
// The game's normal network packets already carry hunter action IDs and transforms. This channel carries only
// motion-play state for peers whose move-affecting mod content matches exactly; it never changes hit or damage data.
#include <pthread.h>
#include <string.h>

#include "../hle.h"
#include "../mods.h"
#include "../config.h"
#include "../diag.h"
#include "net.h"

#define FN_MOTION 0x0073a1dcu
#define FN_MOTION_WORD 0xe92d4bf0u
#define FN_HOOK_WORD 0xe51ff004u
#define G_MEMBER 0x1a8ca48u
#define G_SPLAYER 0x1a85b58u
#define PL_ACT_ST 0x2506u
#define PL_ACT_NO 0x250au
#define MOTION_MAGIC "MHMS"
#define MOTION_VERSION 5u
#define HELLO_NS 1000000000ull
#define PEER_TIMEOUT_NS 4000000000ull
#define MOTION_SEND_NS 50000000ull
#define MOTION_RETRY_NS 500000000ull
#define MOTION_PENDING_NS 750000000ull
#define MOTION_PORT MOVESYNC_PORT

enum { M_HELLO = 1, M_MOTION = 2 };
enum { HELLO_SIZE = 76, MOTION_HEADER_SIZE = 16, MOTION_EVENT_SIZE = 20, MOTION_QUEUE_CAP = 8 };

typedef struct {
    bool valid;
    uint32_t seq;
    uint16_t act_st, act_no;
    uint32_t motion;
    float frame, rate;
    uint64_t received_at;
} MotionState;

typedef struct {
    bool valid;
    uint32_t motion;
    float frame, rate;
    uint64_t at;
} LastPlay;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_initialized, g_has_mods, g_log_override_set, g_log_override;
static bool g_enabled_active;  // game-thread owned; the hook remains installed while the feature is toggled
static bool g_log_was_enabled; // game-thread owned; detects MoveSync Log being enabled after startup
static char g_fingerprint[65];
static uint8_t g_rejected_protocol[4];
static uint32_t g_rejected_protocol_nonce[4];
static bool g_peer_compatible[4];
static bool g_peer_status_logged[4];
static uint64_t g_peer_seen[4];
static uint32_t g_last_applied[4], g_last_received[4];
static MotionState g_pending[4][MOTION_QUEUE_CAP];
static uint8_t g_pending_count[4];
static MotionState g_local_queue[MOTION_QUEUE_CAP];
static uint8_t g_local_count;
static int g_local_slot = -1;  // cached on the game thread; the network thread never reads game memory
static uint32_t g_local_seq, g_last_sent_seq, g_session_nonce;
static uint32_t g_peer_nonce[4];
static uint64_t g_last_hello, g_last_motion_send;
static LastPlay g_last_play[4];
static uint32_t g_wait_logged_seq[4];
static uint8_t g_wait_logged_reason[4];
static uint32_t g_last_rejected_seq[4];
static uint64_t g_last_rejected_log_at[4];
static uint8_t g_last_rejected_reason[4];
enum { WAIT_NONE, WAIT_REMOTE_PLAYER, WAIT_REMOTE_ACTION };
enum { REJECT_NONE, REJECT_STALE_APPLIED, REJECT_DUPLICATE_PENDING, REJECT_OLDER_THAN_PENDING };

static bool movesync_log_enabled(void) {
    return g_log_override_set ? g_log_override : config_live_movesync_log() != 0;
}

#define MOVESYNC_STATUS_LOG(...) do { \
    if (diag_detailed_log_enabled()) diag_log_detail(__VA_ARGS__); \
    else if (movesync_log_enabled()) LOG(__VA_ARGS__); \
} while (0)

static uint32_t new_session_nonce(void) {
    uint64_t seed = plat_now_ns();
    uint32_t nonce = (uint32_t)seed ^ (uint32_t)(seed >> 32) ^ (uint32_t)(uintptr_t)&g_session_nonce;
    return nonce ? nonce : 1;
}

static void movesync_clear_session(void) {
    pthread_mutex_lock(&g_lock);
    memset(g_peer_compatible, 0, sizeof g_peer_compatible);
    memset(g_peer_status_logged, 0, sizeof g_peer_status_logged);
    memset(g_peer_seen, 0, sizeof g_peer_seen);
    memset(g_peer_nonce, 0, sizeof g_peer_nonce);
    memset(g_pending, 0, sizeof g_pending);
    memset(g_pending_count, 0, sizeof g_pending_count);
    memset(g_last_applied, 0, sizeof g_last_applied);
    memset(g_last_received, 0, sizeof g_last_received);
    memset(g_local_queue, 0, sizeof g_local_queue);
    g_local_count = 0;
    memset(g_last_play, 0, sizeof g_last_play);
    memset(g_wait_logged_seq, 0, sizeof g_wait_logged_seq);
    memset(g_wait_logged_reason, 0, sizeof g_wait_logged_reason);
    memset(g_last_rejected_seq, 0, sizeof g_last_rejected_seq);
    memset(g_last_rejected_log_at, 0, sizeof g_last_rejected_log_at);
    memset(g_last_rejected_reason, 0, sizeof g_last_rejected_reason);
    memset(g_rejected_protocol, 0, sizeof g_rejected_protocol);
    memset(g_rejected_protocol_nonce, 0, sizeof g_rejected_protocol_nonce);
    g_local_slot = -1;
    pthread_mutex_unlock(&g_lock);
    g_last_hello = 0;
    g_last_motion_send = 0;
    g_last_sent_seq = 0;
}

static bool sane(uint32_t p) {
    return p >= 0x08000000u && p < 0xf0000000u && !(p & 3u);
}

static int local_slot(void) {
    uint32_t member = LD32(G_MEMBER);
    if (!sane(member)) return -1;
    uint32_t slot = LD32(member + 0x30);
    return slot < 4 ? (int)slot : -1;
}

static uint32_t player_for_slot(int slot) {
    if (slot < 0 || slot >= 4) return 0;
    uint32_t sp = LD32(G_SPLAYER);
    if (!sane(sp)) return 0;
    uint32_t pl = LD32(sp + 0x1c + 4u * (uint32_t)slot);
    return sane(pl) ? pl : 0;
}

static int slot_of(uint32_t pl) {
    if (!sane(pl)) return -1;
    uint32_t sp = LD32(G_SPLAYER);
    if (!sane(sp)) return -1;
    for (int i = 0; i < 4; i++)
        if (LD32(sp + 0x1c + 4u * (uint32_t)i) == pl) return i;
    return -1;
}

static bool stack_word(Cpu *c, unsigned index, uint32_t *out) {
    uint32_t sp = c->r[13];
    uint32_t at = sp + 4u * index;
    if (!sane(sp) || at < sp || !kernel_mapped(at, 4)) return false;
    *out = LD32(at);
    return true;
}

static bool finite_float(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return (bits & 0x7f800000u) != 0x7f800000u;
}

static float abs_delta(float value) { return value < 0.0f ? -value : value; }

static float from_bits(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static uint32_t to_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool seq_after(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) > 0;
}

static void packet_header(uint8_t *p, uint8_t kind, int slot) {
    memcpy(p, MOTION_MAGIC, 4);
    p[4] = MOTION_VERSION;
    p[5] = kind;
    p[6] = (uint8_t)slot;
    p[7] = 1;  // move-affecting mods are present
}

static void send_packet(const void *data, uint32_t len) {
    if (!ldn_net_up()) return;
    VPacket p = {ldn_own_ip(), ldn_broadcast_ip(), MOTION_PORT, MOTION_PORT, VPROTO_UDP, 0, 17};
    ldn_send(&p, data, len);
}

static void send_hello(int me) {
    uint8_t p[HELLO_SIZE] = {0};
    packet_header(p, M_HELLO, me);
    put32(p + 8, g_session_nonce);
    memcpy(p + 12, g_fingerprint, 64);
    send_packet(p, sizeof p);
}

static void send_motion_batch(int me, const MotionState *events, uint8_t count) {
    if (!events || !count || count > MOTION_QUEUE_CAP) return;
    uint8_t p[MOTION_HEADER_SIZE + MOTION_QUEUE_CAP * MOTION_EVENT_SIZE] = {0};
    packet_header(p, M_MOTION, me);
    put32(p + 8, g_session_nonce);
    p[12] = count;
    for (uint8_t i = 0; i < count; i++) {
        uint8_t *e = p + MOTION_HEADER_SIZE + (size_t)i * MOTION_EVENT_SIZE;
        put32(e, events[i].seq);
        put16(e + 4, events[i].act_st);
        put16(e + 6, events[i].act_no);
        put32(e + 8, events[i].motion);
        put32(e + 12, to_bits(events[i].frame));
        put32(e + 16, to_bits(events[i].rate));
    }
    send_packet(p, MOTION_HEADER_SIZE + (uint32_t)count * MOTION_EVENT_SIZE);
}

static void pending_drop_through(int slot, uint32_t seq, bool applied) {
    if (slot < 0 || slot >= 4) return;
    pthread_mutex_lock(&g_lock);
    int remove = 0;
    for (uint8_t i = 0; i < g_pending_count[slot]; i++) {
        if (g_pending[slot][i].seq == seq) {
            remove = (int)i + 1;
            break;
        }
    }
    if (remove) {
        uint8_t have = g_pending_count[slot];
        memmove(&g_pending[slot][0], &g_pending[slot][remove],
                (size_t)(have - remove) * sizeof g_pending[slot][0]);
        memset(&g_pending[slot][have - remove], 0,
               (size_t)remove * sizeof g_pending[slot][0]);
        g_pending_count[slot] = (uint8_t)(have - remove);
    }
    if (applied && seq_after(seq, g_last_applied[slot])) g_last_applied[slot] = seq;
    pthread_mutex_unlock(&g_lock);
}

static bool pending_contains(int slot, uint32_t seq) {
    if (slot < 0 || slot >= 4) return false;
    bool found = false;
    pthread_mutex_lock(&g_lock);
    for (uint8_t i = 0; i < g_pending_count[slot]; i++) {
        if (g_pending[slot][i].seq == seq) { found = true; break; }
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

// Called by vsock.c from the network-delivery thread. It only validates and queues data;
// all reads/writes to hunter objects happen later on the game's thread in movesync_tick().
void movesync_packet_received(const VPacket *packet, const void *data, uint32_t len) {
    if (!__atomic_load_n(&g_initialized, __ATOMIC_ACQUIRE) || !config_live_movesync_enabled() ||
        !packet || !data || packet->proto != VPROTO_UDP ||
        packet->dst_port != MOTION_PORT || packet->src_port != MOTION_PORT || len < 8) return;
    const uint8_t *p = data;
    if (memcmp(p, MOTION_MAGIC, 4)) return;
    uint8_t kind = p[5], slot = p[6];
    if (slot >= 4) return;
    uint64_t now = plat_now_ns();
    if (p[4] != MOTION_VERSION) {
        // Do not consume the once-per-session report while both diagnostic channels are Off.
        if (movesync_log_enabled() || diag_detailed_log_enabled()) {
            uint32_t nonce = len >= 12 ? get32(p + 8) : 0;
            bool report = false;
            pthread_mutex_lock(&g_lock);
            if (g_rejected_protocol[slot] != p[4] ||
                g_rejected_protocol_nonce[slot] != nonce) {
                g_rejected_protocol[slot] = p[4];
                g_rejected_protocol_nonce[slot] = nonce;
                report = true;
            }
            pthread_mutex_unlock(&g_lock);
            if (report)
                MOVESYNC_STATUS_LOG("[movesync] slot %u uses protocol %u; this build uses protocol %u. Update every multiplayer client to the same MHGU Recomp build; ignoring this peer\n",
                                    slot, p[4], MOTION_VERSION);
        }
        return;
    }
    pthread_mutex_lock(&g_lock);
    if ((int)slot == g_local_slot) { pthread_mutex_unlock(&g_lock); return; }
    g_rejected_protocol[slot] = 0;
    g_rejected_protocol_nonce[slot] = 0;
    if (kind == M_HELLO && len == HELLO_SIZE && (p[7] & 1)) {
        uint32_t nonce = get32(p + 8);
        if (!nonce) { pthread_mutex_unlock(&g_lock); return; }
        bool new_session = g_peer_seen[slot] == 0 || g_peer_nonce[slot] != nonce;
        bool match = g_has_mods && !memcmp(p + 12, g_fingerprint, 64);
        bool changed = new_session || g_peer_compatible[slot] != match;
        if (changed) g_peer_status_logged[slot] = false;
        if (new_session) {
            memset(g_pending[slot], 0, sizeof g_pending[slot]);
            g_pending_count[slot] = 0;
            g_last_applied[slot] = 0;
            g_last_received[slot] = 0;
            g_last_rejected_seq[slot] = 0;
            g_last_rejected_log_at[slot] = 0;
            g_last_rejected_reason[slot] = REJECT_NONE;
            memset(&g_last_play[slot], 0, sizeof g_last_play[slot]);
        }
        g_peer_nonce[slot] = nonce;
        g_peer_seen[slot] = now;
        g_peer_compatible[slot] = match;
        if (!match) {
            memset(g_pending[slot], 0, sizeof g_pending[slot]);
            g_pending_count[slot] = 0;
            g_last_applied[slot] = 0;
            g_last_received[slot] = 0;
        }
        if (!g_peer_status_logged[slot] && movesync_log_enabled()) {
            if (match) {
                LOG("[movesync] slot %u has matching move mods; visual motion sync enabled\n", slot);
            } else {
                char peer_prefix[17];
                memcpy(peer_prefix, p + 12, 16);
                peer_prefix[16] = 0;
                LOG("[movesync] slot %u has different move mods (local=%.*s peer=%s); visual motion sync disabled for that peer\n",
                    slot, 16, g_fingerprint, peer_prefix);
            }
            g_peer_status_logged[slot] = true;
        }
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (kind == M_MOTION && len >= MOTION_HEADER_SIZE && g_peer_compatible[slot] &&
        g_peer_seen[slot] && now >= g_peer_seen[slot] &&
        now - g_peer_seen[slot] <= PEER_TIMEOUT_NS && get32(p + 8) == g_peer_nonce[slot]) {
        uint8_t count = p[12];
        if (!count || count > MOTION_QUEUE_CAP || p[13] || p[14] || p[15] ||
            len != MOTION_HEADER_SIZE + (uint32_t)count * MOTION_EVENT_SIZE) {
            pthread_mutex_unlock(&g_lock);
            return;
        }
        MotionState batch[MOTION_QUEUE_CAP] = {0};
        for (uint8_t i = 0; i < count; i++) {
            const uint8_t *e = p + MOTION_HEADER_SIZE + (size_t)i * MOTION_EVENT_SIZE;
            MotionState *s = &batch[i];
            s->valid = true;
            s->seq = get32(e);
            s->act_st = get16(e + 4);
            s->act_no = get16(e + 6);
            s->motion = get32(e + 8);
            s->frame = from_bits(get32(e + 12));
            s->rate = from_bits(get32(e + 16));
            s->received_at = now;
            if (s->motion > 0xffffu || !finite_float(s->frame) || !finite_float(s->rate) ||
                s->frame < -1.0f || s->frame > 100000.0f || s->rate < -8.0f || s->rate > 8.0f ||
                (i && !seq_after(s->seq, batch[i - 1].seq))) {
                pthread_mutex_unlock(&g_lock);
                return;
            }
        }
        for (uint8_t i = 0; i < count; i++) {
            MotionState *s = &batch[i];
            if (!seq_after(s->seq, g_last_received[slot])) continue;  // expected retransmission or reordered duplicate
            if (g_pending_count[slot] == MOTION_QUEUE_CAP) {
                memmove(&g_pending[slot][0], &g_pending[slot][1],
                        (MOTION_QUEUE_CAP - 1u) * sizeof g_pending[slot][0]);
                g_pending_count[slot]--;
                if (movesync_log_enabled())
                    LOG("[movesync] RX queue full for slot=%u; oldest pending motion dropped\n", slot);
            }
            g_pending[slot][g_pending_count[slot]++] = *s;
            g_last_received[slot] = s->seq;
            if (movesync_log_enabled())
                LOG("[movesync] RX slot=%u act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u queue=%u\n",
                    slot, s->act_st, s->act_no, s->motion, s->frame, s->rate, s->seq,
                    g_pending_count[slot]);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

// The outer hook is transparent. Capture occurs at the original-function boundary, after plugin wrappers
// have adjusted arguments and just before the game function consumes them.
static void motion_play(Cpu *c) {
    fnhook_call_next(c, FN_MOTION);
}

static void motion_observe_original(Cpu *c) {
    if (!config_live_movesync_enabled()) return;
    // FN_MOTION(player, 0, motion_id, 0, 0, frame, playback_rate).
    // A plugin that rewrites r2 or stack arguments and calls its original trampoline is observed here.
    uint32_t pl = c->r[0], motion = c->r[2], frame_bits = 0, rate_bits = to_bits(1.0f);
    bool args_ok = stack_word(c, 1, &frame_bits) && stack_word(c, 2, &rate_bits);
    float frame = args_ok ? from_bits(frame_bits) : 0.0f;
    float rate = args_ok ? from_bits(rate_bits) : 1.0f;
    if (motion == 0xffffu) frame = 0.0f, rate = 1.0f;
    int slot = slot_of(pl), me = local_slot();
    uint64_t now = plat_now_ns();

    if (slot >= 0 && (motion == 0xffffu ||
        (motion <= 0xffffu && args_ok && finite_float(frame) && finite_float(rate) &&
         frame >= -1.0f && frame <= 100000.0f && rate >= -8.0f && rate <= 8.0f))) {
        LastPlay last = {true, motion, frame, rate, now};
        pthread_mutex_lock(&g_lock);
        g_last_play[slot] = last;
        if (slot == me && g_has_mods) {
            MotionState s = {0};
            s.valid = true;
            s.seq = ++g_local_seq;
            if (!s.seq) s.seq = ++g_local_seq;
            s.act_st = LD16(pl + PL_ACT_ST);
            s.act_no = LD16(pl + PL_ACT_NO);
            s.motion = motion;
            s.frame = frame;
            s.rate = rate;
            s.received_at = now;
            if (g_local_count == MOTION_QUEUE_CAP) {
                memmove(&g_local_queue[0], &g_local_queue[1],
                        (MOTION_QUEUE_CAP - 1u) * sizeof g_local_queue[0]);
                g_local_count--;
                if (movesync_log_enabled())
                    LOG("[movesync] local queue full; oldest unsent motion dropped\n");
            }
            g_local_queue[g_local_count++] = s;
            if (movesync_log_enabled())
                LOG("[movesync] local slot=%d act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u queue=%u\n",
                    slot, s.act_st, s.act_no, s.motion, s.frame, s.rate, s.seq, g_local_count);
        }
        pthread_mutex_unlock(&g_lock);
    }
}

static bool apply_motion(Cpu *c, uint32_t pl, const MotionState *s) {
    uint32_t old_sp = c->r[13];
    if (!sane(old_sp) || old_sp < 16) return false;
    uint32_t new_sp = (old_sp - 16u) & ~7u;
    if (!sane(new_sp) || !kernel_mapped(new_sp, 16)) return false;

    Cpu saved;
    memcpy(&saved, c, sizeof saved);
    ST32(new_sp, 0);                    // 5th argument
    ST32(new_sp + 4, to_bits(s->frame)); // 6th: starting frame
    ST32(new_sp + 8, to_bits(s->rate));  // 7th: playback rate
    ST32(new_sp + 12, 0);
    c->r[0] = pl;
    c->r[1] = 0;
    c->r[2] = s->motion;
    c->r[3] = 0;
    c->r[13] = new_sp;
    guest_call(c, FN_MOTION);
    memcpy(c, &saved, sizeof saved);
    return true;
}

void movesync_tick(Cpu *c) {
    if (!__atomic_load_n(&g_initialized, __ATOMIC_ACQUIRE) || !c) return;

    bool log_now = movesync_log_enabled();
    if (log_now && !g_log_was_enabled) {
        LOG("[movesync] diagnostic logging enabled; protocol %u; motion hook active; local fingerprint details follow\n",
            MOTION_VERSION);
        mods_movesync_fingerprint_log();
    }
    g_log_was_enabled = log_now;

    // The setting is live. Keep the hook installed, but stop all MoveSync traffic/capture while Off.
    if (!config_live_movesync_enabled()) {
        if (g_enabled_active) {
            movesync_clear_session();
            g_enabled_active = false;
            if (movesync_log_enabled()) LOG("[movesync] disabled by setting\n");
        }
        return;
    }
    if (!g_enabled_active) {
        movesync_clear_session();
        g_session_nonce = new_session_nonce();
        g_enabled_active = true;
        if (movesync_log_enabled()) LOG("[movesync] enabled by setting\n");
    }

    uint64_t now = plat_now_ns();
    int me = local_slot();
    pthread_mutex_lock(&g_lock);
    g_local_slot = me;
    pthread_mutex_unlock(&g_lock);
    if (!ldn_net_up() || me < 0) {
        pthread_mutex_lock(&g_lock);
        memset(g_peer_compatible, 0, sizeof g_peer_compatible);
        memset(g_peer_status_logged, 0, sizeof g_peer_status_logged);
        memset(g_peer_seen, 0, sizeof g_peer_seen);
        memset(g_pending, 0, sizeof g_pending);
        memset(g_pending_count, 0, sizeof g_pending_count);
        memset(g_last_applied, 0, sizeof g_last_applied);
        memset(g_last_received, 0, sizeof g_last_received);
        memset(g_peer_nonce, 0, sizeof g_peer_nonce);
        memset(g_last_play, 0, sizeof g_last_play);
        memset(g_wait_logged_seq, 0, sizeof g_wait_logged_seq);
        memset(g_wait_logged_reason, 0, sizeof g_wait_logged_reason);
        memset(g_last_rejected_seq, 0, sizeof g_last_rejected_seq);
        memset(g_last_rejected_log_at, 0, sizeof g_last_rejected_log_at);
        memset(g_last_rejected_reason, 0, sizeof g_last_rejected_reason);
        memset(g_local_queue, 0, sizeof g_local_queue);
        g_local_count = 0;
        pthread_mutex_unlock(&g_lock);
        g_last_hello = 0;
        g_last_motion_send = 0;
        g_last_sent_seq = 0;
        return;
    }

    if (!g_last_hello || now - g_last_hello >= HELLO_NS) {
        send_hello(me);
        g_last_hello = now;
    }

    bool compatible[4];
    MotionState local[MOTION_QUEUE_CAP];
    uint8_t local_count;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 4; i++) {
        bool peer_fresh = g_peer_seen[i] && now >= g_peer_seen[i] &&
                          now - g_peer_seen[i] <= PEER_TIMEOUT_NS;
        compatible[i] = peer_fresh && g_peer_compatible[i];
        // Keep an incompatible HELLO alive as an incompatibility, not as a timeout.
        if (g_peer_seen[i] && !peer_fresh) {
            if (movesync_log_enabled()) {
                if (g_peer_compatible[i])
                    LOG("[movesync] peer slot=%d heartbeat timed out after compatibility was established\n", i);
                else
                    LOG("[movesync] peer slot=%d stopped sending HELLO; last status was incompatible\n", i);
            }
            g_peer_seen[i] = 0;
            g_peer_compatible[i] = false;
            g_peer_status_logged[i] = false;
            memset(g_pending[i], 0, sizeof g_pending[i]);
            g_pending_count[i] = 0;
            g_last_applied[i] = 0;
            g_last_received[i] = 0;
            g_peer_nonce[i] = 0;
            memset(&g_last_play[i], 0, sizeof g_last_play[i]);
        }
    }

    // Retain recent local events for a short retransmission window without collapsing a combo to its last motion.
    for (uint8_t i = 0; i < g_local_count;) {
        uint64_t at = g_local_queue[i].received_at;
        if (now >= at && now - at > MOTION_RETRY_NS) {
            memmove(&g_local_queue[i], &g_local_queue[i + 1],
                    (size_t)(g_local_count - i - 1u) * sizeof g_local_queue[0]);
            g_local_count--;
            memset(&g_local_queue[g_local_count], 0, sizeof g_local_queue[0]);
        } else {
            i++;
        }
    }
    local_count = g_local_count;
    if (local_count) memcpy(local, g_local_queue, (size_t)local_count * sizeof local[0]);
    pthread_mutex_unlock(&g_lock);

    bool have_peer = false;
    for (int i = 0; i < 4; i++) if (i != me && compatible[i]) have_peer = true;
    if (have_peer && local_count &&
        (!g_last_motion_send || now - g_last_motion_send >= MOTION_SEND_NS)) {
        send_motion_batch(me, local, local_count);
        if (movesync_log_enabled()) {
            for (uint8_t i = 0; i < local_count; i++) {
                if (seq_after(local[i].seq, g_last_sent_seq))
                    LOG("[movesync] TX slot=%d act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u batch=%u\n",
                        me, local[i].act_st, local[i].act_no, local[i].motion, local[i].frame,
                        local[i].rate, local[i].seq, local_count);
            }
        }
        g_last_sent_seq = local[local_count - 1u].seq;
        g_last_motion_send = now;
    }

    for (int slot = 0; slot < 4; slot++) {
        if (slot == me || !compatible[slot]) continue;
        MotionState pending[MOTION_QUEUE_CAP];
        uint8_t pending_count;
        pthread_mutex_lock(&g_lock);
        pending_count = g_pending_count[slot];
        if (pending_count) memcpy(pending, g_pending[slot], (size_t)pending_count * sizeof pending[0]);
        pthread_mutex_unlock(&g_lock);
        if (!pending_count) continue;

        // Expired FIFO entries cannot block newer combo events.
        uint8_t stale = 0;
        while (stale < pending_count && now >= pending[stale].received_at &&
               now - pending[stale].received_at > MOTION_PENDING_NS) {
            if (movesync_log_enabled())
                LOG("[movesync] drop stale motion from slot=%d seq=%u\n", slot, pending[stale].seq);
            stale++;
        }
        if (stale) {
            pending_drop_through(slot, pending[stale - 1u].seq, false);
            memmove(&pending[0], &pending[stale], (size_t)(pending_count - stale) * sizeof pending[0]);
            pending_count = (uint8_t)(pending_count - stale);
        }
        if (!pending_count) continue;

        uint32_t pl = player_for_slot(slot);
        if (!pl) {
            if (movesync_log_enabled() &&
                (g_wait_logged_seq[slot] != pending[0].seq || g_wait_logged_reason[slot] != WAIT_REMOTE_PLAYER)) {
                LOG("[movesync] WAIT slot=%d seq=%u: remote hunter object is not ready\n", slot, pending[0].seq);
                g_wait_logged_seq[slot] = pending[0].seq;
                g_wait_logged_reason[slot] = WAIT_REMOTE_PLAYER;
            }
            continue;
        }

        uint16_t remote_act_st = LD16(pl + PL_ACT_ST);
        uint16_t remote_act_no = LD16(pl + PL_ACT_NO);
        int matching = -1;
        for (uint8_t i = 0; i < pending_count; i++) {
            if (remote_act_st == pending[i].act_st && remote_act_no == pending[i].act_no) {
                matching = (int)i;
                break;
            }
        }
        if (matching < 0) {
            if (movesync_log_enabled() &&
                (g_wait_logged_seq[slot] != pending[0].seq || g_wait_logged_reason[slot] != WAIT_REMOTE_ACTION)) {
                LOG("[movesync] WAIT slot=%d seq=%u: remote action=%u/%u, sender action=%u/%u (queued=%u)\n",
                    slot, pending[0].seq, remote_act_st, remote_act_no, pending[0].act_st,
                    pending[0].act_no, pending_count);
                g_wait_logged_seq[slot] = pending[0].seq;
                g_wait_logged_reason[slot] = WAIT_REMOTE_ACTION;
            }
            continue;
        }

        // The remote game action can advance while motion packets are in flight; discard only the obsolete prefix.
        if (matching) {
            if (movesync_log_enabled()) {
                for (int i = 0; i < matching; i++)
                    LOG("[movesync] drop superseded motion slot=%d seq=%u before matching seq=%u\n",
                        slot, pending[i].seq, pending[matching].seq);
            }
            pending_drop_through(slot, pending[matching - 1].seq, false);
        }
        if (!pending_contains(slot, pending[matching].seq)) continue;
        g_wait_logged_seq[slot] = 0;
        g_wait_logged_reason[slot] = WAIT_NONE;

        pthread_mutex_lock(&g_lock);
        LastPlay seen = g_last_play[slot];
        pthread_mutex_unlock(&g_lock);
        bool already_played = false;
        if (seen.valid && now >= seen.at && now - seen.at < 180000000ull) {
            // If the receiving mod has already played a later queued combo phase, do not rewind to an older one.
            for (uint8_t i = 0; i < pending_count; i++) {
                if (pending[i].act_st != remote_act_st || pending[i].act_no != remote_act_no ||
                    seen.motion != pending[i].motion ||
                    abs_delta(seen.frame - pending[i].frame) >= 1.0f ||
                    abs_delta(seen.rate - pending[i].rate) >= 0.02f) continue;
                if (pending_contains(slot, pending[i].seq)) {
                    pending_drop_through(slot, pending[i].seq, true);
                    if (movesync_log_enabled())
                        LOG("[movesync] SKIP slot=%d seq=%u: remote already played this or a later queued motion\n",
                            slot, pending[i].seq);
                    already_played = true;
                }
                break;
            }
        }
        if (already_played) continue;

        MotionState s = pending[matching];
        if (!pending_contains(slot, s.seq)) continue;
        if (apply_motion(c, pl, &s)) {
            if (movesync_log_enabled())
                LOG("[movesync] APPLY slot=%d act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u\n",
                    slot, s.act_st, s.act_no, s.motion, s.frame, s.rate, s.seq);
            pending_drop_through(slot, s.seq, true);
        } else if (movesync_log_enabled()) {
            LOG("[movesync] APPLY_FAIL slot=%d seq=%u: guest stack is not writable\n", slot, s.seq);
        }
    }
}

void movesync_init(void) {
    const char *log = ENV("MHGU_LOG_MOVESYNC");
    g_log_override_set = log != NULL;
    g_log_override = log && atoi(log) != 0;
    g_log_was_enabled = movesync_log_enabled();
    bool has_mods = false;
    if (!mods_movesync_fingerprint(g_fingerprint, &has_mods, movesync_log_enabled())) {
        MOVESYNC_STATUS_LOG("[movesync] move-mod fingerprint unavailable; visual sync disabled\n");
        return;
    }
    if (!has_mods) {
        if (movesync_log_enabled()) LOG("[movesync] no move-affecting mod content found; not installing hook\n");
        return;
    }
    g_has_mods = true;

    g_session_nonce = new_session_nonce();

    uint32_t word = LD32(FN_MOTION);
    if (word != FN_MOTION_WORD && word != FN_HOOK_WORD) {
        MOVESYNC_STATUS_LOG("[movesync] motion hook address %08x has unexpected instruction %08x; visual sync disabled\n",
                             FN_MOTION, word);
        g_has_mods = false;
        return;
    }
    uint32_t hook = hle_register("movesync:motion", motion_play);
    if (!fnhook_set_outer(FN_MOTION, hook)) {
        MOVESYNC_STATUS_LOG("[movesync] could not install the motion hook at %08x; visual sync disabled\n", FN_MOTION);
        g_has_mods = false;
        return;
    }
    if (!fnhook_set_observer(FN_MOTION, motion_observe_original)) {
        fnhook_set_outer(FN_MOTION, 0);
        MOVESYNC_STATUS_LOG("[movesync] could not install the final-motion observer at %08x; visual sync disabled\n", FN_MOTION);
        g_has_mods = false;
        return;
    }
    __atomic_store_n(&g_initialized, true, __ATOMIC_RELEASE);
    MOVESYNC_STATUS_LOG("[movesync] ready (protocol %u, UDP port %u); waiting for peers with an identical move-mod fingerprint\n",
                         MOTION_VERSION, MOTION_PORT);
}
