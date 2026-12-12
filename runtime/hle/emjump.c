// Monster jumps that move by a fixed amount per game update (tools/gen.py PATCHES, "Monster jump physics").
// Some actions move the monster with the velocity / acceleration in its status block (*(monster + 0x1428): +0x40
// position, +0x10 velocity, +0x20 acceleration) and integrate them once per update, without the frame step:
//     pos += vel; vel += acc; acc.y += -0.2   (the last one in some of them)
// tuned for the Switch's 30 updates a second. At 60 fps the jump plays twice as fast, at 120 four times (the same
// height, a quarter of the airtime): Volvidon's body press, the Arzuros / Lagombi / Volvidon hops, a Zinogre move.
// The patched stores advance the same sequence by s = step / 2 updates instead (step: the engine's frame step in
// 60 fps frames, so s = 1 at 30 fps): Newton's forward differences, exact for this cubic sequence, so the monster
// is where the original 30 fps game has it at every 30 fps frame. s is at most 1 (below 30 fps as the original).
// The stores come in the original order (all positions, then velocities, then the acceleration), so each one still
// sees the values from before the update.
#include <math.h>
#include <stdlib.h>

#include "../config.h"
#include "../hle.h"
#include <string.h>

#define G_SYSTEM 0x2326764u  // engine system object *: +0x68 the frame step in 60 fps frames

static float step_s(void) {
    static int off = -1;  // MHGU_NO_EMJUMP=1: the original per-update jumps (for comparing)
    if (off < 0) off = getenv("MHGU_NO_EMJUMP") && *getenv("MHGU_NO_EMJUMP") == '1';
    if (off) return 1.0f;
    uint32_t sys = LD32(G_SYSTEM);
    float s = sys ? LDF(sys + 0x68) * 0.5f : 1.0f;
    return s > 0.0f && s < 1.0f ? s : 1.0f;
}

// r0: the status block; axis 0..2; jerk: the acceleration's change per update on that axis
void emjump_pos(Cpu *c, int axis, float jerk) {
    uint32_t b = c->r[0] + 4u * (uint32_t)axis;
    float s = step_s(), c2 = s * (s - 1) * 0.5f, c3 = c2 * (s - 2) / 3.0f;
    STF(b + 0x40, LDF(b + 0x40) + s * LDF(b + 0x10) + c2 * LDF(b + 0x20) + c3 * jerk);
}

void emjump_vel(Cpu *c, int axis, float jerk) {
    uint32_t b = c->r[0] + 4u * (uint32_t)axis;
    float s = step_s();
    STF(b + 0x10, LDF(b + 0x10) + s * LDF(b + 0x20) + s * (s - 1) * 0.5f * jerk);
}

void emjump_acc(Cpu *c, int axis, float jerk) {
    uint32_t b = c->r[0] + 4u * (uint32_t)axis;
    STF(b + 0x20, LDF(b + 0x20) + step_s() * jerk);
}

// Plesioth's hop out of the water (em010, action 6:14): launched from under the water (vertical speed +0x14 = 144,
// gravity +0x24 = -6 a frame), each update it moves with 0x27d7c4 (pos += v t + a t^2 / 2, v += a t; t its step,
// monster +0x1c) and is lifted to the ground (0x2bf0f4, where that move ends: below the ground's height, status +0x5b4
// and a term, it is set there and returns 1; the hop's own code, 0xf69f78, ignores that while it still rises). The
// first move from under the water ends below the ground, so the arc starts from the ground one update into the hop:
// 2 frames at 30 fps, with the speed those 2 frames left (132), 1 frame at 60 (138): it peaked 2009 at 30 fps and
// 2144 at 60 (landing the same). Here, while less than 2 frames of the hop have gone by, the lift leaves the monster
// as far under the ground as the arc still rises by frame 2 (or where the move left it, when that is higher), so it
// is where the 30 fps game has it at frame 2 (at the ground, speed 132), and on the 30 fps arc from there.
// The frames since the launch: the first call of a hop is one step into it; a call whose speed isn't the last one
// plus a t is a new hop. MHGU_NO_EMJUMP=1: the original; MHGU_LOG_EMJUMP=1: each lift in the first 2 frames.
#include <math.h>

#define FN_GROUND    0x2bf0f4u  // (monster, s0): the monster's height kept at or above the ground; 1 when lifted
#define LR_HOP_MOVE  0xf69f78u  // the hop's update, after its move (0x27d7c4 ends in a tail call of FN_GROUND)
#define EN_STATUS    0x1428u    // monster: its status block (+0x14 vertical speed, +0x24 gravity, +0x44 height)
#define HOP_SLOTS    4

static struct { uint32_t st; float t, v; } g_hop[HOP_SLOTS];  // hops seen: status block, frames into it, last speed
static int g_hop_log;

static void ground(Cpu *c) {
    uint32_t en = c->r[0];
    if (c->r[14] != LR_HOP_MOVE) { fnhook_call_original(c, FN_GROUND); return; }
    uint32_t st = LD32(en + EN_STATUS);
    float step = LDF(en + 0x1cu), v = LDF(st + 0x14), a = LDF(st + 0x24), y0 = LDF(st + 0x44);
    int k = 0;
    while (k < HOP_SLOTS - 1 && g_hop[k].st && g_hop[k].st != st) k++;
    bool cont = g_hop[k].st == st && fabsf(v - (g_hop[k].v + a * step)) <= 0.001f + 0.01f * fabsf(a * step);
    float t = cont ? g_hop[k].t + step : step;
    g_hop[k].st = st, g_hop[k].t = t, g_hop[k].v = v;
    fnhook_call_original(c, FN_GROUND);
    if (c->r[0] != 1 || !(step > 0.0f && step < 2.0f) || t >= 2.0f - 0.01f || !(v > 0.0f)) return;
    float y = LDF(st + 0x44), left = 2.0f - t, rise = v * left + 0.5f * a * left * left;  // (the arc to frame 2)
    if (!(rise > 0.0f)) return;
    float y1 = y0 + rise <= y ? y - rise : y0;
    if (g_hop_log) LOG("[emjump] hop %08x: %.2f frames in, %.1f lifted to %.1f, left at %.1f (rises %.1f by frame 2)\n", st,
                       (double)t, (double)y0, (double)y, (double)y1, (double)rise);
    STF(st + 0x44, y1);
}

// Seltas Queen hauled up by Seltas (em069, action 7:58: the lift before he drops her on a hunter, as when he bails her
// out of a pitfall trap). Each update its sub-state 1 (0x1198be4) sets the velocity afresh to k x d (k from the motion,
// 1 here; d at status +0x20, its y 5, kept as the acceleration too) and moves once with 0x27d718 (pos += v t + a t^2 / 2,
// v += a t; t the step, monster +0x1c). With the velocity reset every update the a t^2 / 2 term doesn't add up to the
// same arc at other steps: 5 + 2.5 t units of height a 60 fps frame, 10 at 30 fps (600 a second) and 5.6 at 240 (338).
// She rose ~450 less over the 1.4 s lift at 240 fps, so the drop that follows (7:51, 0x1197e28: falls, lands at the
// ground via 0x2bf178) started that much lower: from a pitfall trap hardly out of it, so she landed at once. Here,
// for that one move, the acceleration counts as a x 2 / t (its term a t, and v += 2a, as at 30 fps), then is put back.
#define FN_MOVE      0x27d718u  // (monster): one update's move from the status block's velocity and acceleration
#define LR_LIFT_MOVE 0x1198c44u // Seltas Queen 7:58's update, after its move

static void lift_move(Cpu *c) {
    uint32_t en = c->r[0];
    float t = LDF(en + 0x1cu);
    if (c->r[14] != LR_LIFT_MOVE || !(t > 0.0f && t < 2.0f)) { fnhook_call_original(c, FN_MOVE); return; }
    uint32_t st = LD32(en + EN_STATUS);
    float a[3], s = 2.0f / t;
    for (int k = 0; k < 3; k++) a[k] = LDF(st + 0x20u + 4u * k), STF(st + 0x20u + 4u * k, a[k] * s);
    fnhook_call_original(c, FN_MOVE);
    for (int k = 0; k < 3; k++) STF(st + 0x20u + 4u * k, a[k]);
}

void emjump_init(void) {
    if (getenv("MHGU_NO_EMJUMP") && *getenv("MHGU_NO_EMJUMP") == '1') return;
    g_hop_log = getenv("MHGU_LOG_EMJUMP") && *getenv("MHGU_LOG_EMJUMP") == '1';
    fnhook_set(FN_GROUND, hle_register("emjump:ground", ground));
    fnhook_set(FN_MOVE, hle_register("emjump:lift_move", lift_move));
}

// Akantor's tail swipe uses a quarter-turn divided by motion length on every update, without the frame step.
// Scale that per-update turn by step / 2 and carry the fractional part per monster so the total matches 30 fps.
static bool emturn_disabled(void) {
    static int disabled = -1;
    if (disabled < 0) disabled = getenv("MHGU_NO_EMTURN") && *getenv("MHGU_NO_EMTURN") == '1';
    return disabled != 0;
}
static float emturn_carry(uint32_t en, float add, bool keep) {
    static struct { uint32_t en; float frac; } slots[8];
    static unsigned next;
    int i = 0;
    while (i < 8 && slots[i].en != en) i++;
    if (i == 8) {
        if (!keep) return add;
        i = (int)(next++ & 7u);
        slots[i].en = en;
        slots[i].frac = 0.0f;
    }
    float value = add + slots[i].frac;
    slots[i].frac = keep ? value - truncf(value) : 0.0f;
    return value;
}
float emturn_per_update(uint32_t en, float numerator, float denominator) {
    float q = numerator / denominator;
    float half_step = LDF(en + 0x1cu) * 0.5f;
    if (emturn_disabled() || !(half_step > 0.0f && half_step < 1.0f))
        return emturn_carry(en, q, false);
    return emturn_carry(en, q * half_step, true);
}

// [Graphics] FixWalkCycle: the known village walking motion's uneven root-motion keys make the hunter lurch once a stride.
// Modify only the exact original key track; modded or otherwise changed tracks are left untouched.
#define FN_LMT_LOAD 0xd49e78u
#define LMT_DATA    0x64u
#define LMT_MAGIC   0x00544d4cu
#define LMT_TRACK   0x24u
#define WALK_MOTION 2
#define WALK_SIZE   240u
#define WALK_F0     96
#define WALK_F1     110
#define WALK_HASH   0xd2488a6a996a7ab8ull
#define WALK_FIXED  0x74c8c2d855449497ull
static uint64_t walk_fnv1a(const uint8_t *p, size_t n, uint64_t h) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t walk_track_hash(uint32_t keys, uint32_t bounds) {
    return walk_fnv1a(G2H(bounds), 32, walk_fnv1a(G2H(keys), WALK_SIZE, 0xcbf29ce484222325ull));
}
static bool walk_even_keys(uint32_t keys, uint32_t bounds) {
    float mult[3], add[3];
    for (int axis = 0; axis < 3; axis++)
        mult[axis] = LDF(bounds + 4u * (uint32_t)axis), add[axis] = LDF(bounds + 16u + 4u * (uint32_t)axis);
    int count = (int)(WALK_SIZE / 8), k0 = -1, k1 = -1, frame = 0;
    int frames[WALK_SIZE / 8];
    for (int k = 0; k < count; k++) {
        frames[k] = frame;
        if (frame == WALK_F0) k0 = k;
        if (frame == WALK_F1) k1 = k;
        frame += LD16(keys + 8u * (uint32_t)k + 6u);
    }
    if (k0 < 0 || k1 <= k0) return false;
    for (int k = k0 + 1; k < k1; k++) {
        double t = (double)(frames[k] - WALK_F0) / (WALK_F1 - WALK_F0);
        for (int axis = 0; axis < 3; axis++) {
            if (mult[axis] == 0.0f) continue;
            double v0 = add[axis] + mult[axis] * LD16(keys + 8u * (uint32_t)k0 + 2u * (uint32_t)axis) / 65535.0;
            double v1 = add[axis] + mult[axis] * LD16(keys + 8u * (uint32_t)k1 + 2u * (uint32_t)axis) / 65535.0;
            long value = lrint(((v0 + (v1 - v0) * t) - add[axis]) / mult[axis] * 65535.0);
            ST16(keys + 8u * (uint32_t)k + 2u * (uint32_t)axis,
                 value < 0 ? 0 : value > 65535 ? 65535 : value);
        }
    }
    return true;
}
static void walk_fix_lmt(uint32_t lmt) {
    if (lmt < 0x1000u || LD32(lmt) != LMT_MAGIC || LD16(lmt + 4u) != 67 || LD16(lmt + 6u) <= WALK_MOTION) return;
    uint32_t motion = LD32(lmt + 8u + 4u * WALK_MOTION);
    if (motion < 0x1000u) return;
    uint32_t tracks = LD32(motion), ntracks = LD32(motion + 4u);
    for (uint32_t i = 0; i < ntracks && tracks >= 0x1000u; i++) {
        uint32_t entry = tracks + i * LMT_TRACK;
        uint8_t codec = LD8(entry), usage = LD8(entry + 1u), bone = LD8(entry + 3u);
        if (bone != 255 || (usage != 1 && usage != 4)) continue;
        uint32_t keys = LD32(entry + 0x0cu), bounds = LD32(entry + 0x20u);
        if (codec != 4 || LD32(entry + 8u) != WALK_SIZE || keys < 0x1000u || bounds < 0x1000u) return;
        if (walk_track_hash(keys, bounds) != WALK_HASH) return;
        uint8_t before[WALK_SIZE];
        memcpy(before, G2H(keys), WALK_SIZE);
        if (!walk_even_keys(keys, bounds) || walk_track_hash(keys, bounds) != WALK_FIXED) {
            memcpy(G2H(keys), before, WALK_SIZE);
            LOG("[walkcycle] fix did not match the verified data; original keys restored\n");
            return;
        }
        LOG("[walkcycle] village walking root-motion keys corrected in memory\n");
        return;
    }
}
static void walk_lmt_load(Cpu *c) {
    uint32_t self = c->r[0];
    fnhook_call_original(c, FN_LMT_LOAD);
    if (c->r[0]) walk_fix_lmt(LD32(self + LMT_DATA));
}
void walkcycle_init(void) {
    if (g_config.fix_walk_cycle) fnhook_set(FN_LMT_LOAD, hle_register("walkcycle:lmt_load", walk_lmt_load));
}
