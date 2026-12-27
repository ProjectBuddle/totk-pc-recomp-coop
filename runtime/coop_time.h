// Who may slow or stop the world in co-op: the rules alone, with no reads of the game, so tests/coop_units.c runs them without it.
// coop_time.c feeds them.
//
// The game slows itself through a table of step rates: one rate for each (what is slowed, cause). Every frame the lowest rate of the
// causes that are asked for becomes each slot's target (main+0x3e69d0) and the current rate eases towards it (main+0x3e67f0). Each
// player's game does that for itself, so one player's bow in mid-air slows the things their game simulates for everybody. The rules:
//   - alone in a session the game keeps its own slow motion;
//   - with others there, the world is slowed only by an event's slow motion, and only while every connected player is in that scene;
//   - Link keeps the short stops of a hit (0.1 for a few frames). Being slow in a world that is not would only get him hit, so no other
//     cause slows him; behind a bow in mid-air his body alone falls as slowly as it would have (ct_falls_slowly).
#pragma once
#include <math.h>
#include <stdint.h>

// The table's causes, by number (System/CombinationDataTableData/Default_engine__framework__SpStepRateConfig, 1.4.3)
enum {
    CT_HITSTOP, CT_GUARD, CT_BOW, CT_PREAVOID, CT_AVOID, CT_AVOIDATTACK, CT_SCOPE, CT_EVENT1, CT_EVENT2, CT_EVENT3, CT_EVENT4,
    CT_RECALL, CT_GANONDORF, CT_DRAGON, CT_RAUMI, CT_THINFILM, CT_SHATTERED,
    CT_CAUSES
};
// Its rows: what is slowed
enum { CT_WORLD, CT_LINK, CT_CAMERA, CT_DEATH, CT_POUCH, CT_CLOTH, CT_SLOTS };

static inline const char *ct_name(int cause) {
    static const char *const n[CT_CAUSES] = {"HitStop", "Guard", "Bow", "PreAvoid", "Avoid", "AvoidAttack", "Scope", "EventSlow1", "EventSlow2",
        "EventSlow3", "EventSlow4", "ReverseRecorder", "GanondorfAvoid", "DragonDarkness", "RaumiGuard", "ThinFilmBoardHit", "Shattered"};
    return cause >= 0 && cause < CT_CAUSES ? n[cause] : "none";
}

// May this cause slow the world? others: how many other players are here; shared: all of them are in the scene this player is in.
static inline int ct_world_may_slow(int cause, int others, int shared) {
    return others <= 0 || (shared && cause >= CT_EVENT1 && cause <= CT_EVENT4);
}
static inline int ct_link_may_slow(int cause, int others, int shared) {
    return ct_world_may_slow(cause, others, shared) || cause == CT_HITSTOP || cause == CT_GUARD || cause == CT_SHATTERED;
}
static inline int ct_may_slow(int slot, int cause, int others, int shared) {
    return slot == CT_WORLD || slot == CT_DEATH ? ct_world_may_slow(cause, others, shared)
         : slot == CT_LINK ? ct_link_may_slow(cause, others, shared) : 1;   // the camera, the pouch and cloth are this player's picture alone
}

typedef struct { int cause; float rate[CT_SLOTS]; } CtCause;   // a cause asked for this frame, with its column of the table
// The target of a slot: the lowest rate of the causes that may slow it, 1 with none (as main+0x3e69d0, which starts from 1 and leaves
// out what is not above 0). *cause: the one it comes from, -1 none.
static inline float ct_target(const CtCause *on, int n, int slot, int others, int shared, int *cause) {
    float r = 1;
    if (cause) *cause = -1;
    for (int i = 0; i < n; i++)
        if (on[i].rate[slot] > 0 && on[i].rate[slot] < r && ct_may_slow(slot, on[i].cause, others, shared)) {
            r = on[i].rate[slot];
            if (cause) *cause = on[i].cause;
        }
    return r;
}

// One frame of main+0x3e67f0's easing: down at once, up by doubling (raw: this frame's step in 30ths of a second), at least 0.01.
static inline float ct_ease(float cur, float target, float raw) {
    if (!(target > cur)) return target == target ? target : cur;   // NaN: nothing to do
    float d = raw * cur;
    cur += d > 0.01f ? d : 0.01f;
    return cur < target ? cur : target;
}

// In this state of Link's own slow motion (its cause, CT_CAUSES none) his fall was slow only because the whole world was: rate is what the world
// would have had. A dodge and a flurry rush are not among them: the game makes his body up for the slow step there.
static inline int ct_falls_slowly(int state, float rate) { return (state == CT_BOW || state == CT_SCOPE) && rate > 0 && rate < 1; }
