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
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "cfg.h"
#include "coop_game.h"
#include "coop_time.h"
#include "host.h"
#include "platform/platform.h"

static _Atomic float g_would = 1;   // the world's rate as it would be without the others (Link's own state goes by it)
static int32_t g_act;          // atomic: with others here and the switch on, the world's rate is not that one
static int32_t g_others = -1, g_shared;   // atomics: the other players here, -1 no session; all of them are in this player's scene (coop.c, once a frame)

void coop_time_people(int others, int shared) {
    __atomic_store_n(&g_others, others, __ATOMIC_RELAXED);
    __atomic_store_n(&g_shared, shared, __ATOMIC_RELAXED);
}
int coop_time_others(void) { int n = __atomic_load_n(&g_others, __ATOMIC_RELAXED); return n > 0 ? n : 0; }

// TOTK_COOP_WORLD_TIME=0: every player's slow motion and time stops as the game has them (for comparisons). Read once.
int coop_time_on(void) {
    static int32_t on = -1;
    int32_t v = __atomic_load_n(&on, __ATOMIC_RELAXED);
    if (v < 0) {
        const char *e = cfg_get("TOTK_COOP_WORLD_TIME");
        __atomic_store_n(&on, v = !(e && *e == '0'), __ATOMIC_RELAXED);
        rt_log("coop: time: one player's slow motion %s", v ? "leaves the world alone while others are here" : "slows this game's world (TOTK_COOP_WORLD_TIME=0)");
    }
    return v;
}

// Guest memory is the host's own, as everywhere in the co-op code
static uint32_t u32_of(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static float f32_of(uint64_t a) { float v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static void f32_to(uint64_t a, float v) {
    mem_thaw(a, 4);   // the runtime write-protects quiet regions (host.h)
    memcpy((void *)(uintptr_t)a, &v, 4);
}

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
// And two for each slow motion the world was kept out of.
static void log_kept(int kept, float rate, int cause, int others) {
    static uint64_t from;
    static int why;
    if (kept && !from) {
        from = plat_now_ms(), why = cause;
        rt_log("coop: time: %s (%.2f) leaves the world at normal speed (others here: %d)", ct_name(cause), rate, others);
    } else if (!kept && from) {
        rt_log("coop: time: %s over after %.2f s (others here: %d)", ct_name(why), (double)(plat_now_ms() - from) / 1000.0, others);
        from = 0;
    }
}

// After main+0x3e69d0: the targets are written, the rates not eased yet. With others here the world's, Link's and the beaten enemies' targets
// are worked out again from the causes that count now. The causes stay asked for: Link's own state and the flurry rush live by them.
// Somebody joining or leaving in the middle changes the targets alone, and the game's easing does the rest.
void coop_time_targets(uint64_t t, const CtCause *on, int n) {
    int others = coop_time_others(), shared = __atomic_load_n(&g_shared, __ATOMIC_RELAXED), cause = -1, game_cause = -1;
    int act = others > 0 && coop_time_on();
    float game = ct_target(on, n, CT_WORLD, 0, 0, &game_cause), world = act ? ct_target(on, n, CT_WORLD, others, shared, &cause) : game;
    if (act && n > 0) {
        f32_to(t + 0xb4, world);
        f32_to(t + 0xb4 + 8 * CT_LINK, ct_target(on, n, CT_LINK, others, shared, NULL));
        f32_to(t + 0xb4 + 8 * CT_DEATH, ct_target(on, n, CT_DEATH, others, shared, NULL));
    }
    // What the world's rate would be without that: where the two are the same it starts from the real one
    float t_cur = f32_of(t + 0xb0), cur = act ? atomic_load_explicit(&g_would, memory_order_relaxed) : t_cur;
    atomic_store_explicit(&g_would, ct_ease(cur, game, f32_of(t + 0x10)), memory_order_relaxed);
    __atomic_store_n(&g_act, act, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_others, __ATOMIC_RELAXED) < 0) return;   // no session: single player's log says nothing of it
    log_rate(world < 1 ? world : f32_of(t + 0xb0) * f32_of(t + 0x130), act ? cause : game_cause, others);
    log_kept(game < world, game, game_cause, others);
}

// "The world's rate" for the code that means Link's own slow motion by it. Without the others here: the real one.
// Every function that reads T+0xb0 and T+0x130 together (31 in 1.4.3), and what it asks:
//   Link's own state, given this rate (coop_hooks.c): 0x32c33c, his slow motion (two of its three reads; the third, at 0x32c554, makes his
//     body up for a slow physics step, which there is not: the real rate); 0x4b3274, his next action; 0xcdc9a8, "is the world slow", asked by
//     his AI nodes only; 0xe2e198, how far down he looks for the ground while he falls; 0xf23d70, his target in a flurry rush.
//   the step itself, left alone: 0x3e55e0, 0x3e67f0; 0x2f1554, 0x2f1d30, 0x2f9910, 0x716ec8, 0xae2f60, which set a thread's step again after
//     another slot's; 0x1ccc08c, a component's own step.
//   an amount for each second of the world, left alone: 0x318a80, 0x781344, 0x89f290 (stamina and battery filling up again); 0xbaff64, 0xd30a78,
//     0xd8d738, 0x1bd0fdc, 0x1bd10f0, 0x1bd1154, 0x1bd1200, 0x1fa4ca8, 0x1fa4e44, 0x1fa4ed4, 0x1fa4fec, 0x1fa5178 (what an action costs).
//   the picture, left alone: 0x6c7868, a byte "the rate is not 1".
//   not the time object (another object with the same offsets): 0x2a6ed0, 0x1c03ce4.
float coop_time_rate(void) {
    uint64_t t = 0;
    memcpy(&t, (const void *)(uintptr_t)0x7003ada848ull, 8);
    if (!t) return 1;
    return (__atomic_load_n(&g_act, __ATOMIC_ACQUIRE) ? atomic_load_explicit(&g_would, memory_order_relaxed) : f32_of(t + 0xb0)) * f32_of(t + 0x130);
}

// Link's slow fall behind a bow (or the scope) in mid-air. The game has it only because the whole physics step is slow then. Here his body
// alone gets it, through the game's own factor on a body: motion object + 0x20 -> +0x2ec, the word main+0x298fc6c writes (the slow motion state
// calls that itself, main+0x32c540..0x32c57c, by this same way to Link's body). The last of the body's controllers (main+0x614084) takes the
// factor for one step: his velocity and his fall limit times it. It keeps the factor in +0x2f0, by which the next step gets the full velocity back,
// so he falls as he would in the slow world (2.2 m/s where he fell 44, seen in play) and at his own speed again as soon as this stops.
// Nothing has to be put back. Called where Link's state 0x32c33c asks whether his slow motion goes on. s: that state's component: +0x18 Link,
// +0x1324 the cause he is in.
static uint64_t at(uint64_t a, uint64_t off) {
    uint64_t v = 0;
    if (a) memcpy(&v, (const void *)(uintptr_t)(a + off), 8);
    return v;
}
void coop_time_link(uint64_t s, float rate) {
    if (!__atomic_load_n(&g_act, __ATOMIC_ACQUIRE) || !ct_falls_slowly((int)u32_of(s + 0x1324), rate)) return;
    uint64_t body = at(at(at(at(at(at(at(s, 0x18), 0x228), 0x50), 0x20), 0x10), 0x8), 0x20);
    if (body) f32_to(body + 0x2ec, rate);
}
