// Whole co-op sessions of runtime/coop_enemy.h without the game: two to four simulated games, each with its own world, clock and
// network thread, and a relay with delay, jitter, stalls and cuts between them (tests/coop_enemy_test.py builds and runs this).
// Usage: coop_enemy_sim            the tests' names, one a line
//        coop_enemy_sim <name>     runs one, for 2, 3 and 4 players, hosted by a player and on a server; exit 0 when every check held
#include <stdarg.h>
#include "coop_enemy.h"

static int g_fails, g_n, g_server;   // g_server: ids 1..n, nobody hosts; else ids 0..n-1, player 0 is the relay
static void check(int ok, int line, const char *what, const char *fmt, ...) {
    if (ok || g_fails++ > 20) return;
    va_list ap;
    printf("%d players%s: line %d: %s: ", g_n, g_server ? ", server" : "", line, what);
    va_start(ap, fmt), vprintf(fmt, ap), va_end(ap), printf("\n");
}
#define CHECK(x, ...) check(!!(x), __LINE__, #x, __VA_ARGS__)

static uint32_t g_seed = 1;
static uint32_t rnd(void) { g_seed ^= g_seed << 13, g_seed ^= g_seed >> 17, g_seed ^= g_seed << 5; return g_seed; }
static double rnd01(void) { return rnd() / 4294967296.0; }

enum { STEP = 4, FRAME = 16, FOES = 24, HOPQ = 1 << 14, TRUTH = 512 };
#define FULL 100
#define LOAD_M 120.0f

typedef struct { double due; uint32_t to; int from; char line[EN_LINE]; } Msg;
typedef struct { Msg *q; int h, t; double last; } Hop;
typedef struct { int loaded, life, deaths, counted; EnRec *r; float pos[3]; int copy; } Actor;   // one enemy in one game's world
typedef struct {
    EnSession *s;
    int id, on, tick;            // on: connected
    double clock, stall_until, away_until;   // clock: its machine's; away: a loading screen, no frames
    float pos[3];
    Actor a[FOES];
    uint8_t beaten[FOES];        // the beaten list
    Hop up, down;
    double join_at;
} Game;
typedef struct { float pos[3]; double t; } Truth;
static Game g_g[EN_PLAYERS];
static double g_now;             // ms
static double g_delay, g_jitter, g_stall_every, g_stall_ms;
static struct { uint64_t key; float home[3], r, speed; int placed, maker, spawned; Truth truth[EN_PLAYERS][TRUTH]; int nt[EN_PLAYERS]; } g_foe[FOES];
static int g_nfoe;
static double g_twice[FOES], g_twice_most;   // ms a foe was run by two games that could both see it, now and at most
static int g_frame_old;         // ms a frame's time lies before that of lines heard while it waited for the lock
static double g_err_sum; static long g_err_n; static double g_err_most; static int g_errs[1000];
static long g_bytes;

static uint64_t ms_of(const Game *g) { return (uint64_t)(g_now + g->clock); }
static void hop_put(Hop *h, uint32_t to, int from, const char *line, double extra, double stall_until) {
    if (((h->t + 1) & (HOPQ - 1)) == (h->h & (HOPQ - 1))) { CHECK(0, "a queue ran full"); return; }
    Msg *m = &h->q[h->t++ & (HOPQ - 1)];
    double due = g_now + extra * (g_delay + rnd01() * g_jitter);
    if (extra > 0 && due < stall_until) due = stall_until;
    if (due < h->last) due = h->last;
    h->last = due, m->due = due, m->to = to, m->from = from, snprintf(m->line, sizeof m->line, "%s", line);
}
static double half(const Game *g) { return g->id == 0 ? 0 : 0.5; }   // the hosting player's own lines cross no network
static void send_line(void *ctx, uint32_t to, const char *line, size_t n) {
    Game *g = ctx;
    if (!g->on) return;
    g_bytes += (long)n;
    char l[EN_LINE];
    snprintf(l, sizeof l, "%.*s", (int)(n - 1), line);
    hop_put(&g->up, to, g->id, l, half(g), g->stall_until);
}
static Game *by_id(int id) {
    for (int i = 0; i < g_n; i++) if (g_g[i].id == id) return &g_g[i];
    return NULL;
}
static void beat(Game *g, int f) {   // coop.c's beaten list
    if (!g_foe[f].placed || g->beaten[f]) return;
    g->beaten[f] = 1;
    char d[32];
    snprintf(d, sizeof d, "D %d\n", f);
    send_line(g, 0x1f, d, strlen(d));
}
static void take_line(Game *g, const Msg *m) {
    int f;
    if (sscanf(m->line, "D %d", &f) == 1) {
        if (!g->beaten[f]) g->beaten[f] = 1, en_beaten(g->s, g_foe[f].key, 1, ms_of(g));
    } else en_line(g->s, m->line, m->from, ms_of(g));
}
static void net(void) {
    for (int i = 0; i < g_n; i++) {
        Game *g = &g_g[i];
        while (g->up.h != g->up.t && g->up.q[g->up.h & (HOPQ - 1)].due <= g_now) {
            Msg *m = &g->up.q[g->up.h++ & (HOPQ - 1)];
            for (int k = 0; k < g_n; k++)
                if (&g_g[k] != g && g_g[k].on && (m->to >> g_g[k].id & 1)) hop_put(&g_g[k].down, m->to, m->from, m->line, half(&g_g[k]), g_g[k].stall_until);
        }
        while (g->down.h != g->down.t && g->down.q[g->down.h & (HOPQ - 1)].due <= g_now) take_line(g, &g->down.q[g->down.h++ & (HOPQ - 1)]);
        if (g_stall_every > 0 && half(g) > 0 && fmod(g_now + 777 * i, g_stall_every) < STEP) g->stall_until = g_now + g_stall_ms;
    }
}
static void leave(Game *g) {   // its connection is gone: it knows, and the relay tells the others
    g->on = 0, g->up.h = g->up.t, g->down.h = g->down.t;
    en_join(g->s, -1, ms_of(g));
    for (int k = 0; k < g_n; k++) if (&g_g[k] != g && g_g[k].on) en_player_gone(g_g[k].s, g->id, ms_of(&g_g[k]));
}
static void join(Game *g) {
    g->on = 1, g->up.last = g->down.last = g_now, en_join(g->s, g->id, ms_of(g));
    for (int k = 0; k < g_n; k++)   // the beaten lists meet, as "D ... r" lines
        for (int f = 0; f < g_nfoe && g_g[k].on; f++)
            if (g->beaten[f] != g_g[k].beaten[f] && g_foe[f].placed)
                en_beaten(g->beaten[f] ? g_g[k].s : g->s, g_foe[f].key, 0, ms_of(g->beaten[f] ? &g_g[k] : g)), g->beaten[f] = g_g[k].beaten[f] = 1;
}
static void actor_load(Game *g, int f, const float *pos, int life) {
    Actor *a = &g->a[f];
    static const float up[4] = {0, 0, 0, 1};
    a->loaded = 1, a->life = life, a->copy = 0, memcpy(a->pos, pos, 12);
    if (!g_foe[f].placed && g_foe[f].maker == g->id && !g_foe[f].key) {
        a->r = en_make(g->s, "Enemy_Test", a->pos, up, life, FULL, ms_of(g));
        g_foe[f].key = a->r ? a->r->key : 0;
    } else a->r = en_seen(g->s, g_foe[f].placed, g_foe[f].key, "Enemy_Test", a->pos, up, life, FULL, ms_of(g));
}
static void actor_unload(Game *g, int f) {
    Actor *a = &g->a[f];
    if (a->loaded && a->r) en_gone(g->s, a->r, ms_of(g));
    a->loaded = 0, a->r = NULL;
}
static void walk(Game *g, int f) {   // the enemy's own AI in one world
    float r = g_foe[f].r, w = g_foe[f].speed / (r > 0 ? r : 1), t = (float)(g_now / 1000) * w + (float)f;
    Actor *a = &g->a[f];
    float want[3] = {g_foe[f].home[0] + r * sinf(t), g_foe[f].home[1], g_foe[f].home[2] + r * cosf(t)}, d = dist3(want, a->pos);
    float step = g_foe[f].speed * 1.5f * FRAME / 1000;   // toward its path, no jump when another game's enemy becomes this one's
    for (int k = 0; k < 3; k++) a->pos[k] += d > step ? (want[k] - a->pos[k]) * step / d : want[k] - a->pos[k];
}
static void frame(Game *g) {
    uint64_t ms = ms_of(g) - (uint64_t)g_frame_old;
    EnSession *s = g->s;
    for (int k = 0; k < g_n; k++) {
        Game *o = &g_g[k];
        en_player(s, o->id, g->on && o->on, 1, o->pos, ms);
        if (g->on && o->on && o != g && g_now > o->stall_until) en_heard(s, o->id, ms);   // their other lines
    }
    for (int f = 0; f < g_nfoe; f++) {
        Actor *a = &g->a[f];
        if (g_foe[f].placed) {
            float d = dist3(g->pos, g_foe[f].home);
            if (!a->loaded && d < LOAD_M && !g->beaten[f]) actor_load(g, f, g_foe[f].home, FULL);
            else if (a->loaded && d > LOAD_M + 20) actor_unload(g, f);
        } else {
            EnRec *r = g_foe[f].key ? en_find(s, 0, g_foe[f].key) : NULL;
            if (!a->loaded && r && en_theirs(s, r) && dist3(r->pos, g->pos) < 100) actor_load(g, f, r->pos, FULL), a->copy = 1, a->r ? a->r->copy = 1 : 0;
            else if (a->loaded && dist3(a->pos, g->pos) > EN_RANGE_M) actor_unload(g, f);
        }
        if (!a->loaded || !a->r) continue;
        EnRec *r = a->r;
        if (r->key != g_foe[f].key || !r->used) { a->r = en_seen(s, g_foe[f].placed, g_foe[f].key, "Enemy_Test", a->pos, (float[4]){0, 0, 0, 1}, a->life, FULL, ms); if (a->r) a->r->copy = (uint8_t)a->copy; continue; }
        int was = r->end, want = en_life(s, r, a->life, ms);
        a->life = want;
        if (a->life <= 0) { a->deaths++, a->counted += en_counts(s, r, was), beat(g, f), en_gone(s, r, ms), a->loaded = 0, a->r = NULL; continue; }
        if (r->late) { actor_unload(g, f); continue; }
        if (en_leftover(s, r)) { actor_unload(g, f); continue; }
        float p[3], q[4] = {0, 0, 0, 1};
        if (en_theirs(s, r)) {
            if (en_show(s, r, ms, p, q)) {
                memcpy(a->pos, p, 12);
                Game *o = by_id(r->owner);
                const EnClock *c = &s->clock[r->owner];
                double lag = c->delay > r->gap * 1.4 ? c->delay : fmin(r->gap * 1.4, EN_DELAY_MAX_MS), t = (double)ms - en_clock_off(c) - lag - o->clock;
                for (int i = 0; i < TRUTH - 1 && i < g_foe[f].nt[r->owner] - 1; i++) {   // where the owner had it then
                    Truth *b = &g_foe[f].truth[r->owner][(g_foe[f].nt[r->owner] - 1 - i) % TRUTH], *e = &g_foe[f].truth[r->owner][(g_foe[f].nt[r->owner] - 2 - i) % TRUTH];
                    if (e->t > t || b->t < t || b->t - e->t > 3 * FRAME) continue;
                    double u = (t - e->t) / (b->t - e->t);
                    float at[3];
                    for (int k = 0; k < 3; k++) at[k] = e->pos[k] + (float)u * (b->pos[k] - e->pos[k]);
                    double err = dist3(at, p);
                    g_err_sum += err, g_err_n++, g_errs[err < 9.99 ? (int)(err * 100) : 999]++;
                    if (err > g_err_most) g_err_most = err;
                    break;
                }
            }
        } else {
            if (!s->stopped) walk(g, f);
            en_pose_in(r, a->pos, q, ms);
            Truth *t = &g_foe[f].truth[g->id][g_foe[f].nt[g->id]++ % TRUTH];
            memcpy(t->pos, a->pos, 12), t->t = g_now;
        }
    }
    en_tick(s, ms);
}
static void run(double ms) {
    for (double end = g_now + ms; g_now < end; g_now += STEP) {
        net();
        for (int i = 0; i < g_n; i++)
            if (((long)(g_now / STEP) + i) % (FRAME / STEP) == 0 && g_now >= g_g[i].away_until) frame(&g_g[i]);
        for (int f = 0; f < g_nfoe; f++) {
            int own = 0;
            for (int i = 0; i < g_n; i++) own += g_g[i].on && g_now >= g_g[i].away_until && g_g[i].a[f].loaded && g_g[i].a[f].r && en_mine(g_g[i].s, g_g[i].a[f].r);
            g_twice[f] = own > 1 ? g_twice[f] + STEP : 0;
            if (g_twice[f] > g_twice_most) g_twice_most = g_twice[f];
        }
    }
}
static void setup(int n, int server) {
    g_n = n, g_server = server, g_now = 1000, g_nfoe = 0, g_seed = 12345u + (uint32_t)n * 7 + (uint32_t)server;
    g_delay = 30, g_jitter = 5, g_stall_every = g_stall_ms = 0, g_twice_most = 0, g_err_sum = g_err_most = 0, g_err_n = 0, g_bytes = 0, g_frame_old = 0;
    memset(g_errs, 0, sizeof g_errs), memset(g_foe, 0, sizeof g_foe), memset(g_twice, 0, sizeof g_twice);
    for (int i = 0; i < EN_PLAYERS; i++) {
        Game *g = &g_g[i];
        Msg *u = g->up.q ? g->up.q : malloc(sizeof(Msg) * HOPQ), *d = g->down.q ? g->down.q : malloc(sizeof(Msg) * HOPQ);
        EnSession *s = g->s ? g->s : malloc(sizeof *s);
        memset(g, 0, sizeof *g);
        g->up.q = u, g->down.q = d, g->s = s, g->id = i + server;
        g->clock = 60000.0 * 7 * i + 1e6;   // clocks minutes apart
        s->send = send_line, s->ctx = g;
        en_init(s, 0xabc0u + (uint64_t)i), s->map = 7;
        g->pos[0] = 3.0f * (float)i, g->pos[2] = 0;
    }
}
static void all_join(void) { for (int i = 0; i < g_n; i++) join(&g_g[i]); }
static int foe(float x, float z, float speed) {   // a placed one
    int f = g_nfoe++;
    g_foe[f].key = 0xf00d000000000000ull + (uint64_t)f, g_foe[f].placed = 1, g_foe[f].home[0] = x, g_foe[f].home[2] = z, g_foe[f].speed = speed, g_foe[f].r = speed > 0 ? 6 : 0;
    return f;
}
static int spawned(Game *g, float x, float z, float speed) {
    int f = g_nfoe++;
    g_foe[f].maker = g->id, g_foe[f].home[0] = x, g_foe[f].home[2] = z, g_foe[f].speed = speed, g_foe[f].r = speed > 0 ? 6 : 0;
    actor_load(g, f, g_foe[f].home, FULL);
    return f;
}
static void hit(Game *g, int f, int dmg) { if (g->a[f].loaded && g->a[f].r) en_own_hit(g->s, g->a[f].r, NULL, ms_of(g)); if (g->a[f].loaded) g->a[f].life = g->a[f].life > dmg ? g->a[f].life - dmg : 0; }
static int owner_seen(int f) {   // the owner every game that has it agrees on; -2 they don't
    int o = -3;
    for (int i = 0; i < g_n; i++)
        if (g_g[i].on && g_g[i].a[f].loaded && g_g[i].a[f].r) o = o == -3 || o == g_g[i].a[f].r->owner ? g_g[i].a[f].r->owner : -2;
    return o;
}
static double err_share(double part) {
    long want = (long)(part * (double)g_err_n), sum = 0;
    for (int i = 0; i < 1000; i++) if ((sum += g_errs[i]) > want) return (i + 1) / 100.0;
    return 10;
}
static void same_end(int f, int life, const char *what) {   // everyone near it: one owner, that life
    for (int i = 0; i < g_n; i++) {
        Actor *a = &g_g[i].a[f];
        if (!g_g[i].on || dist3(g_g[i].pos, g_foe[f].home) > 90) continue;
        if (life > 0) CHECK(a->loaded && a->life == life, "%s: enemy %d in game %d: loaded %d, life %d, not %d", what, f, g_g[i].id, a->loaded, a->life, life);
        else CHECK(!a->loaded, "%s: enemy %d in game %d still there, life %d", what, f, g_g[i].id, a->life);
    }
    if (life > 0) CHECK(owner_seen(f) >= 0, "%s: enemy %d: owner %d", what, f, owner_seen(f));
}
static void others_far(float x) { g_g[0].pos[0] = 0; for (int i = 1; i < g_n; i++) g_g[i].pos[0] = x + 4 * (float)i; }   // player 0's game is the nearest
static void bad_net(void) { g_delay = 200, g_jitter = 100, g_stall_every = 10000, g_stall_ms = 2000; }

// ---- the tests. Each runs in a fresh session of g_n players.
static void t_lan_places(void) {
    for (int i = 0; i < 6; i++) foe(10.0f + 4 * (float)i, 20, 4);
    all_join(), run(6000);
    g_err_n = 0, g_err_most = 0, g_twice_most = 0, memset(g_errs, 0, sizeof g_errs), g_bytes = 0;
    run(30000);
    if (getenv("SIM_SAY")) printf("good line, %d players%s: half %.2f m, 95%% %.2f, worst %.2f; %ld bytes a second\n", g_n, g_server ? ", server" : "", err_share(0.5), err_share(0.95), g_err_most, g_bytes / 30);
    CHECK(err_share(0.95) <= 0.05 && g_err_most <= 0.3, "95%% %.2f m, worst %.2f", err_share(0.95), g_err_most);
    CHECK(g_twice_most == 0, "%.0f ms", g_twice_most);
    for (int i = 0; i < g_n; i++) for (int p = 0; p < EN_PLAYERS; p++) CHECK(!g_g[i].s->st[p].snaps && !g_g[i].s->st[p].stale, "game %d: %u snaps, %u stale", i, g_g[i].s->st[p].snaps, g_g[i].s->st[p].stale);
    CHECK(g_bytes / 30 < 6 * 5000, "%ld bytes a second for 6 enemies", g_bytes / 30);
}
static void t_frame_behind(void) {   // the network threads take the time themselves, so a line can be newer than the frame that reads it
    int f = foe(5, 20, 4), u = spawned(&g_g[0], 5, 5, 3);
    g_frame_old = 12, all_join(), run(20000);
    hit(&g_g[1], f, 10), run(3000);
    same_end(f, FULL - 10, "frames behind"), same_end(u, FULL, "frames behind");
    CHECK(g_twice_most == 0, "%.0f ms", g_twice_most);
    for (int i = 0; i < g_n; i++) for (int p = 0; p < EN_PLAYERS; p++) CHECK(g_g[i].s->st[p].owner_changes <= 2, "game %d: %u owner changes", i, g_g[i].s->st[p].owner_changes);
}
static void t_bad_places(void) {
    for (int i = 0; i < 6; i++) foe(10.0f + 4 * (float)i, 20, 4);
    all_join(), bad_net(), run(60000);
    if (getenv("SIM_SAY")) printf("bad line, %d players%s: half %.2f m, 95%% %.2f, worst %.2f; %ld bytes a second\n", g_n, g_server ? ", server" : "", err_share(0.5), err_share(0.95), g_err_most, g_bytes / 60);
    CHECK(err_share(0.5) <= 0.10, "half %.2f m, 95%% %.2f, worst %.2f", err_share(0.5), err_share(0.95), g_err_most);
    g_stall_every = 0, run(5000);
    for (int f = 0; f < 6; f++) same_end(f, FULL, "bad line");
}
static void t_first_claim(void) {   // the nearest gets it, and two at the same distance still make one owner
    int f = foe(0, 40, 0);
    g_g[0].pos[0] = -10, g_g[1].pos[0] = 10;
    for (int i = 2; i < g_n; i++) g_g[i].pos[0] = 30;
    all_join(), run(8000);
    CHECK(owner_seen(f) == g_g[0].id, "owner %d", owner_seen(f));
    CHECK(g_twice_most <= 120, "%.0f ms", g_twice_most);
    uint32_t e = g_g[0].a[f].r->epoch;
    for (int k = 0; k < 40; k++) g_g[k & 1].pos[0] += k & 2 ? 0.4f : -0.4f, run(250);   // both shift about
    CHECK(g_g[0].a[f].r->epoch == e, "changed hands %u times", g_g[0].a[f].r->epoch - e);
}
static void t_walk_away(void) {   // the owner goes: one hand-over, nobody else's life lost, no flapping on the way back
    int f = foe(0, 5, 3);
    g_g[0].pos[0] = 0;
    for (int i = 1; i < g_n; i++) g_g[i].pos[0] = 12.0f + 3 * (float)i;
    all_join(), run(5000);
    CHECK(owner_seen(f) == g_g[0].id, "owner %d", owner_seen(f));
    for (int i = 0; i < g_n; i++) hit(&g_g[i], f, 7);
    for (int k = 0; k < 100; k++) g_g[0].pos[0] -= 1, run(100);
    CHECK(owner_seen(f) == g_g[1].id, "owner %d", owner_seen(f));
    CHECK(g_twice_most <= 150, "%.0f ms", g_twice_most);
    uint32_t e = g_g[1].a[f].r->epoch;
    for (int k = 0; k < 100; k++) g_g[0].pos[0] += 1, run(100);
    CHECK(owner_seen(f) == g_g[1].id && g_g[1].a[f].r->epoch == e, "owner %d", owner_seen(f));
    same_end(f, FULL - 7 * g_n, "after the way back");
}
static void t_owner_leaves(void) {   // its connection cut in the middle of the fight
    int f = foe(0, 5, 3), u = spawned(&g_g[0], 5, 5, 3);
    others_far(20);
    all_join(), run(6000);
    CHECK(owner_seen(f) == g_g[0].id && owner_seen(u) == g_g[0].id, "%d %d", owner_seen(f), owner_seen(u));
    for (int k = 0; k < 10; k++) { for (int i = 0; i < g_n; i++) hit(&g_g[i], f, 1), hit(&g_g[i], u, 1); run(100); }
    run(300);
    leave(&g_g[0]);
    run(1500);
    CHECK(owner_seen(f) == g_g[1].id, "owner %d", owner_seen(f));
    CHECK(owner_seen(u) == g_g[1].id, "owner %d", owner_seen(u));
    if (g_n > 2) same_end(f, FULL - 10 * g_n, "after it left");
    for (int i = 1; i < g_n; i++) hit(&g_g[i], f, 5);
    run(1000);
    join(&g_g[0]), run(8000);
    same_end(f, FULL - 10 * g_n - 5 * (g_n - 1), "back in");
    same_end(u, FULL - 10 * g_n, "back in");
    CHECK(g_twice_most <= 700, "%.0f ms", g_twice_most);
}
static void t_owner_loads(void) {   // a loading screen: its game stands still for ten seconds, its lines go on
    int f = foe(0, 5, 3);
    others_far(20);
    all_join(), run(5000);
    g_g[0].away_until = g_now + 10000;
    double t0 = g_now;
    while (owner_seen(f) == g_g[0].id || (g_g[1].a[f].r && g_g[1].a[f].r->owner == g_g[0].id)) { run(100); if (g_now - t0 > 9000) break; }
    CHECK(g_now - t0 < 5000, "%.0f ms until another took it", g_now - t0);
    run(12000);
    same_end(f, FULL, "after the load");
}
static void t_owner_dies(void) {   // a death reload: all its actors go at once, he comes back 500 m away
    int f = foe(0, 5, 3);
    others_far(20);
    all_join(), run(5000);
    actor_unload(&g_g[0], f), g_g[0].pos[0] = 500, g_g[0].away_until = g_now + 8000;
    run(1500);
    CHECK(owner_seen(f) == g_g[1].id, "owner %d", owner_seen(f));
    run(10000);
    g_g[0].pos[0] = 0, run(5000);
    same_end(f, FULL, "he came back");
    CHECK(owner_seen(f) == g_g[1].id, "owner %d", owner_seen(f));
}
static void t_owner_stopped(void) {   // a Game Over screen: its frames and lines go on, its world stands still, and so would its enemies for all
    int f = foe(0, 5, 3);
    all_join(), run(5000);
    for (int k = 0; k + 1 < g_n; k++) {   // one after the other, the nearest included
        g_g[k].s->stopped = ms_of(&g_g[k]);
        run(g_n * 1000 + 1500);
        for (int i = 0; i <= k; i++) CHECK(owner_seen(f) != g_g[i].id, "%d stopped, owner %d", k + 1, owner_seen(f));
        same_end(f, FULL, "stopped");
    }
    int last = g_n - 1, changes = 0, was = owner_seen(f);
    g_g[last].s->stopped = ms_of(&g_g[last]);
    for (int k = 0; k < 100; k++) { run(100); if (owner_seen(f) != was) changes++, was = owner_seen(f); }
    CHECK(changes == 0, "nobody's world runs: %d hand-overs", changes);
    hit(&g_g[0], f, 10), run(2000);
    for (int i = 0; i < g_n; i++) g_g[i].s->stopped = 0;
    run(3000);
    same_end(f, FULL - 10, "all back");
    if (g_n > 2) {   // its owner leaves while the nearest one's world stands still
        g_g[0].s->stopped = ms_of(&g_g[0]), run(g_n * 1000 + 1500);
        int o = owner_seen(f);
        CHECK(o >= 0 && o != g_g[0].id, "owner %d", o);
        leave(by_id(o));
        for (int k = 0; k < 200; k++) run(16), CHECK(g_g[0].a[f].r->owner != g_g[0].id, "taken by the one that stands still, %d ms after", k * 16);
        g_g[0].s->stopped = 0, join(by_id(o)), run(4000), same_end(f, FULL - 10, "all back again");
    }
    CHECK(g_twice_most < 400, "owned twice for %.0f ms", g_twice_most);
}
static void t_hits_count_once(void) {   // everyone at it, on a bad line, while its owner keeps changing
    int f = foe(0, 5, 2);
    g_g[0].pos[0] = 0;
    all_join(), bad_net(), run(8000);
    int total = 0, low = FULL;
    for (int k = 0; k < 40; k++) {
        for (int i = 0; i < g_n; i++) {
            if (k % 4 == i && total < FULL - 5) hit(&g_g[i], f, 1), total++;
            int v = g_g[i].a[f].loaded ? g_g[i].a[f].life : 0;
            CHECK(v > 0, "gone in game %d", i);
        }
        if (k == 10) g_g[0].pos[0] = -110;   // hand-over in the middle of it
        if (k == 25) g_g[0].pos[0] = 0, g_g[1].pos[0] = 115;
        int before = g_g[g_n - 1].a[f].life;
        run(700);
        if (g_g[g_n - 1].a[f].life > before) low = -1;
    }
    CHECK(low == FULL, "a life went up again");
    g_g[1].pos[0] = 3, g_stall_every = 0, run(12000);
    same_end(f, FULL - total, "all counted");
}
static void t_burns_once(void) {   // it burns, falls and is struck by its like in every game's world: its owner's word on that counts, once
    int f = foe(0, 5, 2);
    all_join(), run(6000);
    for (int k = 0; k < 10; k++) {
        for (int i = 0; i < g_n; i++) if (g_g[i].a[f].loaded) g_g[i].a[f].life -= 3;
        run(200);
    }
    for (int i = 0; i < g_n; i++) hit(&g_g[i], f, 5);
    run(1500), same_end(f, FULL - 30 - 5 * g_n, "burnt");
}
static void t_killed_by_two(void) {   // the last blow from every game in the same frame
    int f = foe(0, 5, 2), u = spawned(&g_g[g_n - 1], 4, 5, 0);
    all_join(), g_delay = 150, run(6000);
    for (int i = 0; i < g_n; i++) hit(&g_g[i], f, FULL), hit(&g_g[i], u, FULL);
    run(3000);
    same_end(f, 0, "killed"), same_end(u, 0, "killed");
    run(20000);
    for (int i = 0; i < g_n; i++)
        CHECK(g_g[i].a[f].deaths == 1 && g_g[i].a[u].deaths == 1 && g_g[i].beaten[f], "game %d: %d and %d deaths, beaten %d", i, g_g[i].a[f].deaths,
              g_g[i].a[u].deaths, g_g[i].beaten[f]);
}
static void t_counted_once(void) {   // whoever's blow is the last, one game counts the defeat (the medals)
    for (int by = 0; by <= g_n; by++) {   // g_n: all at once
        int f = foe(0, 5, 2);
        if (!by) all_join();
        run(6000);
        for (int i = 0; i < g_n; i++) if (by == g_n || by == i) hit(&g_g[i], f, FULL);
        run(3000), same_end(f, 0, "killed");
        int sum = 0;
        for (int i = 0; i < g_n; i++) sum += g_g[i].a[f].counted;
        CHECK(sum == 1, "killed by %d: counted %d times", by, sum);
    }
}
static void t_killed_then_cut(void) {   // killed elsewhere, and the connection goes before this game's next frame: no enemy left over that nobody else has
    int u = spawned(&g_g[0], 5, 5, 0), f = foe(0, 5, 0);
    all_join(), run(6000);
    Game *g = &g_g[1];
    CHECK(g->a[u].loaded && g->a[f].loaded, "both seen");
    g->away_until = g_now + 700;
    hit(&g_g[0], u, FULL), hit(&g_g[0], f, FULL), run(500);
    for (int i = 0; i < g_n; i++) leave(&g_g[i]);   // (the host's game ended the session: nobody is left to say it again)
    all_join(), run(6000);
    same_end(u, 0, "after the cut"), same_end(f, 0, "after the cut");
}
static void t_kill_at_hand_over(void) {   // killed while its owner is giving it away
    int f = foe(0, 5, 0);
    g_g[0].pos[0] = 0;
    all_join(), g_delay = 150, run(5000);
    g_g[0].pos[0] = -100, run(EN_HOLD_MS - 600), g_g[0].pos[0] = 0, run(3000);   // away for less than it takes: still his
    CHECK(owner_seen(f) == g_g[0].id, "owner %d", owner_seen(f));
    g_g[0].pos[0] = -100;
    run(EN_HOLD_MS - 60);
    for (int k = 0; k < 20; k++) { for (int i = 0; i < g_n; i++) hit(&g_g[i], f, 3); run(32); }
    run(3000);
    hit(&g_g[1], f, FULL), run(4000);
    for (int i = 0; i < g_n; i++) CHECK(g_g[i].a[f].deaths == 1 && !g_g[i].a[f].loaded, "game %d: %d deaths", i, g_g[i].a[f].deaths);
}
static void t_late_join(void) {   // one joins into a fight: hurt, dead and spawned ones as the others have them
    int hurt = foe(0, 5, 2), dead = foe(10, 5, 0), u = spawned(&g_g[0], 5, 8, 2), gone = spawned(&g_g[0], 8, 8, 0);
    for (int i = 0; i < g_n - 1; i++) join(&g_g[i]);
    run(6000);
    Game *late = &g_g[g_n - 1];
    hit(late, hurt, 40);   // what it did alone before is its own affair
    hit(&g_g[0], hurt, 30), hit(&g_g[0], dead, FULL), hit(&g_g[0], u, 20), hit(&g_g[0], gone, FULL);
    run(1000);
    join(late), run(1500);
    same_end(hurt, 70, "joined"), same_end(dead, 0, "joined"), same_end(u, 80, "joined"), same_end(gone, 0, "joined");
    CHECK(late->a[dead].deaths == 0, "a beaten one died again before the joining player's eyes");
    hit(late, hurt, 10), run(1000), same_end(hurt, 60, "its first hit");
    leave(late), run(3000), join(late), hit(late, hurt, 10), run(3000);   // back under the same number: its hits go on counting
    same_end(hurt, 50, "its next hit");
}
static void t_blood_moon(void) {   // beaten, back again as a new life; nothing of the old one holds
    int f = foe(0, 5, 2);
    all_join(), run(5000);
    hit(&g_g[0], f, 60), hit(&g_g[1], f, 60), run(3000);
    same_end(f, 0, "beaten");
    for (int i = 0; i < g_n; i++) en_blood_moon(g_g[i].s), g_g[i].beaten[f] = 0, run(400);   // not in the same moment
    run(8000);
    same_end(f, FULL, "back");
    hit(&g_g[1], f, 25), run(1000), same_end(f, 75, "hit again");
    char old[256];   // a line of the last life, late
    snprintf(old, sizeof old, "H 1f %d p%016llx 1 90 ;", g_g[1].id, (unsigned long long)g_foe[f].key);
    en_line(g_g[0].s, old, g_g[1].id, ms_of(&g_g[0])), run(1000);
    same_end(f, 75, "an old hit");
    int o = owner_seen(f);
    snprintf(old, sizeof old, "E s 1f %d p%016llx 1 500 1 0 0 0 5 0 0 0 1 7 Enemy_Test 0 90 9 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;", g_g[1].id,
             (unsigned long long)g_foe[f].key);
    CHECK(en_line(g_g[0].s, old, g_g[1].id, ms_of(&g_g[0])), "an old claim, late: a whole line"), run(1000);
    snprintf(old, sizeof old, "E x 1f %d p%016llx 1 500 k 90 9 0 0 0 0 90 ;", g_g[1].id, (unsigned long long)g_foe[f].key);
    en_line(g_g[0].s, old, g_g[1].id, ms_of(&g_g[0])), run(1000);
    same_end(f, 75, "the last life's lines");
    CHECK(owner_seen(f) == o, "owner %d", owner_seen(f));
}
static void t_reused_place(void) {   // spawned, killed, and the next one made at once: never taken for the last one
    all_join(), run(4000);
    for (int k = 0; k < 12; k++) {
        int f = spawned(&g_g[k % g_n], 5, 5, 0);
        run(400);
        for (int i = 0; i < g_n; i++) CHECK(g_g[i].a[f].loaded && g_g[i].a[f].life == FULL, "number %d in game %d: loaded %d life %d", k, i, g_g[i].a[f].loaded, g_g[i].a[f].life);
        hit(&g_g[(k + 1) % g_n], f, FULL), run(300);
        for (int i = 0; i < g_n; i++) CHECK(g_g[i].a[f].deaths == 1, "number %d in game %d: %d deaths", k, i, g_g[i].a[f].deaths);
    }
}
static void t_maker_goes(void) {   // a spawned enemy whose maker walked off is another's while someone is there, else it goes
    int u = spawned(&g_g[0], 0, 5, 0);
    all_join(), run(5000);
    g_g[0].pos[0] = 400, run(3000);
    CHECK(owner_seen(u) == g_g[1].id && g_g[1].a[u].loaded, "owner %d", owner_seen(u));
    for (int i = 1; i < g_n; i++) g_g[i].pos[0] = 100.0f + (float)i;
    leave(&g_g[1]);   // the last one near runs it alone now; in the others' games its owner is gone and nobody is near
    run(6000);
    for (int i = 2; i < g_n; i++) CHECK(!g_g[i].a[u].loaded, "game %d still shows it", i);
}
static void t_table_full(void) {   // more enemies than records: what this game runs or shows stays, the rest is refused, and it recovers
    all_join(), run(4000);
    EnSession *s = g_g[1].s;
    char l[EN_LINE];
    for (int i = 0; i < 1000; i++) {
        snprintf(l, sizeof l, "E s 1f %d p%016x 1 1 %d 0 500 0 500 0 0 0 1 7 Enemy_Many 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;", g_g[0].id, 0x1000 + i, 5000 + i);
        CHECK(en_line(s, l, g_g[0].id, ms_of(&g_g[1])), "line %d refused", i);
    }
    int f = foe(5, 5, 0);
    run(8000);
    same_end(f, FULL, "a near one in a full table");
}
static void t_bad_lines(void) {
    all_join(), run(4000);
    int f = foe(5, 5, 0);
    run(3000);
    EnSession *s = g_g[1].s;
    int from = g_g[0].id;
    uint64_t ms = ms_of(&g_g[1]);
    char good[EN_LINE], l[EN_LINE];
    EnRec *r = g_g[0].a[f].r;
    size_t n = en_full_line(g_g[0].s, r, 's', 0x1f, ms, good, sizeof good);
    good[n - 1] = 0;
    CHECK(en_line(s, good, from, ms), "the whole line");
    CHECK(!en_line(s, good, g_n > 2 ? g_g[2].id : 4, ms), "another player's name on it");
    EnSession was = *s;
    for (size_t k = 0; k < n - 2; k++) {   // cut anywhere
        snprintf(l, sizeof l, "%.*s", (int)k, good);
        CHECK(!en_line(s, l, from, ms), "cut at %zu: %s", k, l);
    }
    static const char *const bad[] = {
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -+Obj_X,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 Weapon_%%s,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 ,, ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 nan 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 1e30 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 0 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Weapon_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Te/st 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 -50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 99999999 0 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d pf00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 5000 -1 -1 -1 -1 -1 - -9 -9 -9 -,-,- ;",
        "E s 1f %d f00d000000000000 1 9 5000 0 0 0 0 0 0 0 1 7 Enemy_Test 0 50 0 0 0 0 0 0 0 -1 - -9 -9 -9 -,-,- ;",
        "E p 1f %d pf00d000000000000 1 1 5000 0 0 inf 0 0 0 0 1 0 ;", "E x 1f %d pf00d000000000000 1 1 z 50 0 0 0 0 0 0 ;",
        "E q 1f %d pf00d000000000000 1 1 ;", "H 1f %d pf00d000000000000 1 -5 ;", "H 1f %d pf00d000000000000 1 5", "H 1f %d pf00d000000000000 1 5 ; 6",
        "E  1f %d", "E", "H", "E s", "" };
    for (size_t k = 0; k < sizeof bad / sizeof *bad; k++) {
        snprintf(l, sizeof l, bad[k], from);
        CHECK(!en_line(s, l, from, ms), "%s", l);
    }
    memset(l, 'E', sizeof l - 1), l[sizeof l - 1] = 0;
    CHECK(!en_line(s, l, from, ms), "one long word");
    for (int k = 0; k < 20000; k++) {   // bytes changed anywhere: refused or sensible, never a crash (the sanitizers watch)
        snprintf(l, sizeof l, "%s", good);
        for (int c = 0; c < 3; c++) l[rnd() % strlen(l)] = (char)(32 + rnd() % 95);
        en_line(s, l, from, ms);
        for (int i = 0; i < EN_MAX; i++) CHECK(!s->e[i].used || (isfinite(s->e[i].pos[0]) && fabsf(s->e[i].pos[1]) <= 20000 && s->e[i].base <= EN_LIFE_MAX), "record %d", i);
    }
    *s = was;
}
static void t_dead_while_away(void) {   // cut off, he goes on fighting what the others beat meanwhile: over there means over here
    int u = spawned(&g_g[0], 5, 5, 0);
    all_join(), run(5000);
    leave(&g_g[1]), run(1000);
    hit(&g_g[0], u, FULL), run(1000);
    CHECK(g_g[1].a[u].loaded, "his own is still there");
    join(&g_g[1]), run(6000);
    same_end(u, 0, "back in");
}
// One game and lines by hand: what arrives in an order a whole session hardly makes
static char g_said[64][EN_LINE];
static int g_nsaid;
static void note_line(void *ctx, uint32_t to, const char *line, size_t n) { (void)ctx, (void)to; if (g_nsaid < 64) snprintf(g_said[g_nsaid++], EN_LINE, "%.*s", (int)n, line); }
static int said(const char *start) { int k = 0; for (int i = 0; i < g_nsaid; i++) k += !strncmp(g_said[i], start, strlen(start)); return k; }
static EnRec *hear(EnSession *s, int from, int epoch, int life_base, int d0, int d1, int d2, uint64_t ms) {
    char l[EN_LINE];
    snprintf(l, sizeof l, "E s 1f %d p00000000000000aa 1 %d %llu 0 5 0 5 0 0 0 1 7 Enemy_Test 0 %d 0 %d %d %d 0 0 0 -1 - -9 -9 -9 -,-,- ;", from, epoch,
             (unsigned long long)ms, life_base, d0, d1, d2);
    CHECK(en_line(s, l, from, ms), "%s", l);
    return en_find(s, 1, 0xaa);
}
static void t_by_hand(void) {
    static const float at[3] = {5, 0, 5}, q[4] = {0, 0, 0, 1};
    EnSession *s = g_g[0].s;
    s->send = note_line, g_nsaid = 0;
    uint64_t ms = 100000;
    en_join(s, 2, ms);
    for (int i = 0; i < 4; i++) en_player(s, i, 1, 1, (float[3]){(float)i, 0, 0}, ms);
    EnRec *r = en_seen(s, 1, 0xaa, "Enemy_Test", at, q, 100, 100, ms);
    hear(s, 1, 5, 100, 0, 0, 0, ms);
    CHECK(r->owner == 1 && r->epoch == 5, "owner %d", r->owner);
    hear(s, 3, 5, 100, 0, 0, 0, ms), CHECK(r->owner == 1, "the same claim from a higher id: owner %d", r->owner);
    hear(s, 0, 5, 100, 0, 0, 0, ms), CHECK(r->owner == 0, "from a lower id: owner %d", r->owner);
    hear(s, 1, 4, 100, 0, 0, 0, ms), CHECK(r->owner == 0, "an older one: owner %d", r->owner);
    CHECK(en_life(s, r, 90, ms) == 100 && said("H ") == 0, "it burned here: its owner's to count");
    EnHit blow = {8, 2, 1, 1, 0x20, 0x1234, {1, 2}, 0x800000000000ull, 5, {1, 0, 0}, {0.1f, 1, 0}, {-10, 0, 0}, {4, 0, 5}}, got;
    en_own_hit(s, r, &blow, ms);
    CHECK(said("E k b 2 p00000000000000aa ") == 1, "everyone near is told how it was hit");
    en_own_hit(s, r, &blow, ms + 10), CHECK(said("E k ") == 1, "not every frame");
    {   // the arrow, and a frame later what was on it
        static EnSession o;
        o.send = note_line, en_init(&o, 9), en_join(&o, 2, ms), en_player(&o, 1, 1, 1, at, ms);
        EnRec *e = en_seen(&o, 1, 0xab, "Enemy_Test", at, q, 100, 100, ms);
        EnHit arrow = blow, burst = blow;
        arrow.elem = 0, burst.elem = 0x4;
        en_own_hit(&o, e, &arrow, ms), en_own_hit(&o, e, &burst, ms + 16), en_own_hit(&o, e, &burst, ms + 30);
        CHECK(said("E k b 2 p00000000000000ab ") + said("E k 2 2 p00000000000000ab ") == 2, "the burst as well, once");
    }
    {   // the other way round: only for what this game runs, and only when it makes sense
        static EnSession o;
        o.send = note_line, en_init(&o, 9), en_join(&o, 0, ms);
        EnRec *mine = en_seen(&o, 1, 0xaa, "Enemy_Test", at, q, 100, 100, ms);
        char k[EN_LINE], bad[EN_LINE];
        for (int i = 0; i < g_nsaid; i++) if (strstr(g_said[i], "E k ") && strstr(g_said[i], "aa ")) snprintf(k, sizeof k, "%.*s", (int)strcspn(g_said[i], "\n"), g_said[i]);
        mine->gen = 2, en_line(&o, k, 2, ms), CHECK(!en_hit_next(&o, &got), "an earlier life");
        mine->gen = 1, en_line(&o, k, 2, ms);
        CHECK(en_hit_next(&o, &got) == mine && got.type == 8 && got.elem == 0x20 && got.attr == 0x800000000000ull && got.from[2] == 5 && got.vel[0] == -10, "as it was sent");
        CHECK(!en_hit_next(&o, &got), "once");
        snprintf(bad, sizeof bad, "%.*s nan ;", (int)strlen(k) - 8, k), CHECK(!en_line(&o, bad, 2, ms), "%s", bad);
        for (int i = 0; i < 100; i++) en_line(&o, k, 2, ms);
        int n = 0;
        while (en_hit_next(&o, &got)) n++;
        CHECK(n == EN_HITS, "%d", n);
        en_line(&o, k, 2, ms), mine->gen = 2, CHECK(!en_hit_next(&o, &got), "it came back meanwhile: a blow for its last life");
        mine->gen = 1, en_line(&o, k, 2, ms), en_join(&o, 0, ms), CHECK(!en_hit_next(&o, &got), "a blow of an earlier session");
    }
    CHECK(en_life(s, r, 90, ms) == 90 && said("H ") == 1, "my hit: said %d times", said("H "));
    en_tick(s, ms + 200), CHECK(said("H ") == 1, "too early to say it again");
    en_tick(s, ms + 500), CHECK(said("H ") == 2, "nobody confirmed it: said %d times", said("H "));
    hear(s, 0, 5, 100, 0, 7, 10, ms + 600), CHECK(en_life(s, r, 90, ms + 600) == 83, "with player 1's");
    en_tick(s, ms + 1500), CHECK(said("H ") == 2, "confirmed, and said again");
    hear(s, 3, 6, 100, 0, 0, 4, ms + 1600);   // a new owner that has heard less: what I know stays, and it is told
    CHECK(r->owner == 3 && en_life(s, r, 83, ms + 1600) == 83, "life %d", en_left(r));
    en_tick(s, ms + 2200), CHECK(said("H ") == 3, "the new owner is told: said %d times", said("H "));
    hear(s, 3, 6, 100, 0, 7, 10, ms + 2300), en_own_hit(s, r, NULL, ms + 2300), CHECK(en_life(s, r, 60, ms + 2300) == 60 && r->dealt[2] == 33, "my total %d", r->dealt[2]);
    // An ended one stays ended, and numbers at the limit are still read by the others
    char l[EN_LINE], id[24];
    en_beaten(s, 0xaa, 1, ms + 2400), CHECK(r->end == EN_KILLED, "end %d", r->end);
    snprintf(l, sizeof l, "E x 1f 3 p00000000000000aa 1 6 d 100 0 0 7 40 0 0 ;"), en_line(s, l, 3, ms + 2500);
    CHECK(r->end == EN_KILLED, "its owner gave it up after it was killed: end %d", r->end);
    r->late = 1, en_next_life(r, EN_GEN_MAX + 5, ms), en_id(id, sizeof id, r);
    CHECK(r->gen == EN_GEN_MAX && !r->late, "gen %u", r->gen);
    en_own(s, r, EN_EPOCH_MAX + 1u, ms + 2600), r->base = 100, r->end = EN_ALIVE, g_nsaid = 0, r->here = 1, r->seen_ms = ms + 2600;
    en_tick(s, ms + 2700);
    int read = 0;
    EnLine e;
    for (int i = 0; i < g_nsaid; i++) if (!strncmp(g_said[i], "E s", 3)) g_said[i][strcspn(g_said[i], "\n")] = 0, read += en_parse(g_said[i], &e);
    CHECK(read, "%d lines, none readable", g_nsaid);
    // The other games' word for what is a boss doesn't take it from this one's; a line newer than the frame is no line from ages ago
    s->send = note_line, en_next_life(r, 1, ms), r->boss = 1, hear(s, 1, 5, 100, 0, 0, 0, ms + 3000);
    CHECK(r->boss, "a boss no more");
    r->here = 0, en_tick(s, ms + 2990);
    CHECK((r = en_find(s, 1, 0xaa)) && r->owner == 1, "forgotten");
    s->send = send_line;
}
static void t_stall_is_no_leave(void) {   // six seconds without any line: the owner still has it
    int f = foe(0, 5, 3);
    others_far(20), all_join(), run(5000);
    uint32_t e = g_g[0].a[f].r->epoch;
    for (int i = 0; i < g_n; i++) g_g[i].stall_until = g_now + 6000;
    run(12000);
    CHECK(owner_seen(f) == g_g[0].id && g_g[0].a[f].r->epoch == e, "owner %d", owner_seen(f));
}
static void t_twin_given_up(void) {   // two games made the same one (a nest's): one gives its own up, and no copy of that is left or goes on
    all_join(), run(4000);
    int keep = spawned(&g_g[0], 5, 5, 2), drop = spawned(&g_g[1], 6, 5, 2);
    run(1500);
    CHECK(g_g[0].a[drop].loaded && g_g[1].a[keep].loaded, "each shows the other's first");
    uint64_t was = g_foe[drop].key;
    en_drop(g_g[1].s, g_g[1].a[drop].r), g_g[1].a[drop].r = NULL, g_g[1].a[drop].loaded = 0;
    run(1500);
    for (int i = 0; i < g_n; i++) {
        EnRec *r = en_find(g_g[i].s, 0, was);
        CHECK(!r || (r->end == EN_RELEASED && !en_mine(g_g[i].s, r)), "game %d still has it: end %d, owner %d", i, r ? r->end : -1, r ? r->owner : -1);
        CHECK(!g_g[i].a[drop].loaded && g_g[i].a[keep].loaded, "game %d: the one kept only", i);
    }
    CHECK(owner_seen(keep) == g_g[0].id, "owner %d", owner_seen(keep));
}
static void t_life_known_late(void) {   // an enemy whose life can't be read in its first frames: it still counts from then on
    static EnSession s;
    float p[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1};
    memset(&s, 0, sizeof s), en_init(&s, 7), en_join(&s, 0, 1000);
    EnRec *r = en_seen(&s, 1, 0x77, "Enemy_X", p, q, -1, 0, 1000);
    for (uint64_t t = 1000; t < 6000; t += 16) en_tick(&s, t);
    CHECK(en_mine(&s, r) && en_left(r) < 0, "unknown so far: %d", en_left(r));
    en_life(&s, r, 120, 6000), en_life(&s, r, 90, 6016);
    CHECK(en_left(r) == 90, "after a hit of 30: %d", en_left(r));
}
static void t_moved_at_once(void) {   // an enemy that vanishes and stands elsewhere is not walked across
    int f = foe(0, 5, 0);
    all_join(), run(5000);
    Actor *a = &g_g[1].a[f];
    memcpy(g_foe[f].home, (float[3]){30, 0, 5}, 12);
    for (int i = 0; i < g_n; i++) if (en_mine(g_g[i].s, g_g[i].a[f].r)) memcpy(g_g[i].a[f].pos, g_foe[f].home, 12);
    int between = 0;
    for (int k = 0; k < 60; k++) run(16), between += a->pos[0] > 3 && a->pos[0] < 27;
    CHECK(!between && a->pos[0] > 29, "%d frames on the way, now at %.1f", between, a->pos[0]);
}
static void t_boss_fills_up(void) {   // a boss's next phase: each game fills its own up a moment apart; nobody's falls back or dies of it
    int f = foe(0, 5, 0);
    all_join(), g_delay = 150, run(5000);
    for (int i = 0; i < g_n; i++) g_g[i].a[f].r->boss = 1;
    hit(&g_g[1], f, 90), run(2000), same_end(f, 10, "end of phase one");
    int o = owner_seen(f);
    for (int k = 0; k < g_n; k++) {   // the owner's game is the last to start it
        Game *g = &g_g[(k + 1) % g_n];
        g->a[f].life = FULL, run(200);
        CHECK(g->a[f].life == FULL, "game %d: life %d", g->id, g->a[f].life);
    }
    run(5000);
    CHECK(o == g_g[0].id, "owner %d", o);
    same_end(f, FULL, "phase two");
    hit(&g_g[1], f, 30), run(2000), same_end(f, 70, "phase two goes on");
}
static void t_boss_phase_at_hand_over(void) {   // the owner fills up while its connection is cut; who goes on with it must not bring the old life back
    int f = foe(0, 5, 0);
    others_far(15);
    all_join(), run(5000);
    for (int i = 0; i < g_n; i++) g_g[i].a[f].r->boss = 1;
    hit(&g_g[1], f, 90), run(2000), same_end(f, 10, "end of phase one");
    CHECK(owner_seen(f) == g_g[0].id, "owner %d", owner_seen(f));
    // Another one claims it with an epoch above the owner's, not having heard of the new phase
    for (int i = 0; i < g_n; i++) g_g[i].stall_until = g_now + 1500;
    g_g[0].a[f].life = FULL, run(100);
    for (int i = 0; i < g_n; i++) g_g[i].up.h = g_g[i].up.t, g_g[i].down.h = g_g[i].down.t, g_g[i].stall_until = 0;
    en_own(g_g[1].s, g_g[1].a[f].r, g_g[1].a[f].r->epoch + 1, ms_of(&g_g[1]));
    run(6000);
    CHECK(owner_seen(f) == g_g[1].id, "owner %d", owner_seen(f));
    same_end(f, FULL, "phase two");
    hit(&g_g[0], f, 30), run(2000), same_end(f, 70, "phase two goes on");
    for (int i = 0; i < g_n; i++) CHECK(g_g[i].a[f].r->boss, "game %d takes it for no boss", i);
}
static void t_an_hour(void) {   // an hour of everything at random on a changing line: afterwards every game says the same
    if (g_n == 3) return;
    for (int i = 0; i < 6; i++) foe(-60.0f + 25 * (float)i, 10, i % 3 ? 3.0f : 0);
    all_join();
    for (int k = 0; k < 3600; k++) {
        if (k % 60 == 0) { bad_net(); if (k / 60 % 2) g_delay = 20, g_jitter = 5, g_stall_every = 0; }
        Game *g = &g_g[rnd() % (uint32_t)g_n];
        switch (rnd() % 12) {
        case 0: g->pos[0] = (float)(rnd01() * 300 - 150); break;
        case 1: if (g->on && g->id && rnd() % 4 == 0) leave(g), g->join_at = g_now + rnd01() * 9000; break;
        case 2: g->away_until = g_now + rnd01() * 8000; break;
        case 3: if (g->on && g_nfoe < FOES) spawned(g, g->pos[0] + 5, 5, 2); break;
        case 4: if (rnd() % 60 == 0) for (int i = 0; i < g_n; i++) { en_blood_moon(g_g[i].s); memset(g_g[i].beaten, 0, sizeof g_g[i].beaten); } break;
        default: for (int f = 0; f < g_nfoe; f++) if (dist3(g->a[f].pos, g->pos) < 30) hit(g, f, 1 + (int)(rnd() % 30)); break;
        }
        for (int i = 0; i < g_n; i++) if (!g_g[i].on && g_g[i].join_at < g_now) join(&g_g[i]);
        if (g_nfoe == FOES && k % 100 == 0)   // the oldest spawned ones make room
            for (int f = 6; f < FOES; f++) {
                int live = 0;
                for (int i = 0; i < g_n; i++) live += g_g[i].a[f].loaded;
                if (live) continue;
                memmove(&g_foe[f], &g_foe[f + 1], sizeof g_foe[0] * (size_t)(FOES - 1 - f)), memset(&g_foe[FOES - 1], 0, sizeof g_foe[0]);
                for (int i = 0; i < g_n; i++) memmove(&g_g[i].a[f], &g_g[i].a[f + 1], sizeof(Actor) * (size_t)(FOES - 1 - f)), memset(&g_g[i].a[FOES - 1], 0, sizeof(Actor));
                g_nfoe--;
                break;
            }
        run(1000);
        for (int i = 0; i < g_n; i++) CHECK(g_g[i].up.t - g_g[i].up.h < 4000 && g_g[i].down.t - g_g[i].down.h < 4000, "a queue of %d", g_g[i].down.t - g_g[i].down.h);
    }
    g_delay = 20, g_jitter = 5, g_stall_every = 0;
    for (int i = 0; i < g_n; i++) g_g[i].pos[0] = 3.0f * (float)i, g_g[i].away_until = 0;
    run(30000);
    for (int f = 0; f < g_nfoe; f++) {
        int first = -1;
        for (int i = 0; i < g_n; i++) {
            Actor *a = &g_g[i].a[f];
            if (dist3(g_foe[f].placed ? g_foe[f].home : a->pos, g_g[i].pos) > 70) continue;
            if (first < 0) first = i;
            CHECK(a->loaded == g_g[first].a[f].loaded && (!a->loaded || a->life == g_g[first].a[f].life), "enemy %d: game %d has %d (life %d), game %d has %d (life %d)", f,
                  i, a->loaded, a->life, first, g_g[first].a[f].loaded, g_g[first].a[f].life);
        }
        CHECK(owner_seen(f) != -2 && owner_seen(f) != -1, "enemy %d: owner %d", f, owner_seen(f));
    }
    for (int i = 0; i < g_n; i++) {
        int used = 0;
        for (int k = 0; k < EN_MAX; k++) used += g_g[i].s->e[k].used;
        CHECK(used < 200, "game %d holds %d records", i, used);
    }
}

#define T(n) {#n, t_##n}
static const struct { const char *name; void (*fn)(void); } kTests[] = {
    T(lan_places), T(frame_behind), T(counted_once), T(killed_then_cut), T(boss_phase_at_hand_over), T(bad_places), T(first_claim), T(walk_away), T(owner_leaves), T(owner_loads), T(owner_dies), T(owner_stopped), T(hits_count_once), T(killed_by_two), T(burns_once),
    T(kill_at_hand_over), T(late_join), T(blood_moon), T(reused_place), T(maker_goes), T(table_full), T(bad_lines), T(dead_while_away), T(by_hand), T(stall_is_no_leave), T(twin_given_up), T(life_known_late),
    T(moved_at_once), T(boss_fills_up), T(an_hour) };
int main(int argc, char **argv) {
    for (size_t i = 0; i < sizeof kTests / sizeof *kTests; i++) {
        if (argc < 2) { puts(kTests[i].name); continue; }
        if (strcmp(argv[1], kTests[i].name)) continue;
        for (int n = 2; n <= 4; n++)
            for (int server = 0; server < 2; server++) setup(n, server), kTests[i].fn();
        return g_fails != 0;
    }
    return argc > 1;
}
