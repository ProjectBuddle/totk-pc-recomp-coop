// Ultrahand builds in co-op: the decisions, apart from the code that reads the game for them (coop_glue.inc, coop_phys2.inc), so
// tests/coop_units.c can hold them to it. Nothing here reads the game, takes a lock or keeps state of its own.
//
//  - A bond (one glue joint) is known by the two parts' keys and their body indices, and carries a version: every glue and every
//    unglue makes a higher one, and the newest wins in every game. Two made at the same moment: the lower player id's. A removed bond
//    stays in the table as removed, so a late or repeated "glued" cannot bring it back.
//  - A hold names the one part a player grips (or, for Recall and a steering stick, the part they started on), and since when.
//    The times are on one clock (CbClock), so every game compares the same numbers and finds the same winner.
//  - A build (parts joined by bonds) with holds on it is moved by one player: the first who took hold; within CB_TIE_S of each other
//    the lower id. Another Ultrahand hold on another part of it only waits for that part to be shaken off (CB_DETACH: taken when the
//    build was already another player's; it comes after every other hold, however close the times are).
//
// Lines, all reliable ("from" is the sender, checked by the relay):
//   g + <ka> <ia> <kb> <ib> <B in A: 12 floats> <version> <author> <from> <owner>     glued ("owner": who simulates the build at rest)
//   g - <from> <n> { <ka> <ia> <kb> <ib> <version> <author> } * n                     unglued: everything one shake broke
//   g h <from> <kind> <key> <since> <x> <y> <z>                                      this player's hold; kind 0: none. x y z: the
//                                                                                    gripped point in the part's own space (metres)
//   g c <from> <to> <t0> <t1>                                                        clock: t1 = 0 asks, else the answer
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_math.h"

enum { CB_BONDS = 1024, CB_PLAYERS = 32, CB_BODY_MAX = 2, CB_UNGLUE_MAX = 32 };
#define CB_TIE_S 0.05          // two grabs this close: the lower id's
#define CB_HOLD_SAY_S 0.5      // a hold is said again this often
#define CB_HOLD_LOST_S 2.0     // a hold nobody confirmed for this long is over (a player who froze or lost the connection)
#define CB_SPLIT_S 1.0         // how long after an unglue the game's own idea of the build may still be the old one
#define CB_REACH_M 200.0f      // no two glued bodies are further apart than this

// ---- bonds
typedef struct {
    uint64_t ka, kb;       // the two parts' shared keys
    int ia, ib;            // their body indices
    float t[12];           // body B in body A (3x4 row-major)
    uint64_t ver;
    int author;            // who made this version
    int on;                // 1 glued, 0 removed
    int owner;             // who simulates the build when nobody holds it
    int label;             // the build it belongs to (cb_label)
    double at;             // when this version came (local clock)
} CbBond;
typedef struct { CbBond b[CB_BONDS]; int n, labelled; } CbTable;

static inline int cb_key_ok(uint64_t k) { return k && k != ~0ull; }
static inline int cb_newer(uint64_t v1, int a1, uint64_t v2, int a2) { return v1 > v2 || (v1 == v2 && a1 < a2); }

static inline int cb_same_pair(const CbBond *b, uint64_t ka, int ia, uint64_t kb, int ib) {
    return (b->ka == ka && b->ia == ia && b->kb == kb && b->ib == ib) || (b->ka == kb && b->ia == ib && b->kb == ka && b->ib == ia);
}
static inline CbBond *cb_find(CbTable *t, uint64_t ka, int ia, uint64_t kb, int ib) {
    for (int i = 0; i < t->n; i++) if (cb_same_pair(&t->b[i], ka, ia, kb, ib)) return &t->b[i];
    return NULL;
}
// The version for a change made here: above the one it replaces, and above anything a forgotten or restarted game could have
// said before (epoch: seconds since 1970). Games whose clocks differ still agree: the higher number wins everywhere.
// A line may glue with a version below CB_VER_MAX and unglue with one up to it: whatever anybody glued can be unglued.
#define CB_VER_MAX (1ull << 40)
// Another game's version may be this far ahead of our clock (a clock set wrong). Without a limit one line with the highest version would
// keep that pair from ever being glued again.
#define CB_VER_AHEAD (10ull * 366 * 86400)
#define CB_VER_FLOOR 1767225600ull   // 2026-01-01: a clock that lost its battery does not make everybody else's versions wrong
static inline int cb_ver_ok(uint64_t ver, uint64_t epoch) { return ver <= (epoch > CB_VER_FLOOR ? epoch : CB_VER_FLOOR) + CB_VER_AHEAD; }
static inline uint64_t cb_next_ver(const CbBond *old, uint64_t epoch) { return old && old->ver >= epoch ? old->ver + 1 : epoch; }

typedef enum { CB_FULL = -1, CB_STALE, CB_SAME, CB_NEWS } CbPut;
// A bond as another game (or this one) says it is now. *out: the table's entry, also for a stale one (what to answer with).
static inline CbPut cb_put(CbTable *t, const CbBond *in, double now, CbBond **out) {
    CbBond *b = cb_find(t, in->ka, in->ia, in->kb, in->ib);
    if (out) *out = b;
    if (b) {
        if (b->ver == in->ver && b->author == in->author) {
            if (b->on == in->on) { b->owner = in->owner; return CB_SAME; }   // (who looks after it may have changed: cb_owner_said)
            if (!b->on) return CB_STALE;   // of one version, "removed" is the last word
        } else if (!cb_newer(in->ver, in->author, b->ver, b->author)) return CB_STALE;
    } else if (t->n < CB_BONDS) b = &t->b[t->n++];
    else {   // full: the bond removed longest ago makes room
        for (int i = 0; i < t->n; i++) if (!t->b[i].on && (!b || t->b[i].at < b->at)) b = &t->b[i];
        if (!b) return CB_FULL;
    }
    *b = *in, b->at = now, t->labelled = 0;
    if (out) *out = b;
    return CB_NEWS;
}

// Every live bond gets the number of its build: bonds that share a part, directly or through others, have the same one.
static inline int cb_root(const CbTable *t, int i) { while (t->b[i].label != i) i = t->b[i].label; return i; }
static inline void cb_label(CbTable *t) {
    enum { SLOTS = 4 * CB_BONDS };   // part key -> a bond it is in; two parts a bond: never more than half full
    int16_t in[SLOTS];
    if (t->labelled) return;
    memset(in, -1, sizeof in);
    for (int i = 0; i < t->n; i++) t->b[i].label = t->b[i].on ? i : -1;
    for (int i = 0; i < t->n; i++)
        for (int side = 0; t->b[i].on && side < 2; side++) {
            uint64_t k = side ? t->b[i].kb : t->b[i].ka;
            unsigned at = (unsigned)((k * 0x9e3779b97f4a7c15ull) >> 40) % SLOTS;
            while (in[at] >= 0 && t->b[in[at]].ka != k && t->b[in[at]].kb != k) at = (at + 1) % SLOTS;
            if (in[at] < 0) { in[at] = (int16_t)i; continue; }
            int x = cb_root(t, i), y = cb_root(t, in[at]);
            if (x < y) t->b[y].label = x;
            else t->b[x].label = y;
        }
    for (int i = 0; i < t->n; i++) if (t->b[i].on) t->b[i].label = cb_root(t, i);   // (a root is the lowest of its build: done before the others)
    t->labelled = 1;
}
static inline int cb_build_of(CbTable *t, uint64_t key) {   // the build a part is glued into, -1: none
    cb_label(t);
    for (int i = 0; i < t->n; i++) if (t->b[i].on && (t->b[i].ka == key || t->b[i].kb == key)) return t->b[i].label;
    return -1;
}
static inline int cb_joined(CbTable *t, uint64_t k1, uint64_t k2) {
    if (k1 == k2) return 1;
    int b = cb_build_of(t, k1);
    return b >= 0 && b == cb_build_of(t, k2);
}
// key's own piece had a bond removed a moment ago: it came off something, whatever the game's build still says
static inline int cb_just_split(CbTable *t, uint64_t key, double now) {
    int own = cb_build_of(t, key);
    for (int i = 0; i < t->n; i++) {
        const CbBond *b = &t->b[i];
        if (b->on || now - b->at >= CB_SPLIT_S) continue;
        if (b->ka == key || b->kb == key || (own >= 0 && (cb_build_of(t, b->ka) == own || cb_build_of(t, b->kb) == own))) return 1;
    }
    return 0;
}

// ---- holds
typedef enum { CB_NONE, CB_ULTRAHAND, CB_AUTOBUILD, CB_RECALL, CB_STEER, CB_DETACH, CB_KINDS } CbKind;   // CB_DETACH: Ultrahand on a part of what another holds
typedef struct { uint64_t key; double since, heard; int kind; float grip[3]; } CbHold;   // since: shared clock, 0 not known; heard: local clock

// A hold as said (kind CB_NONE: let go). While the same part stays held the way it was, its first time stays.
static inline void cb_hold_set(CbHold *h, int kind, uint64_t key, double since, double now) {
    if (kind == CB_NONE) { memset(h, 0, sizeof *h); return; }
    if (h->kind != kind || h->key != key || h->since == 0) h->since = since;
    h->kind = kind, h->key = key, h->heard = now;
}
// Another player's hold as their line says it. Since when is their own word each time: their clock may have been set right meanwhile.
static inline void cb_hold_heard(CbHold *h, const CbHold *in, double now) {
    if (in->kind == CB_NONE) { memset(h, 0, sizeof *h); return; }
    *h = *in, h->heard = now;
}
static inline int cb_by_hand(int kind) { return kind == CB_ULTRAHAND || kind == CB_DETACH; }
static inline int cb_hold_expire(CbHold *h, double now) {   // 1: it ended just now
    if (h->kind == CB_NONE || now - h->heard <= CB_HOLD_LOST_S) return 0;
    memset(h, 0, sizeof *h);
    return 1;
}
// Which of the players in the set (bit per id) took hold first. A detaching hold comes after all others, a time nobody knows yet after
// every known one (it becomes "now" when it is known, which is later too: the winner stays the same).
static inline int cb_first(const CbHold h[CB_PLAYERS], uint32_t set) {
    uint32_t firm = 0;
    double first = 0;
    for (int i = 0; i < CB_PLAYERS; i++) if ((set >> i & 1) && h[i].kind != CB_DETACH) firm |= 1u << i;
    if (firm) set = firm;
    for (int i = 0; i < CB_PLAYERS; i++)
        if ((set >> i & 1) && h[i].since > 0 && (first == 0 || h[i].since < first)) first = h[i].since;
    for (int i = 0; i < CB_PLAYERS; i++)
        if ((set >> i & 1) && (first == 0 || (h[i].since > 0 && h[i].since <= first + CB_TIE_S))) return i;
    return -1;
}
// joined: bit per player whose hold is on the same build as the part asked about (cb_holders, plus what only the game knows)
static inline uint32_t cb_holders(CbTable *t, const CbHold h[CB_PLAYERS], uint64_t key) {
    uint32_t set = 0;
    for (int i = 0; i < CB_PLAYERS; i++) if (h[i].kind != CB_NONE && cb_joined(t, h[i].key, key)) set |= 1u << i;
    return set;
}
// This game's player was id was and is id now since a new session: the bonds it looked after stay its own. What an earlier player with its
// new id looked after does not become its own by that: those get the id that is free now, and whoever has the build says so, or takes it over
// when nobody does.
static inline void cb_new_id(CbTable *t, int was, int now) {
    for (int i = 0; was >= 0 && was != now && i < t->n; i++)
        t->b[i].owner = t->b[i].owner == was ? now : t->b[i].owner == now ? was : t->b[i].owner;
}

typedef enum { CB_GRAB_NO, CB_GRAB_YES, CB_GRAB_DETACH } CbGrab;
// May player me take hold of key with Ultrahand, when these others hold something of its build?
static inline CbGrab cb_may_grab(const CbHold h[CB_PLAYERS], uint32_t joined, int me, uint64_t key) {
    joined &= ~(1u << me);
    if (!joined) return CB_GRAB_YES;
    for (int i = 0; i < CB_PLAYERS; i++) if ((joined >> i & 1) && h[i].key == key) return CB_GRAB_NO;   // that very part is in a hand
    int w = cb_first(h, joined);
    return cb_by_hand(h[w].kind) ? CB_GRAB_DETACH : CB_GRAB_NO;
}
typedef enum { CB_ROLE_NONE, CB_ROLE_MOVES, CB_ROLE_WAITS, CB_ROLE_LOSES } CbRole;
// What player me's own hold is worth now: it moves the build; it waits on a part of another's (rule 4: no effect on the motion);
// or it lost the part to another player and has to end.
static inline CbRole cb_role(const CbHold h[CB_PLAYERS], uint32_t joined, int me) {
    if (h[me].kind == CB_NONE) return CB_ROLE_NONE;
    joined |= 1u << me;
    int w = cb_first(h, joined);
    if (w == me) return CB_ROLE_MOVES;
    if (!cb_by_hand(h[me].kind) || !cb_by_hand(h[w].kind)) return CB_ROLE_LOSES;
    uint32_t same = 0;
    for (int i = 0; i < CB_PLAYERS; i++) if ((joined >> i & 1) && h[i].key == h[me].key) same |= 1u << i;
    return cb_first(h, same) == me ? CB_ROLE_WAITS : CB_ROLE_LOSES;
}
// Who simulates a piece: the player whose hold moves it, else who broke it off or glued it last.
static inline int cb_owner(const CbHold h[CB_PLAYERS], uint32_t joined, int last) { return joined ? cb_first(h, joined) : last; }
// A bond is said again by another game with player said as the one who looks after the build at rest; here it was player was. Theirs
// counts (this game may have missed the change), except where this game does look after it (mine) and has the lower id: two took over
// at once, and the other hears it from us.
static inline int cb_owner_said(int was, int said, int me, int mine) { return mine && was == me && me < said ? me : said; }

// ---- whose pose lines to follow for one thing
// cur: the player followed now (-1 none), silent: s since their last line, cur_held/held: they say they hold it; mover: the player
// whose hold moves it by everybody's holds (cb_first), -1 nobody. One order for any number of senders: the mover, one who holds it,
// the lower id.
static inline int cb_follow(int cur, double silent, int cur_held, int id, int held, int mover) {
    if (cur < 0 || cur == id) return 1;
    if (silent > 0.25) return 1;             // they stopped: a handover
    if (mover >= 0 && (id == mover || cur == mover)) return id == mover;
    if (!cur_held != !held) return held != 0;
    return id < cur;
}
// Where a thing lies is said when it comes to rest, and again when a player joins ("y s"). Is that word taken over what this game knows?
// mine, theirs: 1 moved or followed there in this session, 0 left from an earlier one (or by a player who left), -1 nothing known.
static inline int cb_said_again(int mine, int me, int theirs, int id) { return theirs > mine || (theirs == mine && id < me); }

// Player id says their game's own of a thing died or is given up ("y e"): is it theirs to end here? cur, silent, mover: as above; mine:
// this game (player me) looks after it, or did last. What this game holds or moves is not killed by another's word, late or false. A
// thing nobody moves any more (at rest, no longer followed) is ended by whoever still looks after it.
static inline int cb_may_end(int cur, double silent, int mover, int mine, int me, int id) {
    if (mover >= 0) return mover == id;
    if (mine) return cur == id && id < me;   // both move it: the lower id's it is
    return cur < 0 || cur == id || silent > 0.25;
}

// ---- one clock for all. off: add to the local clock.
// The first game of a session starts it; every other takes it over from one that has it, and keeps it when that one leaves. The lowest
// id that has it is the one the others compare with (their clocks drift). A player who joins with the lowest id has none yet and does
// not answer: nobody's times change when players come and go.
#define CB_CLOCK_WAIT_S 2.0    // nobody answered for this long: there is no clock yet, the lowest id starts it
#define CB_TIME_MAX 1e12       // no time on a line is later than this (s)
typedef struct { double off, rtt, at, from; int ref, have; } CbClock;   // from: since when it has been asked for
static inline double cb_clock_now(const CbClock *c, double now) { return c->have ? now + c->off : 0; }   // 0: not known yet
static inline void cb_clock_start(CbClock *c, int me, int host, int lowest, double now) {
    if (c->have) return;
    if (!c->from) c->from = now;
    if (host || (lowest && now - c->from >= CB_CLOCK_WAIT_S)) c->have = 1, c->off = c->rtt = 0, c->at = now, c->ref = me;
}
// Asked at t0, their clock said t1. Returns how far the shared time jumped here (cb_hold_shift).
static inline double cb_clock_answer(CbClock *c, int ref, double t0, double t1, double now) {
    double rtt = now - t0, was = c->off;
    int had = c->have;
    if (!(rtt >= 0 && rtt < 5) || !isfinite(t1)) return 0;
    if (!c->have || c->ref != ref || rtt <= c->rtt * 1.2 || now - c->at > 60)   // the quickest answers are the truest
        c->off = t1 + rtt / 2 - now, c->rtt = rtt, c->at = now, c->ref = ref, c->have = 1;
    return had ? c->off - was : 0;
}
// The shared time was set right by more than the clocks' noise: this game's own hold began at the same moment on the new time. 1: say it.
static inline int cb_hold_shift(CbHold *h, double jump) {
    if (h->kind == CB_NONE || h->since <= 0 || fabs(jump) <= CB_TIE_S) return 0;
    h->since = h->since + jump > 0.001 ? h->since + jump : 0.001;
    return 1;
}

// ---- making the joints
typedef enum { CB_PART_HERE, CB_PART_SCENERY, CB_PART_AWAY } CbPart;   // live; there but asleep (no actor); not loaded
typedef struct { double next; int tries, woken; } CbTry;
typedef enum { CB_DO_WAIT, CB_DO_WAKE, CB_DO_MAKE } CbDo;
static inline double cb_backoff(int tries) { return tries < 5 ? 0.25 * (1 << tries) : 8.0; }   // 0.25 0.5 1 2 4 8 8 ...
// The next step for a bond that has no joint here. It is never given up: a part may load an hour later.
static inline CbDo cb_make_step(CbTry *t, CbPart a, CbPart b, double now) {
    if (a == CB_PART_AWAY || b == CB_PART_AWAY) { memset(t, 0, sizeof *t); return CB_DO_WAIT; }   // looked up again next time, nothing asked
    int here = a == CB_PART_HERE && b == CB_PART_HERE;
    if (here && t->woken) memset(t, 0, sizeof *t);   // awake now: the wait was for that
    if (now < t->next) return CB_DO_WAIT;
    t->next = now + cb_backoff(t->tries), t->tries++, t->woken = !here;
    return here ? CB_DO_MAKE : CB_DO_WAKE;
}
// A joint went away here: did somebody break it, or did its parts only unload?
// how: 1 the game's own shake-off or joint removal message; 0 only seen destroyed. leaving: a part is being deleted or is gone.
// died: a part was destroyed (its death was asked for). age: s since the joint went.
typedef enum { CB_GONE_LATER, CB_GONE_BROKEN, CB_GONE_UNLOADED } CbGone;
static inline CbGone cb_joint_gone(int how, int leaving, int died, int map_change, double age) {
    if (died) return CB_GONE_BROKEN;
    if (leaving || map_change) return CB_GONE_UNLOADED;
    if (how) return CB_GONE_BROKEN;
    return age < 0.25 ? CB_GONE_LATER : CB_GONE_BROKEN;   // an unload takes the joint first and the parts a few frames later
}

// ---- moving a followed copy
#define CB_PULL_S 0.1f        // what it is off closes in about this long
#define CB_PULL_MPS 12.0f
#define CB_SPIN_MAX 18.0f     // rad/s
static inline void cb_turn(const float a[4], const float b[4], float w[3]) {   // the rotation from a to b, axis * angle
    const float inv[4] = {-a[0], -a[1], -a[2], a[3]};
    float e[4];
    quat_mul(b, inv, e);
    float sg = e[3] < 0 ? -1.0f : 1.0f, s = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
    float k = s < 1e-6f ? 2.0f * sg : 2.0f * atan2f(s, e[3] * sg) / s * sg;
    for (int i = 0; i < 3; i++) w[i] = e[i] * k;
}
// The velocities that take a copy at (cp, cq) along with its owner's: from (p0, q0) where it is to be now, to (p1, q1) one step on, and
// what it is off closed in CB_PULL_S. The place and the turn close at the same rate: for the parts of one build, all off by the same
// small rigid motion, that is one rigid motion again, so they do not pull at their joints. *pull: how much of the closing fits the
// limits (1 all of it); every part of a build is then given the least of its parts'.
typedef struct { float v[3], w[3], ev[3], ew[3]; float fits; } CbDrive;
static inline float cb_len(const float v[3]) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
static inline void cb_drive(const float p0[3], const float q0[4], const float p1[3], const float q1[4], const float cp[3], const float cq[4],
                            float dt, CbDrive *d) {
    if (!(dt >= 0.004f)) dt = 0.004f;
    float pull = dt > CB_PULL_S ? dt : CB_PULL_S;   // a long frame closes it whole, never past it
    cb_turn(q0, q1, d->w), cb_turn(cq, q0, d->ew);
    for (int k = 0; k < 3; k++) d->v[k] = (p1[k] - p0[k]) / dt, d->w[k] /= dt, d->ev[k] = (p0[k] - cp[k]) / pull, d->ew[k] /= pull;
    float m = cb_len(d->ev), s = cb_len(d->ew);
    d->fits = 1;
    if (m > CB_PULL_MPS) d->fits = CB_PULL_MPS / m;
    if (s * d->fits > CB_SPIN_MAX) d->fits = CB_SPIN_MAX / s;
}
static inline void cb_drive_out(const CbDrive *d, float fits, float v[3], float w[3]) {
    for (int k = 0; k < 3; k++) v[k] = d->v[k] + d->ev[k] * fits, w[k] = d->w[k] + d->ew[k] * fits;
    float s = cb_len(w);
    if (s > CB_SPIN_MAX) for (int k = 0; k < 3; k++) w[k] *= CB_SPIN_MAX / s;
}

// ---- the lines
static inline int cb_frame_ok(const float t[12]) {   // a turn and a place within reach, nothing scaled, mirrored or not a number
    for (int i = 0; i < 12; i++) if (!isfinite(t[i])) return 0;
    for (int r = 0; r < 3; r++) {
        if (fabsf(t[r * 4 + 3]) > CB_REACH_M) return 0;
        for (int s = r; s < 3; s++) {
            float d = t[r * 4] * t[s * 4] + t[r * 4 + 1] * t[s * 4 + 1] + t[r * 4 + 2] * t[s * 4 + 2];
            if (fabsf(d - (r == s)) > 0.02f) return 0;
        }
    }
    float det = t[0] * (t[5] * t[10] - t[6] * t[9]) - t[1] * (t[4] * t[10] - t[6] * t[8]) + t[2] * (t[4] * t[9] - t[5] * t[8]);
    return det > 0;
}
// The fields of a line, each after exactly one space, whole and in range; at the first that is not, bad stays set.
typedef struct { const char *s; int bad; } CbRead;
static inline int cb_hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static inline uint64_t cb_read_num(CbRead *r, int base) {
    uint64_t v = 0;
    int n = 0, d;
    if (r->bad || *r->s != ' ') { r->bad = 1; return 0; }
    for (r->s++; (d = cb_hexval(*r->s)) >= 0 && d < base; r->s++, n++) {
        if (v > (~0ull - (unsigned)d) / (unsigned)base) { r->bad = 1; return 0; }
        v = v * (unsigned)base + (unsigned)d;
    }
    if (!n) r->bad = 1;
    return v;
}
static inline int cb_read_int(CbRead *r, int below) {   // 0..below-1
    uint64_t v = cb_read_num(r, 10);
    if (v >= (uint64_t)below) { r->bad = 1; return 0; }
    return (int)v;
}
static inline double cb_read_real(CbRead *r) {
    if (r->bad || r->s[0] != ' ' || !(r->s[1] == '-' || (r->s[1] >= '0' && r->s[1] <= '9'))) { r->bad = 1; return 0; }
    char *end;
    double v = strtod(r->s + 1, &end);
    if (end == r->s + 1 || !isfinite(v)) r->bad = 1;
    r->s = end;
    return v;
}
static inline int cb_read_end(const CbRead *r) { return !r->bad && (!*r->s || (*r->s == '\n' && !r->s[1])); }
static inline CbRead cb_read(const char *s, const char *tag) {
    size_t n = strlen(tag);
    int ok = !strncmp(s, tag, n);
    return (CbRead){ok ? s + n : s, !ok};
}
static inline int cb_id_ok(int id) { return id >= 0 && id < CB_PLAYERS; }
static inline int cb_pair_ok(uint64_t ka, int ia, uint64_t kb, int ib) {
    return cb_key_ok(ka) && cb_key_ok(kb) && ka != kb && ia >= 0 && ia <= CB_BODY_MAX && ib >= 0 && ib <= CB_BODY_MAX;
}
static inline int cb_glue_line(char *out, size_t cap, const CbBond *b, int from) {
    const float *t = b->t;
    int n = snprintf(out, cap, "g + %llx %d %llx %d %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %llu %d %d %d\n",
                     (unsigned long long)b->ka, b->ia, (unsigned long long)b->kb, b->ib, t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8],
                     t[9], t[10], t[11], (unsigned long long)b->ver, b->author, from, b->owner);
    return n > 0 && (size_t)n < cap ? n : 0;
}
static inline void cb_read_pair(CbRead *r, CbBond *b) {
    b->ka = cb_read_num(r, 16), b->ia = cb_read_int(r, CB_BODY_MAX + 1), b->kb = cb_read_num(r, 16), b->ib = cb_read_int(r, CB_BODY_MAX + 1);
}
static inline int cb_glue_parse(const char *s, CbBond *b, int *from) {
    CbRead r = cb_read(s, "g +");
    memset(b, 0, sizeof *b);
    cb_read_pair(&r, b);
    for (int i = 0; i < 12; i++) b->t[i] = (float)cb_read_real(&r);
    b->ver = cb_read_num(&r, 10), b->author = cb_read_int(&r, CB_PLAYERS), *from = cb_read_int(&r, CB_PLAYERS), b->owner = cb_read_int(&r, CB_PLAYERS);
    b->on = 1;
    return cb_read_end(&r) && b->ver && b->ver < CB_VER_MAX && cb_pair_ok(b->ka, b->ia, b->kb, b->ib) && cb_frame_ok(b->t);
}
static inline int cb_unglue_line(char *out, size_t cap, const CbBond *b, int n, int from) {
    if (n < 1 || n > CB_UNGLUE_MAX) return 0;
    int at = snprintf(out, cap, "g - %d %d", from, n);
    for (int i = 0; i < n && at > 0 && (size_t)at < cap; i++) {
        int m = snprintf(out + at, cap - (size_t)at, " %llx %d %llx %d %llu %d", (unsigned long long)b[i].ka, b[i].ia, (unsigned long long)b[i].kb,
                         b[i].ib, (unsigned long long)b[i].ver, b[i].author);
        at = m > 0 ? at + m : -1;
    }
    if (at <= 0 || (size_t)at + 2 > cap) return 0;
    out[at++] = '\n', out[at] = 0;
    return at;
}
static inline int cb_unglue_parse(const char *s, CbBond b[CB_UNGLUE_MAX], int *from) {   // how many bonds; 0: not a good line
    CbRead r = cb_read(s, "g -");
    *from = cb_read_int(&r, CB_PLAYERS);
    int n = cb_read_int(&r, CB_UNGLUE_MAX + 1);
    for (int i = 0; i < n; i++) {
        memset(&b[i], 0, sizeof b[i]);
        cb_read_pair(&r, &b[i]);
        b[i].ver = cb_read_num(&r, 10), b[i].author = cb_read_int(&r, CB_PLAYERS), b[i].owner = *from;
        if (r.bad || !cb_pair_ok(b[i].ka, b[i].ia, b[i].kb, b[i].ib) || !b[i].ver || b[i].ver > CB_VER_MAX) return 0;
    }
    return cb_read_end(&r) ? n : 0;
}
static inline int cb_hold_line(char *out, size_t cap, int from, const CbHold *h) {
    int n = snprintf(out, cap, "g h %d %d %llx %.3f %.2f %.2f %.2f\n", from, h->kind, (unsigned long long)h->key, h->since,
                     h->grip[0], h->grip[1], h->grip[2]);
    return n > 0 && (size_t)n < cap ? n : 0;
}
static inline int cb_hold_parse(const char *s, int *from, CbHold *h) {
    CbRead r = cb_read(s, "g h");
    memset(h, 0, sizeof *h);
    *from = cb_read_int(&r, CB_PLAYERS), h->kind = cb_read_int(&r, CB_KINDS), h->key = cb_read_num(&r, 16), h->since = cb_read_real(&r);
    for (int i = 0; i < 3; i++) h->grip[i] = (float)cb_read_real(&r), r.bad |= !(fabsf(h->grip[i]) <= CB_REACH_M);
    return cb_read_end(&r) && (h->kind == CB_NONE || (cb_key_ok(h->key) && h->since >= 0 && h->since < CB_TIME_MAX));
}
static inline int cb_clock_line(char *out, size_t cap, int from, int to, double t0, double t1) {
    int n = snprintf(out, cap, "g c %d %d %.4f %.4f\n", from, to, t0, t1);
    return n > 0 && (size_t)n < cap ? n : 0;
}
static inline int cb_clock_parse(const char *s, int *from, int *to, double *t0, double *t1) {
    CbRead r = cb_read(s, "g c");
    *from = cb_read_int(&r, CB_PLAYERS), *to = cb_read_int(&r, CB_PLAYERS), *t0 = cb_read_real(&r), *t1 = cb_read_real(&r);
    return cb_read_end(&r) && *t0 >= 0 && *t0 < CB_TIME_MAX && *t1 >= 0 && *t1 < CB_TIME_MAX;
}
// Who a pose line ("y <key> <time> <3> <4> <rest> <id> ...") or an end line ("y e <key> <reason> <id>") says it is from, -1: no such line
static inline int cb_pose_from(const char *s) {
    int skip = s[0] == 'y' && s[1] == ' ' ? (s[2] == 'e' && s[3] == ' ' ? 3 : s[2] == 's' && s[3] == ' ' ? 11 : 10) : -1;
    if (skip < 0) return -1;
    s += 2;
    for (int i = 0; i < skip; i++) {
        if (*s == ' ' || !*s) return -1;
        while ((unsigned char)*s > ' ') s++;   // (a tab would be one field here and two for whoever reads the line)
        if (*s++ != ' ') return -1;
    }
    int id = 0, n = 0;
    for (; *s >= '0' && *s <= '9' && n < 3; s++, n++) id = id * 10 + (*s - '0');
    return n && (!*s || *s == ' ' || *s == '\n') && cb_id_ok(id) ? id : -1;
}
// A glue string: what a holder sees between a part in the hand and one near it, before they are glued. Each end is a body and a frame in
// that body's space. "g s <from> <key a> <body a> <key b> <body b> <frame a> <frame b>", said again every CB_STRING_SAY_S while it is there
// and at once when it moved; CB_STRING_LOST_S after the last one it is gone.
#define CB_STRINGS 4
#define CB_STRING_SAY_S 0.25
#define CB_STRING_LOST_S 0.6
typedef struct { uint64_t ka, kb; int ia, ib; float a[12], b[12]; } CbString;
static inline int cb_string_line(char *out, size_t cap, int from, const CbString *s) {
    int at = snprintf(out, cap, "g s %d %llx %d %llx %d", from, (unsigned long long)s->ka, s->ia, (unsigned long long)s->kb, s->ib);
    for (int i = 0; i < 24 && at > 0 && (size_t)at < cap; i++) {
        int m = snprintf(out + at, cap - (size_t)at, " %.4f", i < 12 ? s->a[i] : s->b[i - 12]);
        at = m > 0 ? at + m : -1;
    }
    if (at <= 0 || (size_t)at + 2 > cap) return 0;
    out[at++] = '\n', out[at] = 0;
    return at;
}
static inline int cb_string_parse(const char *line, int *from, CbString *s) {
    CbRead r = cb_read(line, "g s");
    memset(s, 0, sizeof *s);
    *from = cb_read_int(&r, CB_PLAYERS);
    s->ka = cb_read_num(&r, 16), s->ia = cb_read_int(&r, CB_BODY_MAX + 1), s->kb = cb_read_num(&r, 16), s->ib = cb_read_int(&r, CB_BODY_MAX + 1);
    for (int i = 0; i < 24; i++) *(i < 12 ? &s->a[i] : &s->b[i - 12]) = (float)cb_read_real(&r);
    return cb_read_end(&r) && cb_pair_ok(s->ka, s->ia, s->kb, s->ib) && cb_frame_ok(s->a) && cb_frame_ok(s->b);
}
static inline int cb_string_same(const CbString *a, const CbString *b) { return a->ka == b->ka && a->ia == b->ia && a->kb == b->kb && a->ib == b->ib; }
static inline int cb_string_moved(const CbString *a, const CbString *b) {
    float d = 0;
    for (int i = 0; i < 12; i++) d = fmaxf(d, fmaxf(fabsf(a->a[i] - b->a[i]), fabsf(a->b[i] - b->b[i])));
    return d > 0.02f;
}
// Who a "g" line says it is from, -1: not one of ours (the relay drops a line that names another player)
static inline int cb_line_from(const char *s) {
    int from = -1, n = 0;
    if (s[0] != 'g' || s[1] != ' ') return -1;
    if (s[2] == '+') { CbBond b; return cb_glue_parse(s, &b, &from) ? from : -1; }
    if (s[2] == '-') { CbBond b[CB_UNGLUE_MAX]; return cb_unglue_parse(s, b, &from) ? from : -1; }
    if (s[2] == 'h') { CbHold h; return cb_hold_parse(s, &from, &h) ? from : -1; }
    if (s[2] == 's') { CbString g; return cb_string_parse(s, &from, &g) ? from : -1; }
    double t0, t1;
    return s[2] == 'c' && cb_clock_parse(s, &from, &n, &t0, &t1) ? from : -1;
}

// ---- how often bonds are said again: a new player gets all of them soon, a bond at rest comes round slowly
#define CB_AGAIN_S 20.0
#define CB_AGAIN_PER_S 8       // most lines a second: about 1.6 KB/s, and only while there is something to say
static inline int cb_again_due(double *next, double now, int newcomer) {   // per bond; newcomer: somebody joined since the last look
    if (newcomer && *next > now) *next = now;
    if (now < *next) return 0;
    *next = now + CB_AGAIN_S;
    return 1;
}
