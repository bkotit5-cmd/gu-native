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
#define MOTION_VERSION 4u  // v4 fingerprints ignore each peer's local mod-folder name
#define HELLO_NS 1000000000ull
#define PEER_TIMEOUT_NS 4000000000ull
#define MOTION_SEND_NS 50000000ull
#define MOTION_RETRY_NS 500000000ull
#define MOTION_PENDING_NS 750000000ull
#define MOTION_PORT MOVESYNC_PORT

enum { M_HELLO = 1, M_MOTION = 2 };
enum { HELLO_SIZE = 76, MOTION_SIZE = 32 };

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
static uint32_t g_last_applied[4];
static MotionState g_pending[4];
static MotionState g_local;
static int g_local_slot = -1;  // cached on the game thread; the network thread never reads game memory
static uint32_t g_local_seq, g_last_sent_seq, g_session_nonce;
static uint32_t g_peer_nonce[4];
static uint64_t g_last_hello, g_last_motion_send, g_local_changed_at;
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
    memset(g_last_applied, 0, sizeof g_last_applied);
    memset(g_last_play, 0, sizeof g_last_play);
    memset(g_wait_logged_seq, 0, sizeof g_wait_logged_seq);
    memset(g_wait_logged_reason, 0, sizeof g_wait_logged_reason);
    memset(g_last_rejected_seq, 0, sizeof g_last_rejected_seq);
    memset(g_last_rejected_log_at, 0, sizeof g_last_rejected_log_at);
    memset(g_last_rejected_reason, 0, sizeof g_last_rejected_reason);
    memset(g_rejected_protocol, 0, sizeof g_rejected_protocol);
    memset(g_rejected_protocol_nonce, 0, sizeof g_rejected_protocol_nonce);
    g_local.valid = false;
    g_local_slot = -1;
    g_local_changed_at = 0;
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

static void send_motion(int me, const MotionState *s) {
    uint8_t p[MOTION_SIZE] = {0};
    packet_header(p, M_MOTION, me);
    put32(p + 8, g_session_nonce);
    put32(p + 12, s->seq);
    put16(p + 16, s->act_st);
    put16(p + 18, s->act_no);
    put32(p + 20, s->motion);
    put32(p + 24, to_bits(s->frame));
    put32(p + 28, to_bits(s->rate));
    send_packet(p, sizeof p);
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
            g_pending[slot].valid = false;
            g_last_applied[slot] = 0;
            g_last_rejected_seq[slot] = 0;
            g_last_rejected_log_at[slot] = 0;
            g_last_rejected_reason[slot] = REJECT_NONE;
            memset(&g_last_play[slot], 0, sizeof g_last_play[slot]);
        }
        g_peer_nonce[slot] = nonce;
        g_peer_seen[slot] = now;
        g_peer_compatible[slot] = match;
        if (!match) {
            g_pending[slot].valid = false;
            g_last_applied[slot] = 0;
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
    if (kind == M_MOTION && len == MOTION_SIZE && g_peer_compatible[slot] &&
        now - g_peer_seen[slot] <= PEER_TIMEOUT_NS && get32(p + 8) == g_peer_nonce[slot]) {
        MotionState s = {0};
        s.valid = true;
        s.seq = get32(p + 12);
        s.act_st = get16(p + 16);
        s.act_no = get16(p + 18);
        s.motion = get32(p + 20);
        s.frame = from_bits(get32(p + 24));
        s.rate = from_bits(get32(p + 28));
        s.received_at = now;
        if (s.motion > 0xffffu || !finite_float(s.frame) || !finite_float(s.rate) ||
            s.frame < -1.0f || s.frame > 100000.0f || s.rate < -8.0f || s.rate > 8.0f) {
            pthread_mutex_unlock(&g_lock);
            return;
        }
        bool newer_than_applied = seq_after(s.seq, g_last_applied[slot]);
        bool newer_than_pending = !g_pending[slot].valid || seq_after(s.seq, g_pending[slot].seq);
        if (newer_than_applied && newer_than_pending) {
            g_pending[slot] = s;
            if (movesync_log_enabled()) LOG("[movesync] RX slot=%u act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u\n",
                           slot, s.act_st, s.act_no, s.motion, s.frame, s.rate, s.seq);
        } else if (movesync_log_enabled()) {
            uint8_t reason = !newer_than_applied ? REJECT_STALE_APPLIED
                               : (s.seq == g_pending[slot].seq ? REJECT_DUPLICATE_PENDING
                                                               : REJECT_OLDER_THAN_PENDING);
            const char *why = reason == REJECT_STALE_APPLIED ? "stale-applied"
                            : reason == REJECT_DUPLICATE_PENDING ? "duplicate-pending"
                                                                  : "older-than-pending";
            bool changed = g_last_rejected_seq[slot] != s.seq || g_last_rejected_reason[slot] != reason;
            bool interval = now < g_last_rejected_log_at[slot] ||
                            now - g_last_rejected_log_at[slot] >= 1000000000ull;
            if (changed || interval) {
                LOG("[movesync] REJECT slot=%u reason=%s seq=%u applied=%u pending=%u pending_valid=%d nonce=%u\n",
                    slot, why, s.seq, g_last_applied[slot], g_pending[slot].seq,
                    g_pending[slot].valid, g_peer_nonce[slot]);
                g_last_rejected_seq[slot] = s.seq;
                g_last_rejected_reason[slot] = reason;
                g_last_rejected_log_at[slot] = now;
            }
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
            g_local = s;
            g_local_changed_at = now;
            if (movesync_log_enabled()) LOG("[movesync] local slot=%d act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u\n",
                           slot, s.act_st, s.act_no, s.motion, s.frame, s.rate, s.seq);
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

// Narrow visual-only adapter for the Rise-like drinking animation observed in MHGU 1.4.0.
// The mod uses action 1/85 (then 1/87) and motions 2243-2245. The remote
// hunter can remain in vanilla item-use action 1/0 because action numbers are
// not reproduced by the normal LDN action channel. Only matching-fingerprint
// peers can reach this path; no gameplay action or hit data is changed.
static bool allow_drink_motion_action_bridge(const MotionState *s,
                                             uint16_t remote_act_st,
                                             uint16_t remote_act_no) {
    if (!s || s->act_st != 1 || remote_act_st != 1) return false;

    bool sender_drinking = s->act_no == 85 || s->act_no == 87;
    bool receiver_drinking_context =
        remote_act_no == 0 || remote_act_no == 85 || remote_act_no == 87;
    bool drink_motion = s->motion == 0xffffu ||
                        (s->motion >= 2243u && s->motion <= 2245u);
    return sender_drinking && receiver_drinking_context && drink_motion;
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
        memset(g_last_applied, 0, sizeof g_last_applied);
        memset(g_peer_nonce, 0, sizeof g_peer_nonce);
        memset(g_last_play, 0, sizeof g_last_play);
        memset(g_wait_logged_seq, 0, sizeof g_wait_logged_seq);
        memset(g_wait_logged_reason, 0, sizeof g_wait_logged_reason);
        g_local.valid = false;
        g_local_changed_at = 0;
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
    MotionState local;
    uint64_t local_changed_at;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 4; i++) {
        bool peer_fresh = g_peer_seen[i] && now >= g_peer_seen[i] &&
                          now - g_peer_seen[i] <= PEER_TIMEOUT_NS;
        compatible[i] = peer_fresh && g_peer_compatible[i];
        // A fresh fingerprint mismatch is an incompatible peer, not a timeout.
        // Retain its HELLO timestamp so repeated HELLO packets do not get cleared
        // and misreported as a new peer session on every game tick.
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
            g_pending[i].valid = false;
            g_last_applied[i] = 0;
            g_peer_nonce[i] = 0;
            memset(&g_last_play[i], 0, sizeof g_last_play[i]);
        }
    }
    local = g_local;
    local_changed_at = g_local_changed_at;
    pthread_mutex_unlock(&g_lock);

    bool have_peer = false;
    for (int i = 0; i < 4; i++) if (i != me && compatible[i]) have_peer = true;
    if (have_peer && local.valid && local_changed_at && now >= local_changed_at &&
        now - local_changed_at <= MOTION_RETRY_NS &&
        (local.seq != g_last_sent_seq || !g_last_motion_send || now - g_last_motion_send >= MOTION_SEND_NS)) {
        bool new_sequence = local.seq != g_last_sent_seq;
        send_motion(me, &local);
        if (new_sequence && movesync_log_enabled())
            LOG("[movesync] TX slot=%d act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u\n",
                me, local.act_st, local.act_no, local.motion, local.frame, local.rate, local.seq);
        g_last_sent_seq = local.seq;
        g_last_motion_send = now;
    }

    for (int slot = 0; slot < 4; slot++) {
        if (slot == me || !compatible[slot]) continue;
        MotionState s;
        pthread_mutex_lock(&g_lock);
        s = g_pending[slot];
        pthread_mutex_unlock(&g_lock);
        if (!s.valid) continue;
        if (now - s.received_at > MOTION_PENDING_NS) {
            if (movesync_log_enabled()) LOG("[movesync] drop stale motion from slot=%d seq=%u\n", slot, s.seq);
            pthread_mutex_lock(&g_lock);
            if (g_pending[slot].valid && g_pending[slot].seq == s.seq) g_pending[slot].valid = false;
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        uint32_t pl = player_for_slot(slot);
        if (!pl) {
            if (movesync_log_enabled() &&
                (g_wait_logged_seq[slot] != s.seq || g_wait_logged_reason[slot] != WAIT_REMOTE_PLAYER)) {
                LOG("[movesync] WAIT slot=%d seq=%u: remote hunter object is not ready\n", slot, s.seq);
                g_wait_logged_seq[slot] = s.seq;
                g_wait_logged_reason[slot] = WAIT_REMOTE_PLAYER;
            }
            continue;
        }
        uint16_t remote_act_st = LD16(pl + PL_ACT_ST);
        uint16_t remote_act_no = LD16(pl + PL_ACT_NO);
        bool action_matches = remote_act_st == s.act_st && remote_act_no == s.act_no;
        bool drink_bridge = !action_matches &&
                            allow_drink_motion_action_bridge(&s, remote_act_st, remote_act_no);
        if (!action_matches && !drink_bridge) {
            if (movesync_log_enabled() &&
                (g_wait_logged_seq[slot] != s.seq || g_wait_logged_reason[slot] != WAIT_REMOTE_ACTION)) {
                LOG("[movesync] WAIT slot=%d seq=%u: remote action=%u/%u, sender action=%u/%u\n",
                    slot, s.seq, remote_act_st, remote_act_no, s.act_st, s.act_no);
                g_wait_logged_seq[slot] = s.seq;
                g_wait_logged_reason[slot] = WAIT_REMOTE_ACTION;
            }
            continue;
        }
        g_wait_logged_seq[slot] = 0;
        g_wait_logged_reason[slot] = WAIT_NONE;

        pthread_mutex_lock(&g_lock);
        LastPlay seen = g_last_play[slot];
        pthread_mutex_unlock(&g_lock);
        if (seen.valid && now - seen.at < 180000000ull && seen.motion == s.motion &&
            abs_delta(seen.frame - s.frame) < 1.0f && abs_delta(seen.rate - s.rate) < 0.02f) {
            pthread_mutex_lock(&g_lock);
            if (g_pending[slot].valid && g_pending[slot].seq == s.seq) {
                g_last_applied[slot] = s.seq;
                g_pending[slot].valid = false;
            }
            pthread_mutex_unlock(&g_lock);
            if (movesync_log_enabled())
                LOG("[movesync] SKIP slot=%d seq=%u: remote motion already matches\n", slot, s.seq);
            continue;  // the matching mod already played this remote motion
        }
        if (apply_motion(c, pl, &s)) {
            if (movesync_log_enabled()) {
                LOG("[movesync] APPLY slot=%d act=%u/%u motion=%u frame=%.2f rate=%.3f seq=%u\n",
                    slot, s.act_st, s.act_no, s.motion, s.frame, s.rate, s.seq);
                if (drink_bridge)
                    LOG("[movesync] BRIDGE_APPLY slot=%d: matched-fingerprint drinking motion=%u across action %u/%u -> %u/%u\n",
                        slot, s.motion, s.act_st, s.act_no, remote_act_st, remote_act_no);
            }
            pthread_mutex_lock(&g_lock);
            if (g_pending[slot].valid && g_pending[slot].seq == s.seq) {
                g_last_applied[slot] = s.seq;
                g_pending[slot].valid = false;
            }
            pthread_mutex_unlock(&g_lock);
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
