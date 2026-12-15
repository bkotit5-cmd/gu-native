// The game's texture / sampler descriptor slots, taken and given back under one lock.
//
// MT Framework hands out NVN texture pool slots from a bitmap (the object at device +0x188 +0x34100: +4 the first
// texture id, +0xc 256 words of texture bits, +0x40c sampler bits, +0x50c / +0x510 the word the last search ended
// in). The texture allocator 0xa6c41c starts at the word after the last one, takes its lowest free bit and registers
// the texture there (nvnTexturePoolRegisterTexture, the `blx r6` at 0xa6c4ec); 0xa6c3ac clears a bit again. Neither
// takes a lock: each is a plain load / modify / store of a bitmap word. A lost update between concurrent alloc/free
// operations is one hypothesis for a stale descriptor or later slot reuse, but the available logs do not prove it.
// The investigation records the bitmap bit and descriptor lifecycle for the exact same pool/index before deciding
// whether this, a duplicate free, an out-of-order finalize, or another path is responsible. The symptom reported
// after long sessions (a scene texture over the full screen) is not itself proof of this mechanism.
//
// Here the four functions run under one host mutex. Two threads meeting there are logged (the race this closes).
// MHGU_TEXSLOT_LOCK=0 leaves them as they are (to compare).
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../kernel.h"
#include "../nvn/nvn.h"
#include "../diag.h"
#include "../platform.h"

#define FN_TEX_ALLOC  0xa6c41cu  // r0 the slot object, r1 the NVNtexture: returns the slot (0: none free)
#define FN_SMP_ALLOC  0xa6c4fcu  // the same for samplers
#define FN_TEX_FREE   0xa6c3acu  // r0 the slot object, r1 the slot
#define FN_SMP_FREE   0xa6c3e4u

static pthread_mutex_t g_slot_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_keep = true;   // keep_live_slots (MHGU_TEXSLOT_KEEP=0: off, to compare)
static bool g_free_stats;    // (debug) MHGU_TEXSLOT_STATS=1
static _Atomic uint32_t g_inside_fn, g_inside_thread;  // who holds it (for the log)
static atomic_int g_met;  // times two threads met here
static uint64_t g_diag_calls[4], g_diag_contended, g_diag_wait_ns, g_diag_wait_max_ns;
static uint64_t g_diag_kept, g_diag_live_free, g_diag_dead_free, g_diag_next_ns;

static const char *fn_name(uint32_t fn) {
    return fn == FN_TEX_ALLOC ? "texture slot taken" : fn == FN_SMP_ALLOC ? "sampler slot taken"
         : fn == FN_TEX_FREE ? "texture slot freed" : "sampler slot freed";
}

#define SLOT_POOL     0x540u     // (the slot object's NVNtexturePool)
#define SLOT_FIRST    0x4u       // the first texture slot
#define SLOT_TEXBITS  0xcu       // u32[256]: a bit per texture slot, set = taken
#define SLOT_TEXLAST  0x50cu     // the word the last texture search ended in



static uint64_t g_keep_total, g_contended_total, g_live_free_total;
static uint64_t g_audit_next_ns, g_last_place_state = UINT64_MAX;

static bool texslot_log_powered(uint64_t n, uint64_t first) {
    return n <= first || (n && (n & (n - 1)) == 0);
}

/* Called only from run_locked while g_slot_lock is already held. */
static void texslots_audit(Cpu *c, const char *reason, uint32_t stage, uint32_t zone, uint32_t area) {
    if (!nvn_texslot_diag_enabled()) return;
    uint32_t obj = c->r[0], first = LD32(obj + SLOT_FIRST), pool = obj + SLOT_POOL;
    uint64_t bits_taken = 0, pool_live = 0, live_bit_clear = 0;
    uint64_t bit_taken_no_live = 0, bit_taken_unknown = 0;
    uint64_t pointer_entries = 0, pointer_finalized = 0, pointer_unknown = 0;
    uint64_t bit_clear_finalized_pointer = 0, bit_set_live = 0;
    uint32_t top[4] = {0, 0, 0, 0};
    for (uint32_t w = 0; w < 256; w++) {
        uint32_t word = LD32(obj + SLOT_TEXBITS + 4 * w);
        bits_taken += (uint32_t)__builtin_popcount(word);
        if (w >= 252) top[w - 252] = (uint32_t)__builtin_popcount(word);
        for (uint32_t bit = 0; bit < 32; bit++) {
            bool taken = (word & (1u << bit)) != 0;
            int slot = (int)(first + w * 32 + bit);
            NvnTextureSlotDiag info = {0};
            bool have_history = nvn_texture_slot_diag_read_index(pool, slot, &info);
            int live = nvn_texture_slot_liveness(pool, slot);
            bool pointer = have_history ? info.entry_texture != 0 : nvn_texture_slot(pool, slot) != NULL;
            if (pointer) pointer_entries++;
            if (live > 0) {
                pool_live++;
                if (taken) bit_set_live++;
                else live_bit_clear++;
            } else if (live == 0) {
                if (pointer) pointer_finalized++;
                if (taken) bit_taken_no_live++;
                else if (pointer) bit_clear_finalized_pointer++;
            } else {
                if (pointer) pointer_unknown++;
                if (taken) bit_taken_unknown++;
            }
        }
    }
    uint32_t last_raw = LD32(obj + SLOT_TEXLAST);
    diag_log_detail("[texslots] audit reason=%s stage=%u zone=%u area=%u bits_taken=%llu pool_live=%llu bit_set_live=%llu "
                    "live_bit_clear=%llu bit_set_no_live=%llu bit_set_unknown=%llu pointer_entries=%llu pointer_finalized=%llu "
                    "pointer_unknown=%llu bit_clear_finalized_pointer=%llu last_search_word=%u(raw=%#x) "
                    "top_words_252_255=%u/%u/%u/%u uptime_ms=%llu\n",
                    reason, stage, zone, area, (unsigned long long)bits_taken, (unsigned long long)pool_live,
                    (unsigned long long)bit_set_live, (unsigned long long)live_bit_clear,
                    (unsigned long long)bit_taken_no_live, (unsigned long long)bit_taken_unknown,
                    (unsigned long long)pointer_entries, (unsigned long long)pointer_finalized,
                    (unsigned long long)pointer_unknown, (unsigned long long)bit_clear_finalized_pointer,
                    last_raw & 255u, last_raw, top[0], top[1], top[2], top[3],
                    (unsigned long long)(nvn_texslot_uptime_ns() / 1000000ull));
}

/* This tree has no existing "[place]" log. Use the game-control map/start-zone/area tuple as a conservative scene key. */
static void texslots_check_place(Cpu *c) {
    uint32_t gc = LD32(0x1a8ca48u);
    if (!gc) return;
    uint32_t stage = LD8(gc + 0x48), zone = LD8(gc + 0x4a), area = LD8(gc + 0x4c);
    uint64_t state = (uint64_t)stage | ((uint64_t)zone << 8) | ((uint64_t)area << 16);
    if (g_last_place_state != UINT64_MAX && state != g_last_place_state)
        texslots_audit(c, "place-change", stage, zone, area);
    g_last_place_state = state;
}

// Before the game's texture search runs (under the lock), preserve slots whose descriptor still points to a live
// texture. A non-null descriptor pointer alone is insufficient: it may remain after nvnTextureFinalize.
// Finalized descriptors are safe to reuse; unknown liveness is preserved conservatively.
static uint64_t keep_live_slots(Cpu *c) {
    uint32_t obj = c->r[0], first = LD32(obj + SLOT_FIRST), cur = LD32(obj + SLOT_TEXLAST) & 255;
    uint64_t kept = 0;
    bool diag = nvn_texslot_diag_enabled();
    // Scan the complete bitmap. Stopping after an arbitrary number of live entries could leave the next
    // still-live descriptor unprotected for the game's allocator.
    for (uint32_t guard = 0; guard < 8192; guard++) {
        uint32_t w = (cur + 1) & 255;
        while (w != cur && LD32(obj + SLOT_TEXBITS + 4 * w) == 0xffffffffu) w = (w + 1) & 255;
        if (w == cur) return kept;
        uint32_t word = LD32(obj + SLOT_TEXBITS + 4 * w), bit = (uint32_t)__builtin_ctz(~word);
        int slot = (int)(first + w * 32 + bit);
        int live = nvn_texture_slot_liveness(obj + SLOT_POOL, slot);
        // A missing pointer is not enough to prove that the entry is empty: the descriptor may be
        // mid-registration (sequence odd) or its liveness identity may be unavailable. Only live==0
        // is a safe reuse decision.
        NvnTexture *t = nvn_texture_slot(obj + SLOT_POOL, slot);
        if (live == 0) {
            // Descriptor entry still contains a pointer, but its generation has been finalized.
            // Leave its bit clear so the game's original allocator can safely reuse this exact slot.
            static _Atomic uint64_t stale_candidates;
            uint64_t n = atomic_fetch_add_explicit(&stale_candidates, 1, memory_order_relaxed) + 1;
            if (diag && texslot_log_powered(n, 8))
                diag_log_detail("[texslots] finalized descriptor candidate slot=%d word=%u bit=%u; allow slot reuse\n",
                                slot, w, bit);
            return kept;
        }

        // live > 0 or unknown (< 0): preserve conservatively, even when the pointer snapshot is NULL.
        static _Atomic uint64_t nlogged;
        uint64_t n = atomic_fetch_add_explicit(&nlogged, 1, memory_order_relaxed) + 1;
        if (diag && texslot_log_powered(n, 64)) {
            NvnTextureSlotDiag info = {0};
            bool have_history = nvn_texture_slot_diag_read_index(obj + SLOT_POOL, slot, &info);
            diag_log_detail("[texslots] preserve live/unknown candidate slot=%d word=%u bit=%u entry_texture=%p "
                            "liveness=%d history=%d history_live=%d live_known=%d entry_matches=%d texture_id=%llu\n",
                            slot, w, bit, have_history ? (void *)info.entry_texture : (void *)t,
                            live, have_history, have_history ? info.current_live : 0,
                            have_history ? info.current_live_known : 0,
                            have_history ? info.entry_matches_history : 0,
                            (unsigned long long)(have_history ? info.texture_id : 0));
        }
        ST32(obj + SLOT_TEXBITS + 4 * w, word | 1u << bit);
        if (diag) {
            (void)nvn_texture_slot_record_event(obj + SLOT_POOL, slot, NVN_TEXSLOT_EVENT_RECLAIM,
                                                w, bit, 0, 1, kernel_current_thread_handle());
        }
        kept++;
    }
    return kept;
}

static void run_locked(Cpu *c, uint32_t fn) {
    uint32_t me = kernel_current_thread_handle();
    {  // each thread's first visit, logged (which threads make and free textures)
        static _Atomic uint32_t seen[16];
        bool known = false;
        for (int i = 0; i < 16 && !known; i++) {
            uint32_t s = atomic_load(&seen[i]);
            if (s == me) known = true;
            else if (!s) {
                uint32_t zero = 0;
                if (atomic_compare_exchange_strong(&seen[i], &zero, me)) {
                    if (diag_detailed_log_enabled())
                        diag_log_detail("[texslots] thread %x uses the game's descriptor slots (first: %s, lr %08x)\n",
                                        me, fn_name(fn), c->r[14]);
                    known = true;
                } else if (zero == me) known = true;
            }
        }
    }
    bool detail = diag_detailed_log_enabled();
    uint64_t wait_t0 = detail ? plat_now_ns() : 0;
    int lock_result = pthread_mutex_trylock(&g_slot_lock);
    if (lock_result != 0) {
        uint32_t other_fn = atomic_load(&g_inside_fn), other = atomic_load(&g_inside_thread);
        int n = atomic_fetch_add(&g_met, 1) + 1;
        if (nvn_texslot_diag_enabled()) __atomic_fetch_add(&g_contended_total, 1, __ATOMIC_RELAXED);
        if (diag_detailed_log_enabled() && texslot_log_powered((uint64_t)n, 64))
            diag_log_detail("[texslots] two threads at the game's descriptor slots at once (%d so far): thread %x (%s, r1 %08x) "
                            "waits for thread %x (%s)\n", n, me, fn_name(fn), c->r[1], other,
                            other_fn ? fn_name(other_fn) : "?");
        pthread_mutex_lock(&g_slot_lock);
    }
    uint64_t wait_ns = detail ? plat_now_ns() - wait_t0 : 0;
    int op = fn == FN_TEX_ALLOC ? 0 : fn == FN_SMP_ALLOC ? 1 : fn == FN_TEX_FREE ? 2 : 3;
    if (detail) {
        __atomic_fetch_add(&g_diag_calls[op], 1, __ATOMIC_RELAXED);
        if (lock_result != 0) __atomic_fetch_add(&g_diag_contended, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_diag_wait_ns, wait_ns, __ATOMIC_RELAXED);
        uint64_t old = __atomic_load_n(&g_diag_wait_max_ns, __ATOMIC_RELAXED);
        while (wait_ns > old && !__atomic_compare_exchange_n(&g_diag_wait_max_ns, &old, wait_ns, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    }
    atomic_store(&g_inside_fn, fn);
    atomic_store(&g_inside_thread, me);
    uint64_t kept_for_alloc = 0;
    if (fn == FN_TEX_ALLOC && g_keep) {
        kept_for_alloc = keep_live_slots(c);
        if (kept_for_alloc) {
            if (nvn_texslot_diag_enabled()) __atomic_fetch_add(&g_keep_total, kept_for_alloc, __ATOMIC_RELAXED);
            if (detail) __atomic_fetch_add(&g_diag_kept, kept_for_alloc, __ATOMIC_RELAXED);
        }
    }
    uint32_t alloc_bits_before[256];
    uint32_t alloc_obj = c->r[0];
    uint32_t alloc_requested_texture = c->r[1];
    uint32_t alloc_first = fn == FN_TEX_ALLOC ? LD32(alloc_obj + SLOT_FIRST) : 0;
    if (fn == FN_TEX_ALLOC && detail) {
        for (uint32_t i = 0; i < 256; i++)
            alloc_bits_before[i] = LD32(alloc_obj + SLOT_TEXBITS + 4 * i);
    }
    if (fn == FN_TEX_ALLOC && nvn_texslot_diag_enabled()) {
        uint64_t now = plat_now_ns();
        if (!g_audit_next_ns) g_audit_next_ns = now + 60000000000ull;
        else if (now >= g_audit_next_ns) {
            g_audit_next_ns = now + 60000000000ull;
            texslots_audit(c, "periodic", 0, 0, 0);
        }
        texslots_check_place(c);
    }
    int free_slot = (int)c->r[1];
    uint32_t free_pool = c->r[0] + SLOT_POOL;
    uint32_t free_word_index = 0, free_bit_index = 0;
    int free_bit_before = -1;
    if (fn == FN_TEX_FREE && detail && free_slot > 0) {
        uint32_t first = LD32(c->r[0] + SLOT_FIRST);
        if (free_slot >= (int)first && (uint32_t)(free_slot - (int)first) < 8192u) {
            uint32_t rel = (uint32_t)(free_slot - (int)first);
            free_word_index = rel >> 5; free_bit_index = rel & 31;
            uint32_t word_before = LD32(c->r[0] + SLOT_TEXBITS + free_word_index * 4);
            free_bit_before = (word_before >> free_bit_index) & 1;
            uint64_t event = nvn_texture_slot_record_event(free_pool, free_slot, NVN_TEXSLOT_EVENT_FREE_BEGIN,
                                                           free_word_index, free_bit_index, free_bit_before,
                                                           free_bit_before, me);
            NvnTextureSlotDiag info = {0};
            bool have_history = nvn_texture_slot_diag_read_index(free_pool, free_slot, &info);
            diag_log_detail("[texslot-life] FREE_BEGIN event=%llu uptime_ms=%llu pool=%08x slot=%d word=%u bit=%u "
                            "bit_before=%d entry_texture=%p history=%d texture_id=%llu live=%d live_known=%d "
                            "register_event=%llu finalize_event=%llu thread=%x\n",
                            (unsigned long long)event, (unsigned long long)(nvn_texslot_uptime_ns() / 1000000ull),
                            free_pool, free_slot, free_word_index, free_bit_index, free_bit_before,
                            have_history ? (void *)info.entry_texture : NULL, have_history,
                            (unsigned long long)(have_history ? info.texture_id : 0),
                            have_history ? info.current_live : 0, have_history ? info.current_live_known : 0,
                            (unsigned long long)(have_history ? info.register_sequence : 0),
                            (unsigned long long)(have_history ? info.current_finalize_sequence : 0), me);
        }
    }
    if (fn == FN_TEX_FREE && c->r[1] && detail) {  // Detailed Log only; never dereferences the texture pointer
        static int live, dead;
        NvnTexture *t = nvn_texture_slot(c->r[0] + SLOT_POOL, (int)c->r[1]);
        if (t) {
            live++;
            if (detail) __atomic_fetch_add(&g_diag_live_free, 1, __ATOMIC_RELAXED);
            if (nvn_texture_slot_liveness(c->r[0] + SLOT_POOL, (int)c->r[1]) > 0)
                __atomic_fetch_add(&g_live_free_total, 1, __ATOMIC_RELAXED);
        } else {
            dead++;
            if (detail) __atomic_fetch_add(&g_diag_dead_free, 1, __ATOMIC_RELAXED);
        }
        if (detail && g_free_stats && (live + dead) % 200 == 0)
            diag_log_detail("[texslots] slots freed: %d with their texture registered, %d after it was finalized\n", live, dead);
    }
    fnhook_call_original(c, fn);
    if (fn == FN_TEX_ALLOC && (int)c->r[0] == 0) {
        static _Atomic uint64_t alloc_failures;
        uint64_t failure = atomic_fetch_add_explicit(&alloc_failures, 1, memory_order_relaxed) + 1;
        if (diag_detailed_log_enabled() && texslot_log_powered(failure, 8)) {
            uint64_t taken = 0;
            uint32_t nonempty_words = 0;
            for (uint32_t i = 0; i < 256; i++) {
                uint32_t word = LD32(alloc_obj + SLOT_TEXBITS + 4 * i);
                taken += (uint32_t)__builtin_popcount(word);
                nonempty_words += word != 0;
            }
            uint32_t cursor = LD32(alloc_obj + SLOT_TEXLAST);
            diag_log_detail("[texslots:error] texture descriptor allocator returned slot 0 (occurrence=%llu, pool=%08x, "
                "first=%u, cursor=%u raw=%#x, bitmap_taken=%llu/8192, nonempty_words=%u, "
                "preserved_live=%llu, keep_live=%d, requested_texture=%08x, thread=%x)\n",
                (unsigned long long)failure, alloc_obj + SLOT_POOL, alloc_first, cursor & 255u, cursor,
                (unsigned long long)taken, nonempty_words, (unsigned long long)kept_for_alloc,
                g_keep, alloc_requested_texture, me);
        }
    }
    if (fn == FN_TEX_ALLOC && detail) {
        int slot = (int)c->r[0];
        if (slot > 0 && slot >= (int)alloc_first && (uint32_t)(slot - (int)alloc_first) < 8192u) {
            uint32_t rel = (uint32_t)(slot - (int)alloc_first), word_index = rel >> 5, bit_index = rel & 31;
            uint32_t word_after = LD32(alloc_obj + SLOT_TEXBITS + 4 * word_index);
            int bit_before = (alloc_bits_before[word_index] >> bit_index) & 1;
            int bit_after = (word_after >> bit_index) & 1;
            uint32_t pool = alloc_obj + SLOT_POOL;
            uint64_t event = nvn_texture_slot_record_event(pool, slot, NVN_TEXSLOT_EVENT_ALLOC_RETURN,
                                                           word_index, bit_index, bit_before, bit_after, me);
            NvnTextureSlotDiag info = {0};
            bool have_history = nvn_texture_slot_diag_read_index(pool, slot, &info);
            diag_log_detail("[texslot-life] ALLOC_RETURN event=%llu uptime_ms=%llu pool=%08x slot=%d word=%u bit=%u "
                            "bit=%d->%d entry_texture=%p history=%d texture_id=%llu live=%d live_known=%d "
                            "register_event=%llu previous_id=%llu prior_free_begin=%llu prior_free_return=%llu "
                            "prior_reclaim=%llu thread=%x\n",
                            (unsigned long long)event, (unsigned long long)(nvn_texslot_uptime_ns() / 1000000ull),
                            pool, slot, word_index, bit_index, bit_before, bit_after,
                            have_history ? (void *)info.entry_texture : NULL, have_history,
                            (unsigned long long)(have_history ? info.texture_id : 0),
                            have_history ? info.current_live : 0, have_history ? info.current_live_known : 0,
                            (unsigned long long)(have_history ? info.register_sequence : 0),
                            (unsigned long long)(have_history ? info.previous_id : 0),
                            (unsigned long long)(have_history ? info.free_begin_sequence : 0),
                            (unsigned long long)(have_history ? info.free_end_sequence : 0),
                            (unsigned long long)(have_history ? info.reclaim_sequence : 0), me);
        } else if (slot == 0) {
            diag_log_detail("[texslot-life] ALLOC_RETURN failed: bitmap allocator returned slot 0 (thread=%x)\n", me);
        } else {
            diag_log_detail("[texslot-life] ALLOC_RETURN out-of-range slot=%d first=%u thread=%x\n", slot, alloc_first, me);
        }
    }
    if (fn == FN_TEX_FREE && detail && free_bit_before >= 0) {
        uint32_t word_after = LD32(c->r[0] + SLOT_TEXBITS + free_word_index * 4);
        int bit_after = (word_after >> free_bit_index) & 1;
        uint64_t event = nvn_texture_slot_record_event(free_pool, free_slot, NVN_TEXSLOT_EVENT_FREE_RETURN,
                                                       free_word_index, free_bit_index, free_bit_before, bit_after, me);
        NvnTextureSlotDiag info = {0};
        bool have_history = nvn_texture_slot_diag_read_index(free_pool, free_slot, &info);
        diag_log_detail("[texslot-life] FREE_RETURN event=%llu uptime_ms=%llu pool=%08x slot=%d word=%u bit=%u "
                        "bit=%d->%d entry_texture=%p history=%d texture_id=%llu live=%d live_known=%d "
                        "register_event=%llu finalize_event=%llu thread=%x\n",
                        (unsigned long long)event, (unsigned long long)(nvn_texslot_uptime_ns() / 1000000ull),
                        free_pool, free_slot, free_word_index, free_bit_index, free_bit_before, bit_after,
                        have_history ? (void *)info.entry_texture : NULL, have_history,
                        (unsigned long long)(have_history ? info.texture_id : 0),
                        have_history ? info.current_live : 0, have_history ? info.current_live_known : 0,
                        (unsigned long long)(have_history ? info.register_sequence : 0),
                        (unsigned long long)(have_history ? info.current_finalize_sequence : 0), me);
    }
    atomic_store(&g_inside_fn, 0);
    pthread_mutex_unlock(&g_slot_lock);
    if (detail) {
        uint64_t now = plat_now_ns(), due = __atomic_load_n(&g_diag_next_ns, __ATOMIC_RELAXED);
        if (!due) {
            uint64_t first = now + 60000000000ull;
            __atomic_compare_exchange_n(&g_diag_next_ns, &due, first, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        } else if (now >= due && __atomic_compare_exchange_n(&g_diag_next_ns, &due, now + 60000000000ull,
                                                               false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            uint64_t total_keep = __atomic_load_n(&g_keep_total, __ATOMIC_RELAXED);
            uint64_t total_contended = __atomic_load_n(&g_contended_total, __ATOMIC_RELAXED);
            uint64_t total_live_free = __atomic_load_n(&g_live_free_total, __ATOMIC_RELAXED);
            {
            uint64_t ta = __atomic_exchange_n(&g_diag_calls[0], 0, __ATOMIC_RELAXED);
            uint64_t sa = __atomic_exchange_n(&g_diag_calls[1], 0, __ATOMIC_RELAXED);
            uint64_t tf = __atomic_exchange_n(&g_diag_calls[2], 0, __ATOMIC_RELAXED);
            uint64_t sf = __atomic_exchange_n(&g_diag_calls[3], 0, __ATOMIC_RELAXED);
            uint64_t contended = __atomic_exchange_n(&g_diag_contended, 0, __ATOMIC_RELAXED);
            uint64_t total_calls = ta + sa + tf + sf;
            uint64_t waited = __atomic_exchange_n(&g_diag_wait_ns, 0, __ATOMIC_RELAXED);
            uint64_t max_wait = __atomic_exchange_n(&g_diag_wait_max_ns, 0, __ATOMIC_RELAXED);
            uint64_t kept = __atomic_exchange_n(&g_diag_kept, 0, __ATOMIC_RELAXED);
            uint64_t live = __atomic_exchange_n(&g_diag_live_free, 0, __ATOMIC_RELAXED);
            uint64_t dead = __atomic_exchange_n(&g_diag_dead_free, 0, __ATOMIC_RELAXED);
            diag_log_detail("[texslots] 60 s: texture alloc/free %llu/%llu, sampler alloc/free %llu/%llu; lock contention %llu, "
                            "wait total/per-op avg/max %.2f/%.2f/%.2f ms; live slots preserved %llu; freed slots still registered/finalized %llu/%llu; "
                            "cumulative keep=%llu contended=%llu live_free=%llu\n",
                            (unsigned long long)ta, (unsigned long long)tf, (unsigned long long)sa, (unsigned long long)sf,
                            (unsigned long long)contended, waited / 1e6, total_calls ? waited / (double)total_calls / 1e6 : 0.0,
                            max_wait / 1e6, (unsigned long long)kept, (unsigned long long)live, (unsigned long long)dead,
                            (unsigned long long)total_keep, (unsigned long long)total_contended, (unsigned long long)total_live_free);
            }
        }
    }
}

// (debug) MHGU_TEXSLOT_DROP=<slot>@<n>: at the n-th texture slot taken, that slot's bit is cleared while its texture
// lives on: what the lost update above does, on demand (the next sweep of the cursor gives the slot away again).
static int g_drop_slot = -1, g_drop_at;
static int g_allocs;
static void tex_alloc(Cpu *c) {
    if (g_drop_slot >= 0 && ++g_allocs == g_drop_at) {
        uint32_t obj = c->r[0], first = LD32(obj + 4), rel = (uint32_t)g_drop_slot - first;
        uint32_t wa = obj + 0xc + (rel >> 5) * 4;
        diag_log_detail("[texslots] test: slot %d's bit cleared at slot %d taken (word %u was %08x)\n", g_drop_slot, g_allocs, rel >> 5, LD32(wa));
        ST32(wa, LD32(wa) & ~(1u << (rel & 31)));
    }
    run_locked(c, FN_TEX_ALLOC);
}
static void smp_alloc(Cpu *c) { run_locked(c, FN_SMP_ALLOC); }
static void tex_free(Cpu *c) { run_locked(c, FN_TEX_FREE); }
static void smp_free(Cpu *c) { run_locked(c, FN_SMP_FREE); }

void texslots_init(void) {
    if (nvn_texslot_diag_enabled()) {
        (void)nvn_texslot_uptime_ns();  // start the diagnostic session clock before the first texture registration
        diag_log_detail("[texslots] slot diagnostics enabled; MHGU_TEXSLOT_DIAG=0 disables history collection\n");
    }
    /* Slot lifecycle output is silent unless Detailed Log is enabled. */
    const char *d = getenv("MHGU_TEXSLOT_DROP");
    if (d && sscanf(d, "%d@%d", &g_drop_slot, &g_drop_at) != 2) g_drop_slot = -1;
    const char *k = getenv("MHGU_TEXSLOT_KEEP");
    g_keep = !(k && !strcmp(k, "0"));
    g_free_stats = getenv("MHGU_TEXSLOT_STATS") != NULL;
    const char *e = getenv("MHGU_TEXSLOT_LOCK");
    if (e && !strcmp(e, "0")) {
        diag_log_detail("[texslots] the game's descriptor slots without a lock (MHGU_TEXSLOT_LOCK=0)\n");
        diag_log_detail("[texslots] descriptor-slot lock disabled by MHGU_TEXSLOT_LOCK=0; slot diagnostics are unavailable\n");
        return;
    }
    fnhook_set(FN_TEX_ALLOC, hle_register("texslots:tex_alloc", tex_alloc));
    fnhook_set(FN_SMP_ALLOC, hle_register("texslots:smp_alloc", smp_alloc));
    fnhook_set(FN_TEX_FREE, hle_register("texslots:tex_free", tex_free));
    fnhook_set(FN_SMP_FREE, hle_register("texslots:smp_free", smp_free));
    diag_log_detail("[texslots] descriptor-slot lock active; preserve-live-slots=%s; 10 s lock/slot summaries enabled\n",
                    g_keep ? "on" : "off");
}
