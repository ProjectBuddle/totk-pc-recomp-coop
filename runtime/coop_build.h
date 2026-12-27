// Ultrahand builds in co-op: the decisions, apart from the code that reads the game for them (coop_glue.inc, coop_phys2.inc), so
// tests/coop_units.c can hold them to it. Nothing here reads the game, takes a lock or keeps state of its own.
//
//  - A bond (one glue joint) is known by the two parts' keys and their body indices, and carries a version: every glue and every
//    unglue makes a higher one, and the newest wins in every game. Two made at the same moment: the lower player id's. A removed bond
//    stays in the table as removed, so a late or repeated "glued" cannot bring it back.
//  - A hold names the one part a player grips (or, for Recall and a steering stick, the part they started on), and since when.
//    The times are on one clock (CbClock), so every game compares the same numbers and finds the same winner.
//  - A build (parts joined by bonds) with holds on it is moved by one player: the first who took hold; within CB_TIE_S of each other
//    the lower id. Another Ultrahand hold on another part of it only waits for that part to be shaken off.
//
// Lines, all reliable ("from" is the sender, checked by the relay):
//   g + <ka> <ia> <kb> <ib> <B in A: 12 floats> <version> <author> <from> <owner>     glued ("owner": who simulates the build at rest)
//   g - <from> <n> { <ka> <ia> <kb> <ib> <version> <author> } * n                     unglued: everything one shake broke
//   g h <from> <kind> <key> <since>                                                  this player's hold; kind 0: none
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
static inline uint64_t cb_next_ver(const CbBond *old, uint64_t epoch) { return old && old->ver >= epoch ? old->ver + 1 : epoch; }

typedef enum { CB_FULL = -1, CB_STALE, CB_SAME, CB_NEWS } CbPut;
// A bond as another game (or this one) says it is now. *out: the table's entry, also for a stale one (what to answer with).
static inline CbPut cb_put(CbTable *t, const CbBond *in, double now, CbBond **out) {
    CbBond *b = cb_find(t, in->ka, in->ia, in->kb, in->ib);
    if (out) *out = b;
    if (b) {
        if (b->ver == in->ver && b->author == in->author) {
            if (b->on == in->on) b->owner = in->owner;
            return CB_SAME;
        }
        if (!cb_newer(in->ver, in->author, b->ver, b->author)) return CB_STALE;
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
static inline void cb_label(CbTable *t) {
    if (t->labelled) return;
    for (int i = 0; i < t->n; i++) t->b[i].label = t->b[i].on ? i : -1;
    for (int again = 1; again;) {
        again = 0;
        for (int i = 0; i < t->n; i++) {
            if (!t->b[i].on) continue;
            for (int j = i + 1; j < t->n; j++) {
                CbBond *a = &t->b[i], *b = &t->b[j];
                if (!b->on || a->label == b->label) continue;
                if (a->ka != b->ka && a->ka != b->kb && a->kb != b->ka && a->kb != b->kb) continue;
                if (a->label < b->label) b->label = a->label;
                else a->label = b->label;
                again = 1;
            }
        }
    }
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
    for (int i = 0; i < t->n; i++)
        if (!t->b[i].on && now - t->b[i].at < CB_SPLIT_S && (cb_joined(t, key, t->b[i].ka) || cb_joined(t, key, t->b[i].kb))) return 1;
    return 0;
}

// ---- holds
typedef enum { CB_NONE, CB_ULTRAHAND, CB_AUTOBUILD, CB_RECALL, CB_STEER, CB_KINDS } CbKind;
typedef struct { uint64_t key; double since, heard; int kind; } CbHold;   // since: shared clock, 0 not known; heard: local clock

// A hold as said (kind CB_NONE: let go). While the same part stays held the way it was, its first time stays.
static inline void cb_hold_set(CbHold *h, int kind, uint64_t key, double since, double now) {
    if (kind == CB_NONE) { memset(h, 0, sizeof *h); return; }
    if (h->kind != kind || h->key != key || h->since == 0) h->since = since;
    h->kind = kind, h->key = key, h->heard = now;
}
static inline int cb_hold_expire(CbHold *h, double now) {   // 1: it ended just now
    if (h->kind == CB_NONE || now - h->heard <= CB_HOLD_LOST_S) return 0;
    memset(h, 0, sizeof *h);
    return 1;
}
// Which of the players in the set (bit per id) took hold first. A time nobody knows counts as a tie with the first.
static inline int cb_first(const CbHold h[CB_PLAYERS], uint32_t set) {
    double first = 0;
    for (int i = 0; i < CB_PLAYERS; i++)
        if ((set >> i & 1) && h[i].since > 0 && (first == 0 || h[i].since < first)) first = h[i].since;
    for (int i = 0; i < CB_PLAYERS; i++)
        if ((set >> i & 1) && (h[i].since <= 0 || h[i].since <= first + CB_TIE_S)) return i;
    return -1;
}
// joined: bit per player whose hold is on the same build as the part asked about (cb_holders, plus what only the game knows)
static inline uint32_t cb_holders(CbTable *t, const CbHold h[CB_PLAYERS], uint64_t key) {
    uint32_t set = 0;
    for (int i = 0; i < CB_PLAYERS; i++) if (h[i].kind != CB_NONE && cb_joined(t, h[i].key, key)) set |= 1u << i;
    return set;
}

typedef enum { CB_GRAB_NO, CB_GRAB_YES, CB_GRAB_DETACH } CbGrab;
// May player me take hold of key with Ultrahand, when these others hold something of its build?
static inline CbGrab cb_may_grab(const CbHold h[CB_PLAYERS], uint32_t joined, int me, uint64_t key) {
    joined &= ~(1u << me);
    if (!joined) return CB_GRAB_YES;
    for (int i = 0; i < CB_PLAYERS; i++) if ((joined >> i & 1) && h[i].key == key) return CB_GRAB_NO;   // that very part is in a hand
    int w = cb_first(h, joined);
    return h[w].kind == CB_ULTRAHAND ? CB_GRAB_DETACH : CB_GRAB_NO;
}
typedef enum { CB_ROLE_NONE, CB_ROLE_MOVES, CB_ROLE_WAITS, CB_ROLE_LOSES } CbRole;
// What player me's own hold is worth now: it moves the build; it waits on a part of another's (rule 4: no effect on the motion);
// or it lost the part to another player and has to end.
static inline CbRole cb_role(const CbHold h[CB_PLAYERS], uint32_t joined, int me) {
    if (h[me].kind == CB_NONE) return CB_ROLE_NONE;
    joined |= 1u << me;
    int w = cb_first(h, joined);
    if (w == me) return CB_ROLE_MOVES;
    if (h[me].kind != CB_ULTRAHAND || h[w].kind != CB_ULTRAHAND) return CB_ROLE_LOSES;
    uint32_t same = 0;
    for (int i = 0; i < CB_PLAYERS; i++) if ((joined >> i & 1) && h[i].key == h[me].key) same |= 1u << i;
    return cb_first(h, same) == me ? CB_ROLE_WAITS : CB_ROLE_LOSES;
}
// Who simulates a piece: the player whose hold moves it, else who broke it off or glued it last.
static inline int cb_owner(const CbHold h[CB_PLAYERS], uint32_t joined, int last) { return joined ? cb_first(h, joined) : last; }

// ---- whose pose lines to follow for one thing
// cur: the player followed now (-1 none), silent: s since their last line, cur_held: they said they hold it, cur_since: since when.
static inline int cb_follow(int cur, double silent, int cur_held, double cur_since, int id, int held, double since) {
    if (cur < 0 || cur == id) return 1;
    if (silent > 0.25) return 1;             // they stopped: a handover
    if (cur_held != held) return held;
    if (held && cur_since > 0 && since > 0 && fabs(cur_since - since) > CB_TIE_S) return since < cur_since;
    return id < cur;
}

// ---- one clock for all: the lowest id's. off: add to the local clock.
typedef struct { double off, rtt, at; int ref; int have; } CbClock;
static inline void cb_clock_answer(CbClock *c, int ref, double t0, double t1, double now) {   // asked at t0, their clock said t1
    double rtt = now - t0;
    if (!(rtt >= 0 && rtt < 5) || !isfinite(t1)) return;
    if (!c->have || c->ref != ref || rtt <= c->rtt * 1.2 || now - c->at > 60)   // the quickest answers are the truest
        c->off = t1 + rtt / 2 - now, c->rtt = rtt, c->at = now, c->ref = ref, c->have = 1;
}

// ---- making the joints
typedef enum { CB_PART_HERE, CB_PART_SCENERY, CB_PART_AWAY } CbPart;   // live; there but asleep (no actor); not loaded
typedef struct { double next; int tries; } CbTry;
typedef enum { CB_DO_WAIT, CB_DO_WAKE, CB_DO_MAKE } CbDo;
static inline double cb_backoff(int tries) { return tries < 5 ? 0.25 * (1 << tries) : 8.0; }   // 0.25 0.5 1 2 4 8 8 ...
// The next step for a bond that has no joint here. It is never given up: a part may load an hour later.
static inline CbDo cb_make_step(CbTry *t, CbPart a, CbPart b, double now) {
    if (a == CB_PART_AWAY || b == CB_PART_AWAY) { t->tries = 0; return CB_DO_WAIT; }   // looked up again next time, nothing asked
    if (now < t->next) return CB_DO_WAIT;
    t->next = now + cb_backoff(t->tries), t->tries++;
    return a == CB_PART_HERE && b == CB_PART_HERE ? CB_DO_MAKE : CB_DO_WAKE;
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
    if (dt < 0.004f) dt = 0.004f;
    cb_turn(q0, q1, d->w), cb_turn(cq, q0, d->ew);
    for (int k = 0; k < 3; k++) d->v[k] = (p1[k] - p0[k]) / dt, d->w[k] /= dt, d->ev[k] = (p0[k] - cp[k]) / CB_PULL_S, d->ew[k] /= CB_PULL_S;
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
static inline int cb_glue_parse(const char *s, CbBond *b, int *from) {
    unsigned long long ka, kb, ver;
    float *t = b->t;
    memset(b, 0, sizeof *b);
    int end = 0;
    if (sscanf(s, "g + %llx %d %llx %d %f %f %f %f %f %f %f %f %f %f %f %f %llu %d %d %d%n", &ka, &b->ia, &kb, &b->ib, &t[0], &t[1], &t[2], &t[3],
               &t[4], &t[5], &t[6], &t[7], &t[8], &t[9], &t[10], &t[11], &ver, &b->author, from, &b->owner, &end) != 20) return 0;
    b->ka = ka, b->kb = kb, b->ver = ver, b->on = 1;
    return (!s[end] || s[end] == '\n') && ver && ver < 1ull << 62 && cb_pair_ok(ka, b->ia, kb, b->ib) && cb_frame_ok(t) && cb_id_ok(b->author) &&
           cb_id_ok(*from) && cb_id_ok(b->owner);
}
static inline int cb_unglue_line(char *out, size_t cap, const CbBond *b, int n, int from) {
    if (n < 1 || n > CB_UNGLUE_MAX) return 0;
    size_t at = (size_t)snprintf(out, cap, "g - %d %d", from, n);
    for (int i = 0; i < n && at < cap; i++)
        at += (size_t)snprintf(out + at, cap - at, " %llx %d %llx %d %llu %d", (unsigned long long)b[i].ka, b[i].ia, (unsigned long long)b[i].kb,
                               b[i].ib, (unsigned long long)b[i].ver, b[i].author);
    if (at + 2 > cap) return 0;
    out[at++] = '\n', out[at] = 0;
    return (int)at;
}
static inline int cb_unglue_parse(const char *s, CbBond b[CB_UNGLUE_MAX], int *from) {   // how many bonds; 0: not a good line
    int n = 0, at = 0;
    if (sscanf(s, "g - %d %d%n", from, &n, &at) != 2 || !cb_id_ok(*from) || n < 1 || n > CB_UNGLUE_MAX) return 0;
    for (int i = 0; i < n; i++) {
        unsigned long long ka, kb, ver;
        int used = 0;
        memset(&b[i], 0, sizeof b[i]);
        if (sscanf(s + at, " %llx %d %llx %d %llu %d%n", &ka, &b[i].ia, &kb, &b[i].ib, &ver, &b[i].author, &used) != 6) return 0;
        b[i].ka = ka, b[i].kb = kb, b[i].ver = ver, b[i].owner = *from, at += used;
        if (!cb_pair_ok(ka, b[i].ia, kb, b[i].ib) || !ver || ver >= 1ull << 62 || !cb_id_ok(b[i].author)) return 0;
    }
    return !s[at] || s[at] == '\n' ? n : 0;
}
static inline int cb_hold_line(char *out, size_t cap, int from, const CbHold *h) {
    int n = snprintf(out, cap, "g h %d %d %llx %.3f\n", from, h->kind, (unsigned long long)h->key, h->since);
    return n > 0 && (size_t)n < cap ? n : 0;
}
static inline int cb_hold_parse(const char *s, int *from, CbHold *h) {
    unsigned long long key;
    memset(h, 0, sizeof *h);
    if (sscanf(s, "g h %d %d %llx %lf", from, &h->kind, &key, &h->since) != 4 || !cb_id_ok(*from) || h->kind < 0 || h->kind >= CB_KINDS) return 0;
    h->key = key;
    return h->kind == CB_NONE || (cb_key_ok(key) && isfinite(h->since) && h->since >= 0);
}
static inline int cb_clock_parse(const char *s, int *from, int *to, double *t0, double *t1) {
    return sscanf(s, "g c %d %d %lf %lf", from, to, t0, t1) == 4 && cb_id_ok(*from) && cb_id_ok(*to) && isfinite(*t0) && isfinite(*t1);
}
// Who a "g" line says it is from, -1: not one of ours (the relay drops a line that names another player)
static inline int cb_line_from(const char *s) {
    int from = -1, n = 0;
    if (s[0] != 'g' || s[1] != ' ') return -1;
    if (s[2] == '+') { CbBond b; return cb_glue_parse(s, &b, &from) ? from : -1; }
    if (s[2] == '-') { CbBond b[CB_UNGLUE_MAX]; return cb_unglue_parse(s, b, &from) ? from : -1; }
    if (s[2] == 'h') { CbHold h; return cb_hold_parse(s, &from, &h) ? from : -1; }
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
