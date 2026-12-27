// ---- How another player's Ultrahand looks here: what they see themselves, painted by this game's own effects. Included by coop.c after
// coop_glue.inc. Who holds what comes from coop_hold.inc ("g h" lines), the object's pose from the physics sync, the hand from the
// player's figure (coop_peer.inc); only the glue strings need lines of their own ("g s").
//
//  - The strand from the hand to the gripped point, its light, the ring at the grab and the dust: the game's effects of the actor
//    SpecialPower (its pack holds effect and sound lists only, no behaviour). main+0x916860 works the player's own, on the one such
//    actor the special power manager keeps. Its shape is set by properties of that actor, so every other player gets an actor of
//    their own here, and this game's Ultrahand never shares one with them.
//  - The green outline and the stripes: the render component of an object ([[actor+0x228]+0x280]) has a mask at +0xa0 which
//    main+0xa652a8 works out from the state of its receiver ([[actor+0x228]+0x480]); 0x28 is "in the player's Ultrahand". The hook at
//    main+0xa653a0 (coop_hooks.c host_uh_mask) adds 0x28 for what another player holds, glued parts included.
//  - Those masks are painted by "Deferred Shading(SpecialPower)" (main+0x6e5d48), which runs only while a special power is on. The
//    renderer's settings for it ([renderer+0xae8]) are switched by main+0x585a30(settings, type, pass, frame); type 3 is Ultrahand's. The
//    hook at main+0x5810e0 (host_uh_filter), in the renderer's frame step right after the game's own switch, turns type 3 on while only
//    another player holds something, and leaves out what is not the held object, four of its eight shapes: 0, the red mist over the
//    ground and the water; 1, the orange outline of everything within reach; 4, the red of the characters; and 2, which the game's own
//    reduced painting (type 4, main+0xb7e6a8) leaves out together with 1 and 4. Shape 3 is the green outline with its stripes (what
//    paints what: seen 2026-12-28 in two connected games, leaving out one at a time). While this game's player uses a power themselves
//    the game's settings stand as they are: that is their own view.
//  - The glue strings and the green footprint on the ground: the bond manager's own, further down.
#define UHFX_SET_TYPE 0x7000585a30ull       // (settings, type, pass, frame): 0 fades out, else on
#define UHFX_FIND_MODEL 0x7000b7e7dcull     // (the frame's system models, &name): index or -1
#define UHFX_MASK 0x7000a652a8ull           // (receiver): the mask of its actor's render component anew
#define UHFX_EMIT 0x70006d24a4ull           // (effect component, &name, handles[2] out, 2), as the game's own helper main+0x21d4b88
#define UHFX_PROP 0x70006e3efcull           // (effect component, &name), s0 = the value
#define UHFX_LIVE 0x7000b9b684ull           // (handles): still running
#define UHFX_STOP 0x70006e34e8ull           // (handles, frames; -1: the effect's own fade)
#define UHFX_AT 0x70006d2354ull             // (handles, position)
#define UHFX_MTX 0x70028e33e8ull            // (handles, 3x4 matrix)
#define UHFX_TYPE_ULTRAHAND 3u
#define UHFX_PASS 2u                        // the game passes 2 with every type (main+0x581c54)
#define UHFX_HIDE 0x17u                     // the shapes left out: 0 mist, 1 orange outlines, 2, 4 red characters
#define UHFX_HELD_BITS 0x28u
#define UHFX_FAR_M 60.0f                    // farther than any hold reaches: one of the two is not where it belongs yet
enum { UHFX_DUST = 20 };                    // as many as the game keeps
typedef struct { int8_t a; uint8_t pad; int16_t ia; uint32_t ida; int8_t b; uint8_t pad2; int16_t ib; uint32_t idb; } UhfxHandle;
_Static_assert(sizeof(UhfxHandle) == 16, "a pair of effect and sound handles is 16 bytes");
typedef struct {
    uint64_t watch;            // the actor's request, still running
    ActorRef fx;               // their own SpecialPower actor
    double watch_t, retry_t;
    float home[3];             // where it was made
    int on, shown;             // a hold is painted; the 2D beam stays off (read by the overlay)
    uint64_t key;              // what they hold
    float lag[3], fade, draw;
    UhfxHandle strand, top, dust[UHFX_DUST];
    uint64_t held;             // the held object's actor, 0 none
    double parts_t;
    ActorRef part[P2_MAX];     // what was made green for them
    int nparts;
} Uhfx;
static Uhfx g_uhfx[COOP_PLAYERS];                                    // the game thread
static uint64_t g_uhfx_actor[COOP_PLAYERS], g_uhfx_build[COOP_PLAYERS];   // atomic: what each holds, for the mask hook (any game thread)
static int g_uhfx_paint;                                             // atomic: somebody else's hold is to be painted

static int uhfx_on(void) { return cfg_bool("TOTK_COOP_ULTRAHAND_FX"); }
int coop_uhfx_shown(int id) { return id >= 0 && id < COOP_PLAYERS && __atomic_load_n(&g_uhfx[id].shown, __ATOMIC_ACQUIRE); }   // any thread

static void uhfx_none(UhfxHandle *h) { memset(h, 0, sizeof *h), h->a = h->b = -1, h->ia = h->ib = -1; }   // as main+0x21d4b88 empties a pair
static void uhfx_emit(Cpu *c, uint64_t el, const char *name, UhfxHandle *h) {
    static const char *ref;   // the game reads the name through this
    ref = name;
    uhfx_none(h);
    rt_call(c, UHFX_EMIT, 4, el, (uint64_t)(uintptr_t)&ref, (uint64_t)(uintptr_t)h, (uint64_t)2);
}
static void uhfx_prop(Cpu *c, uint64_t el, const char *name, float v) {
    static const char *ref;
    ref = name;
    ret_s(c, v);   // s0
    rt_call(c, UHFX_PROP, 2, el, (uint64_t)(uintptr_t)&ref);
}
static int uhfx_live(Cpu *c, UhfxHandle *h) {
    return (h->ia != -1 || h->ib != -1) && (rt_call(c, UHFX_LIVE, 1, (uint64_t)(uintptr_t)h) & 1);
}
static void uhfx_stop(Cpu *c, UhfxHandle *h) {
    if (uhfx_live(c, h)) rt_call(c, UHFX_STOP, 2, (uint64_t)(uintptr_t)h, ~(uint64_t)0);
    uhfx_none(h);
}
static void uhfx_at(Cpu *c, UhfxHandle *h, const float p[3]) {
    static float at[3];
    memcpy(at, p, sizeof at);
    rt_call(c, UHFX_AT, 2, (uint64_t)(uintptr_t)h, (uint64_t)(uintptr_t)at);
}

// The frame of the strand: Y runs from the hand to the gripped point, X lies level (main+0x916d0c..0x916df0). Columns X Y Z, then the hand.
static float uhfx_frame(const float hand[3], const float grip[3], float m[12]) {
    float d[3] = {grip[0] - hand[0], grip[1] - hand[1], grip[2] - hand[2]}, len = cb_len(d), y[3] = {0, 1, 0}, x[3] = {1, 0, 0};
    if (len > 1e-6f) for (int i = 0; i < 3; i++) y[i] = d[i] / len;
    float flat = sqrtf(y[0] * y[0] + y[2] * y[2]);
    if (flat > 1e-5f) x[0] = -y[2] / flat, x[1] = 0, x[2] = y[0] / flat;
    float z[3] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    for (int i = 0; i < 3; i++) m[4 * i] = x[i], m[4 * i + 1] = y[i], m[4 * i + 2] = z[i], m[4 * i + 3] = hand[i];
    return len;
}

// The effects of player id's hold end, softly.
static void uhfx_let_go(Cpu *c, Uhfx *u) {
    if (u->on && actor_ref_valid(&u->fx)) {
        uhfx_stop(c, &u->strand), uhfx_stop(c, &u->top);
        for (int i = 0; i < UHFX_DUST; i++) uhfx_stop(c, &u->dust[i]);
    }
    u->on = 0, u->key = 0;
}
// The actor that carries player id's effects. 0: not there yet.
static uint64_t uhfx_actor(Cpu *c, Uhfx *u, const float hand[3], double wall) {
    if (u->watch) {
        uint64_t a = watch_poll(c, &u->watch, "SpecialPower");
        if (a == (uint64_t)-1) u->watch = 0, u->retry_t = wall + 5;
        else if (a) actor_ref_set(&u->fx, a);
        else if (wall - u->watch_t > 10) watch_cancel(c, &u->watch), u->retry_t = wall + 5;
    }
    if (!u->watch && actor_ref_valid(&u->fx)) {
        float d[3] = {hand[0] - u->home[0], hand[1] - u->home[1], hand[2] - u->home[2]};
        if (u->on || cb_len(d) < 80) return u->fx.actor;   // (the game puts things away that are far from the player: made anew where they are now)
        actor_delete(c, u->fx.actor), memset(&u->fx, 0, sizeof u->fx);
    }
    if (!u->watch && wall >= u->retry_t) {
        u->on = 0, memset(&u->fx, 0, sizeof u->fx), memcpy(u->home, hand, sizeof u->home);
        u->watch_t = wall, u->retry_t = wall + 2;
        if (spawn_w(c, "SpecialPower", hand, &u->watch) < 0) u->watch = 0, u->retry_t = wall + 30;
    }
    return 0;
}
static void uhfx_paint(Cpu *c, Uhfx *u, uint64_t el, uint64_t key, const float hand[3], const float grip[3], float dt) {
    float m[12], len = uhfx_frame(hand, grip, m), v[3], bend[3], t30 = dt * 30;
    if (!u->on || u->key != key) {   // taken just now
        if (!u->on) {
            uhfx_none(&u->strand), uhfx_none(&u->top);
            for (int i = 0; i < UHFX_DUST; i++) uhfx_none(&u->dust[i]);
        }
        u->on = 1, u->key = key, u->fade = u->draw = 0;
        for (int i = 0; i < 3; i++) u->lag[i] = grip[i] - hand[i];
        UhfxHandle ring;
        uhfx_emit(c, el, "UltraHand_Grab", &ring);
        uhfx_at(c, &ring, grip);
    }
    // The strand bends as the object runs ahead of it: the hand-to-grip vector less the same one, late (main+0x916e24..0x916f30)
    float k = 1 - expf(-dt / 0.12f);
    for (int i = 0; i < 3; i++) u->lag[i] += (grip[i] - hand[i] - u->lag[i]) * k, v[i] = grip[i] - hand[i] - u->lag[i];
    for (int i = 0; i < 3; i++) bend[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2];
    u->fade = fminf(1, u->fade + 0.1f * t30), u->draw = fminf(1, u->draw + 0.05f * t30);   // the game's steps per 30 fps frame (main+0x2d02174, 0x2d01cd4)
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u7d10\u306e\u9577\u3055", len);          // the strand's length
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u66f2\u3052VX", bend[0]);                // bend
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u66f2\u3052VY", bend[1]);
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u66f2\u3052VZ", bend[2]);
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u5207\u308c\u305d\u3046\u7387", 0);      // how near it is to tearing: only its player's game knows
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u7d10\u306e\u900f\u904e\u7387", u->fade);   // opacity
    uhfx_prop(c, el, "\u30a6\u30eb\u30c8\u30e9\u30cf\u30f3\u30c9\u7d10\u306e\u63cf\u753b\u7387", u->draw);   // how much of it is drawn
    static float mtx[12];
    memcpy(mtx, m, sizeof mtx);
    for (int i = 0; i < 3; i++) mtx[4 * i + 1] *= len;   // Y is the whole strand
    if (!uhfx_live(c, &u->strand)) uhfx_emit(c, el, "UltraHand_PlayerConnection", &u->strand);
    rt_call(c, UHFX_MTX, 2, (uint64_t)(uintptr_t)&u->strand, (uint64_t)(uintptr_t)mtx);
    if (!uhfx_live(c, &u->top)) uhfx_emit(c, el, "UltraHand_PlayerConnectionTop", &u->top);
    uhfx_at(c, &u->top, grip);
    // Dust at every metre of the strand: a quadratic curve, its middle point 1/4 of the way and 1.5 m to the side at most (main+0x917218..)
    float side = fmaxf(-1, fminf(1, bend[0])) * 1.5f, mid[3];
    for (int i = 0; i < 3; i++) mid[i] = 0.75f * hand[i] + 0.25f * grip[i] + m[4 * i] * side;
    for (int n = 0; n < UHFX_DUST; n++) {
        float s = len > 0 ? (float)(n + 1) / len : 2, p[3];
        if (s > 1) { uhfx_stop(c, &u->dust[n]); continue; }
        for (int i = 0; i < 3; i++) p[i] = (1 - s) * (1 - s) * hand[i] + 2 * s * (1 - s) * mid[i] + s * s * grip[i];
        if (!uhfx_live(c, &u->dust[n])) uhfx_emit(c, el, "UltraHand_FollowDust", &u->dust[n]);
        uhfx_at(c, &u->dust[n], p);
    }
}

// ---- the green on what they hold
int coop_uhfx_held(uint64_t recv) {   // any game thread, from host_uh_mask: another player holds this receiver's actor or its build
    if (!__atomic_load_n(&g_uhfx_paint, __ATOMIC_ACQUIRE)) return 0;
    uint64_t actor = 0, build = 0;
    if (!rd(recv + 0x18, &actor, 8) || !rd(recv + 0x28, &build, 8)) return 0;
    for (int i = 0; i < COOP_PLAYERS; i++) {
        if (actor && __atomic_load_n(&g_uhfx_actor[i], __ATOMIC_ACQUIRE) == actor) return 1;
        if (build && __atomic_load_n(&g_uhfx_build[i], __ATOMIC_ACQUIRE) == build) return 1;
    }
    return 0;
}
static void uhfx_mask(Cpu *c, uint64_t a) {   // worked out anew if it is not what it should be
    uint64_t recv = comp_at(a, 0x480), draw = comp_at(a, 0x280);
    uint32_t m = 0;
    if (!recv || !draw || !rd(draw + 0xa0, &m, 4)) return;
    if (((m & UHFX_HELD_BITS) == UHFX_HELD_BITS) != coop_uhfx_held(recv)) rt_call(c, UHFX_MASK, 1, recv);
}
static void uhfx_green(Cpu *c, int id, uint64_t a, double wall) {   // a: what they hold, 0 nothing
    Uhfx *u = &g_uhfx[id];
    uint64_t build = a ? actor_build(a) : 0;
    if (a == u->held && build == __atomic_load_n(&g_uhfx_build[id], __ATOMIC_ACQUIRE) && (!a || wall < u->parts_t)) return;
    static uint64_t now[P2_MAX];
    ActorRef was[P2_MAX];
    int nwas = u->nparts, n = a ? glue_piece(a, -1, now, wall) : 0;
    memcpy(was, u->part, sizeof was);
    u->held = a, u->parts_t = wall + 0.5;   // (a part glued on or shaken off since: looked at again)
    __atomic_store_n(&g_uhfx_actor[id], a, __ATOMIC_RELEASE), __atomic_store_n(&g_uhfx_build[id], build, __ATOMIC_RELEASE);
    u->nparts = 0;
    for (int i = 0; i < n; i++) actor_ref_set(&u->part[u->nparts++], now[i]), uhfx_mask(c, now[i]);
    for (int i = 0; i < nwas; i++) {
        int still = 0;
        for (int j = 0; j < n; j++) still |= now[j] == was[i].actor;
        if (!still && actor_ref_valid(&was[i])) uhfx_mask(c, was[i].actor);
    }
}

// ---- the glue strings between what they hold and a part near it
// The game keeps each as a candidate for a bond: an object of a pool of the bond manager (main+0x1d61748 takes one; the ones in use hang on
// the list at +0xc0, linked through their +[0xd4]), listed at +0x158 of the receiver of its first part, whose update draws it (main+0x1d61d04).
// The holder's search sends the pair every frame (main+0x1c0b94c): bit 0 at +0x554 lets the string grow (+0x28c, 0..1), without it the
// string shrinks and gives its object back by itself. So here the same object is made for what another player's game says, and that bit
// is set as long as they say it. State 1 at +0x550 is the string alone; only the player's own A press makes it pull (2).
#define UHS_MANAGER 0x7003a4ea30ull          // -> the bond manager
#define UHS_WORLD 0x7003ad27c8ull            // -> [+0xc8] -> [+0xf8]: the table of rigid bodies by id (as main+0x29a5a08 reads it)
#define UHS_NEW 0x7001d61748ull              // (): an object of the pool, 0 none left
#define UHS_SET 0x7001d6196cull              // (string, first part's actor, pair)
#define UHS_LIST 0x7001c0ba28ull             // (receiver + 0x158, string + 8): on its list
#define UHS_LINK 0x70000155ecull             // (actor link, actor, 0)
#define UHS_UNLINK 0x70001aff9cull           // (actor link)
#define UHS_BODY_ID 0x150
#define UHS_BODY_AT 0x98                     // a body's place in the world, 3x4
typedef struct { CbString s; double heard; uint64_t obj; } UhsIn;
static UhsIn g_uhs_in[COOP_PLAYERS][CB_STRINGS];   // heard: under g_lock with s; obj: the game thread
static void uhs_line(const char *line) {   // network threads
    CbString s;
    int from, at = 0;
    if (!cb_string_parse(line, &from, &s) || from >= COOP_PLAYERS || from == my_id()) return;
    plat_mutex_lock(&g_lock);
    UhsIn *in = g_uhs_in[from];
    for (int i = 0; i < CB_STRINGS; i++) {
        if (cb_string_same(&in[i].s, &s)) { at = i; break; }
        if (in[i].heard < in[at].heard) at = i;
    }
    in[at].s = s, in[at].heard = p2_wall();
    plat_mutex_unlock(&g_lock);
}
static uint64_t uhs_body(uint32_t id) {   // the rigid body with this id, 0 none
    uint64_t w = 0, t = 0, base = 0, rb = 0, e;
    uint32_t n = 0, is = 0;
    if (id == ~0u || !rd64(UHS_WORLD, &w) || !w || !rd64(w + 0xc8, &w) || !w || !rd64(w + 0xf8, &t) || !t || !rd(t + 0x38, &n, 4) || (id & 0xffff) >= n || !rd64(t + 0x40, &base) || !base) return 0;
    e = base + 0xc8 * (uint64_t)(id & 0xffff);
    return rd(e + 0x50, &is, 4) && is == id && rd64(e + 0x58, &rb) && plausible(rb) ? rb : 0;
}
static int uhs_all(uint64_t out[64]) {   // the strings in use
    uint64_t m = 0, node = 0;
    int32_t off = 0;
    int n = 0;
    if (!rd64(UHS_MANAGER, &m) || !m || !rd(m + 0xd4, &off, 4) || !rd64(m + 0xc0, &node)) return 0;
    for (; node != m + 0xc0 && n < 64 && plausible(node); n++) {   // (a ring through its head)
        out[n] = node - (uint64_t)(int64_t)off;
        if (!rd64(node, &node)) return n;
    }
    return n;
}
static int uhs_ours(uint64_t obj) {
    for (int p = 0; p < COOP_PLAYERS; p++) for (int i = 0; i < CB_STRINGS; i++) if (g_uhs_in[p][i].obj == obj) return 1;
    return 0;
}
// This game's player's own strings, for the others.
static void uhs_say(Cpu *c, const uint64_t *all, int n, double wall) {
    static struct { CbString s; uint64_t obj; float grown; double at; } was[CB_STRINGS];
    static struct { uint64_t rb, actor; } known[2 * CB_STRINGS];   // (finding a body's actor walks all of them)
    static int next;
    for (int i = 0; i < CB_STRINGS; i++) {
        int there = 0;
        for (int j = 0; j < n; j++) there |= all[j] == was[i].obj;
        if (!there) memset(&was[i], 0, sizeof was[i]);
    }
    for (int j = 0; j < n; j++) {
        uint64_t o = all[j], rb[2], a[2];
        uint32_t id[2], state = 0;
        float world[2][12], body[2][12];
        float grown = 0;
        CbString s;
        int at = -1;
        if (uhs_ours(o) || !rd(o + 0x550, &state, 4) || !state || !rd(o + 0x28c, &grown, 4) || !rd(o + 0x438, &id[0], 4) || !rd(o + 0x4a0, &id[1], 4) ||
            !rd(o + 0x448, world[0], 48) || !rd(o + 0x4b0, world[1], 48)) continue;
        for (int i = 0; i < CB_STRINGS; i++) if (was[i].obj == o) at = i;
        for (int i = 0; i < CB_STRINGS && at < 0; i++) if (!was[i].obj) at = i;
        if (at < 0) return;
        int fades = was[at].obj == o && grown < was[at].grown;
        was[at].obj = o, was[at].grown = grown;
        if (fades) continue;   // (its pair is not sent any more: the others' fade as this one does)
        for (int k = 0; k < 2; k++) {
            a[k] = 0;
            if (!(rb[k] = uhs_body(id[k]))) break;
            for (int i = 0; i < 2 * CB_STRINGS; i++) if (known[i].rb == rb[k] && glue_live(known[i].actor) && glue_body_at(c, known[i].actor, glue_body_index(rb[k])) == rb[k]) a[k] = known[i].actor;
            if (!a[k] && (a[k] = glue_body_actor(c, rb[k]))) known[next].rb = rb[k], known[next].actor = a[k], next = (next + 1) % (2 * CB_STRINGS);
            if (!a[k]) break;
        }
        if (!a[0] || !a[1] || !rd(rb[0] + UHS_BODY_AT, body[0], 48) || !rd(rb[1] + UHS_BODY_AT, body[1], 48)) continue;
        m34_inv_mul(body[0], world[0], s.a), m34_inv_mul(body[1], world[1], s.b);   // where on the part: the others' copy lies a little off
        s.ka = p2_key(a[0]), s.kb = p2_key(a[1]), s.ia = glue_body_index(rb[0]), s.ib = glue_body_index(rb[1]);
        if (!s.ka || !s.kb || !cb_pair_ok(s.ka, s.ia, s.kb, s.ib)) continue;
        if (cb_string_same(&s, &was[at].s) && !cb_string_moved(&s, &was[at].s) && wall < was[at].at) continue;
        if (cb_string_same(&s, &was[at].s) && wall < was[at].at - CB_STRING_SAY_S + 0.05) continue;   // 20 a second at most
        char line[512];
        plat_mutex_lock(&g_lock);
        p2_out(line, cb_string_line(line, sizeof line, my_id(), &s));
        plat_mutex_unlock(&g_lock);
        was[at].s = s, was[at].at = wall + CB_STRING_SAY_S;
    }
}
static uint64_t uhs_make(Cpu *c, const CbString *s, uint64_t a, uint64_t b, uint32_t ida, uint32_t idb) {
    static struct { _Alignas(16) uint8_t b[0x100]; } pair;   // what the holder's search sends: the bodies' ids and frames, the second part's actor
    uint64_t recv = comp_at(a, 0x480), obj;
    if (!recv || !comp_at(b, 0x480) || !(obj = rt_call(c, UHS_NEW, 0)) || !plausible(obj)) return 0;
    memset(&pair, 0, sizeof pair);
    memset(pair.b + 0x88, 0xff, 4), pair.b[0x8c] = 1;   // an empty link: no actor, may be set
    rt_call(c, UHS_LINK, 3, (uint64_t)(uintptr_t)(pair.b + 0x78), b, (uint64_t)0);
    memcpy(pair.b + 0x38, &ida, 4), memcpy(pair.b + 0x3c, s->a, 48), memcpy(pair.b + 0x90, &idb, 4), memcpy(pair.b + 0x94, s->b, 48);
    rt_call(c, UHS_SET, 3, obj, a, (uint64_t)(uintptr_t)pair.b);
    rt_call(c, UHS_LIST, 2, recv + 0x158, obj + 8);
    rt_call(c, UHS_UNLINK, 1, (uint64_t)(uintptr_t)(pair.b + 0x78));
    return obj;
}
static void uhs_tick(Cpu *c, int fx, double wall) {
    uint64_t all[64];
    int n = uhs_all(all), mine;
    plat_mutex_lock(&g_lock);
    mine = cb_by_hand(g_holds[my_id()].kind);
    plat_mutex_unlock(&g_lock);
    if (mine) uhs_say(c, all, n, wall);
    for (int p = 0; p < COOP_PLAYERS; p++) for (int i = 0; i < CB_STRINGS; i++) {
        UhsIn *in = &g_uhs_in[p][i];
        plat_mutex_lock(&g_lock);
        CbString s = in->s;
        int on = fx && p != my_id() && in->heard > 0 && wall - in->heard < CB_STRING_LOST_S && cb_by_hand(g_holds[p].kind);
        plat_mutex_unlock(&g_lock);
        int there = 0;
        for (int j = 0; j < n && in->obj; j++) there |= all[j] == in->obj;
        if (!there) in->obj = 0;
        if (!on) continue;   // (one that is still there shrinks and goes by itself)
        uint64_t a = glue_actor(s.ka, wall, NULL), b = glue_actor(s.kb, wall, NULL), ra = glue_body_at(c, a, s.ia), rb = glue_body_at(c, b, s.ib);
        uint32_t ida = ~0u, idb = ~0u, xa, xb;
        if (!ra || !rb || !rd(ra + UHS_BODY_ID, &ida, 4) || !rd(rb + UHS_BODY_ID, &idb, 4) || uhs_body(ida) != ra || uhs_body(idb) != rb) continue;
        CbString w = s;   // its ends in the world
        float ba[12], bb[12];
        if (!rd(ra + UHS_BODY_AT, ba, 48) || !rd(rb + UHS_BODY_AT, bb, 48)) continue;
        m34_mul(ba, s.a, w.a), m34_mul(bb, s.b, w.b);
        if (in->obj && !(rd(in->obj + 0x438, &xa, 4) && rd(in->obj + 0x4a0, &xb, 4) && xa == ida && xb == idb)) in->obj = 0;
        if (!in->obj) {
            int other = 0;   // one between the two is there already: this game's player's own
            for (int j = 0; j < n; j++) other |= rd(all[j] + 0x438, &xa, 4) && rd(all[j] + 0x4a0, &xb, 4) && ((xa == ida && xb == idb) || (xa == idb && xb == ida));
            if (other || !(in->obj = uhs_make(c, &w, a, b, ida, idb))) continue;
        }
        volatile uint8_t *f = (volatile uint8_t *)(uintptr_t)(in->obj + 0x554);
        memcpy((void *)(uintptr_t)(in->obj + 0x448), w.a, 48), memcpy((void *)(uintptr_t)(in->obj + 0x4b0), w.b, 48);
        *f = (uint8_t)((*f | 1) & ~2);
    }
}

// ---- the green footprint of what they hold, painted straight down and to the sides (the game's own way to show where it is)
// The game paints one object's: the player's Ultrahand names the object and the player to the bond manager every frame
// (main+0x2415be8), whose job works out the frame and the object's parts and turns the painting on for that frame (main+0x191706c). So the
// nearest of the others' holds is named here while this game's player holds nothing themselves.
#define UHFX_FOOTPRINT 0x70019163bcull       // (bond manager, link to the object, player)
static void uhfx_footprint(Cpu *c, const uint64_t a[COOP_PLAYERS], const float me[3]) {
    uint64_t held = 0, by = 0, m = 0;
    float best = 0, at[3];
    int own;
    plat_mutex_lock(&g_lock);
    own = cb_by_hand(g_holds[my_id()].kind);
    plat_mutex_unlock(&g_lock);
    if (own || !rd64(UHS_MANAGER, &m) || !m) return;
    for (int k = 0; k < PEER_N; k++) {
        int id = peer_id(k);
        if (id < 0 || id >= COOP_PLAYERS || !a[id] || !g_pa[k].actor || !actor_ref_valid(&g_pa[k].ref) || !rd(a[id] + 0x2b4, at, 12)) continue;
        float d[3] = {at[0] - me[0], at[1] - me[1], at[2] - me[2]}, away = cb_len(d);
        if (!isfinite(away) || (held && away >= best)) continue;
        held = a[id], by = g_pa[k].actor, best = away;
    }
    if (!held) return;
    static struct { _Alignas(8) uint8_t b[0x18]; } link;
    memset(&link, 0, sizeof link), memset(link.b + 0x10, 0xff, 4), link.b[0x14] = 1;   // empty, may be set
    rt_call(c, UHS_LINK, 3, (uint64_t)(uintptr_t)link.b, held, (uint64_t)0);
    rt_call(c, UHFX_FOOTPRINT, 3, m, (uint64_t)(uintptr_t)link.b, by);
    rt_call(c, UHS_UNLINK, 1, (uint64_t)(uintptr_t)link.b);
}

// The game thread, every frame (coop_tick, after glue_tick, under the session gate).
static void uhfx_tick(Cpu *c) {
    static double last;
    static int fx_was;
    double wall = p2_wall();
    if (g_role) uhs_tick(c, uhfx_on(), wall);
    float dt = (float)fmin(fmax(wall - last, 0), 0.1), me[3];
    last = wall;
    int fx = g_role && uhfx_on(), any = 0;
    if (!fx && !fx_was) return;   // (off: one more round lets everything go)
    fx_was = fx;
    int here = game_player_pos(me);
    uint64_t a[COOP_PLAYERS] = {0};
    for (int id = 0; id < COOP_PLAYERS; id++) {
        plat_mutex_lock(&g_lock);
        CbHold h = g_holds[id];
        int own = id == my_id();
        plat_mutex_unlock(&g_lock);
        if (fx && here && !own && cb_by_hand(h.kind) && wall - h.heard <= CB_HOLD_LOST_S) a[id] = glue_actor(h.key, wall, NULL);
        any |= a[id] != 0;
    }
    if (any) __atomic_store_n(&g_uhfx_paint, 1, __ATOMIC_RELEASE);
    if (any) uhfx_footprint(c, a, me);
    for (int id = 0; id < COOP_PLAYERS; id++) {
        Uhfx *u = &g_uhfx[id];
        float hand[3], grip[3];
        uhfx_green(c, id, a[id], wall);
        int want = a[id] && coop_uh_grip_of(id, grip) && coop_peer_hand(id, hand);
        if (want) {
            float d[3] = {grip[0] - hand[0], grip[1] - hand[1], grip[2] - hand[2]};
            want = cb_len(d) < UHFX_FAR_M;
        }
        uint64_t key = 0, el = 0;
        plat_mutex_lock(&g_lock);
        key = g_holds[id].key;
        plat_mutex_unlock(&g_lock);
        uint64_t fxa = want ? uhfx_actor(c, u, hand, wall) : 0;
        if (fxa) el = comp_at(fxa, 0x68);
        if (el) uhfx_paint(c, u, el, key, hand, grip, dt);
        else uhfx_let_go(c, u);
        __atomic_store_n(&u->shown, el != 0 || (want && u->watch && wall - u->watch_t < 2), __ATOMIC_RELEASE);
        if (!fx && !u->watch && actor_ref_valid(&u->fx)) actor_delete(c, u->fx.actor), memset(&u->fx, 0, sizeof u->fx);
    }
    if (!any) __atomic_store_n(&g_uhfx_paint, 0, __ATOMIC_RELEASE);
}

// The renderer's frame step, after the game switched its own settings (coop_hooks.c host_uh_filter). rend: the renderer, frame: what
// main+0x585a30 takes as its last argument.
void coop_uhfx_filter(Cpu *c, uint64_t rend, uint64_t frame) {
    static int ours;   // type 3 is on because of us
    int paint = __atomic_load_n(&g_uhfx_paint, __ATOMIC_ACQUIRE);
    if (!paint && !ours) return;
    uint64_t set = 0, lib = 0, list = 0, slot = 0, model = 0, shapes = 0, e = 0;
    uint32_t type = 0;
    uint16_t n = 0;
    uint8_t mode = 0, pass = 0, dirty = 0;
    if (!rd(rend + 0xc99, &mode, 1) || !rd64(rend + 0xae8, &set) || !rd(set + 8, &type, 4)) return;
    if (mode) { ours = 0; return; }   // this game's player uses a power: their own view
    if (paint && type != UHFX_TYPE_ULTRAHAND) rt_call(c, UHFX_SET_TYPE, 4, set, (uint64_t)UHFX_TYPE_ULTRAHAND, (uint64_t)UHFX_PASS, frame), ours = 1;
    else if (paint) ours = 1;
    else if (ours) rt_call(c, UHFX_SET_TYPE, 4, set, (uint64_t)0, (uint64_t)UHFX_PASS, frame);
    float alpha = 0;
    if (!paint && rd(set + 0x14, &alpha, 4) && alpha <= 0) { ours = 0; return; }   // faded out
    // The shapes stay out of the pass, as main+0xb7e970 takes a whole model out of it: bit 6+pass of the flags at +4 of a shape's entry
    // (0x14 bytes each), its bit 1 and bit 0 of +0x21 of the list saying that something changed. The game sets the bits again meanwhile.
    static const char *name = "DeferredTypeC";
    int at;
    if (!rd(set + 0x11, &pass, 1) || pass > 5 || !rd64(frame + 0x3430, &lib) || !lib) return;
    at = (int)(int32_t)rt_call(c, UHFX_FIND_MODEL, 2, lib, (uint64_t)(uintptr_t)&name);
    if (at < 0 || !rd64(lib + 0x28, &list) || !rd64(list + 8 * (uint64_t)at, &slot) || !rd64(slot, &model) || !model || !rd64(model + 0x30, &shapes) ||
        !rd64(shapes + 8, &e) || !rd(shapes + 0x1c, &n, 2) || !rd(shapes + 0x21, &dirty, 1) || !e) return;
    for (uint32_t i = 0; i < n && i < 8; i++) {
        uint32_t f = 0;
        if (!(UHFX_HIDE >> i & 1) || !rd(e + 0x14 * i + 4, &f, 4) || !(f >> (6 + pass) & 1)) continue;
        *(volatile uint32_t *)(uintptr_t)(e + 0x14 * i + 4) = (f & ~(1u << (6 + pass))) | 2;
        *(volatile uint8_t *)(uintptr_t)(shapes + 0x21) = (uint8_t)(dirty | 1);
    }
}
