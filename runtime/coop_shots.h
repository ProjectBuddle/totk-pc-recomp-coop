// Whose shot is it (coop.c coop_shots.inc)? An enemy's owner decides its shots: every other game shows exactly the owner's, by the
// copy's own shot when it fires at about the same moment, else by one made for it. These rules pair the two and never let both
// stand. No reads of the game: tests/coop_units.c checks them.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SHOT_WINDOW_S 0.7    // the owner's shot and the copy's own are one attack when they come this near each other
#define SHOT_WAIT_S 0.3      // the owner's shot waits this long for the copy to fire by itself, then it is made
#define SHOT_GIVE_UP_S 1.0   // a copy that couldn't be made to fire by then (no bow, no arrow ready): left out

enum { SHOT_NONE, SHOT_ARROW, SHOT_BALL, SHOT_STREAM };
// What the enemies' ShooterParams list, by how it can be shown elsewhere. Arrows: the copy's own bow can be made to fire. Balls:
// one thing in flight, a display copy can stand in for it. Streams: many short-lived puffs a second; the copy's own take the
// owner's aim when they pair up and are left alone when not. Everything else (shock waves, fields, golem arms, boss attacks)
// belongs to a blow the copy makes itself.
static inline int shot_kind(const char *name) {
    static const char *const ball[] = {"Rock_Weapon", "Rock_Moriblin", "Horablin_Rock_Weapon", "Bokoblin_Boss_Rock_Weapon", "Octarock_Bullet",
                                       "Octarock_Bullet_L", "Octarock_SnowBullet", "LikeLikeRock", "Lizalfos_Water", "Lizalfos_ElectricWaterBall",
                                       "Lizalfos_IceBall", "Wizzrobe_WeatherFireBall", "Wizzrobe_WeatherIceBall"},
                      *const stream[] = {"LizalfosFlame", "LikeLikeFlame", "LikeLikeIce", "LikeLikeElectric", "LynelFlame"};
    if (!strcmp(name, "NormalArrow")) return SHOT_ARROW;
    for (size_t i = 0; i < sizeof ball / sizeof *ball; i++)
        if (!strcmp(name, ball[i])) return SHOT_BALL;
    for (size_t i = 0; i < sizeof stream / sizeof *stream; i++)
        if (!strcmp(name, stream[i])) return SHOT_STREAM;
    return SHOT_NONE;
}

// ---- the lines ("j", coop_relay.h). Numbers of an untrusted game: finite, in the world.
typedef struct {
    int owner, kind, flag;   // flag: the launch's fifth argument (the aim is a velocity)
    uint32_t id;             // the owner's own count of shots
    unsigned long long enemy;
    float start[3], aim[3];  // the launch's two vectors, as the owner's game gave them
    char name[40];
} ShotLine;
static inline int shot_num(const float *v, int n, float max) {
    for (int i = 0; i < n; i++)
        if (!isfinite(v[i]) || fabsf(v[i]) > max) return 0;
    return 1;
}
static inline int shot_line_make(char *out, size_t cap, const ShotLine *s) {
    int n = snprintf(out, cap, "j s %d %x %llx %d %.4f %.4f %.4f %.5f %.5f %.5f %s\n", s->owner, s->id, s->enemy, s->flag, s->start[0], s->start[1],
                     s->start[2], s->aim[0], s->aim[1], s->aim[2], s->name);
    return n > 0 && (size_t)n < cap ? n : 0;
}
static inline int shot_line_read(const char *line, int players, ShotLine *s) {
    memset(s, 0, sizeof *s);
    if (sscanf(line, "j s %d %x %llx %d %f %f %f %f %f %f %39s", &s->owner, &s->id, &s->enemy, &s->flag, &s->start[0], &s->start[1], &s->start[2],
               &s->aim[0], &s->aim[1], &s->aim[2], s->name) != 11)
        return 0;
    s->kind = shot_kind(s->name);
    return s->owner >= 0 && s->owner < players && s->enemy && s->kind != SHOT_NONE && (s->flag == 0 || s->flag == 1) &&
           shot_num(s->start, 3, 20000) && shot_num(s->aim, 3, 20000);
}

// ---- pairing
enum { SHOTS_IN = 32, SHOTS_EARLY = 32 };
enum { SHOT_FREE, SHOT_WAITS, SHOT_SHOWN };   // shown: the copy's own shot took it, or one was made
typedef struct { int state; ShotLine s; double at; } ShotIn;
typedef struct { int used; int owner; unsigned long long enemy; char name[40]; double at; } ShotEarly;   // the copy fired first: taken back
typedef struct { ShotIn in[SHOTS_IN]; ShotEarly early[SHOTS_EARLY]; } ShotBook;

// The owner's shot came. Returns its place, -1 for one had already or no room.
static inline int shot_came(ShotBook *b, const ShotLine *s, double t) {
    int fr = -1;
    for (int i = 0; i < SHOTS_IN; i++) {
        if (b->in[i].state && b->in[i].s.owner == s->owner && b->in[i].s.id == s->id) return -1;
        if (fr < 0 && !b->in[i].state) fr = i;
    }
    if (fr < 0) return -1;
    b->in[fr].state = SHOT_WAITS, b->in[fr].s = *s, b->in[fr].at = t;
    for (int i = 0; i < SHOTS_EARLY; i++) {   // the copy already fired this one, and it was taken back: made at once
        ShotEarly *e = &b->early[i];
        if (!e->used || e->owner != s->owner || e->enemy != s->enemy || strcmp(e->name, s->name)) continue;
        int now = t - e->at < SHOT_WINDOW_S;
        e->used = 0;
        if (now) { b->in[fr].at = t - SHOT_WAIT_S - 0.001; break; }
    }
    return fr;
}
// The copy of `enemy` is firing `name` by itself: the owner's shot it stands for (the oldest waiting), or -1: none came yet. Then
// the shot is to be taken back and is remembered (streams aren't: left alone).
static inline int shot_fired(ShotBook *b, int owner, unsigned long long enemy, const char *name, double t) {
    int best = -1;
    for (int i = 0; i < SHOTS_IN; i++) {
        const ShotIn *q = &b->in[i];
        if (q->state != SHOT_WAITS || q->s.owner != owner || q->s.enemy != enemy || strcmp(q->s.name, name) || t - q->at >= SHOT_WINDOW_S) continue;
        if (best < 0 || q->at < b->in[best].at) best = i;
    }
    if (best >= 0) { b->in[best].state = SHOT_SHOWN; return best; }
    if (shot_kind(name) == SHOT_STREAM) return -1;
    int k = 0;
    for (int i = 0; i < SHOTS_EARLY; i++) {
        if (!b->early[i].used) { k = i; break; }
        if (b->early[i].at < b->early[k].at) k = i;
    }
    ShotEarly *e = &b->early[k];
    memset(e, 0, sizeof *e);
    e->used = 1, e->owner = owner, e->enemy = enemy, e->at = t, snprintf(e->name, sizeof e->name, "%s", name);
    return -1;
}
// Is this waiting shot to be made now?
static inline int shot_due(const ShotIn *q, double t) { return q->state == SHOT_WAITS && q->s.kind != SHOT_STREAM && t - q->at >= SHOT_WAIT_S; }
// Forget what can no longer pair up or be made. A shown one is kept until its owner's ends (shot_ended) or `keep` seconds.
static inline void shots_age(ShotBook *b, double t, double keep) {
    for (int i = 0; i < SHOTS_IN; i++)
        if ((b->in[i].state == SHOT_WAITS && t - b->in[i].at > SHOT_GIVE_UP_S + SHOT_WAIT_S) || (b->in[i].state == SHOT_SHOWN && t - b->in[i].at > keep))
            b->in[i].state = SHOT_FREE;
    for (int i = 0; i < SHOTS_EARLY; i++)
        if (b->early[i].used && t - b->early[i].at >= SHOT_WINDOW_S) b->early[i].used = 0;
}
static inline int shot_find(const ShotBook *b, int owner, uint32_t id) {
    for (int i = 0; i < SHOTS_IN; i++)
        if (b->in[i].state && b->in[i].s.owner == owner && b->in[i].s.id == id) return i;
    return -1;
}
