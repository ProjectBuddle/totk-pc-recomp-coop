// Decisions of the co-op line that need no game to be made, apart from the code that reads the game for them, so
// tests/coop_units.c can hold them to it.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// ---- a piece of gear: a thing of the world, or somebody's
// A weapon, bow or shield the map places is every player's own: taking or fusing it here changes nothing in the others' games.
static inline int rule_own_placed(const char *name) { return !strncmp(name, "Weapon_", 7); }

typedef struct {
    int fused;          // it is a fused part now (attachment state 4)
    int equip;          // its equipment component's state: 1 drawn, 2 sheathed; -1 it has none
    int owned;          // that component names Link or another player's figure as its owner, or it is a figure's gear
    int item;           // a shared item of this player's, or the display copy of another's: the item lines move those
} GearState;
// Somebody's, not a loose thing of the world: the physics sync neither sends nor drives it
static inline int rule_not_loose(const GearState *g) {
    return g->fused || g->equip == 1 || g->equip == 2 || g->owned || g->item;
}

// The line that removes a placed thing Link just fused from the other worlds ("b k", kind 3), its length; 0: nothing is sent
static inline int rule_fuse_line(char *out, size_t cap, const char *name, int by_link, uint64_t ph) {
    if (!by_link || !ph || rule_own_placed(name)) return 0;
    int n = snprintf(out, cap, "b k %llx 0 3 0 0 1\n", (unsigned long long)ph);
    return n > 0 && (size_t)n < cap ? n : 0;
}

// ---- the pieces a player's figure wore (coop_peer.inc). Every actor that left one of its three slots (swapped, put away, or
// the figure itself gone) is due for deletion a moment later, however fast one swap follows another.
typedef struct { uint64_t actor, data; uint32_t id; } ActorRef;   // an actor as the engine identifies it (coop.c actor_ref_set)
#define PIECE_LEFT_S 0.3   // the engine finishes the swap first
enum { PIECE_OLD_MAX = 16 };
typedef struct {
    ActorRef now[3];
    struct { ActorRef ref; double at; } old[PIECE_OLD_MAX];
    int n;
} PieceWatch;
static inline int rule_same_ref(const ActorRef *a, const ActorRef *b) { return a->actor == b->actor && a->id == b->id; }
// Each frame: what the slots hold (actor 0: nothing). A piece left out for want of room comes back in *spill (0/1).
static inline int rule_pieces_seen(PieceWatch *w, const ActorRef cur[3], double t, ActorRef *spill) {
    int spilled = 0;
    for (int s = 0; s < 3; s++) {
        if (w->now[s].actor && !rule_same_ref(&w->now[s], &cur[s])) {
            if (w->n == PIECE_OLD_MAX) *spill = w->old[0].ref, spilled = 1, memmove(w->old, w->old + 1, sizeof w->old[0] * (size_t)--w->n);
            w->old[w->n].ref = w->now[s], w->old[w->n++].at = t;
        }
        w->now[s] = cur[s];
    }
    return spilled;
}
// The next piece to delete, 0 none now. One that is back in a slot is worn again, not left over.
static inline int rule_piece_due(PieceWatch *w, double t, ActorRef *out) {
    for (int i = 0; i < w->n; i++) {
        int worn = 0;
        for (int s = 0; s < 3; s++) worn |= rule_same_ref(&w->old[i].ref, &w->now[s]);
        if (!worn && t - w->old[i].at < PIECE_LEFT_S) continue;
        *out = w->old[i].ref;
        w->n--;
        memmove(w->old + i, w->old + i + 1, sizeof w->old[0] * (size_t)(w->n - i));
        if (!worn) return 1;
        i--;
    }
    return 0;
}

// ---- another player's enemy follows its owner's AI (coop.c coop_ai_step)
// A form key off the line or out of the game: a plain word, nothing else is handed to the game.
static inline int rule_ai_key(const char *s) {
    size_t n = 0;
    for (; s[n]; n++)
        if (n > 46 || !((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_')) return 0;
    return n > 0;
}
// Is the copy asked for its owner's form or brain verb now? same: it is there already; fresh: the owner's just changed. A copy that
// left it by itself is asked again only after AI_DRIFT_S: it may have finished an attack a moment before its owner, and asking at
// once would start a second one.
#define AI_DRIFT_S 1.0
static inline int rule_ai_ask(int same, int fresh, double *off_since, double t) {
    if (same) { *off_since = 0; return 0; }
    if (!fresh && !*off_since) *off_since = t;
    if (!fresh && t - *off_since < AI_DRIFT_S) return 0;
    *off_since = 0;
    return 1;
}
