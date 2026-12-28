// The shared enemies of a co-op session: who runs each one, what its life is, where the others show it, when it ends.
// No reads of the game and no network here: coop_enemies.inc feeds it what the game shows and does what it says, and
// tests/coop_enemy_sim.c runs whole sessions of it with a bad network in between. docs/coop-sync.md tells the same in prose.
//
// The rules
//   identity    A placed enemy is its placement hash, the same in every game. Any other is a number its maker gave it, unique for the
//               session. Never an address: the game reuses those at once. Each life of a placed enemy is a generation (gen); one that comes
//               back after a Blood Moon is the next one, so whatever is still on its way about the last one can't touch it.
//   owner       One game runs an enemy, the others show it. A claim carries (gen, epoch, player); the higher gen, then the higher epoch,
//               then the lower player wins, in every game, so two claims at the same moment settle with the first line that arrives.
//               The owner hands over with an offer that carries everything and goes on until the other's claim is heard.
//   life        A fixed base less what each player's game has dealt in total. Totals only grow and the larger one wins, so a hit
//               can be repeated, overtaken, or cross a change of owner and still count exactly once, and life can't come back up.
//               Only the owner may raise the base (the game itself healed it), numbered (bver).
//   end         Killed: base used up, or the owner says so. Released: its owner's game no longer has it; a game that shows it goes on
//               with it when a player is near, else the copy is removed.
//   place       The owner's poses carry its clock. Each player's clock is estimated once, from all their lines; the copy is shown as
//               far behind as that player's line needs (EnClock), goes on a little when poses are late, and eases back after.
//
// Lines (text; <id> is p or u and 16 hex digits; every line ends in " ;" so a cut one is told from a whole one)
//   E s <to> <from> <id> <gen> <epoch> <ms> <jump> <x y z> <qx qy qz qw> <map> <name> <maker> <base> <bver> <dealt 0..4> <boss> <brain>
//       <form> <3 transform ints> <hands> ;         everything about one enemy, from its owner
//   E h ... ;      the same fields: the owner offers it to the one player in <to>
//   E p <to> <from> <id> <gen> <epoch> <ms> <jump> <x y z> <qx qy qz qw> <still ms> ;     its place only
//   E x <to> <from> <id> <gen> <epoch> <k|r|d> <base> <bver> <dealt 0..4> ;
//                                                                    killed; released (its game no longer has it); or dropped: it is another enemy's twin
//   E b <to> <from> <id> <gen> <epoch> <base> <bver> <dealt 0..4> ;  its owner took it over with an older base: the later one, from a game that had it
//   E k <to> <from> <id> <gen> <epoch> <type> <strength> <heavy> <knock-back> <elements> <kind> <two parts> <attributes> <impulse> <direction>
//       <place, from the enemy's> <speed> <attacker's place> ;      how <from>'s attack landed on it (EnHit)
//   H <to> <from> <id> <gen> <total> ;                              all the damage <from>'s game has dealt to it
// <hands>: weapon,bow,shield as actor names, "-" for none, each with "+<actor>" for what is fused to it.
// <to> is a hex bit mask of the players it is for. <from> must be the connection it came in on (the relay checks).
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_math.h"

enum { EN_PLAYERS = 5, EN_MAX = 256, EN_RING = 16, EN_LINE = 800, EN_HANDS = 160, EN_LIFE_MAX = 1000000 };
enum { EN_ALIVE = 0, EN_KILLED, EN_RELEASED };

// ---- how long, how far
#define EN_RANGE_M 150.0f        // the others get an enemy's poses this close to it
#define EN_KEEP_M 60.0f          // an owner this close keeps it, whoever is nearer
#define EN_MARGIN_M 5.0f         // farther than that, one this much nearer gets it
#define EN_HOLD_MS 3000          // when that was so for this long
#define EN_ADOPT_M 60.0f         // a released enemy goes on where a player is this close to it
enum {
    EN_RANK_MS = 600,            // the nearest player claims at once, each further one this much later
    EN_JOIN_MS = 3000,           // after joining: hear what the others have before claiming anything
    EN_FULL_MS = 1000,           // everything about an enemy this often, also when nothing changed
    EN_FULL_FAR_MS = 2500,       //   to players beyond EN_RANGE_M
    EN_SILENT_MS = 4000,         // an owner that is here but says nothing about it this long has lost it
    EN_SILENT_FAR_MS = 9000,
    EN_GEN_MAX = 1000000, EN_EPOCH_MAX = 100000000,
    EN_HITS = 16, EN_OWN_HIT_MS = 700, EN_BLOW_MS = 50,
    EN_OFFER_MS = 1000,
    EN_STOPPED_MS = 300,         // a world standing still this long is not a hitch: its enemies go to a game that runs
    EN_HIT_MS = 400,             // an unconfirmed total again after this long
    EN_REPLY_MS = 500,           // a stale claim is answered at most this often
    EN_AHEAD_MS = 150,           // a copy goes on this far past the last pose
    EN_DELAY_MIN_MS = 50, EN_DELAY_MAX_MS = 500,
    EN_RATE = 48000, EN_BURST = 12000,   // bytes a second for poses
};

// ---- one player's clock: all their lines share it
typedef struct {
    int have;
    double lo[2], lo_at;         // the least (arrival - sent) of the last window and of this one: the fastest a line got through
    double jitter, delay;        // how much later than that lines come, falling slowly; how far behind their enemies are shown
    double slewed_at;
} EnClock;
#define EN_CLOCK_WINDOW_MS 8000.0
static inline double en_clock_off(const EnClock *c) { return c->lo[0] < c->lo[1] ? c->lo[0] : c->lo[1]; }
static inline void en_clock_heard(EnClock *c, double sent, double now) {
    double o = now - sent;
    if (!isfinite(o)) return;
    if (!c->have || fabs(o - en_clock_off(c)) > 20000) {   // new, or their game started again
        *c = (EnClock){.have = 1, .lo = {o, o}, .lo_at = now, .delay = 100, .slewed_at = now};
        return;
    }
    if (now - c->lo_at > EN_CLOCK_WINDOW_MS) c->lo[0] = c->lo[1], c->lo[1] = o, c->lo_at = now;
    if (o < c->lo[1]) c->lo[1] = o;
    double late = o - en_clock_off(c);
    if (late > c->jitter) c->jitter = fmin(late, EN_DELAY_MAX_MS);   // a stall says little about the seconds after it
}
// The delay follows the jitter: up at a tenth of real time (the copies walk a little slower), down at a twentieth.
static inline void en_clock_tick(EnClock *c, double now) {
    if (!c->have) return;
    double dt = now - c->slewed_at;
    c->slewed_at = now;
    if (!(dt > 0)) return;
    if (dt > 250) dt = 250;
    c->jitter -= c->jitter * dt / 6000;
    double want = 45 + c->jitter * 1.1;
    if (want < EN_DELAY_MIN_MS) want = EN_DELAY_MIN_MS;
    if (want > EN_DELAY_MAX_MS) want = EN_DELAY_MAX_MS;
    if (c->delay < want) c->delay = fmin(want, c->delay + dt * 0.1);
    else c->delay = fmax(want, c->delay - dt * 0.05);
}

// ---- what is known about one enemy
typedef struct { int brain, tr[3]; char form[48]; } EnAi;
typedef struct { double ms; float pos[3], q[4]; uint32_t jump; } EnSample;
// How a player's attack landed on another's enemy: what the game's own damage step needs to play it there (the fields of its hit record).
// at: from the enemy's place; from: where the attacker stood. The life it took goes by the totals, not by this.
typedef struct {
    int type, intensity, heavy, knock, elem;
    uint32_t tag, part[2];       // the attack's kind; the physics layer of the body it touched, and that layer's mask
    uint64_t attr;
    float impulse, dir[3], at[3], vel[3], from[3];
} EnHit;
typedef struct {
    uint64_t key;                // the placement hash, or the maker's number
    uint8_t used, placed, made, copy;   // made: by this game; copy: its actor here was made by co-op to show another's
    uint8_t boss, late;          // boss: every game runs its own, only the life is one; late: loaded here after it was killed
    char name[48];
    uint64_t maker;              // made by a placed thing (a nest): the key both games derive from it, 0 none
    uint32_t gen, epoch;
    int owner;                   // -1: nobody's yet
    int end;
    uint64_t end_ms, free_ms, heard_ms, seen_ms;   // ended; without an owner since; its owner's last line; anything about it
    int may_return;              // a Blood Moon came since it was killed
    // life
    int base, dealt[EN_PLAYERS], pending, joined, shown, rose;   // joined: dealt[me] carries on the session's count; shown: the actor's
    uint32_t bver;               // life as last written or read (-1 no actor yet); rose: a boss's copy filled up by itself
    uint64_t rose_ms, hit_ms, took_ms;   // took_ms: its life came from a game that knew better, while this one ran it
    int told;                    // my total as the owner has it (-1 unknown)
    // the actor here
    int here;
    uint64_t here_ms;
    float pos[3], q[4];          // mine: where it is; another's: their latest
    EnAi ai;
    char hands[EN_HANDS];        // what it holds, as in the line ("" not known)
    // shown from another's poses
    EnSample ring[EN_RING];
    int n, head, placed_once, fresh;   // fresh: its owner changed, their jump count is not known yet
    double gap, out_ms;
    float out[3], outq[4], want[3], err[3], errq[4];
    uint32_t out_jump;
    // sent to the others
    int dirty;
    uint64_t full_ms, far_ms, pose_ms, reply_ms, fight_ms, far_since, offer_ms, unheard_ms;
    float sent[3], sentq[4], prev[3];
    uint64_t prev_ms;
    uint32_t jump;
    uint64_t both_at;            // another game's poses for one I run last came
    int resting, offers;
    uint64_t own_ms, blow_ms;    // an attack of this player's landed on it here; the last one told to the others,
    int blow_elem, blow_knock;   //   and what it did
} EnRec;

typedef struct {
    int here, known;             // on this game's map; where they are is known
    uint64_t talk_ms;            // any line of theirs
    float pos[3];
} EnPlayer;

typedef struct { uint32_t hits, confirmed, repeated, owner_changes, stale, refused, bad, full, snaps; double both_ms; } EnStats;

typedef struct EnSession EnSession;
struct EnSession {
    int me;                      // -1: in no session
    uint32_t map;                // this game's map (a hash of its name; 0 unknown)
    uint64_t nonce;              // the high part of the numbers this game gives its unplaced enemies
    uint32_t made;
    uint64_t join_ms, tick_ms;
    double tokens;
    EnPlayer pl[EN_PLAYERS];
    EnClock clock[EN_PLAYERS];
    EnRec e[EN_MAX];
    EnStats st[EN_PLAYERS];
    float keep_m;                // EN_KEEP_M (test runs shorten it)
    int hold_ms;
    uint64_t stopped;            // since when this game's world stands still (Game Over, a film, a loading screen); 0: it runs
    struct { EnRec *r; uint64_t key; uint32_t gen; EnHit h; } hit[EN_HITS];   // others' attacks, for the game (en_hit_next)
    int nhit;
    void (*send)(void *ctx, uint32_t to, const char *line, size_t n);   // a whole line with its newline
    void *ctx;
};

static inline void en_init(EnSession *s, uint64_t nonce) {
    void (*send)(void *, uint32_t, const char *, size_t) = s->send;
    void *ctx = s->ctx;
    memset(s, 0, sizeof *s);
    s->send = send, s->ctx = ctx, s->me = -1, s->nonce = nonce << 24, s->keep_m = EN_KEEP_M, s->hold_ms = EN_HOLD_MS;
}

static inline EnRec *en_find(EnSession *s, int placed, uint64_t key) {
    for (int i = 0; i < EN_MAX; i++)
        if (s->e[i].used && s->e[i].key == key && s->e[i].placed == placed) return &s->e[i];
    return NULL;
}
// How long ago. A line's time may be a little past this frame's: the network threads read the clock themselves.
static inline uint64_t en_ago(uint64_t ms, uint64_t then) { return ms > then ? ms - then : 0; }
static inline int en_mine(const EnSession *s, const EnRec *r) { return r->end == EN_ALIVE && r->owner >= 0 && r->owner == s->me; }
static inline int en_theirs(const EnSession *s, const EnRec *r) { return r->end == EN_ALIVE && r->owner >= 0 && r->owner != s->me; }
static inline int en_left(const EnRec *r) {   // its life by the shared count, -1 unknown
    if (r->base <= 0) return -1;
    int64_t v = r->base;
    for (int i = 0; i < EN_PLAYERS; i++) v -= r->dealt[i];
    return v < 0 ? 0 : (int)v;
}

// A free record. A full table gives up what matters least: an old end, then what this game does not have loaded and was not told
// about for the longest. An enemy whose actor is here, or that this game runs, is never given up (NULL: the new one goes unshared).
static inline EnRec *en_new(EnSession *s, int placed, uint64_t key, uint64_t ms) {
    EnRec *best = NULL;
    for (int i = 0; i < EN_MAX; i++) {
        EnRec *r = &s->e[i];
        if (!r->used) { best = r; break; }
        if (r->here || en_mine(s, r)) continue;
        if (!best || (r->end != EN_ALIVE) > (best->end != EN_ALIVE) || ((r->end != EN_ALIVE) == (best->end != EN_ALIVE) && r->seen_ms < best->seen_ms)) best = r;
    }
    if (!best) return NULL;
    memset(best, 0, sizeof *best);
    best->used = 1, best->placed = (uint8_t)(placed != 0), best->key = key, best->owner = -1, best->shown = best->told = -1;
    best->seen_ms = best->free_ms = ms, best->gen = 1;
    return best;
}

static inline void en_unshow(EnRec *r) { r->n = r->head = r->placed_once = 0, r->gap = 0; }
static inline void en_reshow(EnRec *r, const float at[3], const float q[4], uint64_t ms) {   // other poses from here on, eased into from `at`
    if (!r->placed_once) memcpy(r->want, at, 12), memcpy(r->outq, q, 16), memset(r->err, 0, 12), r->out_ms = (double)ms, r->placed_once = r->here;
    r->n = r->head = 0, r->gap = 0, r->fresh = 1;
}

// ---- lines out
static inline uint32_t en_others(const EnSession *s) {   // every other player on this map
    uint32_t m = 0;
    for (int i = 0; i < EN_PLAYERS; i++) m |= (uint32_t)(i != s->me && s->pl[i].here) << i;
    return m;
}
static inline size_t en_id(char *out, size_t cap, const EnRec *r) {
    return (size_t)snprintf(out, cap, "%c%016llx", r->placed ? 'p' : 'u', (unsigned long long)r->key);
}
static inline size_t en_full_line(const EnSession *s, const EnRec *r, char kind, uint32_t to, uint64_t ms, char *out, size_t cap) {
    char id[24];
    en_id(id, sizeof id, r);
    int n = snprintf(out, cap, "E %c %x %d %s %u %u %llu %u %.3f %.3f %.3f %.4f %.4f %.4f %.4f %x %s %llx %d %u %d %d %d %d %d %d %d %s %d %d %d %s ;\n",
                     kind, to, s->me, id, r->gen, r->epoch, (unsigned long long)ms, r->jump, r->pos[0], r->pos[1], r->pos[2], r->q[0], r->q[1], r->q[2],
                     r->q[3], s->map, r->name, (unsigned long long)r->maker, r->base, r->bver, r->dealt[0], r->dealt[1], r->dealt[2], r->dealt[3],
                     r->dealt[4], r->boss, r->ai.brain,
                     r->ai.form[0] ? r->ai.form : "-", r->ai.tr[0], r->ai.tr[1], r->ai.tr[2], r->hands[0] ? r->hands : "-,-,-");
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
static inline void en_emit(EnSession *s, uint32_t to, const char *line, size_t n) {
    if (to && n && s->send && s->me >= 0) s->send(s->ctx, to, line, n);
}
static inline void en_send_full(EnSession *s, EnRec *r, uint32_t to, uint64_t ms) {
    char line[EN_LINE];
    en_emit(s, to, line, en_full_line(s, r, 's', to, ms, line, sizeof line));
    r->dirty = 0, r->full_ms = r->far_ms = ms, memcpy(r->sent, r->pos, 12), memcpy(r->sentq, r->q, 16), r->pose_ms = ms;
}
static inline void en_send_end_as(EnSession *s, EnRec *r, char why, uint32_t to) {
    char line[256], id[24];
    en_id(id, sizeof id, r);
    int n = snprintf(line, sizeof line, "E x %x %d %s %u %u %c %d %u %d %d %d %d %d ;\n", to, s->me, id, r->gen, r->epoch, why,
                     r->base, r->bver, r->dealt[0], r->dealt[1], r->dealt[2], r->dealt[3], r->dealt[4]);
    en_emit(s, to, line, (size_t)n);
}
static inline void en_send_end(EnSession *s, EnRec *r, uint32_t to) { en_send_end_as(s, r, r->end == EN_KILLED ? 'k' : 'r', to); }
static inline void en_send_total(EnSession *s, EnRec *r, uint64_t ms) {
    char line[128], id[24];
    uint32_t to = en_others(s);
    en_id(id, sizeof id, r);
    int n = snprintf(line, sizeof line, "H %x %d %s %u %d ;\n", to, s->me, id, r->gen, r->dealt[s->me]);
    en_emit(s, to, line, (size_t)n);
    r->hit_ms = ms;
}

static inline uint32_t en_in_range(const EnSession *s, const float pos[3], float range);
// This player's attack touched it. The others' games are told how, so that it staggers, flies, freezes and burns there too: in its owner's
// for good, in the rest as they show it.
static inline void en_own_hit(EnSession *s, EnRec *r, const EnHit *h, uint64_t ms) {
    r->own_ms = ms;
    uint32_t to = en_in_range(s, r->pos, EN_RANGE_M) | (en_theirs(s, r) ? 1u << r->owner : 0);
    if (s->me < 0 || !to || r->end != EN_ALIVE || r->boss || !h) return;
    // One swing touches it with several shapes: told once. Not so the burst of what is on an arrow, right after the arrow itself.
    int more = (h->elem & ~r->blow_elem) || h->knock > r->blow_knock;
    if (r->blow_ms && en_ago(ms, r->blow_ms) < EN_BLOW_MS) { if (!more) return; r->blow_elem |= h->elem, r->blow_knock = h->knock > r->blow_knock ? h->knock : r->blow_knock; }
    else r->blow_elem = h->elem, r->blow_knock = h->knock;
    r->blow_ms = ms;
    char line[512], id[24];
    en_id(id, sizeof id, r);
    int n = snprintf(line, sizeof line, "E k %x %d %s %u %u %d %d %d %d %d %x %x %x %llx %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f ;\n",
                     to, s->me, id, r->gen, r->epoch, h->type, h->intensity, h->heavy, h->knock, h->elem, h->tag, h->part[0], h->part[1],
                     (unsigned long long)h->attr, h->impulse, h->dir[0], h->dir[1], h->dir[2], h->at[0], h->at[1], h->at[2], h->vel[0], h->vel[1], h->vel[2],
                     h->from[0], h->from[1], h->from[2]);
    en_emit(s, to, line, (size_t)n);
}
static inline EnRec *en_hit_next(EnSession *s, EnHit *h) {   // the next attack to hand to the game, NULL: none
    while (s->nhit > 0) {
        EnRec *r = s->hit[0].r;
        *h = s->hit[0].h;
        int same = r->key == s->hit[0].key && r->gen == s->hit[0].gen;
        memmove(s->hit, s->hit + 1, sizeof s->hit[0] * (size_t)--s->nhit);
        if (same && r->used && r->here && r->end == EN_ALIVE && !r->boss) return r;
    }
    return NULL;
}

// ---- ends
static inline void en_killed(EnSession *s, EnRec *r, uint64_t ms) {
    if (r->end == EN_KILLED) return;
    r->end = EN_KILLED, r->end_ms = r->seen_ms = ms, r->may_return = 0;
    en_unshow(r);
    if (r->base <= 0) r->base = 1;
    int left = en_left(r);
    if (left > 0 && s->me >= 0) r->dealt[s->me] += left;   // it died without its life running out (it fell, it drowned)
    if (s->me >= 0) en_send_end(s, r, en_others(s));
}
static inline void en_next_life(EnRec *r, uint32_t gen, uint64_t ms) {   // the next generation: nothing of the last one holds
    r->gen = gen < EN_GEN_MAX ? gen : EN_GEN_MAX, r->epoch = 0, r->owner = -1, r->end = EN_ALIVE, r->free_ms = ms, r->may_return = 0;
    r->base = 0, r->bver = 0, r->pending = r->joined = r->rose = 0, r->late = 0, r->took_ms = 0, r->shown = r->told = -1, r->hit_ms = 0;
    memset(r->dealt, 0, sizeof r->dealt);
    en_unshow(r);
}

// ---- owner
static inline void en_own(EnSession *s, EnRec *r, uint32_t epoch, uint64_t ms) {   // it is mine from here
    r->owner = s->me, r->epoch = epoch < EN_EPOCH_MAX ? epoch : EN_EPOCH_MAX, r->dirty = 1, r->heard_ms = ms, r->far_since = 0, r->offers = 0, r->prev_ms = 0;
    en_unshow(r);
    if (r->base <= 0 && r->shown > 0) r->base = r->shown;   // 0: the life of this kind can't be read here
    if (!r->joined) r->dealt[s->me] += r->pending, r->pending = 0, r->joined = 1;
    r->told = r->dealt[s->me];
}
// A claim heard: 1 it holds (its owner now), 0 it is out of date
static inline int en_claim(EnSession *s, EnRec *r, int from, uint32_t gen, uint32_t epoch, uint64_t ms) {
    if (gen < r->gen) return 0;
    if (gen > r->gen) en_next_life(r, gen, ms);
    if (r->end == EN_KILLED) return 0;
    if (r->end == EN_RELEASED) r->end = EN_ALIVE, r->owner = -1;
    if (epoch < r->epoch || (epoch == r->epoch && r->owner >= 0 && from > r->owner)) return 0;
    if (from != r->owner) {
        if (r->owner >= 0) s->st[from].owner_changes++;
        en_reshow(r, r->pos, r->q, ms);
        r->rose = 0;
    }
    r->owner = from, r->epoch = epoch, r->heard_ms = r->seen_ms = ms;
    return 1;
}
static inline void en_heard(EnSession *s, int id, uint64_t ms) { if (id >= 0 && id < EN_PLAYERS) s->pl[id].talk_ms = ms; }   // any line of theirs
static inline float en_dist(const EnSession *s, int id, const float pos[3]) {
    return s->pl[id].here && s->pl[id].known ? dist3(s->pl[id].pos, pos) : -1;
}
// How many players come before me for an unowned enemy: the nearer ones, at the same distance the lower ids. One whose place is not
// known may be nearer.
static inline int en_rank(const EnSession *s, const EnRec *r) {
    float mine = en_dist(s, s->me, r->pos);
    int rank = 0;
    for (int i = 0; i < EN_PLAYERS; i++) {
        if (i == s->me || !s->pl[i].here) continue;
        float d = en_dist(s, i, r->pos);
        if (d < 0) rank++;
        else if (d <= EN_RANGE_M && (mine < 0 || d < mine - 0.25f || (d <= mine + 0.25f && i < s->me))) rank++;
    }
    return rank;
}

// ---- life
static inline void en_merge(EnSession *s, EnRec *r, const int dealt[EN_PLAYERS]) {
    for (int i = 0; i < EN_PLAYERS; i++) {
        if (i == s->me && !r->joined) continue;
        if (i == s->me && dealt[i] <= r->dealt[i]) continue;
        if (dealt[i] > r->dealt[i]) r->dealt[i] = dealt[i];
    }
}
// The first word about it from the session: my own damage counts on from what the session already has under my number (an earlier
// connection of mine, or an earlier player's), never instead of it.
static inline void en_anchor(EnSession *s, EnRec *r, const int dealt[EN_PLAYERS]) {
    if (r->joined || s->me < 0) return;
    r->dealt[s->me] = dealt[s->me] + r->pending, r->joined = 1;
    r->hit_ms = 0, r->pending = 0;
}
// Its life as another game counts it: a later version (the game healed it, a boss's next phase) wins whoever says it, of the same version
// the owner's word, and before the first word from the session anything. 1: it is taken.
static inline int en_base_in(EnRec *r, int base, uint32_t bver, int owner_says) {
    if (base <= 0 || (r->joined && r->base > 0 && (bver < r->bver || (bver == r->bver && !owner_says)))) return 0;
    if (bver != r->bver) r->rose = 0;
    r->base = base, r->bver = bver;
    return 1;
}
// Who counts its defeat (the medals, the monsters beaten): the one game that ran it, whoever's blow was the last. Asked when its end is known.
static inline int en_counts(const EnSession *s, const EnRec *r, int before) {   // before: its end as this game's last frame had it
    return r->owner >= 0 ? r->owner == s->me : before != EN_KILLED;
}
// Every frame: the actor's life as it is; returns what it should be (write it when it differs).
static inline int en_life(EnSession *s, EnRec *r, int life, uint64_t ms) {
    if (life < 0 || r->end == EN_RELEASED || (r->end == EN_KILLED && r->late)) return life;
    if (r->shown < 0) r->shown = life;
    if (r->end == EN_KILLED) return r->shown = 0;
    int down = r->shown - life;
    // Another's enemy: burning, falls and blows between enemies happen in its owner's world as well and are counted there. Only this
    // player's own attacks count here. (A boss's life may be hit through a part that is another actor, so all of it counts.)
    if (down > 0 && en_theirs(s, r) && !r->boss && en_ago(ms, r->own_ms) > EN_OWN_HIT_MS) life = r->shown, down = 0;
    if (down > 0) {
        r->fight_ms = ms;
        if (s->me >= 0 && (r->joined || en_mine(s, r))) {
            r->dealt[s->me] += down;
            if (en_mine(s, r)) r->dirty = 1, r->told = r->dealt[s->me];
            else s->st[r->owner < 0 ? s->me : r->owner].hits++, en_send_total(s, r, ms);
        } else r->pending += down;
    } else if (down < 0) {
        if (r->boss && r->took_ms && en_ago(ms, r->took_ms) < 10000) r->rose = 1, r->rose_ms = ms;   // (this rise is counted already)
        else if (en_mine(s, r) || r->owner < 0) r->base += r->base > 0 ? -down : 0, r->bver++, r->dirty = 1;   // the game healed it
        else if (r->boss) r->rose = 1, r->rose_ms = ms;   // its next phase began here; the owner's says so in a moment
    }
    r->shown = life;
    if (r->base <= 0 && life > 0 && (en_mine(s, r) || r->owner < 0)) r->base = life, r->dirty = 1;   // (not readable yet when it was first seen)
    if (r->base <= 0 || (r->owner < 0 && !r->joined)) return life;   // nothing shared yet
    if (r->rose) {
        if (en_ago(ms, r->rose_ms) < 3000) return life;
        r->rose = 0;
    }
    int left = en_left(r);
    if (left == 0) en_killed(s, r, ms);
    return r->shown = left;
}

// ---- what the game has
static inline void en_pose_in(EnRec *r, const float pos[3], const float q[4], uint64_t ms) {
    memcpy(r->prev, r->pos, 12), r->prev_ms = r->here_ms;
    memcpy(r->pos, pos, 12), memcpy(r->q, q, 16), r->here_ms = ms;
}
// An enemy's actor is here for the first time (or again). max_life: 0 unknown. NULL: no room, or it stays this game's own.
static inline EnRec *en_seen(EnSession *s, int placed, uint64_t key, const char *name, const float pos[3], const float q[4], int life, int max_life,
                             uint64_t ms) {
    EnRec *r = en_find(s, placed, key);
    if (!r && !(r = en_new(s, placed, key, ms))) { s->st[s->me < 0 ? 0 : s->me].full++; return NULL; }
    snprintf(r->name, sizeof r->name, "%s", name);
    if (r->end == EN_KILLED && r->may_return) en_next_life(r, r->gen + 1, ms);
    r->here = 1, r->copy = 0, r->seen_ms = ms, r->shown = life, r->late = r->end == EN_KILLED;
    if (r->end == EN_RELEASED) r->end = EN_ALIVE, r->owner = -1, r->free_ms = ms;
    if (r->base <= 0 && r->end == EN_ALIVE && life > 0) {   // full life as the base: what was done to it before counts as mine
        r->base = max_life >= life && max_life <= EN_LIFE_MAX ? max_life : life;
        if (s->me >= 0) r->dealt[s->me] = r->base - life;
        else r->base = life;
    }
    if (!en_theirs(s, r)) en_pose_in(r, pos, q, ms);
    if (r->owner < 0) r->free_ms = ms;
    return r;
}
static inline EnRec *en_make(EnSession *s, const char *name, const float pos[3], const float q[4], int life, int max_life, uint64_t ms) {
    EnRec *r = en_seen(s, 0, s->nonce | ++s->made, name, pos, q, life, max_life, ms);   // one of this game's own making
    if (r) r->made = 1;
    if (r && s->me >= 0) en_own(s, r, 1, ms);
    return r;
}
// Another game beat it (coop.c's beaten list): over here too. in_view: it dies where it stands; else it only goes.
static inline void en_beaten(EnSession *s, uint64_t key, int in_view, uint64_t ms) {
    EnRec *r = en_find(s, 1, key);
    if (r && r->end != EN_KILLED) r->end = EN_KILLED, r->end_ms = ms, r->may_return = 0, r->late = !in_view, en_unshow(r);
}
// Its actor is no longer here: dead (its life ran out) or taken away by the game.
static inline void en_gone(EnSession *s, EnRec *r, uint64_t ms) {
    r->here = 0;
    en_unshow(r);
    if (r->end != EN_ALIVE) return;
    if (r->shown == 0) { en_killed(s, r, ms); return; }
    r->shown = -1;
    if (!en_mine(s, r)) { if (r->owner < 0 && !r->placed) r->used = 0; return; }
    en_send_full(s, r, en_others(s), ms);   // the last word on its life and place, for whoever goes on with it
    r->end = EN_RELEASED, r->end_ms = ms, r->owner = -1;
    en_send_end(s, r, en_others(s));
}

// One this game made and another game made too (a nest's, a spawner's): this one is given up, its actor goes on as the other's.
static inline void en_drop(EnSession *s, EnRec *r) {
    if (r->end == EN_ALIVE && en_mine(s, r)) en_send_end_as(s, r, 'd', en_others(s));
    r->used = 0;
}

// ---- players
static inline void en_freed(EnSession *s, EnRec *r, uint64_t ms) {   // its owner is gone
    r->owner = -1, r->free_ms = ms;
    if (!r->here && !r->placed) r->end = EN_RELEASED, r->end_ms = ms;
    else if (s->me >= 0 && r->base > 0) r->joined = 1;
}
static inline void en_player_gone(EnSession *s, int id, uint64_t ms) {   // left the session
    if (id < 0 || id >= EN_PLAYERS || id == s->me) return;
    s->pl[id].here = s->pl[id].known = 0, s->clock[id].have = 0;
    for (int i = 0; i < EN_MAX; i++)
        if (s->e[i].used && s->e[i].end == EN_ALIVE && s->e[i].owner == id) en_freed(s, &s->e[i], ms);
}
static inline void en_player(EnSession *s, int id, int here, int known, const float pos[3], uint64_t ms) {   // each frame
    if (id < 0 || id >= EN_PLAYERS) return;
    EnPlayer *p = &s->pl[id];
    if (here && !p->here && id != s->me)   // new on this map: everything I run, at once
        for (int i = 0; i < EN_MAX; i++)
            if (s->e[i].used && en_mine(s, &s->e[i])) s->e[i].dirty = 1;
    if (!here && p->here && id != s->me)   // went to another map or left: what they ran here is free
        for (int i = 0; i < EN_MAX; i++)
            if (s->e[i].used && s->e[i].end == EN_ALIVE && s->e[i].owner == id) en_freed(s, &s->e[i], ms);
    p->here = here, p->known = here && known;
    if (p->known) memcpy(p->pos, pos, 12);
}
// This game is in a session as player `id` (-1: in none any more). What the last one said is not carried over: the
// others' word on every enemy wins over mine for EN_JOIN_MS, then what nobody runs is claimed.
static inline void en_join(EnSession *s, int id, uint64_t ms) {
    s->me = id >= 0 && id < EN_PLAYERS ? id : -1, s->join_ms = ms, s->tokens = 0, s->nhit = 0;
    memset(s->pl, 0, sizeof s->pl), memset(s->clock, 0, sizeof s->clock);
    for (int i = 0; i < EN_MAX; i++) {
        EnRec *r = &s->e[i];
        if (!r->used) continue;   // what was killed is kept by the beaten list, not here
        if (!r->here) { r->used = 0; continue; }
        if (r->end != EN_ALIVE) continue;   // its actor is still to die or to go (the next frame)
        int left = r->shown;
        r->owner = -1, r->epoch = 0, r->free_ms = ms, r->pending = r->joined = r->rose = 0, r->told = -1, r->offers = 0;
        memset(r->dealt, 0, sizeof r->dealt);
        r->base = left > 0 ? left : r->base, r->bver = 0;
        en_unshow(r);
    }
}
static inline void en_map(EnSession *s, uint32_t map, uint64_t ms) {   // this game is on another map: nothing here holds there
    if (map == s->map) return;
    for (int i = 0; i < EN_MAX; i++) {
        EnRec *r = &s->e[i];
        if (r->used && r->here && en_mine(s, r)) en_gone(s, r, ms);
        r->used = 0;
    }
    s->map = map, s->join_ms = ms, s->nhit = 0;
    memset(s->pl, 0, sizeof s->pl);
}
static inline void en_blood_moon(EnSession *s) {   // what was beaten may come back, as a new life
    for (int i = 0; i < EN_MAX; i++)
        if (s->e[i].used && s->e[i].end == EN_KILLED) s->e[i].may_return = 1;
}

// ---- lines in. The words of a line, one space between them.
typedef struct { const char *p; int bad; } EnRead;
static inline size_t en_word(EnRead *r, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    if (r->bad) return 0;
    while (r->p[n] && r->p[n] != ' ' && r->p[n] != '\n') n++;
    if (!n || n >= cap) return r->bad = 1, 0;
    memcpy(out, r->p, n), out[n] = 0;
    r->p += n;
    if (*r->p == ' ') r->p++;
    return n;
}
static inline uint64_t en_u64(EnRead *r, int base, uint64_t max) {
    char w[24], *end;
    if (!en_word(r, w, sizeof w) || w[0] == '-' || w[0] == '+') return r->bad = 1, 0;
    uint64_t v = strtoull(w, &end, base);
    if (*end || v > max) r->bad = 1;
    return v;
}
static inline int en_int(EnRead *r, int lo, int hi) {
    char w[16], *end;
    if (!en_word(r, w, sizeof w)) return 0;
    long v = strtol(w, &end, 10);
    if (*end || v < lo || v > hi) r->bad = 1;
    return (int)v;
}
static inline float en_float(EnRead *r, float limit) {
    char w[32], *end;
    if (!en_word(r, w, sizeof w)) return 0;
    float v = strtof(w, &end);
    if (*end || !isfinite(v) || fabsf(v) > limit) r->bad = 1;
    return v;
}
static inline int en_plain(const char *s) {   // a plain word: only these reach the game as names
    size_t n = 0;
    for (; s[n]; n++)
        if (n > 46 || !((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_')) return 0;
    return n > 0;
}

typedef struct {
    char kind;                   // s h p x b k, H for a total
    uint32_t to, gen, epoch, jump, map, bver;
    int from, placed, base, dealt[EN_PLAYERS], boss, still, why, dropped, total;
    uint64_t key, ms, maker;
    float pos[3], q[4];
    char name[48], hands[EN_HANDS];
    EnAi ai;
    EnHit hit;
} EnLine;
// The k-th of what it holds (0 weapon, 1 bow, 2 shield): its actor's name and what is fused to it ("" none). 0: not such a list.
static inline int en_hand(const char *hands, int k, char name[48], char fused[48]) {
    name[0] = fused[0] = 0;
    const char *s = hands;
    for (int i = 0; i < 3; i++) {
        size_t n = strcspn(s, ",");
        char one[100];
        if (n == 0 || n >= sizeof one || (s[n] == ',') != (i < 2)) return 0;
        memcpy(one, s, n), one[n] = 0;
        char *plus = strchr(one, '+');
        if (plus) *plus++ = 0;
        if (strcmp(one, "-") ? !en_plain(one) || (plus && !en_plain(plus)) : plus != NULL) return 0;
        if (i == k && one[0] != '-') snprintf(name, 48, "%s", one), snprintf(fused, 48, "%s", plus ? plus : "");
        s += n + (i < 2);
    }
    return 1;
}
static inline int en_parse(const char *line, EnLine *l) {
    memset(l, 0, sizeof *l);
    EnRead r = {.p = line};
    char w[64];
    en_word(&r, w, sizeof w);
    if (w[1] || (w[0] != 'E' && w[0] != 'H')) return 0;
    l->kind = 'H';
    if (w[0] == 'E') {
        en_word(&r, w, sizeof w);
        if (w[1] || !strchr("shpxbk", w[0]) || !w[0]) return 0;
        l->kind = w[0];
    }
    l->to = (uint32_t)en_u64(&r, 16, (1u << EN_PLAYERS) - 1), l->from = en_int(&r, 0, EN_PLAYERS - 1);
    en_word(&r, w, sizeof w);
    char *end = w;
    l->placed = w[0] == 'p', l->key = w[0] ? strtoull(w + 1, &end, 16) : 0;
    if (r.bad || (w[0] != 'p' && w[0] != 'u') || end != w + 17 || *end || !l->key) return 0;
    l->gen = (uint32_t)en_u64(&r, 10, EN_GEN_MAX);
    if (!l->gen) return 0;
    if (l->kind == 'H') l->total = en_int(&r, 0, EN_LIFE_MAX);
    else l->epoch = (uint32_t)en_u64(&r, 10, EN_EPOCH_MAX);
    if (l->kind == 's' || l->kind == 'h' || l->kind == 'p') {
        l->ms = en_u64(&r, 10, 1ull << 52), l->jump = (uint32_t)en_u64(&r, 10, UINT32_MAX);
        for (int i = 0; i < 3; i++) l->pos[i] = en_float(&r, 20000);
        float n2 = 0;
        for (int i = 0; i < 4; i++) l->q[i] = en_float(&r, 1.01f), n2 += l->q[i] * l->q[i];
        if (!(n2 > 0.9f && n2 < 1.1f)) return 0;
        p2_qnorm(l->q);
    }
    if (l->kind == 'k') {
        EnHit *h = &l->hit;
        h->type = en_int(&r, 0, 63), h->intensity = en_int(&r, 0, 15), h->heavy = en_int(&r, 0, 15), h->knock = en_int(&r, 0, 15),   // the game's enums
         h->elem = en_int(&r, 0, 65535);
        h->tag = (uint32_t)en_u64(&r, 16, UINT32_MAX);
        h->part[0] = (uint32_t)en_u64(&r, 16, 63), h->part[1] = (uint32_t)en_u64(&r, 16, UINT32_MAX);
        h->attr = en_u64(&r, 16, UINT64_MAX), h->impulse = en_float(&r, 1e5f);
        for (int i = 0; i < 3; i++) h->dir[i] = en_float(&r, 1.01f);
        for (int i = 0; i < 3; i++) h->at[i] = en_float(&r, 100);
        for (int i = 0; i < 3; i++) h->vel[i] = en_float(&r, 1000);
        for (int i = 0; i < 3; i++) h->from[i] = en_float(&r, 20000);
    }
    if (l->kind == 'p') l->still = en_int(&r, 0, 1000000);
    if (l->kind == 'x') {
        en_word(&r, w, sizeof w);
        if (w[1] || !strchr("krd", w[0]) || !w[0]) return 0;
        l->why = w[0] == 'k' ? EN_KILLED : EN_RELEASED, l->dropped = w[0] == 'd';
    }
    if (l->kind == 's' || l->kind == 'h') {
        l->map = (uint32_t)en_u64(&r, 16, UINT32_MAX);
        en_word(&r, l->name, sizeof l->name);
        if (strncmp(l->name, "Enemy_", 6) || !en_plain(l->name)) return 0;
        l->maker = en_u64(&r, 16, UINT64_MAX);
    }
    if (l->kind != 'H' && l->kind != 'p' && l->kind != 'k') {
        l->base = en_int(&r, 0, EN_LIFE_MAX), l->bver = (uint32_t)en_u64(&r, 10, EN_EPOCH_MAX);
        for (int i = 0; i < EN_PLAYERS; i++) l->dealt[i] = en_int(&r, 0, EN_LIFE_MAX);
    }
    if (l->kind == 's' || l->kind == 'h') {
        l->boss = en_int(&r, 0, 1), l->ai.brain = en_int(&r, -1, 1023);
        en_word(&r, l->ai.form, sizeof l->ai.form);
        if (!strcmp(l->ai.form, "-")) l->ai.form[0] = 0;
        else if (!en_plain(l->ai.form)) return 0;
        for (int i = 0; i < 3; i++) l->ai.tr[i] = en_int(&r, -9, 63);
        char a[48], b[48];
        en_word(&r, l->hands, sizeof l->hands);
        if (!en_hand(l->hands, 0, a, b)) return 0;
    }
    en_word(&r, w, sizeof w);
    return !r.bad && !strcmp(w, ";") && !*r.p;
}

static inline void en_sample(EnRec *r, double ms, const float pos[3], const float q[4], uint32_t jump, int still) {
    const EnSample *last = r->n ? &r->ring[(r->head + EN_RING - 1) % EN_RING] : NULL;
    if (last && ms <= last->ms) return;
    if (last && still > 0 && ms - still > last->ms + 1 && jump == last->jump) {   // it stood where it was last until then
        EnSample held = *last;
        held.ms = ms - still;
        r->ring[r->head] = held, r->head = (r->head + 1) % EN_RING, r->n += r->n < EN_RING;
        last = &r->ring[(r->head + EN_RING - 1) % EN_RING];
    }
    if (last && ms - last->ms < 400) r->gap = r->gap > 0 ? r->gap + (ms - last->ms - r->gap) * 0.15 : ms - last->ms;
    EnSample *e = &r->ring[r->head];
    e->ms = ms, e->jump = jump, memcpy(e->pos, pos, 12), memcpy(e->q, q, 16);
    r->head = (r->head + 1) % EN_RING, r->n += r->n < EN_RING;
}
static inline void en_reply(EnSession *s, EnRec *r, int to, uint64_t ms) {   // a stale claim: what is so, to the one who doesn't know
    if (en_ago(ms, r->reply_ms) < EN_REPLY_MS) return;
    if (r->end == EN_KILLED) r->reply_ms = ms, en_send_end(s, r, 1u << to);
    else if (en_mine(s, r)) r->reply_ms = ms, r->dirty = 1;
}
static inline void en_tell_life(EnSession *s, EnRec *r, int to, uint64_t ms) {   // its owner counts its life from before a heal or a phase
    if (en_ago(ms, r->reply_ms) < EN_REPLY_MS) return;
    char line[256], id[24];
    en_id(id, sizeof id, r);
    int n = snprintf(line, sizeof line, "E b %x %d %s %u %u %d %u %d %d %d %d %d ;\n", 1u << to, s->me, id, r->gen, r->epoch, r->base, r->bver,
                     r->dealt[0], r->dealt[1], r->dealt[2], r->dealt[3], r->dealt[4]);
    r->reply_ms = ms, en_emit(s, 1u << to, line, (size_t)n);
}
static inline void en_both(EnSession *s, EnRec *r, int other, uint64_t ms) {
    if (en_ago(ms, r->both_at) < 300) s->st[other].both_ms += (double)(en_ago(ms, r->both_at));
    r->both_at = ms;
}
// One line from player `sender` (-1: only the line's own word for it, the relay checked). 0: it makes no sense or is not for me.
static inline int en_line(EnSession *s, const char *line, int sender, uint64_t ms) {
    EnLine l;
    if (s->me < 0) return 0;
    if (!en_parse(line, &l) || (sender >= 0 && l.from != sender)) { s->st[sender >= 0 && sender < EN_PLAYERS ? sender : 0].bad++; return 0; }
    if (l.from == s->me || !(l.to >> s->me & 1)) return 0;
    s->pl[l.from].talk_ms = ms;
    EnStats *st = &s->st[l.from];
    if (l.kind == 's' || l.kind == 'h' || l.kind == 'p') en_clock_heard(&s->clock[l.from], (double)l.ms, (double)ms);
    EnRec *r = en_find(s, l.placed, l.key);
    if (l.kind == 'H') {
        if (!r || l.gen != r->gen || l.total <= r->dealt[l.from]) return 1;
        r->dealt[l.from] = l.total, r->fight_ms = ms;
        if (en_mine(s, r)) r->dirty = 1;
        if (r->end == EN_ALIVE && r->joined && r->base > 0 && en_left(r) == 0 && !r->here) en_killed(s, r, ms);
        return 1;
    }
    if (l.kind == 's' || l.kind == 'h') {
        if (s->map && l.map && l.map != s->map) return 0;
        if (!r) {
            if (!(r = en_new(s, l.placed, l.key, ms))) { st->full++; return 1; }
            r->gen = l.gen;
        }
        if (en_mine(s, r)) en_both(s, r, l.from, ms);
        if (!en_claim(s, r, l.from, l.gen, l.epoch, ms)) {
            if (l.gen == r->gen) en_merge(s, r, l.dealt), en_base_in(r, l.base, l.bver, 0);
            st->refused++;
            en_reply(s, r, l.from, ms);
            return 1;
        }
        snprintf(r->name, sizeof r->name, "%s", l.name);
        r->maker = l.maker, r->boss |= (uint8_t)l.boss, r->ai = l.ai, memcpy(r->hands, l.hands, sizeof r->hands);
        if (!en_base_in(r, l.base, l.bver, 1) && l.base > 0) en_tell_life(s, r, l.from, ms);
        en_anchor(s, r, l.dealt), en_merge(s, r, l.dealt);
        if (r->told >= 0 && r->told < r->dealt[s->me] && l.dealt[s->me] == r->dealt[s->me]) st->confirmed++;
        r->told = l.dealt[s->me];   // also down: a new owner may not have heard my last hits
        if (r->boss == 0 || !r->here) memcpy(r->pos, l.pos, 12), memcpy(r->q, l.q, 16);
        en_sample(r, (double)l.ms, l.pos, l.q, l.jump, 0);
        r->jump = l.jump;
        if (en_left(r) == 0 && !r->here) en_killed(s, r, ms);
        if (l.kind == 'h' && r->here && r->end == EN_ALIVE && r->shown != 0 && !s->stopped) en_own(s, r, r->epoch + 1, ms), st->owner_changes++;
        return 1;
    }
    if (!r || l.gen < r->gen) return 1;
    if (l.kind == 'p') {
        if (l.gen > r->gen) return 1;   // its full line comes first
        if (en_mine(s, r)) en_both(s, r, l.from, ms);
        if (r->end != EN_ALIVE || r->owner != l.from || r->epoch != l.epoch) { if (r->end == EN_KILLED) en_reply(s, r, l.from, ms); return 1; }
        r->heard_ms = r->seen_ms = ms;
        memcpy(r->pos, l.pos, 12), memcpy(r->q, l.q, 16), r->jump = l.jump;
        en_sample(r, (double)l.ms, l.pos, l.q, l.jump, l.still);
        return 1;
    }
    if (l.kind == 'b') {   // I run it, and they know its life better
        if (l.gen != r->gen || r->end != EN_ALIVE) return 1;
        en_merge(s, r, l.dealt);
        if (en_base_in(r, l.base, l.bver, 0)) r->took_ms = ms, r->dirty = 1;
        return 1;
    }
    if (l.kind == 'k') {
        if (l.gen == r->gen && r->here && r->end == EN_ALIVE && !r->boss && s->nhit < EN_HITS) s->hit[s->nhit].r = r, s->hit[s->nhit].key = r->key, s->hit[s->nhit].gen = r->gen, s->hit[s->nhit++].h = l.hit;
        return 1;
    }
    // x: an end
    if (l.gen > r->gen) en_next_life(r, l.gen, ms);
    if (l.why == EN_RELEASED && (l.epoch < r->epoch || r->owner != l.from)) return 1;   // someone else has it already
    en_merge(s, r, l.dealt);
    if (l.why == EN_KILLED) { if (r->end != EN_KILLED) r->end = EN_KILLED, r->end_ms = ms, r->may_return = 0, en_unshow(r); }
    else if (l.dropped && r->end == EN_ALIVE) r->end = EN_RELEASED, r->end_ms = ms, r->owner = -1, en_unshow(r);
    else if (r->end == EN_ALIVE) en_freed(s, r, ms);
    r->seen_ms = ms;
    return 1;
}

// The copy of another's enemy that nobody goes on with: 1 when it should be taken away. (This game's own twin of one, shown as
// another's, is left: it is this game's to run again.)
static inline int en_leftover(const EnSession *s, const EnRec *r) {
    if (!r->here || !r->copy) return 0;
    if (r->end == EN_RELEASED) return 1;
    if (r->end != EN_ALIVE || r->owner >= 0 || s->me < 0) return 0;
    for (int i = 0; i < EN_PLAYERS; i++) {
        float d = en_dist(s, i, r->pos);
        if (d >= 0 && d <= EN_ADOPT_M) return 0;
    }
    return 1;
}

// ---- each frame
typedef struct { EnRec *r; float due; } EnDue;
static inline float en_nearest_other(const EnSession *s, const float pos[3]) {   // -1 nobody whose place is known
    float best = -1;
    for (int i = 0; i < EN_PLAYERS; i++) {
        float d = i == s->me ? -1 : en_dist(s, i, pos);
        if (d >= 0 && (best < 0 || d < best)) best = d;
    }
    return best;
}
static inline uint32_t en_in_range(const EnSession *s, const float pos[3], float range) {
    uint32_t m = 0;
    for (int i = 0; i < EN_PLAYERS; i++) {
        float d = i == s->me ? -1 : en_dist(s, i, pos);
        m |= (uint32_t)(d >= 0 && d <= range) << i;
    }
    return m;
}
static inline int en_interval(const EnSession *s, const EnRec *r, uint64_t ms) {   // between two poses, ms; 0 none
    float d = en_nearest_other(s, r->pos);
    if (d < 0 || d > EN_RANGE_M || r->boss) return 0;
    if (d < 30 || (r->fight_ms && en_ago(ms, r->fight_ms) < 3000 && d < 80)) return 33;
    return d < 80 ? 66 : 250;
}
static inline void en_offer(EnSession *s, EnRec *r, uint64_t ms) {   // an owner that went away, or whose world stands still: to the nearest player
    float mine = en_dist(s, s->me, r->pos), near_d[EN_PLAYERS];
    int by[EN_PLAYERS], n = 0, stopped = s->stopped && en_ago(ms, s->stopped) >= EN_STOPPED_MS;
    for (int i = 0; i < EN_PLAYERS; i++) {
        float d = i == s->me ? -1 : en_dist(s, i, r->pos);
        if (d < 0 || d > EN_RANGE_M) continue;
        int k = n++;
        for (; k > 0 && near_d[k - 1] > d; k--) near_d[k] = near_d[k - 1], by[k] = by[k - 1];
        near_d[k] = d, by[k] = i;
    }
    int away = mine > s->keep_m && n && near_d[0] < mine - EN_MARGIN_M;
    if (r->boss || !n || (!away && !stopped)) { r->far_since = 0, r->offers = 0; return; }
    if (!r->far_since) r->far_since = ms;
    if ((!stopped && en_ago(ms, r->far_since) < (uint64_t)s->hold_ms) || en_ago(ms, r->offer_ms) < EN_OFFER_MS) return;
    // While the world here stands still any player will do: the nearest may be on a Game Over screen too, and doesn't take it.
    int to = by[stopped ? r->offers % n : 0];
    char line[EN_LINE];
    r->offer_ms = ms, r->offers++;
    en_emit(s, 1u << to, line, en_full_line(s, r, 'h', 1u << to, ms, line, sizeof line));
}
static inline void en_tick(EnSession *s, uint64_t ms) {
    double dt = s->tick_ms ? (double)en_ago(ms, s->tick_ms) : 0;
    s->tick_ms = ms;
    for (int i = 0; i < EN_PLAYERS; i++) en_clock_tick(&s->clock[i], (double)ms);
    s->tokens = fmin(EN_BURST, s->tokens + dt * EN_RATE / 1000);
    if (s->me < 0) return;
    uint32_t others = en_others(s);
    EnDue due[EN_MAX];
    int nd = 0;
    for (int i = 0; i < EN_MAX; i++) {
        EnRec *r = &s->e[i];
        if (!r->used) continue;
        if (r->end != EN_ALIVE) {   // an end is remembered while it can still be asked about
            if (!r->here && ((r->end == EN_RELEASED && en_ago(ms, r->end_ms) > 30000) || (!r->placed && en_ago(ms, r->end_ms) > 600000))) r->used = 0;
            continue;
        }
        if (en_theirs(s, r)) {
            float d = en_dist(s, s->me, r->pos);
            uint64_t limit = d >= 0 && d <= EN_RANGE_M ? EN_SILENT_MS : EN_SILENT_FAR_MS, talk = s->pl[r->owner].talk_ms;
            // Their lines go on without a word about it. (No lines at all is a bad connection: they still have it.)
            if (r->here && talk > r->heard_ms + limit) s->st[r->owner].stale++, en_freed(s, r, ms);
            else if (!r->here && en_ago(ms, r->heard_ms) > 60000) r->used = 0;
            else if (r->here && r->joined && r->dealt[s->me] > r->told && en_ago(ms, r->hit_ms) >= EN_HIT_MS) {
                if (r->hit_ms) s->st[r->owner].repeated++;
                en_send_total(s, r, ms);
            }
            continue;
        }
        if (r->owner < 0) {   // nobody's
            if (!r->here) { if (en_ago(ms, r->seen_ms) > 60000) r->used = 0; continue; }
            if (r->shown == 0 || en_leftover(s, r)) continue;
            if (s->stopped && en_in_range(s, r->pos, EN_RANGE_M)) continue;   // it would stand still for everybody
            uint64_t wait = (uint64_t)en_rank(s, r) * EN_RANK_MS, from = r->free_ms;
            if (others && from < s->join_ms + EN_JOIN_MS) from = s->join_ms + EN_JOIN_MS;
            if (ms >= from + wait) en_own(s, r, r->epoch + 1, ms);
            else continue;
        }
        // mine
        if (r->prev_ms && r->here_ms - r->prev_ms < 200 && dist3(r->pos, r->prev) > 4) r->jump++, r->dirty = 1, r->prev_ms = 0;   // it warped
        if (!others) { r->far_since = 0; continue; }
        en_offer(s, r, ms);
        if (r->dirty && en_ago(ms, r->full_ms) >= 33) { en_send_full(s, r, others, ms); continue; }
        uint32_t in = en_in_range(s, r->pos, EN_RANGE_M + 30), unknown = others;
        for (int p = 0; p < EN_PLAYERS; p++) if (s->pl[p].known) unknown &= ~(1u << p);
        if (en_ago(ms, r->far_ms) >= EN_FULL_FAR_MS) { en_send_full(s, r, others, ms); continue; }
        if (en_ago(ms, r->full_ms) >= EN_FULL_MS && (in | unknown)) {
            uint64_t far = r->far_ms;
            en_send_full(s, r, in | unknown, ms), r->far_ms = far;
            continue;
        }
        int every = en_interval(s, r, ms);
        if (!every) continue;
        int moved = dist3(r->pos, r->sent) > 0.004f || quat_diff(r->q, r->sentq) > 0.008f;
        if (!moved && r->resting) continue;
        if (en_ago(ms, r->pose_ms) + 4 < (uint64_t)every) continue;
        due[nd].r = r, due[nd++].due = (float)(en_ago(ms, r->pose_ms)) / (float)every;
    }
    while (nd > 0 && s->tokens > 0) {   // the longest overdue first, by its own interval: nothing waits for ever
        int k = 0;
        for (int i = 1; i < nd; i++) if (due[i].due > due[k].due) k = i;
        EnRec *r = due[k].r;
        due[k] = due[--nd];
        int moved = dist3(r->pos, r->sent) > 0.004f || quat_diff(r->q, r->sentq) > 0.008f, every = en_interval(s, r, ms);
        char line[256], id[24];
        uint32_t to = en_in_range(s, r->pos, EN_RANGE_M);
        en_id(id, sizeof id, r);
        uint64_t still = r->resting && en_ago(ms, r->pose_ms) > (uint64_t)every * 2 ? (uint64_t)every : 0;   // it began to move just now
        int n = snprintf(line, sizeof line, "E p %x %d %s %u %u %llu %u %.3f %.3f %.3f %.4f %.4f %.4f %.4f %llu ;\n", to, s->me, id, r->gen, r->epoch,
                         (unsigned long long)ms, r->jump, r->pos[0], r->pos[1], r->pos[2], r->q[0], r->q[1], r->q[2], r->q[3], (unsigned long long)still);
        en_emit(s, to, line, (size_t)n);
        s->tokens -= n * __builtin_popcount(to);
        r->pose_ms = ms, r->resting = !moved, memcpy(r->sent, r->pos, 12), memcpy(r->sentq, r->q, 16);
    }
}

// ---- where to show another's enemy now
static inline int en_at(const EnRec *r, double t, float pos[3], float q[4], float vel[3], uint32_t *jump) {   // t: the sender's clock
    if (!r->n) return 0;
    const EnSample *b = &r->ring[(r->head + EN_RING - 1) % EN_RING], *a = b;
    for (int i = 1; i < r->n && t < b->ms; i++) {
        a = &r->ring[(r->head + EN_RING - 1 - i) % EN_RING];
        if (t >= a->ms) break;
        b = a;
    }
    memset(vel, 0, 12);
    if (t >= b->ms) {   // past the last one: on at its speed, slowing, for a moment
        const EnSample *p = r->n > 1 ? &r->ring[(r->head + EN_RING - 2) % EN_RING] : NULL;
        memcpy(pos, b->pos, 12), memcpy(q, b->q, 16), *jump = b->jump;
        double span = p ? b->ms - p->ms : 0, ahead = fmin(t - b->ms, EN_AHEAD_MS);
        if (!p || p->jump != b->jump || span < 5 || span > 300) return 1;
        double far = ahead - ahead * ahead / (2.0 * EN_AHEAD_MS);
        for (int k = 0; k < 3; k++) {
            float v = (float)((b->pos[k] - p->pos[k]) / span);
            pos[k] += v * (float)far, vel[k] = t - b->ms < EN_AHEAD_MS ? v * (float)(1 - ahead / EN_AHEAD_MS) : 0;
        }
        return 1;
    }
    if (a == b || t <= a->ms || a->jump != b->jump) { memcpy(pos, a->pos, 12), memcpy(q, a->q, 16), *jump = a->jump; return 1; }
    float span = (float)(b->ms - a->ms), f = (float)((t - a->ms) / span);
    for (int k = 0; k < 3; k++) vel[k] = (b->pos[k] - a->pos[k]) / span, pos[k] = a->pos[k] + f * (b->pos[k] - a->pos[k]);
    p2_slerp(a->q, b->q, f, q);
    *jump = b->jump;
    return 1;
}
// Where its copy belongs this frame. 0: nothing to show it from, it is left to itself.
static inline int en_show(EnSession *s, EnRec *r, uint64_t ms, float pos[3], float q[4]) {
    if (!en_theirs(s, r) || !s->clock[r->owner].have) return 0;
    if (en_dist(s, s->me, r->pos) > EN_RANGE_M + 15) { en_unshow(r); return 0; }   // too far for poses: its own AI has it till this player comes nearer
    const EnClock *c = &s->clock[r->owner];
    double lag = c->delay > r->gap * 1.4 ? c->delay : fmin(r->gap * 1.4, EN_DELAY_MAX_MS), t = (double)ms - en_clock_off(c) - lag;
    float at[3], aq[4], vel[3];
    uint32_t jump;
    if (!en_at(r, t, at, aq, vel, &jump)) return 0;
    if (r->fresh) r->out_jump = jump, r->fresh = 0;
    float dt = (float)((double)en_ago(ms, r->out_ms));
    if (r->placed_once && jump == r->out_jump && dt >= 0 && dt < 1000) {   // what the poses did not promise is eased in, not jumped to
        float off[3];
        for (int k = 0; k < 3; k++) off[k] = r->want[k] + vel[k] * dt - at[k];
        if (sqrtf(off[0] * off[0] + off[1] * off[1] + off[2] * off[2]) > 0.03f)
            for (int k = 0; k < 3; k++) r->err[k] += off[k];
        float keep = expf(-dt / 110), len = sqrtf(r->err[0] * r->err[0] + r->err[1] * r->err[1] + r->err[2] * r->err[2]);
        if (len > 12) memset(r->err, 0, 12), s->st[r->owner].snaps++;
        for (int k = 0; k < 3; k++) r->err[k] *= keep;
        p2_slerp(r->outq, aq, 1 - expf(-dt / 40), q);
    } else {
        if (r->placed_once) s->st[r->owner].snaps++;
        memset(r->err, 0, 12), memcpy(q, aq, 16);
    }
    memcpy(r->want, at, 12);
    for (int k = 0; k < 3; k++) pos[k] = at[k] + r->err[k];
    memcpy(r->out, pos, 12), memcpy(r->outq, q, 16), r->out_ms = (double)ms, r->out_jump = jump, r->placed_once = 1;
    return 1;
}
