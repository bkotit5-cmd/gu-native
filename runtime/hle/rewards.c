// [Comforts] RewardsNoTimeLimit: hold the post-quest result countdown while the player chooses rewards.
#include <math.h>
#include <string.h>

#include "../config.h"
#include "../hle.h"

#define FN_RESULT_UPDATE 0x584848u
#define RES_STATE        0x3cu
#define RES_LEFT         0x154u
#define TIMED_STATES     (0x7cu | 0xff00u | 0x20000u)

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

static void result_update(Cpu *c) {
    static uint32_t held_state;
    static float held_at;
    uint32_t res = c->r[0];
    uint32_t state = sane(res) ? LD32(res + RES_STATE) : 0;
    if (state < 32 && ((TIMED_STATES >> state) & 1) && config_live_rewards_no_limit()) {
        float left;
        uint32_t bits = LD32(res + RES_LEFT);
        memcpy(&left, &bits, sizeof left);
        if (isfinite(left) && left > 0.0f && left < 1000.0f) {
            if (state != held_state || left > held_at + 1.0f) {
                held_at = floorf(left < 1.0f ? 1.0f : left) + 0.5f;
                if (state != held_state)
                    LOG("[rewards] no time limit: state %u countdown held at %.1f s\n", state, (double)held_at);
                held_state = state;
            }
            memcpy(&bits, &held_at, sizeof bits);
            ST32(res + RES_LEFT, bits);
        }
    } else {
        held_state = 0;
    }
    fnhook_call_original(c, FN_RESULT_UPDATE);
}

void rewards_init(void) {
    fnhook_set(FN_RESULT_UPDATE, hle_register("rewards:result_update", result_update));
}
