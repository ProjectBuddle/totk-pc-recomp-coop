// ---- PROP-011: Ultrahand / Autobuild glue the same in every game (Saito + Saito's Claude, 2026-11-29). Included by coop.c after
// coop_spawn.inc. Fable static read: coop/re/fable-glue/FINDINGS.md. The rules (versions, builds, owners) are coop_build.h's.
//
// A glue bond is a physics joint between two parts' rigid bodies (no list in the build; the build is the set of parts joined). The
// game makes it with 0x1916830(world, desc); the joint keeps body A at [joint+0x100], body B at [joint+0x108], and holds B where it
// was relative to A when it was made: T = inv(W_A) * W_B (the bodies' world 3x4 at rb+0x98). Ultrahand's finalise (0x1d67060, call at
// main+0x1d677a4) and Autobuild's receiver update (0x46fe60, call at main+0x4702c8) are the player's glue; both are hooked
// (coop_hooks.c host_glue_made).
//
// g_cb (coop_hold.inc) says which bonds there are; every game brings its own joints in line with it (glue_make): a bond without a
// joint is made as soon as both parts are here, with the game's own bond call 0x1c05a98(receiverA, bodyA, rbB, &identity, &T) - the
// frames as Ultrahand passes them (frameA identity, frameB = B in A) - and is asked for again until the joint is there. A bond said to
// be removed loses its joint at once, held or not:
//   An unglue used to wait while this game's player held the build (guest crash 2026-11-30, a dispatch into main+0x97df14, read then
//   as Ultrahand left on a freed joint). That address was the mod's own bad cancel of an actor being replaced (coop.c watch_cancel, found
//   2026-12-01). The game itself takes joints off held builds the same way: main+0x455e10 (damage, a part going away) has no test for a
//   hold and calls the same main+0x1cf54d4, and main+0xa14340 only marks the joint (word +0xa8 of its world object: 4 set, 2 cleared) for
//   the physics world to take out at its next step. Ultrahand's hold hangs on the gripped body, not on the build's glue.
//
// A joint that goes away because its parts unload is no unglue: the bond stays in the table, nothing is sent, and the joint is made
// again when the parts are back. TOTK_COOP_GLUE=0: off.
#define GLUE_BOND 0x7001c05a98ull
#define GLUE_BODY_OF 0x7000456d70ull   // (phys, body index) -> rigid body
#define GLUE_KEY_WAIT_S 3.0   // a bond made here whose part has no key yet: kept this long (Autobuild's zonaite parts)
#define GLUE_APART_S 5.0      // parts of a bond lying apart here for this long, when nobody has said the bond for GLUE_QUIET_S either: it is gone
#define GLUE_QUIET_S (2 * CB_AGAIN_S + 3 + COOP_PLAYERS)   // (whoever has the joint says it every CB_AGAIN_S; a takeover waits a little more)
#define GLUE_WAKE_M 80.0f     // a sleeping part this near is asked for (farther off the game refuses anyway)
#define GUEST_JOINT_REMOVE_C 0x7001cf54d4ull   // (actor+0x378, joint, destroy, soft): the game's own removal of one joint
#define GLUE_Q_MAX 512
typedef struct { uint64_t rba, rbb, joint; float t[12]; double since; } GlueMade;
typedef struct { uint64_t rba, rbb, joint; int how; } GlueGone;   // how: 1 = the game's shake-off or its removal message
static GlueMade g_glue_made[GLUE_Q_MAX];   // the hook's notes (g_lock)
static GlueGone g_glue_gone[GLUE_Q_MAX];   // joints removed here (g_lock)
static int g_nglue_made, g_nglue_gone;
typedef struct { CbBond b; int from, line, op; } GlueIn;   // line: bonds of one "g -" line share a number (one shake)
static GlueIn g_glue_in[GLUE_Q_MAX * 2];   // lines in (g_lock)
static int g_nglue_in, g_glue_line_no;
// What this game has for each bond of g_cb, by the same index. The game thread.
typedef struct {
    uint64_t ka, kb;         // whose record this is (the table's slot may have been given to another pair)
    int ia, ib;
    uint64_t joint, rba, rbb;   // 0: none here
    uint64_t aa, ab;         // the parts' actors when the joint was made (checked again at each use)
    uint64_t joint_ver;      // the bond's version the joint was made for
    CbTry make;
    double look_at, say_at, answer_at, made_at, gone_at;   // gone_at: a joint went and it is not clear yet why
    double heard_at, apart_since;   // when anybody said the bond last; since when its parts lie apart here
    int gone_how, said;      // said: bit per cause of not being made, logged once each
    int built;               // the physics world has built the joint (it was seen so)
    int owner;               // whose the bond was at the last look (glue_again_tick)
} GlueHere;
static GlueHere g_here[CB_BONDS];
static GlueHere g_orphans[32];   // joints here that no bond of the table stands for any more: taken out as soon as they are built
static int g_norphans;
static void glue_orphan(const GlueHere *h) {
    if (!h->joint) return;
    if (g_norphans == 32) { rt_log("coop: glue: a joint of %016llx + %016llx is left: too many wait to be taken out", (unsigned long long)h->ka, (unsigned long long)h->kb); return; }
    g_orphans[g_norphans++] = *h;
}
static __thread int t_glue_applying;   // the mod itself is making or removing a bond (not the player's: never sent)
static __thread uint64_t t_glue_applied;   // the joint the mod's bond call made
static struct { uint64_t key; double at; int copy; } g_glue_died[32];   // parts whose death was asked for lately (g_lock)
static int g_glue_ndied;
static void glue_full(const char *what) {   // under g_lock: a queue is full; logged once per queue
    static const char *told[4];
    for (int i = 0; i < 4; i++) {
        if (told[i] == what) return;
        if (!told[i]) { told[i] = what; rt_log("coop: glue: too many %s at once: the rest is made good by what the others say again", what); return; }
    }
}
static int glue_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_GLUE");
        on = !(e && *e == '0');
        rt_log("coop: glue: shared glue %s (TOTK_COOP_GLUE=0: off)", on ? "on" : "off");
    }
    return on;
}
static void m34_inv_mul(const float a[12], const float b[12], float out[12]) {   // inv(a) * b, both rigid 3x4 row-major [R|t]
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[r * 4 + c] = a[0 * 4 + r] * b[0 * 4 + c] + a[1 * 4 + r] * b[1 * 4 + c] + a[2 * 4 + r] * b[2 * 4 + c];
        float d0 = b[3] - a[3], d1 = b[7] - a[7], d2 = b[11] - a[11];
        out[r * 4 + 3] = a[0 * 4 + r] * d0 + a[1 * 4 + r] * d1 + a[2 * 4 + r] * d2;
    }
}
static void m34_mul(const float a[12], const float b[12], float out[12]) {   // a * b
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] + a[r * 4 + 2] * b[2 * 4 + c];
        out[r * 4 + 3] = a[r * 4 + 0] * b[3] + a[r * 4 + 1] * b[7] + a[r * 4 + 2] * b[11] + a[r * 4 + 3];
    }
}
static uint64_t glue_body_at(Cpu *c, uint64_t a, int idx) {   // body idx of an actor, 0 none
    uint32_t st = 0, req = 0;
    if (!a || !rd(a + STATE_AT, &st, 4) || st < 1 || st > 4 || !rd(a + REQUEST_AT, &req, 4) || (req & REQ_DELETE)) return 0;   // not one on its way out
    uint64_t pc = a ? comp_at(a, 0x50) : 0, phys = 0;
    if (!pc || !rd(pc + 0x20, &phys, 8) || !plausible(phys)) return 0;
    uint64_t rb = rt_call(c, GLUE_BODY_OF, 2, phys, (uint64_t)idx);
    return plausible(rb) ? rb : 0;
}
// The actor a rigid body belongs to: the one among all here that has it. (What [[rb+0x110]+0x18] points to is no actor: seen in play. And
// only the main body was looked at once: glue on a wheel's rim or a lift's platform - body 1 or 2 - was never shared.)
typedef struct { uint64_t rb, main, a[1024]; int n; } BodyFind;
static int body_find_cb(uint64_t a, const char *name, void *ctx) {
    BodyFind *f = ctx;
    (void)name;
    if (p2_rb(a) == f->rb) { f->main = a; return 1; }
    if (f->n < 1024 && comp_at(a, 0x480)) f->a[f->n++] = a;   // only what can be glued has the receiver
    return 0;
}
static uint64_t glue_body_actor(Cpu *c, uint64_t rb) {
    if (!plausible(rb)) return 0;
    static BodyFind f;
    f.rb = rb, f.main = 0, f.n = 0;
    each_actor(body_find_cb, &f);
    if (f.main) return f.main;
    for (int k = 0; k < f.n; k++)
        for (int i = 1; i <= CB_BODY_MAX; i++) if (glue_body_at(c, f.a[k], i) == rb) return f.a[k];
    return 0;
}
static int glue_body_index(uint64_t rb) {   // rb+0x1e8 bits 1/2/3 -> 0/1/2 (Fable: the CmbAct record's body index)
    uint32_t f = 0;
    if (!rd(rb + 0x1e8, &f, 4)) return 0;
    return f & 2 ? 0 : f & 4 ? 1 : f & 8 ? 2 : 0;
}

// coop_hooks.c host_glue_frames, then host_glue_made, on the same thread a few instructions apart (Ultrahand's finalise 0x1d67060).
// g1: reading the bodies off the joint (+0x100/+0x108) gave no rigid bodies (garbage names, a "key" of instruction words): the bodies
// and B in A are taken from the finalise's own call 0x299daec(rel, rbA, rbB, identity, B-in-A) instead.
static __thread struct { uint64_t rba, rbb; float t[12]; int have; } t_glue;
void coop_glue_frames(uint64_t rba, uint64_t rbb, uint64_t frame_a, uint64_t frame_b) {
    t_glue.have = 0;
    static int said;
    if (g_role && said++ < 20) rt_log("coop: glue: finalise: rbA %#llx rbB %#llx frames %#llx %#llx", (unsigned long long)rba, (unsigned long long)rbb,
                                      (unsigned long long)frame_a, (unsigned long long)frame_b);
    // frame_b points into the game's stack (sp+0x50): above plausible()'s heap range (g2: every glue was thrown away there)
    if (!g_role || !plausible(rba) || !plausible(rbb) || !frame_a || !frame_b) return;
    t_glue.rba = rba, t_glue.rbb = rbb;
    float fa[12], fb[12];
    memcpy(fa, (const void *)(uintptr_t)frame_a, 48), memcpy(fb, (const void *)(uintptr_t)frame_b, 48);
    m34_inv_mul(fa, fb, t_glue.t);   // B in A, whatever common space the two frames use
    t_glue.have = 1;
}
void coop_glue_made(uint64_t joint, int generic) {   // generic: the joint of the bond call 0x1c05a98
    if (t_glue_applying) { t_glue_applied = joint; return; }   // our own bond call (0x1c05ce4): its joint, for the table
    int have = t_glue.have && !generic;   // (frames noted by a finalise that gave up before its joint belong to nothing)
    t_glue.have = 0;
    if (!g_role || !joint || !have || !glue_on()) return;
    plat_mutex_lock(&g_lock);
    if (g_nglue_made < GLUE_Q_MAX) {
        GlueMade *m = &g_glue_made[g_nglue_made++];
        m->rba = t_glue.rba, m->rbb = t_glue.rbb, m->joint = joint, m->since = 0, memcpy(m->t, t_glue.t, 48);
    } else glue_full("bonds made here");
    plat_mutex_unlock(&g_lock);
}

static void glue_gone_note(uint64_t joint, int how) {   // under g_lock
    if (g_nglue_gone == GLUE_Q_MAX) { glue_full("bonds removed here"); return; }
    GlueGone *g = &g_glue_gone[g_nglue_gone++];
    g->joint = joint, g->how = how, g->rba = g->rbb = 0;
    rd(joint + 0x100, &g->rba, 8), rd(joint + 0x108, &g->rbb, 8);
}
// The known glue joints for the hooks (any thread): a copy of g_here's joints under g_lock; the count is read without the lock first
// (0 = nothing glued: the 114 callers of 0xa14340 pay one load).
static uint64_t g_glue_known[CB_BONDS];
static volatile int g_glue_nknown;
static void glue_known_sync(void) {   // the game thread, after a joint came or went
    plat_mutex_lock(&g_lock);
    int n = 0;
    for (int i = 0; i < g_cb.n; i++) if (g_here[i].joint) g_glue_known[n++] = g_here[i].joint;
    g_glue_nknown = n;
    plat_mutex_unlock(&g_lock);
}
// A glue joint ([joint+0xec], what the finalise and the bond call set) is about to be removed: the 6 callers of 0x1cf54d4. how: 1 for the
// three in the receiver's message handlers (a shake, or the game telling the part to come off), which only ask its partner to take it
// out (destroy 0) but always mean it.
void coop_glue_unbond(uint64_t joint, int destroy, int how) {
    if (!g_role || (!destroy && !how) || t_glue_applying || !plausible(joint) || !glue_on()) return;
    uint8_t is_glue = 0;
    if (!rd(joint + 0xec, &is_glue, 1) || !is_glue) return;
    plat_mutex_lock(&g_lock);
    glue_gone_note(joint, how);
    plat_mutex_unlock(&g_lock);
}
void coop_glue_destroyed(uint64_t obj) {   // 0xa14340, on any physics object
    if (!g_glue_nknown || t_glue_applying || !obj) return;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_glue_nknown; i++) if (g_glue_known[i] == obj) { glue_gone_note(obj, 0); break; }
    plat_mutex_unlock(&g_lock);
}
// Under g_lock (p2_died: the game asked for the part's death). copy: it is another player's: whether it broke is for their game to say
// (a copy that broke here alone once took the glue off in every game).
static void glue_part_died(uint64_t key, int copy) {
    g_glue_died[g_glue_ndied].copy = copy, g_glue_died[g_glue_ndied].key = key, g_glue_died[g_glue_ndied].at = p2_wall(), g_glue_ndied = (g_glue_ndied + 1) % 32;
}
static int glue_died(uint64_t key, int copy, double wall) {   // under g_lock
    for (int i = 0; i < 32; i++) if (g_glue_died[i].key == key && g_glue_died[i].copy == copy && wall - g_glue_died[i].at < 5) return 1;
    return 0;
}

// The "g" lines (network threads): coop_build.h has their forms; a line that is not whole and sensible is dropped there.
static void glue_line(const char *line) {
    if (line[1] != ' ') return;
    if (line[2] == 'h' || line[2] == 'c' || line[2] == 'l') { hold_line(line); return; }
    if (!glue_on()) return;
    CbBond b[CB_UNGLUE_MAX];
    int from = -1, n = line[2] == '+' ? cb_glue_parse(line, b, &from) : line[2] == '-' ? cb_unglue_parse(line, b, &from) : 0;
    for (int i = 0; i < n; i++) if (!cb_ver_ok(b[i].ver, (uint64_t)time(NULL))) n = 0;
    if (!n || from >= COOP_PLAYERS) {
        static int said;
        if (said++ < 8) rt_log("coop: glue: a line that makes no sense dropped: %.80s", line);
        return;
    }
    if (from == my_id()) return;
    plat_mutex_lock(&g_lock);
    if (g_nglue_in + n <= (int)(sizeof g_glue_in / sizeof g_glue_in[0])) {
        g_glue_line_no++;
        for (int i = 0; i < n; i++) g_glue_in[g_nglue_in++] = (GlueIn){b[i], from, g_glue_line_no, line[2]};
    } else glue_full("lines");
    plat_mutex_unlock(&g_lock);
}

// ---- who simulates a part. The game thread. A build another player holds is never taken, and what this game's player holds is never
// given away: the holds decide (coop_hold.inc), a bond, a switch or a push only where nobody holds anything.
static void glue_take(uint64_t key, uint64_t a) {
    if (hold_others(key) >= 0) return;
    int i = 0;
    while (i < g_np2o && g_p2o[i].ph != key) i++;
    if (i == g_np2o && g_np2o < P2_MAX) memset(&g_p2o[i], 0, sizeof g_p2o[i]), g_p2o[i].ph = key, g_p2o[i].a = a, g_np2o++;
    p2_mine_add(key);
    plat_mutex_lock(&g_lock);
    for (int j = 0; j < g_np2f; j++) if (g_p2f[j].ph == key) { g_p2f[j--] = g_p2f[--g_np2f]; }
    plat_mutex_unlock(&g_lock);
}
static void glue_give(uint64_t key) {
    for (int i = 0; i < g_np2o; i++) if (g_p2o[i].ph == key) {
        if (g_p2o[i].held) return;
        g_p2o[i--] = g_p2o[--g_np2o];
    }
    p2_mine_drop(key);
}

// Every part of a's build (the glued set, actor_build) by key: the last player to glue owns the whole build, not only the two parts
// the new bond joins (Saito's play test 2026-11-30: the rest of a group kept its old owner once the hold ended, so one build had two
// owners). take = 1: this game's (the gluer); 0: given up (another game glued: follow its lines for all of them).
typedef struct { uint64_t build, build2, a, b; int take, n; } GlueBuildWalk;
static int glue_build_cb(uint64_t x, const char *name, void *ctx) {
    GlueBuildWalk *w = ctx;
    (void)name;
    uint64_t bx = actor_build(x);
    if (!(x == w->a || x == w->b || (bx && (bx == w->build || bx == w->build2)))) return 0;
    uint64_t k = p2_key(x);
    if (!k) return 0;
    if (w->take) glue_take(k, x);
    else glue_give(k);
    w->n++;
    return 0;
}
// Both parts' builds: in a game that applied another's bond, a part may not have joined the other's build (m5: the fan stayed build 0
// beside the trunk's build), so either build, and both parts themselves, count.
static int glue_build_owner(uint64_t a, uint64_t b, int take) {   // the game thread; returns how many parts
    GlueBuildWalk w = {actor_build(a), actor_build(b), a, b, take, 0};
    each_actor(glue_build_cb, &w);
    return w.n;
}

static int glue_live(uint64_t a) {
    uint32_t st = 0, req = 0;
    return a && rd(a + STATE_AT, &st, 4) && st == 4 && rd(a + REQUEST_AT, &req, 4) && !(req & REQ_DELETE);
}
// This game's live actor for a key (placed or made during play). 0 is "not found", not "not there": the index of placements is filled by a
// walk every 2 s, so a part touched for the first time is found by what this game sends and by its joints before that.
static uint64_t glue_actor(uint64_t key, double wall, uint64_t *rec) {
    if (rec) *rec = 0;
    if (sp_known(key)) { uint64_t a = sp_actor(key); return glue_live(a) ? a : 0; }
    uint64_t a = p2_actor_of(key, wall, rec);
    if (a) return glue_live(a) ? a : 0;
    for (int i = 0; i < g_np2o; i++) if (g_p2o[i].ph == key && g_p2o[i].a && p2_key(g_p2o[i].a) == key && glue_live(g_p2o[i].a)) return g_p2o[i].a;
    for (int i = 0; i < g_cb.n; i++) {
        const GlueHere *h = &g_here[i];
        uint64_t x = !h->joint ? 0 : h->ka == key ? h->aa : h->kb == key ? h->ab : 0;
        if (x && p2_key(x) == key && glue_live(x)) return x;
    }
    return 0;
}

// ---- the table and this game's joints. The game thread.
static CbPut glue_put(const CbBond *in, double wall, int *at) {
    CbBond *e = NULL;
    plat_mutex_lock(&g_lock);
    CbPut r = cb_put(&g_cb, in, wall, &e);
    cb_label(&g_cb);   // whoever reads it under the lock finds the labels made
    plat_mutex_unlock(&g_lock);
    if (r == CB_FULL) {
        static int told;
        if (!told++) rt_log("coop: glue: %d bonds in this session, no room for more: new ones are not shared", CB_BONDS);
        return r;
    }
    *at = (int)(e - g_cb.b);
    GlueHere *h = &g_here[*at];
    if (!cb_same_pair(e, h->ka, h->ia, h->kb, h->ib)) {   // a new pair in this slot
        glue_orphan(h);
        memset(h, 0, sizeof *h);
    } else if (h->ka != e->ka) {   // the same two, said the other way round: the joint stays theirs
        uint64_t rb = h->rba;
        h->rba = h->rbb, h->rbb = rb;
        rb = h->aa, h->aa = h->ab, h->ab = rb;
    }
    h->ka = e->ka, h->ia = e->ia, h->kb = e->kb, h->ib = e->ib;
    if (r == CB_NEWS) h->owner = -1;   // whoever looks after it: new to glue_again_tick
    return r;
}
static int glue_joint_index(uint64_t joint) {
    for (int i = 0; i < g_cb.n; i++) if (g_here[i].joint == joint) return i;
    return -1;
}
// Is the noted joint still the one between these two parts? Addresses are used again. The joint call only queues the joint: its bodies
// (+0x100, +0x108: main+0x2993f98 and 0x2994078 read them there) are filled in when the physics world builds it, and bit 3 of
// [joint+0x10] says it is built (main+0x2993218, which 0x1cf54d4 asks first: a joint not built yet is not removed by it).
typedef enum { GLUE_J_NOT = 0, GLUE_J_BUILT, GLUE_J_QUEUED } GlueJoint;
static GlueJoint glue_joint_at(uint64_t joint, uint64_t rba, uint64_t rbb) {
    uint64_t ja = 0, jb = 0;
    uint32_t st = 0;
    uint8_t is_glue = 0;
    if (!joint || !rd(joint + 0xec, &is_glue, 1) || !is_glue || !rd(joint + 0x10, &st, 4)) return GLUE_J_NOT;
    if (!(st >> 3 & 1)) return GLUE_J_QUEUED;
    return rd(joint + 0x100, &ja, 8) && rd(joint + 0x108, &jb, 8) && ((ja == rba && jb == rbb) || (ja == rbb && jb == rba)) ? GLUE_J_BUILT : GLUE_J_NOT;
}
// Are the two bodies still the parts'? -1: a part is not found now, so nothing can be said. (Taken for a no once: the game that had just glued
// two parts forgot its own joint, made a second one beside it, and the two threw the build apart.)
static int glue_bodies_are(Cpu *c, const GlueHere *h, double wall) {
    uint64_t a = glue_actor(h->ka, wall, NULL), b = glue_actor(h->kb, wall, NULL);
    if ((a && glue_body_at(c, a, h->ia) != h->rba) || (b && glue_body_at(c, b, h->ib) != h->rbb)) return 0;
    return a && b ? 1 : -1;
}
// Queued for as long as it takes: the physics world may stand still (a pause, a loading screen), and that is no unglue. Nothing in a
// queued joint says whose it is, so then its parts have to be the same ones still.
static GlueJoint glue_joint_is(Cpu *c, GlueHere *h, double wall) {
    GlueJoint is = glue_joint_at(h->joint, h->rba, h->rbb);
    if (is == GLUE_J_BUILT) h->built = 1;
    if (is != GLUE_J_QUEUED) return is;
    if (h->built || glue_bodies_are(c, h, wall) == 0) return GLUE_J_NOT;
    if (wall - h->made_at > 10 && !(h->said >> 7 & 1))
        h->said |= 1 << 7, rt_log("coop: glue: bond %016llx + %016llx: its joint has not been built here for 10 s", (unsigned long long)h->ka, (unsigned long long)h->kb);
    return GLUE_J_QUEUED;
}
// Take a joint of this game out. 1: there was one and it is gone now. A joint still queued stays noted: glue_make_tick asks again.
static int glue_cut(Cpu *c, GlueHere *h, double wall) {
    GlueJoint is = glue_joint_is(c, h, wall);
    int done = 0, same = is == GLUE_J_BUILT ? glue_bodies_are(c, h, wall) : 0;
    if (is == GLUE_J_QUEUED || same < 0) return 0;
    if (is == GLUE_J_BUILT && same) {   // (the removal reads both bodies)
        uint64_t a = glue_actor(h->ka, wall, NULL);
        t_glue_applying = 1;
        rt_call(c, GUEST_JOINT_REMOVE_C, 4, a + 0x378, h->joint, (uint64_t)1, (uint64_t)0);
        t_glue_applying = 0;
        done = 1;
    }
    if (h->joint && !done) {
        uint64_t ja = 0, jb = 0;
        uint32_t st = 0;
        rd(h->joint + 0x10, &st, 4), rd(h->joint + 0x100, &ja, 8), rd(h->joint + 0x108, &jb, 8);
        rt_log("coop: glue: bond %016llx + %016llx: its joint here is no longer theirs: forgotten (state %#x, bodies %#llx %#llx for %#llx %#llx, built %d)",
               (unsigned long long)h->ka, (unsigned long long)h->kb, st, (unsigned long long)ja, (unsigned long long)jb, (unsigned long long)h->rba,
               (unsigned long long)h->rbb, h->built);
    }
    h->joint = h->rba = h->rbb = h->aa = h->ab = 0, h->gone_at = 0, h->gone_how = 0, h->built = 0;
    return done;
}

static void glue_send(const char *line, int n) {
    plat_mutex_lock(&g_lock);
    p2_out(line, n);
    plat_mutex_unlock(&g_lock);
}
static void glue_say(const CbBond *b) {
    char line[420];
    if (b->on) glue_send(line, cb_glue_line(line, sizeof line, b, my_id()));
    else glue_send(line, cb_unglue_line(line, sizeof line, b, 1, my_id()));
}

// Bonds were removed (one shake, one blast): every piece goes to whoever holds something of it, the rest to the game that broke them
// off, before anything is sent or driven again.
static void glue_split(const CbBond *cut, int n, int breaker, double wall) {
    const int me = my_id();   // (a new session may change it at any time)
    uint64_t done[2 * CB_UNGLUE_MAX * 4];
    int nd = 0;
    for (int i = 0; i < 2 * n; i++) {
        uint64_t k = i & 1 ? cut[i / 2].kb : cut[i / 2].ka, keys[P2_MAX];
        int nk = 0, seen = 0, b;
        for (int j = 0; j < nd; j++) if (done[j] == k) seen = 1;
        if (seen) continue;
        plat_mutex_lock(&g_lock);
        int own = cb_owner(g_holds, cb_holders(&g_cb, g_holds, k), breaker);
        keys[nk++] = k;
        b = cb_build_of(&g_cb, k);
        for (int j = 0; b >= 0 && j < g_cb.n; j++) {
            CbBond *e = &g_cb.b[j];
            if (!e->on || e->label != b) continue;
            e->owner = own;
            for (int side = 0; side < 2; side++) {
                uint64_t x = side ? e->kb : e->ka;
                int have = 0;
                for (int m = 0; m < nk; m++) have |= keys[m] == x;
                if (!have && nk < P2_MAX) keys[nk++] = x;
            }
        }
        for (int m = 0; m < nk; m++) if (own != me) p2_expect_locked(keys[m], own, wall); else p2_ours_locked(keys[m], wall);
        plat_mutex_unlock(&g_lock);
        for (int m = 0; m < nk; m++) {
            if (nd < (int)(sizeof done / sizeof done[0])) done[nd++] = keys[m];
            uint64_t a = own == me ? glue_actor(keys[m], wall, NULL) : 0;
            if (a) glue_take(keys[m], a);
            else if (own != me) {
                for (int j = 0; j < g_np2o; j++) if (g_p2o[j].ph == keys[m]) g_p2o[j].held = 0;   // the hand has another piece now
                plat_mutex_lock(&g_lock);
                for (int j = 0; j < g_np2_held; j++) if (g_p2_held[j] == keys[m]) g_p2_held[j--] = g_p2_held[--g_np2_held];
                plat_mutex_unlock(&g_lock);
                glue_give(keys[m]);
            }
        }
        rt_log("coop: glue: split: %016llx and %d more: player %d's", (unsigned long long)k, nk - 1, own);
    }
}

// Made here by the player: to the others.
static void glue_made_tick(Cpu *c, double wall) {
    static GlueMade made[GLUE_Q_MAX];   // this tick's plus the ones still waiting for a key (Autobuild: a zonaite part is registered by the next
    static int nmade;                   // actor walk, its joint is made in the same or the next frame)
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nglue_made; i++) {
        if (nmade == GLUE_Q_MAX) { glue_full("bonds waiting for a key"); break; }
        made[nmade] = g_glue_made[i], made[nmade++].since = wall;
    }
    g_nglue_made = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nmade; i++) {
        GlueMade *m = &made[i];
        uint64_t a = glue_body_actor(c, m->rba), b = glue_body_actor(c, m->rbb), ka = a ? p2_key(a) : 0, kb = b ? p2_key(b) : 0;
        char na[48] = "?", nb[48] = "?";
        if (a) actor_name(a, na);
        if (b) actor_name(b, nb);
        if (wall > m->since && glue_joint_at(m->joint, m->rba, m->rbb) == GLUE_J_NOT) {   // (its maker flags it right after the call that was noted)
            rt_log("coop: glue: %s + %s glued here: the joint is gone again already: not shared", na, nb);
            *m = made[--nmade], i--;
            continue;
        }
        if (a && !ka) sp_seen(a, na), ka = p2_key(a);   // made during play and not registered yet: now ("w +" goes out ahead of "g +")
        if (b && !kb) sp_seen(b, nb), kb = p2_key(b);
        if (!ka || !kb) {
            if (a && b && wall - m->since < GLUE_KEY_WAIT_S) continue;   // kept: tried again next tick
            rt_log("coop: glue: %s + %s glued here, not shared: %s %s", na, nb, ka ? nb : na, (ka ? b : a) ? "has no key" : "is no actor's body");
            *m = made[--nmade], i--;
            continue;
        }
        if (solo_korok_name(na) || solo_korok_name(nb) || solo_actor_why(a, "(glued here)") || solo_actor_why(b, "(glued here)")) {   // TASK-169
            rt_log("coop: glue: %s + %s glued here, not shared: local here (a carry Korok or a single-player area)", na, nb);
            solo_key_mark(ka), solo_key_mark(kb);
            *m = made[--nmade], i--;
            continue;
        }
        CbBond bond = {.ka = ka, .kb = kb, .ia = glue_body_index(m->rba), .ib = glue_body_index(m->rbb), .author = my_id(), .owner = my_id(), .on = 1};
        memcpy(bond.t, m->t, 48);
        if (!cb_pair_ok(ka, bond.ia, kb, bond.ib) || !cb_frame_ok(bond.t)) {
            rt_log("coop: glue: %s + %s glued here, not shared: the joint's frame makes no sense", na, nb);
            *m = made[--nmade], i--;
            continue;
        }
        bond.ver = cb_next_ver(cb_find(&g_cb, ka, bond.ia, kb, bond.ib), (uint64_t)time(NULL));
        int at = -1;
        if (glue_put(&bond, wall, &at) == CB_NEWS) {
            GlueHere *h = &g_here[at];
            if (h->joint != m->joint) glue_orphan(h);   // another's joint between the same two, made here a moment before
            h->joint = m->joint, h->rba = m->rba, h->rbb = m->rbb, h->aa = a, h->ab = b, h->joint_ver = bond.ver, h->built = 0, h->gone_at = 0, h->gone_how = 0;
            h->made_at = h->heard_at = wall, h->apart_since = 0, h->say_at = wall + CB_AGAIN_S;
            glue_known_sync();
            int by = hold_others(ka), parts = by < 0 ? glue_build_owner(a, b, 1) : 0;   // the last to glue owns the build, unless it is in another's hand
            plat_mutex_lock(&g_lock);
            hold_keeps_locked(ka, by < 0 ? my_id() : by);
            plat_mutex_unlock(&g_lock);
            glue_say(&g_cb.b[at]);
            rt_log("coop: glue: %s (%016llx) + %s (%016llx) glued here: to the others, %d parts ours now (B in A %.3f %.3f %.3f, version %llu)", na,
                   (unsigned long long)ka, nb, (unsigned long long)kb, parts, m->t[3], m->t[7], m->t[11], (unsigned long long)bond.ver);
        }
        *m = made[--nmade], i--;
    }
}

// Joints that went away here: an unglue goes to the others, all of one moment in one line; an unload is nobody's business.
static void glue_gone_tick(Cpu *c, double wall) {
    static GlueGone gone[GLUE_Q_MAX];
    CbBond cut[CB_UNGLUE_MAX];
    int ngone, ncut = 0, changed = 0;
    plat_mutex_lock(&g_lock);
    ngone = g_nglue_gone, memcpy(gone, g_glue_gone, sizeof gone[0] * (size_t)ngone), g_nglue_gone = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < ngone; i++) {
        int at = glue_joint_index(gone[i].joint);
        if (at >= 0) {   // (a joint is noted by both hooks: the second time it is no longer in the table)
            if (!g_here[at].gone_at) g_here[at].gone_at = wall;
            g_here[at].gone_how |= gone[i].how;
            continue;
        }
        if (!gone[i].how) continue;
        if (ncut == CB_UNGLUE_MAX) {   // more than a line's worth: next tick
            plat_mutex_lock(&g_lock);
            if (g_nglue_gone < GLUE_Q_MAX) g_glue_gone[g_nglue_gone++] = gone[i];
            plat_mutex_unlock(&g_lock);
            continue;
        }
        // a joint from before this session, or the game's own: told by its bodies
        uint64_t a = glue_body_actor(c, gone[i].rba), b = glue_body_actor(c, gone[i].rbb);
        CbBond x = {.ka = a ? p2_key(a) : 0, .kb = b ? p2_key(b) : 0, .ia = glue_body_index(gone[i].rba), .ib = glue_body_index(gone[i].rbb),
                    .t = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, .author = my_id(), .owner = my_id()};
        if (!cb_pair_ok(x.ka, x.ia, x.kb, x.ib)) continue;
        CbBond *old = cb_find(&g_cb, x.ka, x.ia, x.kb, x.ib);
        if (old && !old->on) continue;
        x.ver = cb_next_ver(old, (uint64_t)time(NULL));
        if (glue_put(&x, wall, &at) == CB_NEWS) cut[ncut++] = g_cb.b[at];
    }
    int map_change = !player_actor();
    for (int i = 0; i < g_cb.n && ncut < CB_UNGLUE_MAX; i++) {   // (more than a line's worth: the rest next tick)
        GlueHere *h = &g_here[i];
        if (!h->gone_at) continue;
        CbBond b = g_cb.b[i];
        int away = !glue_actor(b.ka, wall, NULL) || !glue_actor(b.kb, wall, NULL);
        plat_mutex_lock(&g_lock);
        int died = glue_died(b.ka, 0, wall) || glue_died(b.kb, 0, wall), copy = glue_died(b.ka, 1, wall) || glue_died(b.kb, 1, wall);
        plat_mutex_unlock(&g_lock);
        CbGone why = cb_joint_gone(h->gone_how, away || copy, died, map_change, wall - h->gone_at);
        if (why == CB_GONE_LATER) continue;
        h->joint = h->rba = h->rbb = 0, h->gone_at = 0, h->gone_how = 0, h->built = 0, h->apart_since = 0, h->make = (CbTry){.next = wall + 0.5, .tries = copy ? h->make.tries : 0}, changed = 1;
        if (why == CB_GONE_UNLOADED) {
            if (copy) h->make.next = h->look_at = wall + 5;   // (its death plays out first)
            rt_log("coop: glue: bond %016llx + %016llx: its parts %s here: kept, made again when they are back", (unsigned long long)b.ka,
                   (unsigned long long)b.kb, copy ? "broke, but are another player's," : "unloaded");
            continue;
        }
        if (!b.on) continue;
        b.on = 0, b.ver = cb_next_ver(&b, (uint64_t)time(NULL)), b.author = b.owner = my_id();
        int at;
        if (glue_put(&b, wall, &at) == CB_NEWS) cut[ncut++] = b;
    }
    if (changed) glue_known_sync();
    if (!ncut) return;
    char line[CB_UNGLUE_MAX * 100];
    glue_send(line, cb_unglue_line(line, sizeof line, cut, ncut, my_id()));
    for (int i = 0; i < ncut; i++)
        rt_log("coop: glue: bond %016llx + %016llx removed here: to the others (%d of %d)", (unsigned long long)cut[i].ka, (unsigned long long)cut[i].kb, i + 1, ncut);
    glue_split(cut, ncut, my_id(), wall);
}

// A bond is said again by its build's owner every CB_AGAIN_S. When nobody has said it for longer, the owner's parts are not loaded (it
// walked away) or the owner left: then a game that has the joint takes the build over, the lowest id first. Hearing it puts this off.
static double glue_say_after(double wall) { return wall + CB_AGAIN_S + 3 + my_id() + g_cb.n / CB_AGAIN_PER_S; }
// Another game says one bond of a build it looks after: it is about to say the others too, so none of them is taken over meanwhile (a big
// build takes longer to say than the ids are apart). Under g_lock.
static void glue_others_say(int label, double wall) {
    double at = glue_say_after(wall);
    for (int i = 0; label >= 0 && i < g_cb.n; i++) if (g_cb.b[i].on && g_cb.b[i].label == label && g_here[i].say_at < at) g_here[i].say_at = at;
}
// What the others said.
static void glue_heard_tick(Cpu *c, double wall) {
    static GlueIn in[GLUE_Q_MAX * 2];
    int n, changed = 0;
    plat_mutex_lock(&g_lock);
    n = g_nglue_in, memcpy(in, g_glue_in, sizeof in[0] * (size_t)n), g_nglue_in = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < n;) {
        int end = i, ncut = 0, at = -1, from = in[i].from, cutn = 0;
        CbBond cut[CB_UNGLUE_MAX];
        while (end < n && in[end].line == in[i].line) end++;
        for (; i < end; i++) {
            CbBond *b = &in[i].b;
            const CbBond *known = cb_find(&g_cb, b->ka, b->ia, b->kb, b->ib);
            int was = known ? known->owner : -1;
            CbPut r = glue_put(b, wall, &at);
            if (r == CB_FULL) continue;
            GlueHere *h = &g_here[at];
            if (r == CB_STALE) {   // we know better: said back to them, not more than once a second
                if (wall >= h->answer_at) h->answer_at = wall + 1, glue_say(&g_cb.b[at]);
                continue;
            }
            h->heard_at = wall;
            if (r == CB_SAME && b->on) {   // said by somebody: not by us too
                int own = cb_owner_said(was, b->owner, my_id(), h->joint && !h->gone_at);
                plat_mutex_lock(&g_lock);
                int by = hold_mover(b->ka, wall);   // (in a hand: the holds say whose it is)
                hold_keeps_locked(b->ka, by >= 0 ? by : own);
                if ((by >= 0 ? by : own) != my_id()) glue_others_say(g_cb.b[at].label, wall);   // (else the rest is still for us to say)
                if (own != b->owner) h->say_at = wall;   // they hear it from us again
                static uint64_t keys[CB_BONDS * 2];
                int nk = 0;
                for (int j = 0; j < g_cb.n; j++) if (g_cb.b[j].on && g_cb.b[j].label == g_cb.b[at].label) keys[nk++] = g_cb.b[j].ka, keys[nk++] = g_cb.b[j].kb;
                plat_mutex_unlock(&g_lock);
                if (by < 0 && own != my_id() && was == my_id()) {   // another looks after it now
                    uint64_t a = glue_actor(b->ka, wall, NULL), bb = glue_actor(b->kb, wall, NULL);
                    if (a || bb) glue_build_owner(a ? a : bb, bb ? bb : a, 0);
                    for (int j = 0; j < nk; j++) glue_give(keys[j]);   // (the whole build, loaded here or not: its other bonds are marked as theirs already)
                }
            }
            if (r != CB_NEWS) continue;
            if (!b->on) {
                cutn += glue_cut(c, h, wall), changed = 1;
                if (ncut < CB_UNGLUE_MAX) cut[ncut++] = *b;
                continue;
            }
            if (h->joint) glue_cut(c, h, wall), h->joint_ver = 0, changed = 1;   // glued anew, in another place perhaps (still queued: glue_make_tick, once it is built)
            memset(&h->make, 0, sizeof h->make), h->look_at = 0, h->apart_since = 0, h->said = 0, h->say_at = glue_say_after(wall);
            uint64_t a = glue_actor(b->ka, wall, NULL), bb = glue_actor(b->kb, wall, NULL);
            static uint64_t keys[CB_BONDS * 2];
            int nk = 0;
            plat_mutex_lock(&g_lock);
            int by = hold_mover(b->ka, wall);
            int own = by >= 0 ? by : b->owner, label = g_cb.b[at].label, theirs = own != my_id();
            hold_keeps_locked(b->ka, own);
            for (int j = 0; theirs && j < g_cb.n; j++)   // the build's poses come from there now, the last ones on their way from elsewhere do not count
                if (g_cb.b[j].on && g_cb.b[j].label == label) keys[nk++] = g_cb.b[j].ka, keys[nk++] = g_cb.b[j].kb;
            for (int j = 0; j < nk; j++) p2_expect_locked(keys[j], own, wall);
            plat_mutex_unlock(&g_lock);
            if (theirs) {   // theirs to simulate now: all of it, also what is not joined to it here yet
                if (a || bb) glue_build_owner(a ? a : bb, bb ? bb : a, 0);
                for (int j = 0; j < nk; j++) glue_give(keys[j]);
            }
        }
        if (ncut) {
            rt_log("coop: glue: player %d unglued %d bond%s: %d joint%s taken out here", from, ncut, ncut == 1 ? "" : "s", cutn, cutn == 1 ? "" : "s");
            glue_split(cut, ncut, from, wall);
        }
    }
    if (changed) glue_known_sync();
}

// ---- making the joints
static void glue_why(GlueHere *h, const CbBond *b, int bit, const char *why) {
    if (h->said >> bit & 1) return;
    h->said |= 1 << bit;
    rt_log("coop: glue: bond %016llx + %016llx (player %d's) waits: %s", (unsigned long long)b->ka, (unsigned long long)b->kb, b->author, why);
}
static CbPart glue_part(uint64_t key, double wall, uint64_t *a, uint64_t *rec) {   // is it here, asleep near the player, or away?
    *a = glue_actor(key, wall, rec);
    if (*a) return CB_PART_HERE;
    float p[3], me[3];
    if (!*rec || !rd(*rec + 0x40, p, 12) || !game_player_pos(me)) return CB_PART_AWAY;
    float d[3] = {p[0] - me[0], p[1] - me[1], p[2] - me[2]};
    return cb_len(d) < GLUE_WAKE_M ? CB_PART_SCENERY : CB_PART_AWAY;
}
// What hangs together with a here: the game's own build (also what was glued before anybody was here), and the bonds whose joint is still
// queued. Not by bond i.
typedef struct { uint64_t build, *a; int n; } GluePiece;
static int glue_piece_cb(uint64_t x, const char *name, void *ctx) {
    GluePiece *w = ctx;
    (void)name;
    if (x == w->a[0] || w->n == P2_MAX || actor_build(x) != w->build) return 0;
    w->a[w->n++] = x;
    return 0;
}
static int glue_piece(uint64_t a, int bond, uint64_t out[P2_MAX], double wall) {
    GluePiece w = {actor_build(a), out, 1};
    out[0] = a;
    if (w.build) each_actor(glue_piece_cb, &w);
    for (int i = 0; i < w.n; i++) {
        uint64_t key = p2_key(out[i]);
        for (int j = 0; key && j < g_cb.n; j++) {
            const CbBond *b = &g_cb.b[j];
            if (j == bond || !b->on || !g_here[j].joint || (b->ka != key && b->kb != key)) continue;
            uint64_t o = glue_actor(b->ka == key ? b->kb : b->ka, wall, NULL);
            int have = !o;
            for (int m = 0; m < w.n; m++) have |= out[m] == o;
            if (!have && w.n < P2_MAX) out[w.n++] = o;
        }
    }
    return w.n;
}
static int glue_piece_stays(const uint64_t *a, int n) {   // in the hand of this game's player (or theirs otherwise), or kept in its place by the game
    for (int i = 0; i < n; i++) {
        uint64_t rb = p2_rb(a[i]), fl = 0;
        if (held_by_ultrahand(a[i]) || held_by_autobuild(a[i]) || p2_recalled(a[i]) || build_held(actor_build(a[i])) || dev2_driven_here(actor_build(a[i])) ||
            (rb && rd(rb + 0x68, &fl, 8) && (fl & 0x80))) return 1;   // (bit 7: keyframed, as p2_moving_here)
    }
    return 0;
}
// A whole piece moved by the motion that takes a body from now to want: moving one part would tear it off the rest.
static void glue_place(Cpu *c, const uint64_t *piece, int n, const float now[12], const float want[12]) {
    for (int i = 0; i < n; i++) {
        uint64_t rb = p2_rb(piece[i]);
        float w[12], rel[12], to[12];
        if (!rb || !rd(rb + 0x98, w, 48)) continue;
        m34_inv_mul(now, w, rel), m34_mul(want, rel, to);   // where it is relative to the glued body, then the same at that one's new place
        float pos[3] = {to[3], to[7], to[11]}, rot[9] = {to[0], to[1], to[2], to[4], to[5], to[6], to[8], to[9], to[10]};
        if (isfinite(pos[0] + pos[1] + pos[2])) actor_set_transform(c, piece[i], pos, rot);
    }
}
static int g_glue_others;   // somebody else is in the session now (glue_again_tick; the game thread)
static int glue_make(Cpu *c, int i, uint64_t a, uint64_t b, double wall) {   // 1: the joint is there
    CbBond *bond = &g_cb.b[i];
    GlueHere *h = &g_here[i];
    char na[48] = "", nb[48] = "";
    actor_name(a, na), actor_name(b, nb);
    if (solo_actor_why(a, "(glue from another game)") || solo_actor_why(b, "(glue from another game)")) {   // TASK-169
        glue_why(h, bond, 0, "a part is local here");
        return 0;
    }
    uint64_t recv = comp_at(a, 0x480), pa = comp_at(a, 0x50), phys = 0, d8 = 0, rba = glue_body_at(c, a, bond->ia), rbb = glue_body_at(c, b, bond->ib);
    float wa[12], wb[12], want[12], own_a[12];
    static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (pa && rd(pa + 0x20, &phys, 8) && plausible(phys)) rd(phys + 0xd8, &d8, 8);
    if (!recv || !d8 || !comp_at(a, 0x288) || !rba || !rbb || !rd(rba + 0x98, wa, 48) || !rd(rbb + 0x98, wb, 48) || !isfinite(wa[3] + wa[7] + wa[11] + wb[3] + wb[7] + wb[11])) {
        glue_why(h, bond, 1, "a part is there but not ready");
        h->make = (CbTry){.next = wall + 0.25};
        return 0;
    }
    // A where its owner has it now, and B there relative to it. Our copies hang a little lower and tilted; a wing 5 m long put on the fan as that
    // lay here ended up 0.24 m off, in the rock under it, and broke.
    uint64_t main_a = p2_rb(a);   // (the poses that go over the network are the main body's; the glue may be on another of A's)
    float w0[12], own0[12], in0[12];
    int placed = main_a && rd(main_a + 0x98, w0, 48) && isfinite(w0[3] + w0[7] + w0[11]) && p2_owner_pose(bond->ka, wall, own0);
    if (placed) m34_inv_mul(w0, wa, in0), m34_mul(own0, in0, own_a);
    else memcpy(own_a, wa, sizeof own_a);
    m34_mul(own_a, bond->t, want);
    float off[3] = {want[3] - wb[3], want[7] - wb[7], want[11] - wb[11]}, m = cb_len(off);
    const float off_a[3] = {own_a[3] - wa[3], own_a[7] - wa[7], own_a[11] - wa[11]};
    if (m > P2_SNAP_M || cb_len(off_a) > P2_SNAP_M) {   // one of them is not where its owner has it yet (back at its first place after a load): their lines bring it
        glue_why(h, bond, 2, "the parts lie apart here until their owner's poses come");
        h->make = (CbTry){.next = wall + 0.25};   // (nothing was asked of the game: looked at again soon)
        // Everybody went away and the game put the parts back in their first places: no game has this joint, no poses are to come, and later
        // the two would jump together when they pass each other. That build is gone, as it is in the game alone.
        if (!h->apart_since) h->apart_since = wall;
        plat_mutex_lock(&g_lock);
        int moved = p2_following(bond->ka) || p2_following(bond->kb) || hold_mover(bond->ka, wall) >= 0 || hold_mover(bond->kb, wall) >= 0;
        plat_mutex_unlock(&g_lock);
        if (moved || !g_glue_others) h->apart_since = wall;   // (alone, nobody can say whether they have it)
        if (wall - h->apart_since > GLUE_APART_S && wall - h->heard_at > GLUE_QUIET_S + g_cb.n / CB_AGAIN_PER_S) {
            rt_log("coop: glue: %s + %s: back in their own places (%.1f m apart) and nobody has them glued: the bond is over", na, nb, m);
            h->gone_at = wall, h->gone_how = 1;   // glue_gone_tick tells the others
        }
        return 0;
    }
    h->apart_since = 0;
    static uint64_t part_a[P2_MAX], part_b[P2_MAX];
    int n_a = glue_piece(a, i, part_a, wall), n_b = glue_piece(b, i, part_b, wall), ring = 0;
    for (int j = 0; j < n_a; j++) ring |= part_a[j] == b;   // a ring closes: the two hang together already, the joint fits as they lie
    if (!ring) {   // the smaller one goes to the other; never one in this player's hand
        int stay_a = glue_piece_stays(part_a, n_a), stay_b = glue_piece_stays(part_b, n_b);
        if (stay_a && placed) {   // A stays where it is
            m34_mul(wa, bond->t, want), placed = 0;
            const float gap[3] = {want[3] - wb[3], want[7] - wb[7], want[11] - wb[11]};
            m = cb_len(gap);
        }
        if (stay_a && stay_b && m > 0.05f) {
            glue_why(h, bond, 4, "neither part can be moved to the other now");
            h->make = (CbTry){.next = wall + 0.25};
            return 0;
        }
        if (placed && !stay_b) glue_place(c, part_a, n_a, wa, own_a), glue_place(c, part_b, n_b, wb, want);   // each as its owner has it
        else if (!stay_b && (stay_a || n_b <= n_a)) m34_mul(wa, bond->t, want), glue_place(c, part_b, n_b, wb, want);
        else if (!stay_a) {
            float inv[12], want_a[12];
            m34_inv_mul(bond->t, ident, inv), m34_mul(wb, inv, want_a);   // A where B, as it lies, wants it
            glue_place(c, part_a, n_a, wa, want_a);
        }
    }
    static float fa[12], fb[12];
    memcpy(fa, ident, sizeof fa), memcpy(fb, bond->t, sizeof fb);
    t_glue_applying = 1, t_glue_applied = 0;
    rt_call(c, GLUE_BOND, 5, recv, (uint64_t)bond->ia, rbb, (uint64_t)(uintptr_t)fa, (uint64_t)(uintptr_t)fb);
    t_glue_applying = 0;
    if (!plausible(t_glue_applied)) {
        glue_why(h, bond, 3, "the game made no joint");
        return 0;
    }
    static const uint8_t one = 1;   // flagged as Ultrahand's finalise flags its joint (0x1d677b4..bc): a glue bond, shake-off-able here
    wr(t_glue_applied + 0xec, &one, 1), wr(t_glue_applied + 0xef, &one, 1), wr(t_glue_applied + 0xf1, &one, 1);
    h->joint = t_glue_applied, h->rba = rba, h->rbb = rbb, h->aa = a, h->ab = b, h->joint_ver = bond->ver, h->built = 0, h->gone_at = 0, h->gone_how = 0, h->made_at = wall;
    rt_log("coop: glue: player %d's bond %s + %s made here (%.2f m off, try %d): build %#llx %#llx", bond->author, na, nb, m, h->make.tries,
           (unsigned long long)actor_build(a), (unsigned long long)actor_build(b));
    return 1;
}
static void glue_make_tick(Cpu *c, double wall) {
    int changed = 0;
    for (int i = 0; i < g_norphans; i++) {
        glue_cut(c, &g_orphans[i], wall);
        if (!g_orphans[i].joint) g_orphans[i--] = g_orphans[--g_norphans];
    }
    for (int i = 0; i < g_cb.n; i++) {
        CbBond *bond = &g_cb.b[i];
        GlueHere *h = &g_here[i];
        if (h->joint && !h->gone_at && (!bond->on || h->joint_ver != bond->ver)) {   // unglued, or glued anew elsewhere, while its joint was still queued here
            glue_cut(c, h, wall);
            if (h->joint) continue;
            changed = 1;
        }
        if (!bond->on || h->joint || h->gone_at || wall < h->look_at) continue;
        plat_mutex_lock(&g_lock);
        int dead = g_np2_dead && (p2_dead_find(bond->ka) >= 0 || p2_dead_find(bond->kb) >= 0);
        plat_mutex_unlock(&g_lock);
        if (dead) {   // a part broke here: not asked for (it would break again and again), but glued again when the game or its owner brings it back
            h->look_at = wall + 0.5, glue_why(h, bond, 8, "a part broke here");
            continue;
        }
        uint64_t a, b, ra, rb;
        CbPart pa = glue_part(bond->ka, wall, &a, &ra), pb = glue_part(bond->kb, wall, &b, &rb);
        if (pa == CB_PART_AWAY || pb == CB_PART_AWAY) h->look_at = wall + 0.5, glue_why(h, bond, 5, "a part is not loaded here");
        CbDo d = cb_make_step(&h->make, pa, pb, wall);
        if (d == CB_DO_WAKE) {   // as p2_pushes_tick: the game makes the actor a few frames later
            glue_why(h, bond, 6, "a part is scenery here: asked for");
            if (pa == CB_PART_SCENERY && ra) p2_request_actor(c, ra);
            if (pb == CB_PART_SCENERY && rb) p2_request_actor(c, rb);
        } else if (d == CB_DO_MAKE) changed |= glue_make(c, i, a, b, wall);
        else if (h->look_at < wall) h->look_at = wall + 0.1;
    }
    if (changed) glue_known_sync();
}

// A part at rest is said again with its bonds: a player who joined or came near puts it where it lies, then the bond fits.
static void glue_say_pose(uint64_t key, double wall) {
    for (int i = 0; i < g_np2o; i++) if (g_p2o[i].ph == key) return;   // it moves: its poses go out anyway
    uint64_t a = glue_actor(key, wall, NULL), rb = a ? p2_rb(a) : 0;
    float p[3], q[4];
    if (!rb || !p2_pose(rb, p, q)) return;
    char line[256];
    glue_send(line, snprintf(line, sizeof line, "y %llx %.4f %.4f %.4f %.4f %.5f %.5f %.5f %.5f 1 %d 0 0 0 0 0 0 0 0\n", (unsigned long long)key, wall,
                             p[0], p[1], p[2], q[0], q[1], q[2], q[3], my_id()));
}
static void glue_again_tick(Cpu *c, double wall) {
    static double room, last;
    static int next;
    int joined = __atomic_exchange_n(&g_hold_joined, 0, __ATOMIC_ACQ_REL), others = 0;
    room += (wall - last) * CB_AGAIN_PER_S, last = wall;
    if (room > CB_AGAIN_PER_S) room = CB_AGAIN_PER_S;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < COOP_PLAYERS; i++) others |= i != my_id() && g_hold_seen[i] > 0 && wall - g_hold_seen[i] < 15;
    for (int i = 0; i < g_cb.n; i++) {   // it changed hands (a hold on it ended): the new owner has a whole round's time to say it, then the others
        GlueHere *h = &g_here[i];
        if (g_cb.b[i].owner == h->owner) continue;
        h->owner = g_cb.b[i].owner;
        double at = h->owner == my_id() ? wall + CB_AGAIN_S : glue_say_after(wall);
        if (h->owner == my_id() ? h->say_at > at : h->say_at < at) h->say_at = at;
    }
    if (others && !g_glue_others) joined = 1;
    g_glue_others = others;
    for (int i = 0; joined && i < g_cb.n; i++) {   // somebody new: the owner or who holds it at once, the others if they do not
        GlueHere *h = &g_here[i];
        h->heard_at = wall;                        // (and time for all of them to say what they have)
        double at = h->owner == my_id() || hold_mover(g_cb.b[i].ka, wall) == my_id() ? wall : glue_say_after(wall) - CB_AGAIN_S;
        if (h->say_at > at) h->say_at = at;
    }
    plat_mutex_unlock(&g_lock);
    if (!others) return;   // nobody to tell
    for (int k = 0; k < g_cb.n && room >= 1; k++) {
        int i = next = (next + 1) % g_cb.n;
        CbBond *b = &g_cb.b[i];
        GlueHere *h = &g_here[i];
        if (!b->on || !h->joint || h->gone_at) continue;
        if (glue_joint_is(c, h, wall) == GLUE_J_NOT) {   // it went without either hook seeing it; one never built was no glue yet: made again
            if (h->built) h->gone_at = wall;
            else {
                rt_log("coop: glue: bond %016llx + %016llx: its joint went before it was built here: made again", (unsigned long long)b->ka, (unsigned long long)b->kb);
                h->joint = h->rba = h->rbb = 0, h->make = (CbTry){.next = wall + 0.5}, glue_known_sync();
            }
            continue;
        }
        if (!cb_again_due(&h->say_at, wall, 0)) continue;
        int by = hold_others(b->ka);
        if (by >= 0) continue;   // in a hand: that player's game has all of it
        plat_mutex_lock(&g_lock);
        int was = b->owner;
        plat_mutex_unlock(&g_lock);
        if (was != my_id()) {
            if (was != h->owner) continue;   // let go just now: seen above next time
            uint64_t a = glue_actor(b->ka, wall, NULL), bb = glue_actor(b->kb, wall, NULL);
            if (!a || !bb) continue;
            plat_mutex_lock(&g_lock);
            hold_keeps_locked(b->ka, my_id());
            plat_mutex_unlock(&g_lock);
            int n = glue_build_owner(a, bb, 1);
            rt_log("coop: glue: bond %016llx + %016llx: player %d has not said it for long: the build (%d parts) is ours to look after",
                   (unsigned long long)b->ka, (unsigned long long)b->kb, was, n);
        }
        h->heard_at = wall;
        glue_say_pose(b->ka, wall), glue_say_pose(b->kb, wall);
        glue_say(b);
        room -= 1;
    }
}

// The game thread (from coop_tick, after p2_tick).
static void glue_tick(Cpu *c) {
    if (!g_role || !glue_on()) return;
    double wall = p2_wall();
    if (!p2_enabled()) hold_mine(c, CB_NONE, 0, 0, wall);   // no holds without the physics sync, but who is here and the clock
    glue_made_tick(c, wall);
    glue_gone_tick(c, wall);
    glue_heard_tick(c, wall);
    glue_make_tick(c, wall);
    glue_again_tick(c, wall);
}
