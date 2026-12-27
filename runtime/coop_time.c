// One player's slow motion and time stops in co-op: what the game's step rates are, and what this game does with them. The rules are
// coop_time.h's; coop_hooks.c calls in from the game's code; coop.c says who else is here.
//
// The game's side (1.4.3, exefs main), each read in the lifted code:
//   M = [main+0x3ada838], the step rate manager: +0x8 the number of causes, +0x10 an array of 0x50-byte entries, each with flags at +0x8
//       (bit 29: asked for until cancelled, set by main+0x2b3c730; bits 20-27: asked for that many more half-steps, set by
//       main+0x2b3c794) and, from +0xc, one float for each slot (main+0x3e6e6c reads them so).
//   T = [main+0x3ada848], the time object: +0x10 this frame's real step in 30ths of a second, +0xb0 + 8 * slot the slot's rate now and,
//       4 further on, its target (NaN: nothing to do), +0x130 a rate over all of them.
//   main+0x3e67f0(T, step) is the whole game's step, once a frame from the frame function main+0x3e55e0. It has main+0x3e69d0(M, T) work
//       out the targets (its only call, main+0x3e685c): an entry counts while its flags word is above 0, before that function takes
//       this frame off its time; then every rate eases towards its target (coop_time.h ct_ease).
// The hook there runs on the game's frame thread. It takes no lock and allocates nothing; it writes a log line only when the rate leaves
// or comes back to 1.
#include <stdint.h>
#include <string.h>

#include "cfg.h"
#include "coop_game.h"
#include "coop_time.h"
#include "host.h"
#include "platform/platform.h"

static int32_t g_others, g_shared;   // atomics: the other players here; all of them are in this player's scene (coop.c, once a frame)

void coop_time_people(int others, int shared) {
    __atomic_store_n(&g_others, others, __ATOMIC_RELAXED);
    __atomic_store_n(&g_shared, shared, __ATOMIC_RELAXED);
}
int coop_time_others(void) { return __atomic_load_n(&g_others, __ATOMIC_RELAXED); }

// Guest memory is the host's own, as everywhere in the co-op code
static uint32_t u32_of(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static float f32_of(uint64_t a) { float v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }

// Which causes are asked for, before main+0x3e69d0 counts their time down. Returns their number.
int coop_time_causes(uint64_t m, CtCause on[CT_CAUSES]) {
    uint64_t at = 0;
    uint32_t n = u32_of(m + 0x8);
    memcpy(&at, (const void *)(uintptr_t)(m + 0x10), 8);
    int k = 0;
    if (!at) return 0;
    for (uint32_t i = 0; i < n && i < CT_CAUSES; i++) {
        uint64_t e = at + 0x50ull * i;
        if ((int32_t)u32_of(e + 0x8) < 1) continue;
        on[k].cause = (int)i;
        for (int s = 0; s < CT_SLOTS; s++) on[k].rate[s] = f32_of(e + 0xc + 4ull * (uint64_t)s);
        k++;
    }
    return k;
}

// Two log lines for each time the world leaves its normal speed: what and how much, then how long it took.
static void log_rate(float rate, int cause, int others) {
    static uint64_t from;
    static float low;
    static int why;
    uint64_t now = plat_now_ms();
    if (rate < 1 && !from) {
        from = now, low = rate, why = cause;
        rt_log("coop: time: the world slows to %.2f (%s, others here: %d)", rate, ct_name(cause), others);
    } else if (rate < 1) {
        if (rate < low) low = rate, why = cause;
    } else if (from) {
        rt_log("coop: time: the world is back at normal speed after %.2f s (%s, lowest %.2f, others here: %d)", (double)(now - from) / 1000.0,
               ct_name(why), low, others);
        from = 0;
    }
}

// After main+0x3e69d0: the targets are written, the rates not eased yet.
void coop_time_targets(uint64_t t, const CtCause *on, int n) {
    int others = coop_time_others(), cause = -1;
    float target = ct_target(on, n, CT_WORLD, 0, 0, &cause);
    log_rate(target < 1 ? target : f32_of(t + 0xb0) * f32_of(t + 0x130), cause, others);
}
