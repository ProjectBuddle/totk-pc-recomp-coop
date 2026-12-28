// ---- Physics sync v2 (PROP-008, TASK-076; Saito + Saito's Claude, 2026-11-28). Included by coop.c (uses its helpers).
// On by default; TOTK_COOP_P2=0 brings back the old object movement sync (PROP-005, archived as src tag physics-sync-v1). Shared items
// (TASK-057), breakables (TASK-058) and devices run either way. Findings, probes and every test: docs/notes/physics-sync-v2.md.
//
// One owner per thing: the game whose player moves it (Ultrahand, Recall, a hit, a bomb, a bump, a chain reaction) simulates it with
// the game's own physics and sends its pose ("y <placement> <time> <pos> <quat> <rest> <player id> <build>", ~60/s while it moves,
// then once "at rest"). Ties: the lower player id keeps it. Things the game moves by itself the same in every world (settling at load,
// traps; keyframed bodies) are left vanilla.
// Every other game drives its copy the way the game moves a body for Recall (main+0x1d4a1c8) and Ultrahand (main+0x1cf7430), found by
// probe (r1c-r1e): each frame the copy's linear velocity (main+0x567750) and angular velocity (main+0x25a1f0) are set to go along with
// the owner's pose, played back g_p2_delay (0.1 s) behind between samples, over this step (dt: the recomp steps physics on real frame
// time), plus what closes the way it is off in about CB_PULL_S (coop_build.h cb_drive), the same share of it for every part of a build. No teleports (a snap only past P2_SNAP_M), so the copy keeps real motion: riders are carried, it
// pushes and hits, and nothing fights its solver (the old sync's teleports did: bouncing, stutter, gaps).
// A copy that is still scenery here (a PreActor: no actor) is turned into its actor the way the game does it (p2_request_actor) with
// the owner's pose written into its record first; outside this game's own area that is refused, and the record gets the rest pose.
// A push here on another player's thing goes to its owner ("z" lines), whose game simulates it. Bosses: coop.c boss_local.
// Test aid only, off unless set: TOTK_COOP_SPAWN_FILE=1 (live spawns from /tmp/p2l/spawn.txt, host). TOTK_COOP_P2_DELAY=<s>.
#define P2_MAX 128          // things followed (moving or at rest) / owned
#define P2_RING 32
#define P2_SNAP_M 2.0f          // a copy this far off is put there (a load, a warp): beyond what one step's drive can close
#define P2_REST_S 0.6           // the owner sends "at rest" after this long still, then stops
#define P2_STILL_M 0.002f       // still = moved less than this between frames (rest jitter is under 1 mm)
#define P2_STILL_Q 0.0015f      // and turned less than this (quaternion components)
#define P2_LOST_S 1.5           // a follower with no line for this long lets go
#define RB_SET_ANGVEL 0x700025a1f0ull   // the rigid body's angular velocity request (probe r1c: called right after 0x567750 by Recall)
#define P2_BUMP_MPS 0.25f       // a resting copy moving faster than this was pushed here; also "moving here" (noise at rest ~0.01 m/s)
#define P2_MINE_MAX 512
#define P2_SAY_S 2.0            // after a join: its number and clock are known by then
#define P2_SAY_LINES 8          // a frame

typedef struct { double t; float p[3], q[4], v[3], w[3]; int rest, have_vel; } P2Sample;
typedef struct {
    uint64_t ph, a, rb;
    P2Sample ring[P2_RING];
    int n, head;       // samples in the ring, next write
    double last_rx;    // wall s of the last line
    int started, mode_set, frames, snaps, turns, resting, sender, rest_written, wait_logged;
    double miss_since;   // TASK-088: since when no actor here (the fallback)
    int sheld;           // PROP-011: the sender's player holds it (Ultrahand/Recall) - its last line said so
    int left;            // the sender left: nobody's, until another player's line takes it on (p2_players_left)
    int old;             // the sender only passed on where an earlier session left it ("y s")
    double expect_until;   // a split or a bond says whose it is: until then (wall s) sender counts though the ring is empty
    double rest_since;     // the owner's is at rest since then (wall s), this copy still on its way there
    double sgrab_t;      // sender's grab timestamp (sender wall s) for simultaneous grab tie-break
    double parked_since;
    double turn_at, turn_gap, bump_at, pull_until;
    double log_at;
    float err_max;
    uint64_t orig_rec;      // TASK-164: the record's own pose before this follow first wrote the owner's pose into it
    float orig_p[3], orig_r[9];
    int orig_saved;
} P2Follow;
typedef struct { uint64_t ph, a; double still_since, named_at, grab_t, prev_t; float p[3], q[4]; int held, sent; } P2Own;

static P2Follow g_p2f[P2_MAX];   // under g_lock (lines arrive on the network threads)
static int g_np2f;
static P2Own g_p2o[P2_MAX];      // the game thread only
static uint64_t g_p2_held[P2_MAX];   // placements this game's player holds now (under g_lock; lines for them are dropped)
static int g_np2_held;
static volatile uint64_t g_p2_uh_key;   // primary key held by local Ultrahand/Autobuild (for remote tether beam)
static uint64_t g_p2_tmp;
static uint64_t g_p2_mine[P2_MINE_MAX];   // placements this game owns (under g_lock so p2_died/glue/own stay race-free)
static int g_np2_mine;
static struct { uint64_t ph; float dv[3]; double at; } g_p2_push[32];   // pushes for things this game owns (under g_lock)
static int g_np2_push;
static int p2_is_mine_locked(uint64_t ph) { for (int i = 0; i < g_np2_mine; i++) if (g_p2_mine[i] == ph) return 1; return 0; }
static int p2_is_mine(uint64_t ph) { plat_mutex_lock(&g_lock); int r = p2_is_mine_locked(ph); plat_mutex_unlock(&g_lock); return r; }
static void p2_mine_add_locked(uint64_t ph) { if (!p2_is_mine_locked(ph) && g_np2_mine < P2_MINE_MAX) g_p2_mine[g_np2_mine++] = ph; }
static void p2_mine_add(uint64_t ph) { plat_mutex_lock(&g_lock); p2_mine_add_locked(ph); plat_mutex_unlock(&g_lock); }
static void p2_mine_drop_locked(uint64_t ph) { for (int i = 0; i < g_np2_mine; i++) if (g_p2_mine[i] == ph) { g_p2_mine[i] = g_p2_mine[--g_np2_mine]; return; } }
static void p2_mine_drop(uint64_t ph) { plat_mutex_lock(&g_lock); p2_mine_drop_locked(ph); plat_mutex_unlock(&g_lock); }

// Where the things that co-op moved lie now: their last pose at rest, for a player who joins later (p2_say_tick). by: whose game looks
// after it, -1 one that has left, or an earlier session's. old: by only passed on where an earlier session left it. The oldest makes room.
// Under g_lock.
typedef struct { uint64_t ph; float p[3], q[4]; int by, old; } P2Lain;
static P2Lain g_p2_lain[P2_MINE_MAX];
static int g_np2_lain, g_p2_lain_next;
static double g_p2_say_at;                // tell the others at this time (wall s), 0: nothing to tell
static P2Lain *p2_lain_find(uint64_t ph) { for (int i = 0; i < g_np2_lain; i++) if (g_p2_lain[i].ph == ph) return &g_p2_lain[i]; return NULL; }
static void p2_lain_drop(uint64_t ph) { P2Lain *l = p2_lain_find(ph); if (l) l->ph = 0; }   // moved, dead or local: no pose to tell
static void p2_lain_put(uint64_t ph, const float p[3], const float q[4], int by, int old) {
    P2Lain *l = p2_lain_find(ph);
    if (!l) l = p2_lain_find(0);
    if (!l) l = g_np2_lain < P2_MINE_MAX ? &g_p2_lain[g_np2_lain++] : &g_p2_lain[g_p2_lain_next++ % P2_MINE_MAX];
    l->ph = ph, l->by = by, l->old = old, memcpy(l->p, p, 12), memcpy(l->q, q, 16);
}
static void p2_say_lain(void) {   // a player joined (or this game did, or its world was loaded anew): the network threads too
    plat_mutex_lock(&g_lock);
    g_p2_say_at = (double)plat_now_ns() / 1e9 + P2_SAY_S;
    plat_mutex_unlock(&g_lock);
}

// Thread-safe current-frame pose cache of active synced physics actors (for carrier-relative player positioning & remote Ultrahand beam)
typedef struct { uint64_t key; float p[3], q[4], v[3]; double at; } P2PoseCache;
static P2PoseCache g_p2_poses[P2_MAX * 2];
static int g_np2_poses;
static void p2_pose_cache_put_locked(uint64_t key, const float p[3], const float q[4], const float v[3], double wall) {
    if (!key) return;
    for (int i = 0; i < g_np2_poses; i++)
        if (g_p2_poses[i].key == key) {
            memcpy(g_p2_poses[i].p, p, 12), memcpy(g_p2_poses[i].q, q, 16);
            if (v) memcpy(g_p2_poses[i].v, v, 12);
            g_p2_poses[i].at = wall;
            return;
        }
    {
        P2PoseCache *e = &g_p2_poses[0];
        if (g_np2_poses < P2_MAX * 2) e = &g_p2_poses[g_np2_poses++];
        else for (int i = 1; i < g_np2_poses; i++) if (g_p2_poses[i].at < e->at) e = &g_p2_poses[i];   // full: the oldest makes room
        e->key = key, memcpy(e->p, p, 12), memcpy(e->q, q, 16);
        if (v) memcpy(e->v, v, 12); else memset(e->v, 0, 12);
        e->at = wall;
    }
}
int coop_p2_pose_get(uint64_t key, float p[3], float q[4], float v[3]) {
    if (!key) return 0;
    double now = (double)plat_now_ns() / 1e9;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2_poses; i++)
        if (g_p2_poses[i].key == key && now - g_p2_poses[i].at < 2.0) {
            if (p) memcpy(p, g_p2_poses[i].p, 12);
            if (q) memcpy(q, g_p2_poses[i].q, 16);
            if (v) memcpy(v, g_p2_poses[i].v, 12);
            plat_mutex_unlock(&g_lock);
            return 1;
        }
    plat_mutex_unlock(&g_lock);
    return 0;
}
// Find the nearest active moving synced craft/actor directly beneath Link for carrier-relative sync.
uint64_t coop_p2_carrier_near(const float feet[3], float cp[3], float cq[4]) {
    double now = (double)plat_now_ns() / 1e9;
    uint64_t best = 0;
    float best_d2 = 3.2f * 3.2f;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2_poses; i++) {
        if (now - g_p2_poses[i].at > 0.5) continue;
        float sp2 = g_p2_poses[i].v[0] * g_p2_poses[i].v[0] + g_p2_poses[i].v[1] * g_p2_poses[i].v[1] + g_p2_poses[i].v[2] * g_p2_poses[i].v[2];
        if (sp2 < 0.15f * 0.15f) continue;   // only lock onto moving vehicles/platforms
        float dx = feet[0] - g_p2_poses[i].p[0], dy = feet[1] - g_p2_poses[i].p[1], dz = feet[2] - g_p2_poses[i].p[2];
        if (dy < -1.0f || dy > 3.5f) continue;
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = g_p2_poses[i].key;
            if (cp) memcpy(cp, g_p2_poses[i].p, 12);
            if (cq) memcpy(cq, g_p2_poses[i].q, 16);
        }
    }
    plat_mutex_unlock(&g_lock);
    return best;
}
uint64_t coop_p2_local_uh_key(void) { return __atomic_load_n(&g_p2_uh_key, __ATOMIC_RELAXED); }
// ---- TASK-164: why a thing went away (Saito, 2026-12-04: Dungeon046's river board, a game-side loop: Dead -> RespawnTrigger
// Logic_Delete / Logic_Create every ~22 s). v2 knew only "the actor pointer changed" (owner) and "lines stopped for 1.5 s" (follower);
// a follower whose own twin died (or whose owner's did) kept driving or re-making it at the owner's last pose: it wrote that pose (the
// river's end) into the PreActor record and asked for the actor again, so the game's respawn could come back at the pit, twice, or be
// pulled there. Now the game's death hook (coop_item_died -> p2_died, the reason the game gives) decides:
//   owner:    a thing this game owns died here: "y e <key> <reason> <id>" to the others, and it is no longer this game's.
//   follower: the end line ends the follow; a non-break death (the game's own life cycle: abyss, pit, drowned, its logic) is
//             MIRRORED on its twin here (the same death request), so both games' loops stay in step and players can ride the same
//             board (Saito's choice). A break (b lines, TASK-058) is left to breaks. The record gets its own pose back.
//   follower, its own twin died first: the follow ends here, and the owner's lines for that key are dropped until both the owner's
//             end line came (or its lines stopped: P2_LOST_S, the same rule as any follow) AND the game made the thing again here
//             (the create hook, same placement): the old life's poses never drive the new actor.
// No names, no timing of its own: the game's death and create hooks say what happened.
typedef struct { uint64_t ph; int reason, id; } P2Died;
#define P2_DIED_Q 32
static P2Died g_p2_died[P2_DIED_Q], g_p2_ends[P2_DIED_Q];   // deaths here (the death hook's thread) / end lines (network) -> game thread, g_lock
static int g_np2_died, g_np2_ends;
#define P2_DEAD_MAX 64
static struct { uint64_t ph; int ended, made; double last_rx; } g_p2_dead[P2_DEAD_MAX];   // followed things dead here, not yet re-made (g_lock)
static volatile int g_np2_dead;
static int p2_dead_find(uint64_t ph) {   // under g_lock
    for (int i = 0; i < g_np2_dead; i++) if (g_p2_dead[i].ph == ph) return i;
    return -1;
}
static void p2_dead_drop(int i) { g_p2_dead[i] = g_p2_dead[g_np2_dead - 1], g_np2_dead--; }   // under g_lock
static void p2_dead_add(uint64_t ph, int ended, double now) {   // under g_lock
    int i = p2_dead_find(ph);
    if (i < 0) {
        if (g_np2_dead == P2_DEAD_MAX) memmove(g_p2_dead, g_p2_dead + 1, sizeof g_p2_dead[0] * (P2_DEAD_MAX - 1)), g_np2_dead--;   // the oldest goes
        i = g_np2_dead++;
        g_p2_dead[i].ph = ph, g_p2_dead[i].ended = 0, g_p2_dead[i].made = 0;
    }
    g_p2_dead[i].ended |= ended, g_p2_dead[i].last_rx = now;
}
static int g_np2o;
static char g_p2_out[65536];     // "y" / "g" / "w" / "z" lines this game sends (under g_lock; widened for 21-part Autobuild bursts)
static size_t g_np2_out;
static int g_p2_on = -1;
static double g_p2_delay = 0.1;

static double p2_wall(void) { return (double)plat_now_ns() / 1e9; }
// How far behind this game's clock player id's things are shown, s: their clock's offset, and as long as their line needs for its poses to
// be there in time (its jitter; never less than g_p2_delay). Under g_lock.
static double p2_behind(int id) {
    const EnClock *c = &g_en.clock[id];
    return c->have ? (en_clock_off(c) + (c->delay > g_p2_delay * 1000 ? c->delay : g_p2_delay * 1000)) / 1000 : g_p2_delay;
}
static int p2_enabled(void) {
    if (g_p2_on < 0) {
        const char *e = cfg_get("TOTK_COOP_P2"), *d = cfg_get("TOTK_COOP_P2_DELAY");
        g_p2_on = !(e && !strcmp(e, "0"));   // default on (PROP-008 play-test defaults, Saito 2026-11-28): TOTK_COOP_P2=0 = the old object sync
        if (d && *d) g_p2_delay = atof(d);
        rt_log("coop: p2: physics sync v2 %s", g_p2_on ? "on: the owner simulates, the others drive their copy the Recall way (TOTK_COOP_P2=0: the old movement sync)"
                                                : "off (TOTK_COOP_P2=0): the old object movement sync");
    }
    return g_p2_on;
}

// The actor's main rigid body (= main+0x98b050) and its current pose: the wrapper's 3x4 row-major at +0x98.
static uint64_t p2_rb(uint64_t a) {
    uint64_t comps = 0, pc = 0, body = 0, rb = 0;
    return rd(a + 0x228, &comps, 8) && plausible(comps) && rd(comps + 0x50, &pc, 8) && plausible(pc) && rd(pc + 0x20, &body, 8) &&
                   plausible(body) && rd(body + 0x150, &rb, 8) && plausible(rb) ? rb : 0;
}
// TASK-088: a run-time thing (no placement) has a key from the spawn registry (coop_spawn.inc); v2 knows things by p2_key.
static uint64_t sp_key_of(uint64_t a);
static int sp_known(uint64_t key);
static uint64_t sp_actor(uint64_t key);
static void sp_seen(uint64_t a, const char *name);
static void sp_tick(Cpu *c, double wall);
static void sp_fallback(Cpu *c, uint64_t key, const float p[3], const float q[4], int author, double wall);
static double g_p2_walk_last;   // wall s of the last full actor walk (p2_walk)
static uint64_t p2_key(uint64_t a) {
    uint64_t h = placement_hash(a);
    return h ? h : sp_key_of(a);
}
static uint64_t p2_key_any(uint64_t a) {   // on another thread than the game's (hooks in the actors' updates): never while holding g_lock
    uint64_t h = placement_hash(a);
    if (h) return h;
    plat_mutex_lock(&g_lock);
    h = sp_key_of(a);
    plat_mutex_unlock(&g_lock);
    return h;
}
static void p2_m2q(const float m[12], float q[4]) {   // row-major 3x4 -> quaternion x y z w
    float r00 = m[0], r01 = m[1], r02 = m[2], r10 = m[4], r11 = m[5], r12 = m[6], r20 = m[8], r21 = m[9], r22 = m[10];
    float tr = r00 + r11 + r22;
    if (tr > 0) { float s = sqrtf(tr + 1) * 2; q[3] = s / 4, q[0] = (r21 - r12) / s, q[1] = (r02 - r20) / s, q[2] = (r10 - r01) / s; }
    else if (r00 > r11 && r00 > r22) { float s = sqrtf(1 + r00 - r11 - r22) * 2; q[3] = (r21 - r12) / s, q[0] = s / 4, q[1] = (r01 + r10) / s, q[2] = (r02 + r20) / s; }
    else if (r11 > r22) { float s = sqrtf(1 + r11 - r00 - r22) * 2; q[3] = (r02 - r20) / s, q[0] = (r01 + r10) / s, q[1] = s / 4, q[2] = (r12 + r21) / s; }
    else { float s = sqrtf(1 + r22 - r00 - r11) * 2; q[3] = (r10 - r01) / s, q[0] = (r02 + r20) / s, q[1] = (r12 + r21) / s, q[2] = s / 4; }
}
static int p2_pose(uint64_t rb, float p[3], float q[4]) {
    float m[12];
    if (!rb || !rd(rb + 0x98, m, 48)) return 0;
    for (int i = 0; i < 12; i++) if (!isfinite(m[i])) return 0;
    p[0] = m[3], p[1] = m[7], p[2] = m[11];
    p2_m2q(m, q);
    return 1;
}
// The rotation that takes a to b as a rotation vector (axis * angle, rad).
static void p2_qdiff(const float a[4], const float b[4], float w[3]) {
    // e = b * conj(a)
    float ax = -a[0], ay = -a[1], az = -a[2], aw = a[3];
    float ex = b[3] * ax + b[0] * aw + b[1] * az - b[2] * ay;
    float ey = b[3] * ay - b[0] * az + b[1] * aw + b[2] * ax;
    float ez = b[3] * az + b[0] * ay - b[1] * ax + b[2] * aw;
    float ew = b[3] * aw - b[0] * ax - b[1] * ay - b[2] * az;
    if (ew < 0) ex = -ex, ey = -ey, ez = -ez, ew = -ew;
    float s = sqrtf(ex * ex + ey * ey + ez * ez);
    if (s < 1e-7f) { w[0] = 2 * ex, w[1] = 2 * ey, w[2] = 2 * ez; return; }
    float ang = 2 * atan2f(s, ew);
    w[0] = ex / s * ang, w[1] = ey / s * ang, w[2] = ez / s * ang;
}

// ---- the owner's side (game thread)
static unsigned g_session = 1;            // g_lock; one more with every id this game gets (hold_reset)
static __thread unsigned t_session;       // the one this tick of the game thread began in; 0 on the network threads
static void p2_out(const char *line, int n) {   // under g_lock
    if (g_role == 2 ? !(g_joined && g_have_id) : !relay_count()) return;   // nobody to tell, and who comes later is not told of now
    if (t_session && t_session != g_session) return;   // written under the id this game had in the session before
    if (n > 0 && strlen(line) != (size_t)n) return;        // longer than its caller had room for
    if (n > 0 && g_np2_out + (size_t)n < sizeof g_p2_out) memcpy(g_p2_out + g_np2_out, line, (size_t)n), g_np2_out += (size_t)n;
    else if (n > 0) {
        static int told;
        if (!told++) rt_log("coop: p2: outgoing lines full (%zu bytes waiting): a line dropped", g_np2_out);
    }
}
// The lines to send, as many whole lines as fit in cap; the rest stay for the next call (lead's TASK-076 review: all or
// none dropped the whole batch when the caller's room was short - a guest's net thread shares one 16 KiB buffer with a
// join's progress snapshot - and with it an owner's single "at rest" line, so the copy was let go short of its rest pose).
static size_t p2_take_lines(char *out, size_t cap) {
    plat_mutex_lock(&g_lock);
    size_t n = g_np2_out <= cap ? g_np2_out : 0;
    if (!n && g_np2_out)   // not all fit: up to the last whole line that does
        for (size_t k = cap; k > 0; k--)
            if (g_p2_out[k - 1] == '\n') { n = k; break; }
    if (n) {
        memcpy(out, g_p2_out, n);
        memmove(g_p2_out, g_p2_out + n, g_np2_out - n);
        g_np2_out -= n;
    }
    plat_mutex_unlock(&g_lock);
    return n;
}
static int p2_following(uint64_t ph) {   // under g_lock
    for (int i = 0; i < g_np2f; i++) if (g_p2f[i].ph == ph) return 1;
    return 0;
}
typedef struct { uint64_t a[P2_MAX], moving[P2_MAX], hand, hand_key; int n, nm, kind; } P2Held;   // hand: the very part this game's player took hold of
static int p2_recalled(uint64_t a) {   // the game's Recall is moving it: [rb+0x68] bit 38 (set by main+0x447998 for Recall)
    uint64_t rb = p2_rb(a), fl = 0;
    return rb && rd(rb + 0x68, &fl, 8) && (fl >> 38 & 1);
}
// Is it recalled by a living player? A Recall outlives its player: Link's Recall control, which counts its time and takes the message that
// ends it, stands still from his death to the reload (a thing recalled then hung until the reload, for all of the Game Over screen; RECALL_MSG_END sent to
// him changed nothing). In his own world it stays so until the reload; for the others he has let go of it, and it comes to rest and is theirs.
static int p2_recall_held(uint64_t a) {
    return __atomic_load_n(&g_death_state, __ATOMIC_ACQUIRE) == DEATH_IDLE && p2_recalled(a);
}
static int p2_following(uint64_t ph);
// Claiming anything placed that moves here (settling, traps) is off (Saito: leave what the game moves by itself alone). TODO
// (impulse hooks 0x312718 / 0x29ae114 / 0x44be18): a hit, bomb or arrow on a thing nobody owns yet makes this game its owner.
static int g_p2_claim_moving = 1;   // Saito (2026-11-28 evening): anything a player sets moving syncs, chain reactions too; things the
                                     // game moves the same in every world are claimed by both, the lower id keeps it, the others mirror it
// A placed thing this game's physics moves (not a copy of another's): its body reports speed AND it really moved since the last
// look (0.1 s). s1f: a liftable chest and a spike ball near the start report short speed spikes at rest without moving, in both
// games, and were claimed every few seconds. Bodies the game drives itself (keyframed: [rb+0x68] bit 7) are never claimed.
static struct { uint64_t a; float p[3]; } g_p2_cand[256];   // speed seen at the last look (the game thread)
static int g_np2_cand, g_np2_cand_next;
static struct { uint64_t a; float p[3]; } g_p2_cand_new[256];
static int p2_moving_here(uint64_t a, const char *name) {
    // Things with their own AI move themselves in every world (TASK-082: Animal_SkyCassowary_A's copy was "pushed here" by its own AI
    // 500+ times, each sent to its owner and followed again; birds, fish and insects were claimed and followed the same way).
    if (!strncmp(name, "Enemy_", 6) || !strncmp(name, "Npc_", 4) || !strncmp(name, "Player", 6) || !strncmp(name, "Horse", 5) ||
        !strncmp(name, "Animal_", 7)) return 0;
    uint64_t rb = p2_rb(a), fl = 0;
    float v[3], p[3];
    if (!rb || !rd(rb + 0x68, &fl, 8) || (fl & 0x80) || !rd(rb + 0xf8, v, 12) || !isfinite(v[0] + v[1] + v[2]) || !rd(a + POS_AT, p, 12)) return 0;
    if (v[0] * v[0] + v[1] * v[1] + v[2] * v[2] <= P2_BUMP_MPS * P2_BUMP_MPS) return 0;
    if (g_np2_cand_next < 256) g_p2_cand_new[g_np2_cand_next].a = a, memcpy(g_p2_cand_new[g_np2_cand_next].p, p, 12), g_np2_cand_next++;
    for (int i = 0; i < g_np2_cand; i++)
        if (g_p2_cand[i].a == a) {
            float d[3] = {p[0] - g_p2_cand[i].p[0], p[1] - g_p2_cand[i].p[1], p[2] - g_p2_cand[i].p[2]};
            return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 0.02f * 0.02f;
        }
    return 0;   // first look: seen again moving next time
}
// This game's own of a placed thing went into somebody's hands or became a fused part: the others' of it are theirs. The end line
// ("y e", reason 7 picked up) lets their copies go where they are, and their lines for it move nothing here until the game makes
// the thing again (the dead list's rule: a load, a Blood Moon). The game thread.
static void p2_taken(uint64_t ph, const char *name) {
    int news = 0;
    plat_mutex_lock(&g_lock);
    if (p2_dead_find(ph) < 0) {
        news = 1;
        if ((p2_following(ph) || p2_is_mine_locked(ph)) && g_np2_died < P2_DIED_Q)
            g_p2_died[g_np2_died].ph = ph, g_p2_died[g_np2_died].reason = DR_PICKED_UP, g_p2_died[g_np2_died++].id = my_id();
        p2_dead_add(ph, 1, p2_wall());
    }
    plat_mutex_unlock(&g_lock);
    if (news) rt_log("coop: p2: placed %s %016llx is taken here: the others keep theirs", name, (unsigned long long)ph);
}
static int dev2_steers_with(uint64_t a);
static int dev2_driven_here(uint64_t build);   // coop_devices2.inc (fix/coop-build-owner): this game's player steers the build
static int p2_held_cb(uint64_t a, const char *name, void *ctx) {
    P2Held *h = ctx;
    uint64_t ph = placement_hash(a);
    if (!ph) sp_seen(a, name), ph = sp_key_of(a);   // TASK-088: made during play (registered there when it is a shared kind)
    if (h->n >= P2_MAX || !ph) return 0;
    if (fused_attached(a) || (rule_own_placed(name) && gear_not_loose(a))) {   // moves with a hand, not a thing of the world (TASK-131)
        if (rule_own_placed(name) && own_item_slot(a) < 0 && display_copy_slot(a) < 0) p2_taken(ph, name);
        return 0;
    }
    // PROP-011: a part of a build this game's player holds is held too (with the glue in every game the build moves as one; the whole
    // build is this game's, not only the grabbed part - the others' parts followed their old owner and tore the build)
    // fix/coop-build-owner: and a build this game's player steers (its steering stick switched it on here): the driver's game owns it
    if (held_by_ultrahand(a) || held_by_autobuild(a) || p2_recall_held(a) || build_held(actor_build(a)) || dev2_driven_here(actor_build(a))) {
        if (gear_not_loose(a)) return 0;   // a shared item: its own lines ("i") carry it, held or not
        if (solo_actor_why(a, "(physics, held)")) { solo_key_mark(ph); return 0; }   // TASK-169: local here: not this game's to send
        h->a[h->n++] = a;
        int kind = held_by_ultrahand(a) ? CB_ULTRAHAND : held_by_autobuild(a) ? CB_AUTOBUILD : p2_recall_held(a) ? CB_RECALL : dev2_driven_here(actor_build(a)) ? CB_STEER : CB_NONE;
        if (kind == CB_STEER && !dev2_steers_with(a)) kind = CB_NONE;   // the stick itself, not every part of what it drives
        // held_by_ultrahand is true for the gripped part alone: its bit is set only by main+0x1c0b83c, on the receiver that got the
        // grab message (main+0x1c0bf20 type ..03, or ..12 through main+0xa10bc8); the rest of the build is held through build_held
        if (kind != CB_NONE && (!h->hand || kind < h->kind || (kind == h->kind && ph < h->hand_key && kind != CB_ULTRAHAND))) h->hand = a, h->hand_key = ph, h->kind = kind;
    } else if (g_p2_claim_moving && h->nm < P2_MAX && p2_moving_here(a, name) && !gear_not_loose(a)) {   // off: Saito 12:05, the game's own movers stay vanilla
        if (solo_actor_why(a, "(physics, moving)")) { solo_key_mark(ph); return 0; }   // TASK-169
        plat_mutex_lock(&g_lock);
        int f = p2_following(ph) || (g_np2_dead && p2_dead_find(ph) >= 0);   // TASK-164: a dead one moving out (its death playing out) is not claimed
        plat_mutex_unlock(&g_lock);
        if (!f) h->moving[h->nm++] = a;
    }
    return 0;
}
// Claim every sibling part of build_id into g_p2o + g_p2_mine so glued assemblies never split ownership.
typedef struct { uint64_t build; int held; double grab_t; } P2BuildClaim;
static int p2_claim_build_cb(uint64_t a, const char *name, void *ctx) {
    (void)name;
    P2BuildClaim *bc = ctx;
    if (!bc->build || actor_build(a) != bc->build || fused_attached(a)) return 0;
    uint64_t ph = p2_key(a);
    if (!ph) return 0;
    int i = 0;
    while (i < g_np2o && g_p2o[i].ph != ph) i++;
    if (i == g_np2o && g_np2o < P2_MAX) {
        memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = ph, g_p2o[i].a = a, g_p2o[i].grab_t = bc->grab_t, g_np2o++;
    }
    if (i < g_np2o && bc->held) g_p2o[i].held = 1, g_p2o[i].still_since = 0;
    p2_mine_add(ph);
    return 0;
}
static void p2_claim_build(uint64_t a, int held, double grab_t) {
    uint64_t b = actor_build(a);
    if (!b) return;
    P2BuildClaim bc = {b, held, grab_t};
    each_actor(p2_claim_build_cb, &bc);
}
// Is a part that the game says is held by this game's player really joined to what is in the hand? Right after an unglue the game's own
// idea of the build is still the old one: the bonds decide then.
static int p2_with_hand(uint64_t ph, uint64_t hand, double wall) {   // under g_lock
    return ph == hand || cb_joined(&g_cb, ph, hand) || !cb_just_split(&g_cb, ph, wall);
}
static void p2_own_tick(Cpu *c, double wall) {
    static double next_scan;
    if (wall >= next_scan) {   // scan held/driven/moving actors at 30 Hz (down from 100 ms grab latency to 33 ms)
        next_scan = wall + 0.033;
        static P2Held h;
        memset(&h, 0, sizeof h);
        g_np2_cand_next = 0;
        each_actor(p2_held_cb, &h);
        memcpy(g_p2_cand, g_p2_cand_new, sizeof g_p2_cand[0] * (size_t)g_np2_cand_next), g_np2_cand = g_np2_cand_next;
        CbRole role = hold_mine(c, h.kind, h.hand_key, h.hand, wall);
        plat_mutex_lock(&g_lock);
        if (role == CB_ROLE_WAITS || role == CB_ROLE_LOSES) h.n = 0;   // another player's: nothing of it is claimed or sent from here
        for (int k = 0; k < h.n; k++) if (h.hand && !p2_with_hand(p2_key(h.a[k]), h.hand_key, wall)) h.a[k--] = h.a[--h.n];
        double since = g_holds[my_id()].since;
        for (int i = 0; i < g_np2o; i++) {   // what another player took hold of since is theirs
            int w = hold_mover_in(g_p2o[i].ph, p2_key(g_p2o[i].a) == g_p2o[i].ph ? actor_build(g_p2o[i].a) : 0, wall);
            if (w < 0 || w == my_id()) continue;
            rt_log("coop: p2: own placement %016llx ends: player %d holds it", (unsigned long long)g_p2o[i].ph, w);
            p2_mine_drop_locked(g_p2o[i].ph);
            g_p2o[i--] = g_p2o[--g_np2o];
        }
        for (int k = 0; k < h.nm; k++) {   // (moved by this game's own hold, as what hangs on a recalled thing: ours to send)
            int w = hold_mover_in(p2_key(h.moving[k]), actor_build(h.moving[k]), wall);
            if (w >= 0 && w != my_id()) h.moving[k--] = h.moving[--h.nm];
        }
        plat_mutex_unlock(&g_lock);
        for (int k = 0; k < h.nm; k++) {   // moving here and nobody else's: this game owns the whole build until it rests
            uint64_t ph = p2_key(h.moving[k]);
            int i = 0;
            while (i < g_np2o && g_p2o[i].ph != ph) i++;
            if (i < g_np2o || g_np2o == P2_MAX) continue;
            memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = ph, g_p2o[i].a = h.moving[k], g_np2o++;
            p2_mine_add(ph);
            p2_claim_build(h.moving[k], 0, 0);
            char nm[48] = "";
            actor_name(h.moving[k], nm);
            rt_log("coop: p2: own %s placement %016llx (moving here)", nm, (unsigned long long)ph);
        }
        for (int i = 0; i < g_np2o; i++) g_p2o[i].held = 0;
        for (int k = 0; k < h.n; k++) {
            uint64_t ph = p2_key(h.a[k]);
            int i = 0;
            while (i < g_np2o && g_p2o[i].ph != ph) i++;
            if (i == g_np2o) {
                if (g_np2o == P2_MAX) continue;
                memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = ph, g_p2o[i].a = h.a[k], g_np2o++;
                char nm[48] = "";
                float ap[3] = {0, 0, 0};
                actor_name(h.a[k], nm);
                rd(h.a[k] + POS_AT, ap, 12);
                rt_log("coop: p2: own %s placement %016llx at %.1f %.1f %.1f (%s, record %#llx)", nm, (unsigned long long)ph, ap[0], ap[1], ap[2],
                       held_by_ultrahand(h.a[k]) ? "Ultrahand" : held_by_autobuild(h.a[k]) ? "Autobuild" : dev2_driven_here(actor_build(h.a[k])) ? "steering stick" : "Recall", (unsigned long long)(rd64(h.a[k] + 0x370, &g_p2_tmp) ? g_p2_tmp : 0));
            }
            g_p2o[i].grab_t = since;   // the hold's own time, the same for every part and every scan
            g_p2o[i].held = 1, g_p2o[i].still_since = 0;
            p2_mine_add(ph);
        }
        __atomic_store_n(&g_p2_uh_key, h.kind == CB_ULTRAHAND || h.kind == CB_AUTOBUILD ? h.hand_key : 0, __ATOMIC_RELAXED);
        plat_mutex_lock(&g_lock);
        g_np2_held = 0;
        for (int i = 0; i < g_np2o && g_np2_held < P2_MAX; i++)
            if (g_p2o[i].held) g_p2_held[g_np2_held++] = g_p2o[i].ph;
        plat_mutex_unlock(&g_lock);
    }
    for (int i = 0; i < g_np2o; i++) {
        P2Own *o = &g_p2o[i];
        float p[3], q[4], v[3] = {0, 0, 0}, w[3] = {0, 0, 0};
        uint64_t rb = p2_rb(o->a);
        int gone = p2_key(o->a) != o->ph || !p2_pose(rb, p, q) || gear_not_loose(o->a);   // fused, worn or an item here: no longer a world thing
        int rest = 0;
        if (!gone) {
            if (!rd(rb + 0xf8, v, 12) || !isfinite(v[0] + v[1] + v[2])) v[0] = v[1] = v[2] = 0;
            if (o->prev_t > 0 && wall > o->prev_t) {
                double fdt = wall - o->prev_t;
                if (fdt > 0.002 && fdt < 0.2) {
                    p2_qdiff(o->q, q, w);
                    for (int k = 0; k < 3; k++) w[k] = (float)(w[k] / fdt);
                }
            }
            o->prev_t = wall;
            plat_mutex_lock(&g_lock);
            p2_pose_cache_put_locked(o->ph, p, q, v, wall);
            plat_mutex_unlock(&g_lock);
        }
        if (!gone && !o->held) {
            float dp = fabsf(p[0] - o->p[0]) + fabsf(p[1] - o->p[1]) + fabsf(p[2] - o->p[2]);
            float dq = fabsf(q[0] - o->q[0]) + fabsf(q[1] - o->q[1]) + fabsf(q[2] - o->q[2]) + fabsf(q[3] - o->q[3]);
            if (dp < P2_STILL_M && dq < P2_STILL_Q) { if (!o->still_since) o->still_since = wall; }
            else o->still_since = 0;
            rest = o->still_since && wall - o->still_since >= P2_REST_S;
        }
        if (!gone && solo_actor_why(o->a, "(physics, was synced)")) {   // TASK-169: it became local here: one last "at rest" where it is
            char line[256];
            int n = snprintf(line, sizeof line, "y %llx %.4f %.4f %.4f %.4f %.5f %.5f %.5f %.5f 1 %d 0 0 0 0 0 0 0 0\n", (unsigned long long)o->ph, wall, p[0],
                             p[1], p[2], q[0], q[1], q[2], q[3], my_id());
            plat_mutex_lock(&g_lock);
            p2_out(line, n);
            solo_key_mark_locked(o->ph), p2_lain_drop(o->ph);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: p2: own placement %016llx is local now (TASK-169): stopped where it is, no longer sent", (unsigned long long)o->ph);
            p2_mine_drop(o->ph);
            g_p2o[i--] = g_p2o[--g_np2o];
            continue;
        }
        if (!gone) {
            memcpy(o->p, p, 12), memcpy(o->q, q, 16);
            if (rest || !o->sent) {
                plat_mutex_lock(&g_lock);
                if (rest) p2_lain_put(o->ph, p, q, my_id(), 0);
                else p2_lain_drop(o->ph);
                plat_mutex_unlock(&g_lock);
            }
            char line[280];
            int n = snprintf(line, sizeof line, "y %llx %.4f %.4f %.4f %.4f %.5f %.5f %.5f %.5f %d %d %d %.3f %.3f %.3f %.3f %.3f %.3f %.4f\n",
                             (unsigned long long)o->ph, wall, p[0], p[1], p[2], q[0], q[1], q[2], q[3], rest, my_id(), o->held,
                             v[0], v[1], v[2], w[0], w[1], w[2], o->held ? o->grab_t : 0.0);
            plat_mutex_lock(&g_lock);
            p2_out(line, n);
            plat_mutex_unlock(&g_lock);
            o->sent++;
            if (o->held && wall - o->named_at >= 2.0) {   // TASK-088: named while held, so a game that lacks it can make it
                char nm[48] = "";
                if (actor_name(o->a, nm)) {
                    n = snprintf(line, sizeof line, "w = %llx %d %s %.4f %.4f %.4f %.5f %.5f %.5f %.5f\n", (unsigned long long)o->ph, my_id(), nm,
                                 p[0], p[1], p[2], q[0], q[1], q[2], q[3]);
                    plat_mutex_lock(&g_lock);
                    p2_out(line, n);
                    plat_mutex_unlock(&g_lock);
                }
                o->named_at = wall;
            }
        }
        if (gone || rest) {
            char gn[48] = "";
            if (gone && p2_key(o->a) == o->ph && placement_hash(o->a) && actor_name(o->a, gn) && rule_own_placed(gn)) p2_taken(o->ph, gn);
            rt_log("coop: p2: own placement %016llx %s after %d samples", (unsigned long long)o->ph, gone ? "gone" : "at rest", o->sent);
            g_p2o[i--] = g_p2o[--g_np2o];
        }
    }
}

// Pieces this game broke off or got by a split a moment ago: the player who had them has not heard of it yet, and the poses they sent
// meanwhile would take the piece back. For CB_SPLIT_S only what somebody has hold of is theirs.
static struct { uint64_t ph; double until; } g_p2_ours[P2_MAX];   // g_lock
static int g_p2_ours_next;
static void p2_ours_locked(uint64_t ph, double wall) {
    int i = 0;
    while (i < P2_MAX && g_p2_ours[i].ph != ph) i++;
    if (i == P2_MAX) i = g_p2_ours_next, g_p2_ours_next = (g_p2_ours_next + 1) % P2_MAX;
    g_p2_ours[i].ph = ph, g_p2_ours[i].until = wall + CB_SPLIT_S;
}
static int p2_is_ours_locked(uint64_t ph, double wall) {
    for (int i = 0; i < P2_MAX; i++) if (g_p2_ours[i].ph == ph) return wall < g_p2_ours[i].until;
    return 0;
}
// An entry for ph among the followed things, 0: no room. Under g_lock.
static P2Follow *p2_follow_slot_locked(uint64_t ph) {
    int i = 0;
    while (i < g_np2f && g_p2f[i].ph != ph) i++;
    if (i < g_np2f) return &g_p2f[i];
    if (g_np2f < P2_MAX) g_np2f++;
    else {   // full: the copy that has lain at rest longest is let go where it is
        i = -1;
        for (int k = 0; k < g_np2f; k++) if (g_p2f[k].resting && (i < 0 || g_p2f[k].last_rx < g_p2f[i].last_rx)) i = k;
        if (i < 0) return NULL;
    }
    memset(&g_p2f[i], 0, sizeof g_p2f[i]), g_p2f[i].ph = ph;
    return &g_p2f[i];
}
// The players in set are gone, or the session is: their samples count by a clock nobody keeps any more, so nothing is driven by them (the
// game thread picks up what they moved: p2_players_left). Under g_lock.
static uint32_t g_sp_authors_left;   // whose things made during play are nobody's now (coop_spawn.inc sp_tick)
static void p2_senders_gone_locked(uint32_t set) {
    g_sp_authors_left |= set;
    for (int i = 0; i < g_np2_lain; i++) if (g_p2_lain[i].by >= 0 && (set >> g_p2_lain[i].by & 1)) g_p2_lain[i].by = -1;
    for (int i = 0; i < COOP_PLAYERS; i++) if (set >> i & 1) g_en.clock[i].have = 0;
    for (int i = 0; i < g_np2f; i++) if (g_p2f[i].sender >= 0 && (set >> g_p2f[i].sender & 1)) g_p2f[i].n = g_p2f[i].head = 0, g_p2f[i].sheld = 0, g_p2f[i].expect_until = 0, g_p2f[i].left = 1;
}
static void p2_awake(P2Follow *f) { f->resting = 0, f->rest_since = 0, f->rest_written = 0; }   // it is driven to its owner's pose again, at rest or not

// ---- a line from another game (network threads)
static void p2_line(const char *line) {
    unsigned long long ph;
    double t, grab_t = 0;
    float p[3], q[4], v[3] = {0, 0, 0}, w[3] = {0, 0, 0};
    int rest, id = -1, held = 0, again = 0;
    if (line[1] == ' ' && line[2] == 'e' && line[3] == ' ') {   // TASK-164: "y e <key> <reason> <id>": the owner's thing died there
        int reason = -1;
        if (sscanf(line, "y e %llx %d %d", &ph, &reason, &id) < 3 || id == my_id() || !ph || cb_pose_from(line) != id) return;
        plat_mutex_lock(&g_lock);
        if (g_np2_ends < P2_DIED_Q) g_p2_ends[g_np2_ends].ph = ph, g_p2_ends[g_np2_ends].reason = reason, g_p2_ends[g_np2_ends++].id = id;
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (line[1] == ' ' && line[2] == 's' && line[3] == ' ') again = 1;   // "y s <key> <time> <pos> <quat> <in this session> <id>": where it lies, for one who joined
    int nf = sscanf(line + (again ? 4 : 2), "%llx %lf %f %f %f %f %f %f %f %d %d %d %f %f %f %f %f %f %lf",
                    &ph, &t, &p[0], &p[1], &p[2], &q[0], &q[1], &q[2], &q[3], &rest, &id, &held,
                    &v[0], &v[1], &v[2], &w[0], &w[1], &w[2], &grab_t);
    if (nf < 10 || cb_pose_from(line) != id) return;   // (the relay checked the sender by that same reading)
    if (id == my_id() || id < 0 || id >= COOP_PLAYERS || !cb_key_ok(ph) || !(t >= 0 && t < CB_TIME_MAX) || !isfinite(grab_t) || grab_t < 0) return;
    float qq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    for (int k = 0; k < 3; k++) if (!(fabsf(p[k]) < 50000) || !(fabsf(v[k]) < 1000) || !(fabsf(w[k]) < 1000)) return;   // no place in the world
    if (!(qq > 0.8f && qq < 1.2f)) return;
    held = held != 0, rest = rest != 0;
    int theirs = rest;
    if (again) held = 0, rest = 1, nf = 11;
    plat_mutex_lock(&g_lock);
    double now = p2_wall();
    en_clock_heard(&g_en.clock[id], t * 1000, now * 1000);   // one clock a player, for all their lines (coop_enemy.h)
    // Held here: another game's poses of it move nothing (two holds at once: the "g h" lines settle whose it is, coop_hold.inc)
    for (int k = 0; k < g_np2_held; k++) if (g_p2_held[k] == ph) { plat_mutex_unlock(&g_lock); return; }
    if (solo_key_skip_locked(ph)) { plat_mutex_unlock(&g_lock); return; }   // TASK-169: local here
    if (p2_is_ours_locked(ph, now) && hold_mover(ph, now) != id) { plat_mutex_unlock(&g_lock); return; }
    int d = g_np2_dead ? p2_dead_find(ph) : -1;
    if (d >= 0) { g_p2_dead[d].last_rx = now; plat_mutex_unlock(&g_lock); return; }   // TASK-164: the old life's poses (its twin died here)
    if (again) {
        int mine = p2_is_mine_locked(ph) ? 1 : -1, by = my_id(), k = 0;
        P2Lain *l = p2_lain_find(ph);
        while (k < g_np2f && !(g_p2f[k].ph == ph && !g_p2f[k].left)) k++;
        const P2Follow *o = k < g_np2f ? &g_p2f[k] : NULL;
        // Where it lay is old news once it moves: here, in the hands of anybody, or in the game this copy follows.
        if ((mine > 0 && !l) || hold_mover(ph, now) >= 0 ||
            (mine < 0 && o && o->n && !o->ring[(o->head + P2_RING - 1) % P2_RING].rest && now - o->last_rx < P2_LOST_S)) { plat_mutex_unlock(&g_lock); return; }
        if (o && mine < 0) mine = !o->old, by = o->sender;   // another's: they tell of it themselves
        else if (l && mine < 0) mine = l->by >= 0 && !l->old, by = l->by >= 0 ? l->by : by;
        if (by != id || p2_is_mine_locked(ph))
            if (!cb_said_again(mine, by, theirs, id)) { plat_mutex_unlock(&g_lock); return; }
        p2_mine_drop_locked(ph);
    }
    P2Follow *f = p2_follow_slot_locked(ph);
    if (f && again) {
        const P2Sample *o = &f->ring[(f->head + P2_RING - 1) % P2_RING];
        if (f->sender != id) f->n = f->head = 0;
        if (!f->n || fabsf(o->p[0] - p[0]) + fabsf(o->p[1] - p[1]) + fabsf(o->p[2] - p[2]) > 0.02f) p2_awake(f);
        rt_log("coop: p2: player %d says placement %016llx lies at %.1f %.1f %.1f", id, ph, p[0], p[1], p[2]);
    }
    if (f) {
        if (!again && (f->n || now < f->expect_until) && f->sender != id) {   // two games send it, or it changed hands
            int mover = hold_mover(ph, now);   // just given to sender: the last player's poses still on their way do not count, whatever they say
            if (now < f->expect_until ? mover != id : !cb_follow(f->sender, now - f->last_rx, f->sheld, id, held, mover)) { plat_mutex_unlock(&g_lock); return; }
            f->n = f->head = 0;   // its times are another clock's: none of the last sender's samples stay
            f->expect_until = 0, p2_awake(f);
        }
        if (!rest || f->left) p2_awake(f);   // (another's now: also a pose at rest is a new one)
        if (rest) p2_lain_put(ph, p, q, id, again && !theirs);
        else if (!f->n || f->ring[(f->head + P2_RING - 1) % P2_RING].rest) p2_lain_drop(ph);
        P2Sample *s = &f->ring[f->head];
        s->t = t, memcpy(s->p, p, 12), memcpy(s->q, q, 16), s->rest = rest;
        s->have_vel = nf >= 18;
        if (s->have_vel) memcpy(s->v, v, 12), memcpy(s->w, w, 12);
        else memset(s->v, 0, 12), memset(s->w, 0, 12);
        f->head = (f->head + 1) % P2_RING;
        if (f->n < P2_RING) f->n++;
        f->last_rx = now, f->sender = id, f->sheld = held, f->sgrab_t = grab_t, f->left = 0, f->old = again && !theirs;
    }
    plat_mutex_unlock(&g_lock);
}

static void glue_take(uint64_t key, uint64_t a);   // coop_glue.inc: this game simulates key from now on
static void p2_push_line(const char *line) {
    unsigned long long ph;
    float dv[3];
    int id = -1;
    if (sscanf(line, "z %llx %f %f %f %d", &ph, &dv[0], &dv[1], &dv[2], &id) != 5 || id == my_id() || id < 0 || id >= COOP_PLAYERS || !cb_key_ok(ph) ||
        !sane3(dv, 3, 200)) return;
    plat_mutex_lock(&g_lock);
    if (solo_key_skip_locked(ph)) { plat_mutex_unlock(&g_lock); return; }   // TASK-169: local here
    if (g_np2_push < 32) g_p2_push[g_np2_push].ph = ph, memcpy(g_p2_push[g_np2_push].dv, dv, 12), g_p2_push[g_np2_push].at = p2_wall(), g_np2_push++;
    plat_mutex_unlock(&g_lock);
}

// The pose at sender time tt (between the two samples around it; past the newest: carried on by the last two for up to 0.25 s).
// 1 = found; *rest = the newest is the rest pose and tt is past it.
static void p2_carry(const P2Sample *s, float t, float p[3], float q[4]) {   // the sample's pose t seconds on (or back) at its own speed
    float a = sqrtf(s->w[0] * s->w[0] + s->w[1] * s->w[1] + s->w[2] * s->w[2]) * t, k = fabsf(a) > 1e-5f ? sinf(a / 2) / a * t : t / 2;
    const float dq[4] = {s->w[0] * k, s->w[1] * k, s->w[2] * k, cosf(a / 2)};
    for (int i = 0; i < 3; i++) p[i] = s->p[i] + s->v[i] * t;
    quat_mul(dq, s->q, q);
    p2_qnorm(q);
}
static int p2_at(const P2Follow *f, double tt, float p[3], float q[4], int *rest) {
    *rest = 0;
    if (!f->n) return 0;
    const P2Sample *nw = &f->ring[(f->head + P2_RING - 1) % P2_RING];
    if (tt >= nw->t) {
        memcpy(p, nw->p, 12), memcpy(q, nw->q, 16);
        if (nw->rest) { *rest = 1; return 1; }
        if (f->n >= 2) {
            const P2Sample *pv = &f->ring[(f->head + P2_RING - 2) % P2_RING];
            double span = nw->t - pv->t, ex = tt - nw->t;
            if (ex > 0.25) ex = 0.25;   // then it stays there (falling back to the newest pose would be a jump)
            if (nw->have_vel && !pv->rest) p2_carry(nw, (float)ex, p, q);
            if (span > 0.004) for (int k = 0; k < 3; k++) p[k] = nw->p[k] + (nw->p[k] - pv->p[k]) * (float)(ex / span);   // (closer together they say little of the way)
        }
        return 1;
    }
    for (int i = 1; i < f->n; i++) {
        const P2Sample *b = &f->ring[(f->head + P2_RING - i) % P2_RING], *a = &f->ring[(f->head + P2_RING - i - 1) % P2_RING];
        if (a->t <= tt && tt <= b->t) {
            float u = b->t > a->t ? (float)((tt - a->t) / (b->t - a->t)) : 1;
            for (int k = 0; k < 3; k++) p[k] = a->p[k] + (b->p[k] - a->p[k]) * u;
            p2_slerp(a->q, b->q, u, q);
            return 1;
        }
    }
    const P2Sample *old = &f->ring[(f->head + P2_RING - f->n) % P2_RING];   // older than the ring: its oldest
    memcpy(p, old->p, 12), memcpy(q, old->q, 16);
    // A new sender's first poses: the copy is shown g_p2_delay behind, so it is led in from where the thing came from. Else it would lunge
    // forward by that time's way at every handover.
    double back = old->t - tt;
    if (old->have_vel && !old->rest) p2_carry(old, back < 0.25 ? (float)-back : -0.25f, p, q);
    return 1;
}

// Where key's owner has it now, if this game follows it. The game thread.
static int p2_owner_pose(uint64_t key, double wall, float m[12]) {
    float p[3], q[4], r[9];
    int rest, have = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2f && !have; i++) {
        const P2Follow *f = &g_p2f[i];
        if (f->ph == key && f->sender >= 0 && f->sender < COOP_PLAYERS && g_en.clock[f->sender].have) have = p2_at(f, wall - p2_behind(f->sender), p, q, &rest);
    }
    plat_mutex_unlock(&g_lock);
    if (!have) return 0;
    quat_to_rot9(q, r);
    for (int i = 0; i < 3; i++) m[4 * i] = r[3 * i], m[4 * i + 1] = r[3 * i + 1], m[4 * i + 2] = r[3 * i + 2], m[4 * i + 3] = p[i];
    return 1;
}

// ---- scenery -> actor (research.md R6). A placed thing nobody here has touched is a PreActor: a record (0x100 bytes; the
// actor's [actor+0x370]) with +0x20 its actor (0 while it is scenery), +0x40 pos, +0x4c rot, +0x88 placement hash, +0xf0
// 0x7fffffff7fffffff and +0xf8 main+0x2d027d8 (checked here as the record's mark). Records sit in pools at a 0x100 stride, so
// the index is built from the pools around the records of the placed actors this game has (exact placement-hash match). The
// game's own turn-to-actor main+0x2b046f0(record, &opts, &mode) (Ultrahand targeting calls it so: 0x194b060, 0x19d8e0,
// 0x2aecd40) asks the PreActor manager to create its actor (0x5993d0 -> requestCreateActorAsync); it appears a few frames later.
#define P2_REC_MARK 0x7002d027d8ull
#define P2_REC_WIN (1u << 20)        // scanned around each seed record, each way
#define P2_IDX 65536
static struct { uint64_t ph, rec; } g_p2_idx[P2_IDX];   // the game thread only (open addressing)
static int g_p2_nidx;
static uint64_t g_p2_seed_lo[64], g_p2_seed_hi[64];      // pool windows already scanned
static int g_p2_nseed;
// Hotfix 2026-12-05 (Saito's crash 13:56, 2 players): the index above came from a memory scan and lives for the whole run, and
// the mark/hash test passes on a record whose map area has since unloaded: the game frees that memory without clearing it. Eight
// such records (indexed hours earlier, window 0x217832080) were handed to the PreActor create (p2_request_actor) and the game read
// their area's freed placement data: FATAL access violation in main+0x5111a0 (byml read, from 0x7d621c "ConstraintLink").
// The game's own rule for a live placed record (static RE): the PreActor manager [[main+0x395dfe8]] keeps one slot per loaded
// area in two tables (count u32 +0xa8 / slots +0xb0, count u32 +0xb8 / slots +0xc0; slot stride 0x68). A slot holds its records
// at +0x8 (0x100 stride) with +0x10 (u32) of them in use: create 0x59c870 makes record n at base + n*0x100 (0x59d488..0x59d4fc,
// refused unless used < capacity +0x0) and the manager's update 0x59b500/0x59b650 walks exactly these. A record is used only
// while it lies inside a slot's used range. (Run-time records come from the manager's free list, +0xf0/+0xd8, and have no
// placement hash, so p2 never looks them up.) The slot tables are read once per frame (g_p2_frame, p2_tick).
#define P2_PREACTOR_MGR 0x700395dfe8ull
#define P2_SLOT_MAX 2048
static struct { uint64_t lo, hi; } g_p2_slot[P2_SLOT_MAX];
static int g_p2_nslot = -1;   // -1: not read this frame
static unsigned g_p2_frame, g_p2_slot_frame;
static void p2_slots_read(void) {
    g_p2_nslot = 0;
    uint64_t mgr = 0;
    if (!rd64(P2_PREACTOR_MGR, &mgr) || !plausible(mgr) || !rd64(mgr, &mgr) || !plausible(mgr)) return;
    static uint8_t raw[P2_SLOT_MAX * 0x68];
    for (int t = 0; t < 2; t++) {
        uint32_t n = 0;
        uint64_t arr = 0;
        if (!rd(mgr + 0xa8 + 0x10 * t, &n, 4) || !rd64(mgr + 0xb0 + 0x10 * t, &arr) || !n || !plausible(arr)) continue;
        if (n > (uint32_t)(P2_SLOT_MAX - g_p2_nslot)) n = (uint32_t)(P2_SLOT_MAX - g_p2_nslot);
        if (!rd(arr, raw, (size_t)n * 0x68)) continue;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t base;
            uint32_t used;
            memcpy(&base, raw + i * 0x68 + 0x8, 8), memcpy(&used, raw + i * 0x68 + 0x10, 4);
            if (base && used) g_p2_slot[g_p2_nslot].lo = base, g_p2_slot[g_p2_nslot++].hi = base + ((uint64_t)used << 8);
        }
    }
}
static int p2_rec_live(uint64_t r) {   // r is a record the game still uses (inside a loaded area's slot)
    if (g_p2_nslot < 0 || g_p2_slot_frame != g_p2_frame) p2_slots_read(), g_p2_slot_frame = g_p2_frame;
    for (int i = 0; i < g_p2_nslot; i++)
        if (r >= g_p2_slot[i].lo && r < g_p2_slot[i].hi) return !((r - g_p2_slot[i].lo) & 0xff);
    return 0;
}
static int p2_is_rec(uint64_t r, uint64_t *ph) {
    uint64_t m[2];
    return rd(r + 0xf0, m, 16) && m[0] == 0x7fffffff7fffffffull && m[1] == P2_REC_MARK && rd(r + 0x88, ph, 8) && *ph && *ph != ~0ull &&
           p2_rec_live(r);
}
static void p2_idx_put(uint64_t ph, uint64_t rec) {
    if (g_p2_nidx >= P2_IDX * 3 / 4) return;
    unsigned h = (unsigned)(ph ^ ph >> 29) & (P2_IDX - 1);
    while (g_p2_idx[h].ph && g_p2_idx[h].ph != ph) h = (h + 1) & (P2_IDX - 1);
    if (!g_p2_idx[h].ph) g_p2_nidx++;
    g_p2_idx[h].ph = ph, g_p2_idx[h].rec = rec;
}
static uint64_t p2_idx_get(uint64_t ph) {
    unsigned h = (unsigned)(ph ^ ph >> 29) & (P2_IDX - 1);
    for (int n = 0; n < P2_IDX && g_p2_idx[h].ph; n++, h = (h + 1) & (P2_IDX - 1))
        if (g_p2_idx[h].ph == ph) return g_p2_idx[h].rec;
    return 0;
}
static void p2_scan_pool(uint64_t seed) {
    for (int i = 0; i < g_p2_nseed; i++) if (seed >= g_p2_seed_lo[i] && seed < g_p2_seed_hi[i]) return;
    uint64_t lo = seed - P2_REC_WIN, hi = seed + P2_REC_WIN, ph;
    int found = 0;
    for (uint64_t r = lo; r < hi; r += 0x100) if (p2_is_rec(r, &ph)) p2_idx_put(ph, r), found++;
    if (g_p2_nseed < 64) g_p2_seed_lo[g_p2_nseed] = lo, g_p2_seed_hi[g_p2_nseed] = hi, g_p2_nseed++;
    rt_log("coop: p2: record pool %#llx..%#llx: %d records (index %d)", (unsigned long long)lo, (unsigned long long)hi, found, g_p2_nidx);
}
// Placements followed here with no actor found through their record: the 2 s seed walk also looks for their actor (TASK-082: a full
// actor walk per such copy per frame - every read a process_vm_readv - took ~1.2 ms each and grew with play: 78 copies, 7 fps).
static uint64_t g_p2_want[P2_MAX], g_p2_found[P2_MAX][2];
static int g_np2_want, g_np2_found;
static int p2_seed_cb(uint64_t a, const char *name, void *ctx) {
    (void)name, (void)ctx;
    uint64_t rec = 0, ph;
    if (g_np2_want) {
        uint64_t aph = placement_hash(a);
        for (int i = 0; aph && i < g_np2_want; i++)
            if (g_p2_want[i] == aph && g_np2_found < P2_MAX) { g_p2_found[g_np2_found][0] = aph, g_p2_found[g_np2_found++][1] = a; break; }
    }
    if (rd(a + 0x370, &rec, 8) && plausible(rec) && !(rec & 0x7f) && p2_is_rec(rec, &ph)) p2_scan_pool(rec);
    return 0;
}
static double g_p2_walk_next;
static void p2_walk(double wall) {   // at most once per 2 s: the pools around the placed actors there are now, and the wanted actors
    if (wall < g_p2_walk_next) return;
    g_p2_walk_next = wall + 2;
    g_p2_walk_last = wall;
    g_np2_found = 0;
    each_actor(p2_seed_cb, NULL);
    g_np2_want = 0;
}
static void p2_want(uint64_t ph, int soon) {   // soon: another player moves it now
    static uint64_t tried[P2_MAX];
    static int next;
    int at = 0;
    while (at < g_np2_want && g_p2_want[at] != ph) at++;
    if (at == P2_MAX) return;
    if (at == g_np2_want) g_p2_want[g_np2_want++] = ph;
    for (int i = 0; i < P2_MAX; i++) if (!soon || tried[i] == ph) return;
    tried[next] = ph, next = (next + 1) % P2_MAX;
    // Never looked for before: soon, not in 2 s (what a player picked up was found by then where it had been, metres behind, and jumped)
    if (g_p2_walk_next > g_p2_walk_last + 0.1) g_p2_walk_next = g_p2_walk_last + 0.1;
}
// An actor the last walk found for ph (checked again: it may have gone since). It stays wanted: else the next walk lost it, and it was here
// and gone by turns, 2 s each.
static uint64_t p2_found(uint64_t ph) {
    for (int i = 0; i < g_np2_found; i++) {
        if (g_p2_found[i][0] != ph) continue;
        uint64_t a = g_p2_found[i][1];
        p2_want(ph, 0);
        return plausible(a) && placement_hash(a) == ph ? a : 0;
    }
    return 0;
}
static uint64_t p2_record(uint64_t ph, double wall) {   // the PreActor record of a placement here, 0 none found
    uint64_t rec = p2_idx_get(ph), h2;
    if (rec && p2_is_rec(rec, &h2) && h2 == ph) return rec;
    static int stale_said;
    uint64_t m[2];
    if (rec && stale_said < 16 && rd(rec + 0xf0, m, 16) && m[1] == P2_REC_MARK && rd(rec + 0x88, &h2, 8) && h2 == ph)
        stale_said++, rt_log("coop: p2: placement %016llx: its indexed record %#llx is in no loaded area's PreActor slot (area unloaded): "
                             "not used", (unsigned long long)ph, (unsigned long long)rec);
    p2_walk(wall);   // a miss: the next walk seeds the pools
    rec = p2_idx_get(ph);
    return rec && p2_is_rec(rec, &h2) && h2 == ph ? rec : 0;
}
// The game's own request (probe r10, a vanilla Ultrahand grab: Ultrahand only marks the record, the PreActor manager's update
// 0x5945f0 then creates the actor with 0x5993d0(record, opts {byte +0x0d = 1, u32 +0x18 = 1, the rest 0})). The actor goes 1 -> 2
// -> 3 -> 4 in the actor manager's processing list; its first update completes the record (+0x98 bit 30) and hides the scenery
// instance. (0x2b046f0, the Ultrahand-side turn-to-actor, made actors the game never activated: state-3 ghosts, s1j-s1o.)
#define P2_PREACTOR_CREATE 0x70005993d0ull
static int p2_request_actor(Cpu *c, uint64_t rec) {
    uint32_t rf = 0;
    if (rd(rec + 0x98, &rf, 4) && (rf & 0xc0000)) return 0;   // the game is making it already (its own in-flight bits, 0x5993d0)
    static uint8_t opts[0x30] __attribute__((aligned(16)));
    memset(opts, 0, sizeof opts);
    opts[0x0d] = 1, *(uint32_t *)(opts + 0x18) = 1;
    return (int)rt_call(c, P2_PREACTOR_CREATE, 2, rec, (uint64_t)(uintptr_t)opts);
}

static void p2_set_mode(Cpu *c, P2Follow *f, int on) {   // the copy stays a normal dynamic body (s1h: switching motion types
    (void)c;                                              // clashed with the game's own and left bodies stuck keyframed)
    f->mode_set = on;
}
static void p2_drive(Cpu *c, uint64_t rb, const float v[3], const float w[3]) {
    static float lv[3], av[3];   // the game reads them through its own address space (as actor_push)
    memcpy(lv, v, 12), memcpy(av, w, 12);
    rt_call(c, RB_SET_VELOCITY, 3, rb, (uint64_t)(uintptr_t)lv, (uint64_t)0);
    rt_call(c, RB_SET_ANGVEL, 3, rb, (uint64_t)(uintptr_t)av, (uint64_t)0);
}

// ---- the copies' drive (game thread, every frame)
typedef struct { int i, rest, build; float err, tp[3], tq[4], cp[3], cq[4]; float turn; double shown; CbDrive d; } P2Go;   // one copy's way this step
static void p2_follow_tick(Cpu *c, double wall, double dt) {
    static P2Go go[P2_MAX];
    int ngo = 0;
    static P2Follow work[P2_MAX];
    static int done[P2_MAX], fresh[P2_MAX];   // fresh: its actor was found this frame
    double behind[COOP_PLAYERS], clocks[COOP_PLAYERS];   // clocks: how far theirs is off
    plat_mutex_lock(&g_lock);
    int n = g_np2f;
    memcpy(work, g_p2f, sizeof work[0] * (size_t)n);
    for (int i = 0; i < COOP_PLAYERS; i++) behind[i] = p2_behind(i), clocks[i] = g_en.clock[i].have ? en_clock_off(&g_en.clock[i]) / 1000 : 0;
    plat_mutex_unlock(&g_lock);
    float link_pos[3] = {0, 0, 0};
    int have_link = game_player_pos(link_pos);
    for (int i = 0; i < n; i++) {
        P2Follow *f = &work[i];
        done[i] = fresh[i] = 0;
        int mine = 0;
        for (int k = 0; k < g_np2o; k++) if (g_p2o[k].ph == f->ph && g_p2o[k].held) mine = 1;
        if (f->a && p2_key(f->a) != f->ph) {   // the game removed or replaced that actor: never touch its old body again
            rt_log("coop: p2: placement %016llx: its actor here went away (was %#llx), looking again", (unsigned long long)f->ph,
                   (unsigned long long)f->a);
            f->a = f->rb = 0, f->mode_set = 0;
        }
        uint32_t ast = 0, areq = 0;   // on its way out (state 3 is one still being made: that one is waited for below)
        if (f->a && rd(f->a + STATE_AT, &ast, 4) && rd(f->a + REQUEST_AT, &areq, 4) && (ast >= 5 || (areq & REQ_DELETE))) f->a = f->rb = 0, f->mode_set = 0;
        if (f->a && gear_not_loose(f->a)) {   // taken here: not pulled out of the hand to where the owner's lies
            rt_log("coop: p2: follow placement %016llx ends: it is worn, fused or an item here", (unsigned long long)f->ph);
            plat_mutex_lock(&g_lock);
            p2_dead_add(f->ph, 1, wall);
            plat_mutex_unlock(&g_lock);
            done[i] = 1;
            continue;
        }
        if (f->a) {
            uint64_t rb = p2_rb(f->a);
            if (rb != f->rb) {
                rt_log("coop: p2: placement %016llx: body changed %#llx -> %#llx", (unsigned long long)f->ph, (unsigned long long)f->rb,
                       (unsigned long long)rb);
                f->rb = rb, f->mode_set = 0;
            }
            if (!rb) f->a = 0;
        }
        float tp[3], tq[4], cp[3], cq[4];
        int rest = 0;
        double off = f->sender >= 0 && f->sender < COOP_PLAYERS ? behind[f->sender] : g_p2_delay;
        double tt = wall - off + dt;   // the owner's time this copy shows at the end of the next step
        int have_target = p2_at(f, tt, tp, tq, &rest);
        int solo_idx = have_target ? solo_pos(tp) : -1;
        if (solo_idx >= 0 ||
            (f->a && p2_key(f->a) == f->ph && solo_actor_why(f->a, "(physics, a copy)"))) {   // TASK-169: the owner's thing is in an active area, or this copy is local here
            if (solo_idx >= 0 && !f->a) rt_log("coop: p2: placement %016llx: the owner's pose is in single-player area '%s': not made or driven here",
                                                 (unsigned long long)f->ph, g_solo[solo_idx].name);
            if (f->mode_set && f->a) p2_set_mode(c, f, 0);
            solo_key_mark(f->ph);
            done[i] = 1;
            continue;
        }
        if (!f->a) {
            int spk = sp_known(f->ph);   // TASK-088: a run-time thing: its actor from the spawn registry (no record, no scenery)
            uint64_t rec = spk ? 0 : p2_record(f->ph, wall), ra = spk ? sp_actor(f->ph) : 0;
            int leaving = 0;
            if (ra || (rec && rd(rec + 0x20, &ra, 8) && plausible(ra) && placement_hash(ra) == f->ph)) {   // the record's own actor
                uint32_t st = 0;
                if (rd(ra + 0x24, &st, 4) && st >= 5) leaving = 1;   // being deleted (our parked ghost): wait until it is gone
                else f->a = ra;
            }
            if (!f->a && !leaving && !spk && !(f->a = p2_found(f->ph))) p2_want(f->ph, 1), p2_walk(wall);   // no per-frame walk (TASK-082)
            f->rb = f->a ? p2_rb(f->a) : 0;
            if (!f->a || !f->rb) {
                f->a = f->rb = 0;
                // Scenery here (Saito, after s1i): the game judges a turn-to-actor request at the RECORD's place, so the owner's
                // current pose goes into the record right before each request (not every frame: s1g's stale scenery twin). A refused
                // request also redraws the scenery there, so a far copy steps along about once a second; at rest it is put once more.
                int at_rest_now = rest && !f->rest_written;
                uint32_t rf = 0;   // s1k: the record changed under a creation in flight left the new actor parked in state 3 (a ghost):
                int in_flight = rec && rd(rec + 0x98, &rf, 4) && (rf & 0xc0000);   // the game's own in-flight bits (0x5993d0)
                if (rec && have_target && !in_flight && !leaving && (at_rest_now || (!rest && wall >= f->turn_at))) {
                    float r[9];
                    quat_to_rot9(tq, r);
                    if (!f->orig_saved || f->orig_rec != rec)   // TASK-164: its own pose, put back if the follow ends by a death
                        f->orig_saved = rd(rec + 0x40, f->orig_p, 12) && rd(rec + 0x4c, f->orig_r, 36), f->orig_rec = rec;
                    wr(rec + 0x40, tp, 12), wr(rec + 0x4c, r, 36);
                    if (at_rest_now) f->rest_written = 1;
                    f->turn_gap = 1.0;
                    f->turn_at = wall + f->turn_gap;
                    int r2 = p2_request_actor(c, rec);   // the PreActor manager's own creation (tt5: active actors)
                    if (f->turns++ < 2 || at_rest_now)
                        rt_log("coop: p2: placement %016llx is scenery here (record %#llx): put at %.1f %.1f %.1f%s, actor asked (%d)",
                               (unsigned long long)f->ph, (unsigned long long)rec, tp[0], tp[1], tp[2], at_rest_now ? " (rest)" : "", r2);
                }
                if (!rest) f->rest_written = 0;
                if (!rec && !f->started) {
                    f->started = -1;   // logged once
                    rt_log("coop: p2: placement %016llx: no actor and no record here (not loaded?)", (unsigned long long)f->ph);
                }
                // TASK-088 fallback (Saito): another player moves it (Ultrahand/Recall: its "w =" line named it) and it is not in this
                // game: no actor and, after a full walk since, no record (never here, or made during play elsewhere), or a record
                // whose actor the game will not make again (broken or used up here: 3 asks refused). sp_fallback makes a copy by name
                // at the owner's pose under the same key (only near Link, in the same map); v2 then drives it like any copy.
                if (have_target && !spk && !leaving) {
                    if (!f->miss_since) f->miss_since = wall;
                    if ((!rec && g_p2_walk_last > f->miss_since) || (rec && f->turns >= 3)) sp_fallback(c, f->ph, tp, tq, f->sender, wall);
                }
                if (!f->resting && rest) f->resting = 1;
                if (!rest) f->resting = 0;
                if (!f->resting && wall - f->last_rx > P2_LOST_S) done[i] = 1;
                if (rest && f->rest_written) {   // TASK-082: at rest as scenery here, its record holding the rest pose: nothing left to do
                    rt_log("coop: p2: placement %016llx at rest as scenery here: let go", (unsigned long long)f->ph);
                    done[i] = 1;
                }
                continue;
            }
            char nm[48] = "";
            actor_name(f->a, nm);
            rt_log("coop: p2: follow %s placement %016llx (actor %#llx, rb %#llx, record %#llx)", nm, (unsigned long long)f->ph,
                   (unsigned long long)f->a, (unsigned long long)f->rb, (unsigned long long)(rd64(f->a + 0x370, &g_p2_tmp) ? g_p2_tmp : 0));
            fresh[i] = 1, p2_awake(f);   // an actor just made or loaded stands where its game had it, not where its owner's lies
            f->started = 1, f->log_at = wall, f->turn_gap = 0, f->wait_logged = 0, f->miss_since = 0;
        }
        if (mine) {   // this game's player took it: this game owns it now, its lines go out
            rt_log("coop: p2: follow placement %016llx ends: grabbed here", (unsigned long long)f->ph);
            if (f->mode_set) p2_set_mode(c, f, 0);
            done[i] = 1;
            continue;
        }
        if (!have_target && wall - f->last_rx > P2_LOST_S) { done[i] = 1; continue; }   // somebody was to send it, and does not
        if (!have_target || !p2_pose(f->rb, cp, cq)) continue;
        {   // s1j: an actor our turn-to-actor made sits in state 3 (created, not active: not in the actor list, its drawn pose not
            // updated from its body) for a while; driving or snapping it then left it frozen at its first place. Hands off until 4.
            uint32_t st = 0;
            rd(f->a + 0x24, &st, 4);
            if (st != 4) {
                if (!f->wait_logged) f->wait_logged = 1, rt_log("coop: p2: placement %016llx: actor %#llx not active yet (state %u), waiting",
                                                              (unsigned long long)f->ph, (unsigned long long)f->a, st);
                continue;
            }
            if (f->wait_logged == 1) f->wait_logged = 2, rt_log("coop: p2: placement %016llx: actor active, following", (unsigned long long)f->ph);
        }
        if (rest && f->resting && wall >= f->pull_until) {   // at rest: not driven; a push here goes to the owner (Saito: the owner simulates it)
            float v[3];
            int pushed = 0;
            if (rd(f->rb + 0xf8, v, 12) && isfinite(v[0] + v[1] + v[2]) && wall >= f->bump_at) {
                float sp2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
                float ld2 = 1e9f;
                if (have_link) {
                    float dx = link_pos[0] - cp[0], dy = link_pos[1] - cp[1], dz = link_pos[2] - cp[2];
                    ld2 = dx * dx + dy * dy + dz * dz;
                }
                // Tighten push detection: require Link close (< 4 m) OR strong impulse (> 0.65 m/s) to avoid slope-gravity oscillation loops
                if ((ld2 < 16.0f && sp2 > P2_BUMP_MPS * P2_BUMP_MPS) || sp2 > 0.65f * 0.65f) {
                    char line[128];
                    int ln = snprintf(line, sizeof line, "z %llx %.3f %.3f %.3f %d\n", (unsigned long long)f->ph, v[0], v[1], v[2], my_id());
                    plat_mutex_lock(&g_lock);
                    p2_out(line, ln);
                    plat_mutex_unlock(&g_lock);
                    f->bump_at = wall + 0.25, f->pull_until = wall + 0.5;
                    rt_log("coop: p2: placement %016llx pushed here (%.2f %.2f %.2f m/s): sent to its owner, copy held at the owner's pose",
                           (unsigned long long)f->ph, v[0], v[1], v[2]);
                    pushed = 1;
                }
            }
            if (!pushed) {
                plat_mutex_lock(&g_lock);
                p2_pose_cache_put_locked(f->ph, cp, cq, NULL, wall);
                plat_mutex_unlock(&g_lock);
                continue;
            }
        }
        if (!f->mode_set) p2_set_mode(c, f, 1);
        float p0[3], q0[4], turn[3];
        int rest0 = 0;
        P2Go *g = &go[ngo++];
        p2_at(f, tt - (dt > 0.004 ? dt : 0.004), p0, q0, &rest0);   // where it is to be now; tp, tq: at the end of the step
        cb_drive(p0, q0, tp, tq, cp, cq, (float)dt, &g->d);
        if (rest) memcpy(p0, tp, 12), memcpy(q0, tq, 16);
        float e[3] = {p0[0] - cp[0], p0[1] - cp[1], p0[2] - cp[2]};   // how far off it is now: not the step it is about to make
        cb_turn(cq, q0, turn);
        CbDrive way = g->d;
        *g = (P2Go){.i = i, .rest = rest, .err = cb_len(e), .turn = cb_len(turn), .shown = wall - tt - (f->sender >= 0 && f->sender < COOP_PLAYERS ? clocks[f->sender] : 0), .d = way};
        memcpy(g->tp, p0, 12), memcpy(g->tq, q0, 16), memcpy(g->cp, cp, 12), memcpy(g->cq, cq, 16);
        if (g->err > f->err_max) f->err_max = g->err;
        f->frames++;
    }
    // The parts of one build move together: all get the same share of the way they are off, and if one has to be put in its place, all are.
    // Each part closing its own gap at its own limit pulled the joints apart (TASK-174's jitter), and so did half of the newest speed on
    // the wire: it belongs to a pose shown only g_p2_delay later.
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < ngo; k++) go[k].build = cb_build_of(&g_cb, work[go[k].i].ph);
    plat_mutex_unlock(&g_lock);
    for (int k = 0; k < ngo; k++) {
        P2Go *g = &go[k];
        P2Follow *f = &work[g->i];
        float fits = g->d.fits, far_off = g->err, turned = g->turn, v[3], w[3];
        double on_way = f->rest_since;   // of a build that comes to rest: since when the first of its parts is on its way there
        for (int j = 0; g->build >= 0 && j < ngo; j++) {
            if (go[j].build != g->build) continue;
            double t = work[go[j].i].rest_since;
            fits = go[j].d.fits < fits ? go[j].d.fits : fits, far_off = go[j].err > far_off ? go[j].err : far_off, turned = go[j].turn > turned ? go[j].turn : turned;
            if (t > 0 && (on_way <= 0 || t < on_way)) on_way = t;
        }
        int snap = far_off > P2_SNAP_M;
        if (g->rest && !f->resting && !snap && (far_off > 0.02f || turned > 0.03f)) {   // the owner's lies still: this one goes there too, all its parts first
            if (!f->rest_since) f->rest_since = wall;
            if (on_way > 0 && wall - on_way > 1.5) snap = 1;   // something is in its way here
        }
        int there = g->rest && !snap && !(far_off > 0.02f || turned > 0.03f);
        if (snap) {
            float r9[9];
            quat_to_rot9(g->tq, r9);
            actor_set_transform(c, f->a, g->tp, r9);
            cb_drive_out(&g->d, 0, v, w);   // it keeps the owner's motion, none of its own from before
            f->snaps++;
            if (g->rest) there = 1;
            rt_log("coop: p2: placement %016llx snapped (%.2f m off)", (unsigned long long)f->ph, g->err);
        } else cb_drive_out(&g->d, fits, v, w);
        if (there && wall >= f->pull_until) memset(v, 0, 12), memset(w, 0, 12);
        p2_drive(c, f->rb, v, w);
        plat_mutex_lock(&g_lock);
        p2_pose_cache_put_locked(f->ph, snap ? g->tp : g->cp, snap ? g->tq : g->cq, v, wall);
        plat_mutex_unlock(&g_lock);
        if (wall >= f->log_at && !f->resting) {
            f->log_at = wall + 0.5;
            rt_log("coop: p2: placement %016llx err %.3f m (max %.3f) v %.2f %.2f %.2f |w| %.2f dt %.4f lag %.3f s, %d frames %d snaps, build %d",
                   (unsigned long long)f->ph, g->err, f->err_max, v[0], v[1], v[2], cb_len(w), dt, g->shown, f->frames, f->snaps, g->build);
            f->err_max = 0;
        }
        if (there && !f->resting) {   // stays a copy at rest: watched for pushes here, followed again when the owner moves it
            f->resting = 1;
            rt_log("coop: p2: placement %016llx at rest (%d frames, %d snaps); a push here goes to its owner", (unsigned long long)f->ph,
                   f->frames, f->snaps);
            if (f->mode_set) p2_set_mode(c, f, 0);
        }
        if (!g->rest) f->resting = 0;
        if (!g->rest && wall - f->last_rx > P2_LOST_S) {
            rt_log("coop: p2: follow placement %016llx ends: lines stopped (%d frames, %d snaps)", (unsigned long long)f->ph, f->frames, f->snaps);
            if (f->mode_set) p2_set_mode(c, f, 0);
            done[g->i] = 1;
        }
    }
    for (int k = 0; k < ngo; k++) if (!go[k].rest || work[go[k].i].resting) work[go[k].i].rest_since = 0;   // (only now: each part looked at the others')
    plat_mutex_lock(&g_lock);   // write back what the drive learned (the ring stays the network's); drop the finished
    for (int i = 0; i < n; i++)
        for (int j = 0; j < g_np2f; j++) {
            if (g_p2f[j].ph != work[i].ph) continue;
            if (done[i]) g_p2f[j] = g_p2f[--g_np2f];
            else {
                g_p2f[j].a = work[i].a, g_p2f[j].rb = work[i].rb, g_p2f[j].started = work[i].started, g_p2f[j].mode_set = work[i].mode_set;
                g_p2f[j].frames = work[i].frames, g_p2f[j].snaps = work[i].snaps, g_p2f[j].log_at = work[i].log_at;
                g_p2f[j].turns = work[i].turns, g_p2f[j].turn_at = work[i].turn_at, g_p2f[j].turn_gap = work[i].turn_gap;
                g_p2f[j].wait_logged = work[i].wait_logged, g_p2f[j].parked_since = work[i].parked_since;
                // Do not clobber resting/rest_written if a newer moving sample arrived on the network thread while unlocked
                if (g_p2f[j].last_rx <= work[i].last_rx) {
                    g_p2f[j].rest_written = work[i].rest_written;
                    g_p2f[j].resting = work[i].resting, g_p2f[j].rest_since = work[i].rest_since;
                } else if (fresh[i]) p2_awake(&g_p2f[j]);   // (a line came meanwhile: the new actor is still to be put there)
                g_p2f[j].bump_at = work[i].bump_at, g_p2f[j].pull_until = work[i].pull_until;
                g_p2f[j].err_max = work[i].err_max, g_p2f[j].miss_since = work[i].miss_since;
                g_p2f[j].orig_saved = work[i].orig_saved, g_p2f[j].orig_rec = work[i].orig_rec;
                memcpy(g_p2f[j].orig_p, work[i].orig_p, 12), memcpy(g_p2f[j].orig_r, work[i].orig_r, 36);
            }
            break;
        }
    plat_mutex_unlock(&g_lock);
}

// The players whose pose lines say they hold ph now (bit per id). Under g_lock.
static uint32_t p2_held_by_others(uint64_t key, double wall) {
    for (int i = 0; i < g_np2f; i++)
        if (g_p2f[i].ph == key && g_p2f[i].sheld && g_p2f[i].sender >= 0 && wall - g_p2f[i].last_rx < 0.5 && g_holds[g_p2f[i].sender].kind != CB_NONE)
            return 1u << g_p2f[i].sender;
    return 0;
}
// ph is player id's from now on (a bond or a split says so): their lines are taken at once, nobody else's. Under g_lock.
static void p2_expect_locked(uint64_t ph, int id, double wall) {
    for (int i = 0; i < P2_MAX; i++) if (g_p2_ours[i].ph == ph) g_p2_ours[i].until = 0;
    if (id < 0 || id == my_id() || solo_key_skip_locked(ph) || (g_np2_dead && p2_dead_find(ph) >= 0)) return;
    int had = p2_following(ph);   // (not followed: it was this game's. It is waited for all the same, or its fall here would make it ours again)
    P2Follow *f = p2_follow_slot_locked(ph);
    if (!f || (had && f->sender == id)) return;
    f->sender = id, f->n = f->head = 0, f->sheld = 0, f->sgrab_t = 0, f->left = 0, f->last_rx = wall, f->expect_until = wall + CB_SPLIT_S;
    p2_awake(f);
}
static uint64_t p2_actor_of(uint64_t ph, double wall, uint64_t *rec_out) {
    if (sp_known(ph)) { if (rec_out) *rec_out = 0; return sp_actor(ph); }   // TASK-088
    uint64_t rec = p2_record(ph, wall), ra = 0;
    if (rec_out) *rec_out = rec;
    if (rec && rd(rec + 0x20, &ra, 8) && plausible(ra) && placement_hash(ra) == ph) return ra;
    if ((ra = p2_found(ph))) return ra;
    p2_want(ph, 0), p2_walk(wall);   // no walk per push (TASK-082)
    return 0;
}
static void p2_pushes_tick(Cpu *c, double wall) {   // another game's push on a thing this game owns: applied here, then sent as moving
    static struct { uint64_t ph; float dv[3]; double at; } q[32];
    static int nq;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2_push && nq < 32; i++) q[nq].ph = g_p2_push[i].ph, memcpy(q[nq].dv, g_p2_push[i].dv, 12), q[nq].at = g_p2_push[i].at, nq++;
    g_np2_push = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nq; i++) {
        if (!p2_is_mine(q[i].ph)) { q[i--] = q[--nq]; continue; }   // not this game's: its owner applies it
        uint64_t rec = 0, a = glue_actor(q[i].ph, wall, &rec), rb = a ? p2_rb(a) : 0;
        if (!rb) {
            if (rec) p2_request_actor(c, rec);   // folded back into scenery here: wake it, apply it when it is there (up to 1 s)
            if (wall - q[i].at > 1.0) {
                // This game cannot move it (not loaded here, or gone): it is whose it is pushed by, not stuck; and all that is glued to it
                // with it, or the rest would hang on to its old place.
                static uint64_t keys[P2_MAX];
                int nk = 1;
                keys[0] = q[i].ph;
                plat_mutex_lock(&g_lock);
                int label = cb_build_of(&g_cb, q[i].ph);
                for (int j = 0; label >= 0 && j < g_cb.n * 2; j++) {
                    const CbBond *b = &g_cb.b[j / 2];
                    uint64_t k = j & 1 ? b->kb : b->ka;
                    int have = !b->on || b->label != label;
                    for (int m = 0; m < nk && !have; m++) have = keys[m] == k;
                    if (!have && nk < P2_MAX) keys[nk++] = k;
                }
                for (int m = 0; m < nk; m++) {
                    char line[96];
                    p2_out(line, snprintf(line, sizeof line, "y e %llx %d %d\n", (unsigned long long)keys[m], DR_UNEQUIPED, my_id()));   // (ends the follow, nothing dies)
                    p2_mine_drop_locked(keys[m]);
                }
                plat_mutex_unlock(&g_lock);
                rt_log("coop: p2: push on placement %016llx: no actor here: no longer ours, whoever pushes it has it", (unsigned long long)q[i].ph);
                q[i--] = q[--nq];
            }
            continue;
        }
        float cur[3] = {0, 0, 0}, v[3];
        rd(rb + 0xf8, cur, 12);
        for (int k = 0; k < 3; k++) v[k] = (isfinite(cur[k]) ? cur[k] : 0) + q[i].dv[k];
        static float lv[3];
        memcpy(lv, v, 12);
        rt_call(c, RB_SET_VELOCITY, 3, rb, (uint64_t)(uintptr_t)lv, (uint64_t)0);
        int k = 0;
        while (k < g_np2o && g_p2o[k].ph != q[i].ph) k++;
        if (k == g_np2o && g_np2o < P2_MAX) memset(&g_p2o[k], 0, sizeof g_p2o[k]), g_p2o[k].ph = q[i].ph, g_p2o[k].a = a, g_np2o++;
        p2_claim_build(a, 0, 0);   // keep whole glued assembly under single owner when pushed
        rt_log("coop: p2: push from another player on placement %016llx applied here (%.2f %.2f %.2f m/s)", (unsigned long long)q[i].ph,
               q[i].dv[0], q[i].dv[1], q[i].dv[2]);
        q[i--] = q[--nq];
    }
}

// Test aid (2026-11-28): live spawns without a restart. The host checks /tmp/p2l/spawn.txt twice a second; "<actor> [metres]" in it
// spawns that actor that far in front of Link (default 12 m), then the file is removed. Research/test builds only.
static void p2_spawn_file_tick(Cpu *c, double wall) {
    static double next;
    static int on = -1;   // test builds only: TOTK_COOP_SPAWN_FILE=1
    if (on < 0) { const char *e = cfg_get("TOTK_COOP_SPAWN_FILE"); on = e && !strcmp(e, "1"); }
    if (!on || g_role != 1 || wall < next) return;
    next = wall + 0.5;
    FILE *f = fopen("/tmp/p2l/spawn.txt", "r");
    if (!f) return;
    char name[64] = "";
    float dist = 12;
    int n = fscanf(f, "%63s %f", name, &dist);
    fclose(f);
    remove("/tmp/p2l/spawn.txt");
    float me[3], yaw;
    if (n < 1 || !game_player_pose(me, &yaw)) return;
    float pos[3] = {me[0] + dist * sinf(yaw), me[1] + 1, me[2] + dist * cosf(yaw)};
    int r = spawn(c, name, pos);
    rt_log("coop: p2: spawn file: %s %.0f m in front of Link (%d)", name, dist, r);
}

// ---- TASK-164: the death hook (coop_item_died; the game's thread): a thing v2 owns or follows died here. Only a note.
static void glue_part_died(uint64_t key, int copy);   // coop_glue.inc (under g_lock): its bonds are broken, not unloaded
static void p2_died(uint64_t actor, int reason) {
    uint64_t ph = p2_key_any(actor);
    if (!ph) return;
    plat_mutex_lock(&g_lock);
    int copy = !p2_is_mine_locked(ph) && (p2_following(ph) || p2_dead_find(ph) >= 0);   // another player's thing
    for (int i = 0; !copy && !p2_is_mine_locked(ph) && i < g_cb.n; i++) copy = g_cb.b[i].on && (g_cb.b[i].ka == ph || g_cb.b[i].kb == ph) && g_cb.b[i].owner != my_id();
    glue_part_died(ph, copy);   // (the glue is shared without this sync too)
    if (!p2_enabled()) { plat_mutex_unlock(&g_lock); return; }
    if (copy && !p2_following(ph) && p2_dead_find(ph) < 0) p2_dead_add(ph, 0, p2_wall());   // its owner's may live on, its lines on their way (a follow ends in p2_deaths_tick, which notes it)
    if ((p2_following(ph) || p2_is_mine_locked(ph)) && g_np2_died < P2_DIED_Q)
        g_p2_died[g_np2_died].ph = ph, g_p2_died[g_np2_died].reason = reason, g_p2_died[g_np2_died++].id = my_id();
    char nm[48] = "";   // a placed weapon into the pouch: nobody moved it before, but another player may yet move theirs (p2_taken)
    if ((reason == DR_PICKED_UP || reason == DR_UNEQUIPED) && placement_hash(actor) && actor_name(actor, nm) && rule_own_placed(nm)) p2_dead_add(ph, 1, p2_wall());
    plat_mutex_unlock(&g_lock);
}
// The create hook (coop_actor_created; a worker thread): a placed thing made here. A dead followed thing made again is its next life.
static void p2_created(uint64_t actor, uint64_t creator) {
    (void)creator;   // a respawn trigger may be its creator: the record's placement says which thing it is
    if (!g_np2_dead) return;   // the common case: nothing waiting
    uint64_t rec = *(volatile uint64_t *)(uintptr_t)(actor + 0x370);   // read by the create job itself just before (as kb_created)
    if (!plausible(rec)) return;
    uint64_t ph = *(volatile uint64_t *)(uintptr_t)(rec + 0x88);
    if (!ph || ph == ~0ull) return;
    plat_mutex_lock(&g_lock);
    int i = p2_dead_find(ph);
    if (i >= 0) g_p2_dead[i].made = 1;
    plat_mutex_unlock(&g_lock);
}
// Death reasons the game runs as its own life cycle on a thing (not a player's break, not a pick-up or an unequip or an Autobuild
// preview): a follower gives its twin the same death request (coop.c's DeathReason table, TASK-102).
static int p2_mirror_reason(int r) {
    return r == DR_AI || r == DR_DROWNED || r == DR_FALL_INTO_ABYSS || r == DR_BOILED || r == DR_PHYSICS_KINEMATIC_COLLISION ||
           r == DR_LIFE_CONDITION || r == DR_MELT || r == DR_CRUSHED;
}
// The follow of ph ends (a death): dropped, and its record gets back the pose it had before this follow wrote the owner's. Game thread.
static int p2_follow_end(uint64_t ph) {
    P2Follow f;
    int had = 0;
    plat_mutex_lock(&g_lock);
    for (int j = 0; j < g_np2f; j++)
        if (g_p2f[j].ph == ph) { f = g_p2f[j], g_p2f[j] = g_p2f[--g_np2f], had = 1; break; }
    plat_mutex_unlock(&g_lock);
    if (!had) return 0;
    uint64_t h2 = 0;
    uint32_t rf = 0;
    if (f.orig_saved && p2_is_rec(f.orig_rec, &h2) && h2 == ph && rd(f.orig_rec + 0x98, &rf, 4) && !(rf & 0xc0000)) {
        wr(f.orig_rec + 0x40, f.orig_p, 12), wr(f.orig_rec + 0x4c, f.orig_r, 36);
        rt_log("coop: p2: placement %016llx: its record's own pose put back (%.1f %.1f %.1f)", (unsigned long long)ph, f.orig_p[0], f.orig_p[1], f.orig_p[2]);
    }
    return 1;
}
// Is ph player id's to end here (cb_may_end)? build: the game's own build of its actor here, 0 not known. Under g_lock, the game thread (g_p2o).
static int p2_may_end_locked(uint64_t ph, uint64_t build, int id, double wall) {
    if (id < 0 || id >= COOP_PLAYERS || solo_key_skip_locked(ph)) return 0;   // TASK-169: local here
    int cur = -1, mine = 0, mover = hold_mover_in(ph, build, wall);
    double silent = 0;
    if (p2_is_ours_locked(ph, wall)) return mover == id;   // just split off to this game: as with the pose lines (p2_line)
    for (int j = 0; j < g_np2f; j++) {
        const P2Follow *f = &g_p2f[j];
        if (f->ph != ph) continue;
        if (f->sender == id || !f->left)   // (else its player left just now: nobody's, p2_players_left)
            cur = f->sender, silent = wall < f->expect_until ? 0 : wall - f->last_rx;   // (just given to sender, who may not have said a word yet)
        break;
    }
    for (int k = 0; k < g_np2o && !mine; k++) mine = g_p2o[k].ph == ph;
    if (!mine) mine = cur != id && p2_is_mine_locked(ph);   // (a copy of theirs is not this game's any more: p2_tick)
    return cb_may_end(cur, silent, mover, mine, my_id(), id);
}
// Another player ended ph: whatever this game had of it is over too. Else its own death here, asked for next, would be told to them as one of
// ours, and its bonds broken as ours. What still moves here afterwards is found anew by the next scan. Under g_lock, the game thread.
static void p2_not_ours_locked(uint64_t ph) {
    for (int k = 0; k < g_np2o; k++) if (g_p2o[k].ph == ph) g_p2o[k--] = g_p2o[--g_np2o];
    for (int k = 0; k < g_np2_held; k++) if (g_p2_held[k] == ph) g_p2_held[k--] = g_p2_held[--g_np2_held];
    p2_mine_drop_locked(ph);
}
// Another session: what this game moved in the one before and left lying is nobody's by now, others may have moved it since. Still ours: what
// moves here now, and the parts of the builds this game looks after (their bonds say so to the others). Under g_lock, the game thread.
static void p2_new_session_locked(void) {
    int n = 0;
    for (int i = 0; i < g_np2_mine; i++) {
        uint64_t ph = g_p2_mine[i];
        int keep = 0;
        for (int k = 0; k < g_np2o && !keep; k++) keep = g_p2o[k].ph == ph;
        for (int k = 0; k < g_cb.n && !keep; k++) {
            const CbBond *b = &g_cb.b[k];
            keep = b->on && (b->ka == ph || b->kb == ph) && b->owner == my_id();
        }
        if (keep) g_p2_mine[n++] = ph;
    }
    g_np2_mine = n;
}
// The death state in the Life component: bits 1..3 of the word at +0x20, 0 = alive. The death request goes on only from 0, which it swaps
// for 1 (main+0x1b4b92c: ldr w8, [x21 = life + 0x20]; tst w8, #0xe; b.ne; orr #2; ldxr/stxr), and else returns 0 (0x1b4b9bc..0x1b4b7b8).
#define LIFE_DEATH_STATE_AT 0x20
#define LIFE_DEATH_STATE 0xeu
static void p2_deaths_tick(Cpu *c, double wall) {
    P2Died died[P2_DIED_Q], ends[P2_DIED_Q];
    plat_mutex_lock(&g_lock);
    int nd = g_np2_died, ne = g_np2_ends;
    memcpy(died, g_p2_died, sizeof died[0] * (size_t)nd), memcpy(ends, g_p2_ends, sizeof ends[0] * (size_t)ne);
    g_np2_died = g_np2_ends = 0;
    for (int i = 0; i < g_np2_dead; i++) {   // done waiting: its owner ended it (or went quiet) and the game made it again here
        if (!g_p2_dead[i].ended && wall - g_p2_dead[i].last_rx > P2_LOST_S) g_p2_dead[i].ended = 1;
        if (g_p2_dead[i].ended && g_p2_dead[i].made) {
            rt_log("coop: p2: placement %016llx made again here after its death: followed again", (unsigned long long)g_p2_dead[i].ph);
            p2_dead_drop(i--);
        }
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nd; i++) {   // died here
        uint64_t ph = died[i].ph;
        int k = 0;
        while (k < g_np2o && g_p2o[k].ph != ph) k++;
        if (k < g_np2o || p2_is_mine(ph)) {   // ours: the others end their copy (and mirror the death)
            char line[96];
            int n = snprintf(line, sizeof line, "y e %llx %d %d\n", (unsigned long long)ph, died[i].reason, my_id());
            plat_mutex_lock(&g_lock);
            p2_out(line, n);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: p2: own placement %016llx died here (reason %d) after %d samples: end to the others", (unsigned long long)ph,
                   died[i].reason, k < g_np2o ? g_p2o[k].sent : 0);
            if (k < g_np2o) g_p2o[k] = g_p2o[--g_np2o];
            p2_mine_drop(ph);
            plat_mutex_lock(&g_lock);
            p2_lain_drop(ph);
            p2_dead_add(ph, 1, wall);   // not claimed again while its death plays out; its next life (the create hook) is a new thing
            plat_mutex_unlock(&g_lock);
            continue;
        }
        if (p2_follow_end(ph)) {   // another player's: its twin here died first
            plat_mutex_lock(&g_lock);
            p2_dead_add(ph, 0, wall);
            plat_mutex_unlock(&g_lock);
            rt_log("coop: p2: follow placement %016llx ends: its actor here died (reason %d); its owner's lines wait for its next life here",
                   (unsigned long long)ph, died[i].reason);
        }
    }
    for (int i = 0; i < ne; i++) {   // the owner's thing died there
        uint64_t ph = ends[i].ph;
        int r = ends[i].reason, had, waiting;
        uint64_t twin = glue_actor(ph, wall, NULL), build = twin ? actor_build(twin) : 0;
        plat_mutex_lock(&g_lock);
        int may = p2_may_end_locked(ph, build, ends[i].id, wall);
        if (may) p2_not_ours_locked(ph), p2_lain_drop(ph);
        plat_mutex_unlock(&g_lock);
        if (!may) {
            static int said;
            if (said++ < 40) rt_log("coop: p2: placement %016llx died in player %d's game (reason %d): not theirs, it goes on here", (unsigned long long)ph, ends[i].id, r);
            continue;
        }
        had = p2_follow_end(ph);
        plat_mutex_lock(&g_lock);
        int d = p2_dead_find(ph);
        if (d >= 0) g_p2_dead[d].ended = 1;
        waiting = d >= 0;
        plat_mutex_unlock(&g_lock);
        if (waiting) continue;   // ours died first: already waiting for its next life
        const char *what = "the follow ends";
        if (p2_mirror_reason(r)) {   // the game's own life cycle there: the same death here (Saito: both loops in step)
            uint64_t a = p2_actor_of(ph, wall, NULL), comps = 0, life = 0;
            uint32_t st = 0;
            if (a && solo_actor_why(a, "(physics, a death)")) what = "in a single-player area: left to this game";
            else if (a && rd(a + 0x24, &st, 4) && st == 4 && rd(a + 0x228, &comps, 8) && comps && rd(comps + LIFE_COMP_AT, &life, 8) && life) {
                plat_mutex_lock(&g_lock);
                p2_dead_add(ph, 1, wall);   // the late lines of the old life are dropped until it is made again here
                plat_mutex_unlock(&g_lock);
                uint64_t ok = rt_call(c, DEATH_REQUEST, 4, life, (uint64_t)r, (uint64_t)0, (uint64_t)0);
                // 0 also for one that was dying already (nothing is accepted twice): that one stays noted as dead
                uint32_t ds = 0;
                int dying = !(ok & 1) && rd(life + LIFE_DEATH_STATE_AT, &ds, 4) && (ds & LIFE_DEATH_STATE);
                if (!(ok & 1) && !dying) {   // it lives on here
                    plat_mutex_lock(&g_lock);
                    int again = p2_dead_find(ph);
                    if (again >= 0) p2_dead_drop(again);
                    plat_mutex_unlock(&g_lock);
                }
                what = ok & 1 ? "the same death here" : dying ? "its twin here is dying already" : "the same death asked here, the game refused it";
            } else what = a ? "its twin here is not running: left to this game" : "no twin loaded here";
        } else if (death_is_break(r)) what = "a break: left to the breaks lines";
        rt_log("coop: p2: placement %016llx died in player %d's game (reason %d)%s: %s", (unsigned long long)ph, ends[i].id, r,
               had ? "" : " (not followed here)", what);
    }
}

// A player left while their game moved things: those are picked up where they are, so they fall and rest the same for everyone. Every
// game that has them says so; the lower id keeps them (p2_tick).
static void p2_players_left(Cpu *c, double wall) {
    (void)c;
    uint64_t keys[P2_MAX], acts[P2_MAX];
    int n = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2f; i++) {
        P2Follow *f = &g_p2f[i];
        if (!f->left) continue;
        if (f->a && !f->resting && wall - f->last_rx < 5 && hold_mover(f->ph, wall) < 0) keys[n] = f->ph, acts[n++] = f->a;
        g_p2f[i--] = g_p2f[--g_np2f];   // a copy of nobody's: free here, at rest or not
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++) {
        if (p2_key(acts[i]) != keys[i] || g_np2o == P2_MAX) continue;
        rt_log("coop: p2: placement %016llx: the player who moved it left: ours until it rests", (unsigned long long)keys[i]);
        glue_take(keys[i], acts[i]);
    }
}
// Somebody joined: what this game looks after, and what nobody does, is told once more where it lies. Its place in this world now if it is
// loaded, else the last one known.
static void p2_say_tick(double wall) {
    static int at = -1;
    static double reload;
    static P2Lain l[P2_SAY_LINES];
    int n = 0, me = my_id();
    if (g_reload_t != reload) {   // a death or a loaded save put this game's own things back where they started: the others' follow
        reload = g_reload_t;
        if (reload >= 0) p2_say_lain();
    }
    plat_mutex_lock(&g_lock);
    if (g_p2_say_at && wall >= g_p2_say_at) {
        if (g_player) g_p2_say_at = 0, at = 0;
        else g_p2_say_at = wall + 1;   // not in a world yet
    }
    for (; at >= 0 && n < P2_SAY_LINES; at++) {
        if (at >= g_np2_lain) { at = -1; break; }
        if (!g_p2_lain[at].ph || (g_p2_lain[at].by >= 0 && g_p2_lain[at].by != me)) continue;
        l[n++] = g_p2_lain[at];
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++) {
        int k = 0;
        while (k < g_np2o && g_p2o[k].ph != l[i].ph) k++;
        if (k < g_np2o) continue;   // it moves: its poses go out
        uint64_t rec = sp_known(l[i].ph) ? 0 : p2_record(l[i].ph, wall), a = rec ? 0 : sp_actor(l[i].ph), rb = 0;
        float p[3], q[4], m[9];
        if (rec && !(rd(rec + 0x20, &a, 8) && plausible(a) && placement_hash(a) == l[i].ph)) a = 0;
        if (a && (rb = p2_rb(a)) && p2_pose(rb, p, q)) memcpy(l[i].p, p, 12), memcpy(l[i].q, q, 16);
        else if (rec && rd(rec + 0x40, p, 12) && rd(rec + 0x4c, m, 36) && sane3(p, 3, 20000)) memcpy(l[i].p, p, 12), mat_quat(m, 0, l[i].q);
        char line[256];
        int len = snprintf(line, sizeof line, "y s %llx %.4f %.4f %.4f %.4f %.5f %.5f %.5f %.5f %d %d\n", (unsigned long long)l[i].ph, wall, l[i].p[0], l[i].p[1],
                           l[i].p[2], l[i].q[0], l[i].q[1], l[i].q[2], l[i].q[3], l[i].by >= 0, me);
        plat_mutex_lock(&g_lock);
        P2Lain *o = p2_lain_find(l[i].ph);
        if (o && o->by == l[i].by) memcpy(o->p, l[i].p, 12), memcpy(o->q, l[i].q, 16), p2_out(line, len);
        plat_mutex_unlock(&g_lock);
    }
    if (n) rt_log("coop: p2: told the others where %d moved things lie", n);
}
static void p2_tick(Cpu *c) {
    static unsigned mine_session = 1;   // the session g_p2_mine is of
    plat_mutex_lock(&g_lock);
    if (mine_session != g_session) mine_session = g_session, p2_new_session_locked();
    t_session = g_session;
    plat_mutex_unlock(&g_lock);
    if (!p2_enabled()) return;
    g_p2_frame++;   // the PreActor slot tables are read again on their first use this frame (p2_rec_live)
    static double last;
    double wall = p2_wall(), dt = last ? wall - last : 1.0 / 60;
    last = wall;
    if (dt > 0.1) dt = 0.1;
    sp_tick(c, wall);   // TASK-088: things made during play (before the walk that finds them)
    p2_deaths_tick(c, wall);   // TASK-164: deaths first: a dead thing is neither sent nor driven this frame
    p2_players_left(c, wall);
    p2_own_tick(c, wall);
    p2_say_tick(wall);
    p2_pushes_tick(c, wall);
    // One owner for each thing: a hold decides (coop_hold.inc), else the game that moves it
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_np2o; i++) {
        int fj = -1;
        for (int j = 0; j < g_np2f; j++) if (g_p2f[j].ph == g_p2o[i].ph) { fj = j; break; }
        if (fj < 0) continue;
        int s = g_p2f[fj].sender;
        if (g_p2o[i].held || g_p2f[fj].left) {
            g_p2f[fj] = g_p2f[--g_np2f];   // ours by the holds (p2_own_tick kept it): their copy follows us; or they just left
            continue;
        }
        // Not held here: remote holding player immediately wins; otherwise lower id wins
        if (s < my_id() || !g_p2o[i].sent || (g_p2f[fj].sheld && hold_mover(g_p2o[i].ph, wall) == s)) {
            rt_log("coop: p2: own placement %016llx ends: player %d moves it", (unsigned long long)g_p2o[i].ph, s);
            p2_mine_drop_locked(g_p2o[i].ph);
            g_p2o[i--] = g_p2o[--g_np2o];
        } else {
            g_p2f[fj] = g_p2f[--g_np2f];   // ours: their copy follows us
        }
    }
    for (int i = 0; i < g_np2f; i++)   // a copy here (another player owns it): not this game's any more
        if (!g_p2f[i].left && !g_p2f[i].resting && p2_is_mine_locked(g_p2f[i].ph)) {
            int own = 0;
            for (int k = 0; k < g_np2o; k++) if (g_p2o[k].ph == g_p2f[i].ph) own = 1;
            if (!own) p2_mine_drop_locked(g_p2f[i].ph);
        }
    plat_mutex_unlock(&g_lock);
    p2_follow_tick(c, wall, dt);
    p2_spawn_file_tick(c, wall);
}
