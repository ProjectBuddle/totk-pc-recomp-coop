// ---- Who holds what: one player per object (Ultrahand, Autobuild, Recall, a steering stick). Included by coop.c before
// coop_phys2.inc. The rules are coop_build.h's; here is what this game knows of the holds and the bonds, and how it acts on them.
//
//  - A player's game says its hold in "g h" lines: at once when it changes, then every CB_HOLD_SAY_S. The others keep it until it is
//    let go, its player leaves (the relay says so), or nothing was heard for CB_HOLD_LOST_S.
//  - The grab itself is refused in the game's own way: an object gets the grab request as a message (0x20510003) and its handler
//    main+0x1c0bf20 asks main+0x9fb7fc at main+0x1c0c224 whether it may be taken. "No" there sends the player the game's refusal
//    (message ..06) and nothing was ever held. Parts that were scenery are live by then, and TOTK_ABILITY_GUARD plays no part.
//  - Two players who took hold before hearing of each other: coop_build.h's cb_role gives every game the same winner. The other's hold
//    ends with the game's own forced release: message ..06 from the held object to the player, which main+0x1d5d0d4 answers with
//    main+0xb9b3a4 (the object is told ..05 and the hold's state is reset), as the receiver's update main+0x465f8c does it itself.
//    A Recall that lost ends the same way: message ..1d to the player, which main+0x1d540ac (in the vtable at main+0x36954a0 of Link's
//    Recall control) answers with main+0x1d53ef0, the function every end of a Recall goes through: the object is told ..1b, the control's
//    state and the Recall of the special power manager ([[main+0x395f700]]+0x5108) are reset. The game sends ..1d itself, from
//    main+0x1d54930, with the flag 0 and no payload, as here. While one player chooses a target the others' worlds and this one go on
//    (coop_pause_table.h), so two players on one thing are likelier than with the game's own time stop.
//  - A grab on another part of a held build waits for that part to come off (rule 4 of the task: snapping a part off). Its player's game
//    neither claims nor sends anything of the build, and the Ultrahand's own pull is left out meanwhile (main+0x1cf7430, called once a
//    frame at main+0x1d548a8, works out the forces from the hold's target; it returns early by itself when the held body is gone).
#define UH_POST_MSG 0x7002b76c34ull       // (from transceiver = actor+0x378, &{u32 to = [actor+0x380], u32 type, u8 flag}, payload): queues it
#define UH_MSG_DROP 0x20510006u           // held object -> its player: let go
#define RECALL_MSG_END 0x2051001du        // recalled object -> its player: the Recall ends
static CbTable g_cb;                      // every bond anybody said; written under g_lock, labels made: by the game thread, the owners also by a network thread (a hold that ended, a new session); others read under g_lock
static CbHold g_holds[CB_PLAYERS];        // under g_lock
static CbClock g_hold_clock;              // under g_lock
static double g_hold_seen[COOP_PLAYERS];  // wall s of the last "g" line that proves a player is there (g_lock)
static uint64_t g_hold_build[COOP_PLAYERS];   // the game's own build (actor_build) of what each player holds, this one too, as the last scan found it here (g_lock)
static int g_hold_say, g_hold_ask;        // say our own hold / ask for the shared clock again at once (g_lock)
static int g_hold_joined, g_uh_waits, g_uh_refused;   // atomic:   // somebody new; our Ultrahand waits on a part of another's build; grabs refused
_Static_assert((int)COOP_PLAYERS <= (int)CB_PLAYERS, "coop_build.h has room for every player");

static struct { uint64_t rb; float p[3]; double at; } g_uh_grip;   // the held body and the gripped point in it (g_lock; coop_uh_pull)

static uint64_t p2_rb(uint64_t a);
static int p2_recalled(uint64_t a);
static double p2_wall(void);
static void p2_out(const char *line, int n);
static uint64_t p2_key(uint64_t a);
static uint32_t p2_held_by_others(uint64_t key, double wall);
static uint64_t p2_key_any(uint64_t a);
static uint64_t glue_actor(uint64_t key, double wall, uint64_t *rec);
static int solo_key_skip_locked(uint64_t k);
static void p2_senders_gone_locked(uint32_t set);   // coop_phys2.inc
static size_t g_np2_out;
static int g_np2_ends, g_nglue_in;
static unsigned g_session;
static PlatMutex g_session_gate = PLAT_MUTEX_INIT;   // held while p2_tick and glue_tick run and while a session changes: this game's id never changes in
                                          // the middle of a tick. Taken before g_lock; nothing in a tick waits for a network thread
static struct { int to; double t0; } g_hold_asked = {-1, 0};   // our last question for the shared time (g_lock)

static int hold_seen(int id, double wall) { return g_hold_seen[id] > 0 && wall - g_hold_seen[id] < 15; }   // under g_lock
// Who else is in the session now, as bits. The one test of that, for the glue and for coop_time.h's rules. Under g_lock. The holds' lines
// say it (they carry the shared clock); a game that sends none (TOTK_COOP_P2=0 with TOTK_COOP_GLUE=0) is known by the map it names.
static uint32_t others_here(double wall) {
    uint32_t set = 0;
    for (int i = 0; i < COOP_PLAYERS; i++) if (i != my_id() && (hold_seen(i, wall) || peer_map_locked(i, now_s())[0])) set |= 1u << i;
    return set;
}
static int hold_lowest(double wall) {   // under g_lock: the lowest id here
    for (int i = 0; i < my_id(); i++) if (hold_seen(i, wall)) return i;
    return my_id();
}
static double hold_now(double wall) { return cb_clock_now(&g_hold_clock, wall); }   // under g_lock: the time on everybody's clock, 0 not known yet
static void hold_ask_clock(double wall) {   // under g_lock; also how the others learn that this game is here
    char line[128];
    int whom = hold_lowest(wall), n = 0;
    if (!g_hold_clock.have) {   // none yet: the lowest may not have it either, so each of the others in turn
        static unsigned turn;
        int ids[COOP_PLAYERS];
        for (int i = 0; i < COOP_PLAYERS; i++) if (i != my_id() && hold_seen(i, wall)) ids[n++] = i;
        if (n) whom = ids[turn++ % (unsigned)n];
    }
    g_hold_asked.to = whom == my_id() ? -1 : whom, g_hold_asked.t0 = wall;
    p2_out(line, cb_clock_line(line, sizeof line, my_id(), whom, wall, 0));
}

// Everything that has hold of something in key's build: by the bonds, by the game's own build (build: actor_build of key's actor, 0 not
// known; one glued before anybody was here has no bonds in the table), and by the owner's word on its pose lines. Under g_lock.
static uint32_t hold_in_build(uint64_t key, uint64_t build, double wall) {
    uint32_t set = cb_holders(&g_cb, g_holds, key);
    if (build && !cb_just_split(&g_cb, key, wall))
        for (int i = 0; i < COOP_PLAYERS; i++) if (g_hold_build[i] == build && g_holds[i].kind != CB_NONE) set |= 1u << i;
    return set;
}
static uint32_t hold_joined(uint64_t key, uint64_t build, double wall) {
    uint32_t set = hold_in_build(key, build, wall);
    if (!cb_just_split(&g_cb, key, wall)) set |= p2_held_by_others(key, wall);
    return set;
}
static int hold_mover_in(uint64_t key, uint64_t build, double wall) {   // under g_lock: whose hold moves key's build, -1: nobody holds it
    uint32_t set = hold_joined(key, build, wall);
    return set ? cb_first(g_holds, set) : -1;
}
static int hold_mover(uint64_t key, double wall) { return hold_mover_in(key, 0, wall); }
static int hold_others(uint64_t key) {   // the player whose hold moves key's build when that is not this game's, else -1
    plat_mutex_lock(&g_lock);
    int w = hold_mover(key, p2_wall());
    if (w == my_id()) w = -1;
    plat_mutex_unlock(&g_lock);
    return w;
}
// A hold on key ended: its player simulates the build until somebody else takes it. Under g_lock.
static void hold_keeps_locked(uint64_t key, int id) {
    int b = cb_build_of(&g_cb, key);
    for (int i = 0; b >= 0 && i < g_cb.n; i++) if (g_cb.b[i].on && g_cb.b[i].label == b) g_cb.b[i].owner = id;
}

// A session begins (id: this game's player in it) or ended (id -1): nothing is known of the others' holds, clocks and ids any more, and
// nothing that waited for the old session is sent into the new one. The bonds stay: said again to whoever is there. A guest's network thread.
static void hold_reset(int id) {
    plat_mutex_lock(&g_session_gate);
    plat_mutex_lock(&g_lock);
    memset(g_holds, 0, sizeof g_holds), memset(g_hold_seen, 0, sizeof g_hold_seen), memset(g_hold_build, 0, sizeof g_hold_build);
    memset(g_peer_map, 0, sizeof g_peer_map);
    memset(&g_hold_clock, 0, sizeof g_hold_clock), g_hold_asked.to = -1, p2_senders_gone_locked(~0u);   // (what they moved falls and rests here)
    __atomic_store_n(&g_uh_waits, 0, __ATOMIC_RELEASE);
    g_np2_out = 0, g_np2_ends = 0, g_nglue_in = 0, g_session++;   // (what was said under the ids of the session before is nobody's word now)
    if (id >= 0) {
        cb_new_id(&g_cb, g_my_id, id);   // ours stay ours under the new id
        g_my_id = id, g_have_id = 1, g_hold_ask = g_hold_say = 1;
        __atomic_store_n(&g_hold_joined, 1, __ATOMIC_RELEASE);
    } else g_have_id = 0;
    plat_mutex_unlock(&g_lock);
    plat_mutex_unlock(&g_session_gate);
}

// "g h" and "g c" lines (network threads), and "g l <id>" from the relay: that player left.
static void hold_line(const char *line) {
    double wall = p2_wall(), t0, t1;
    int from = -1, to;
    CbHold h;
    if (line[2] == 'l') {
        if (sscanf(line, "g l %d", &from) != 1 || from < 0 || from >= COOP_PLAYERS || from == my_id()) return;
        plat_mutex_lock(&g_lock);
        int kind = g_holds[from].kind;
        memset(&g_holds[from], 0, sizeof g_holds[from]);
        g_hold_seen[from] = 0, g_hold_build[from] = 0, g_peer_map[from].map[0] = 0;
        p2_senders_gone_locked(1u << from);   // (the next player with this id has another clock)
        plat_mutex_unlock(&g_lock);
        rt_log("coop: hold: player %d left%s", from, kind ? ": what they held is free" : "");
        return;
    }
    if (line[2] == 'h') {
        if (!cb_hold_parse(line, &from, &h) || from >= COOP_PLAYERS || from == my_id()) return;
        plat_mutex_lock(&g_lock);
        CbHold was = g_holds[from];
        if (was.kind != CB_NONE && (h.kind == CB_NONE || h.key != was.key)) hold_keeps_locked(was.key, from);
        if (h.key != was.key) g_hold_build[from] = 0;
        cb_hold_heard(&g_holds[from], &h, wall);
        g_hold_seen[from] = wall;
        plat_mutex_unlock(&g_lock);
        static const char *const kind[] = {"nothing", "Ultrahand", "Autobuild", "Recall", "a steering stick", "Ultrahand, to shake it off,"};
        if (was.kind != h.kind || was.key != h.key)
            rt_log("coop: hold: player %d: %s %016llx (since %.3f)", from, kind[h.kind], (unsigned long long)h.key, h.since);
        return;
    }
    if (!cb_clock_parse(line, &from, &to, &t0, &t1) || from >= COOP_PLAYERS || from == my_id()) return;
    plat_mutex_lock(&g_lock);
    int news = !g_hold_seen[from];
    g_hold_seen[from] = wall;
    if (news) __atomic_store_n(&g_hold_joined, 1, __ATOMIC_RELEASE), g_hold_say = 1, hold_ask_clock(wall);   // the newcomer learns of us
    if (t1 != 0) {
        if (to != my_id() || from != g_hold_asked.to || fabs(t0 - g_hold_asked.t0) > 1e-3) { plat_mutex_unlock(&g_lock); return; }   // not asked for
        g_hold_asked.to = -1;
        g_hold_say |= cb_hold_shift(&g_holds[my_id()], cb_clock_answer(&g_hold_clock, from, t0, t1, wall));
    } else if (to == my_id() && g_hold_clock.have) {
        char out[128];
        p2_out(out, cb_clock_line(out, sizeof out, my_id(), from, t0, hold_now(wall)));
    }
    plat_mutex_unlock(&g_lock);
}

// Every frame of an Ultrahand hold, from coop_hooks.c host_uh_pull; 1: the pull is left out. hold: main+0x1cf7430's x0. It takes the held
// body from [hold+8] and multiplies that body's world matrix (rb+0x98) with the translation at [hold+0x28] (x, y, z): the gripped point in
// the body's own space.
int coop_uh_pull(uint64_t hold) {
    if (!g_role) return 0;
    uint64_t rb = 0;
    float p[3];
    if (rd(hold + 8, &rb, 8) && plausible(rb) && rd(hold + 0x28, p, 12) && cb_len(p) < 50) {
        plat_mutex_lock(&g_lock);
        g_uh_grip.rb = rb, memcpy(g_uh_grip.p, p, 12), g_uh_grip.at = p2_wall();
        plat_mutex_unlock(&g_lock);
    }
    return __atomic_load_n(&g_uh_waits, __ATOMIC_ACQUIRE);
}
// The gripped point in the space of the part's main body, whose pose goes over the network (the grip may be on a wheel's rim). Else 0 0 0.
static void hold_grip(uint64_t actor, double wall, float out[3]) {
    float w[12], m[12], at[3];
    memset(out, 0, 12);
    plat_mutex_lock(&g_lock);
    uint64_t rb = wall - g_uh_grip.at < 0.2 ? g_uh_grip.rb : 0, own = p2_rb(actor);
    float p[3] = {g_uh_grip.p[0], g_uh_grip.p[1], g_uh_grip.p[2]};
    plat_mutex_unlock(&g_lock);
    if (!rb || !own || !rd(rb + 0x98, w, 48) || !rd(own + 0x98, m, 48)) return;
    for (int i = 0; i < 3; i++) at[i] = w[4 * i] * p[0] + w[4 * i + 1] * p[1] + w[4 * i + 2] * p[2] + w[4 * i + 3] - m[4 * i + 3];
    if (!(cb_len(at) < 50)) return;
    for (int i = 0; i < 3; i++) out[i] = m[i] * at[0] + m[4 + i] * at[1] + m[8 + i] * at[2];
    if (!(cb_len(out) < 50)) memset(out, 0, 12);
}
// The overlay (ui/coop_menu.cpp): the world point player id grips now with Ultrahand; 0: they hold nothing of the kind, or it is not here.
int coop_uh_grip_of(int id, float at[3]) {
    if (id < 0 || id >= COOP_PLAYERS || id == my_id()) return 0;   // (this game's own beam is the game's)
    plat_mutex_lock(&g_lock);
    CbHold h = g_holds[id];
    plat_mutex_unlock(&g_lock);
    float p[3], q[4], r[9];
    if (!(cb_by_hand(h.kind) || h.kind == CB_AUTOBUILD) || p2_wall() - h.heard > CB_HOLD_LOST_S || !coop_p2_pose_get(h.key, p, q, NULL)) return 0;
    quat_to_rot9(q, r);
    for (int i = 0; i < 3; i++) at[i] = p[i] + r[3 * i] * h.grip[0] + r[3 * i + 1] * h.grip[1] + r[3 * i + 2] * h.grip[2];
    return isfinite(at[0] + at[1] + at[2]);
}

// This game's own hold as the actor walk found it (kind CB_NONE: none), then what it is worth. The game thread, each scan.
static CbRole hold_mine(Cpu *c, int kind, uint64_t key, uint64_t actor, double wall) {
    static double say_at, clock_at, drop_at;
    static uint64_t drop_key;
    static int low_was = -1;
    int changed, expired[COOP_PLAYERS], nx = 0;
    char line[128];
    float grip[3] = {0, 0, 0};
    uint64_t build = actor ? actor_build(actor) : 0, keys[COOP_PLAYERS], builds[COOP_PLAYERS] = {0};
    if (kind == CB_ULTRAHAND) hold_grip(actor, wall, grip);
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < COOP_PLAYERS; i++) keys[i] = g_holds[i].kind == CB_NONE ? 0 : g_holds[i].key;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < COOP_PLAYERS; i++) {   // which of the game's builds the others have hold of
        uint64_t a = keys[i] && i != my_id() ? glue_actor(keys[i], wall, NULL) : 0;
        if (a) builds[i] = actor_build(a);
    }
    plat_mutex_lock(&g_lock);
    int me = my_id();
    for (int i = 0; i < COOP_PLAYERS; i++) g_hold_build[i] = i != me && g_holds[i].kind != CB_NONE && g_holds[i].key == keys[i] ? builds[i] : 0;
    CbHold *h = &g_holds[me];
    if (h->key != key) g_uh_grip.at = 0, memset(grip, 0, sizeof grip);   // the point noted last was on the thing held before
    static CbRole role_was = CB_ROLE_NONE;
    if (kind == CB_ULTRAHAND) {   // on what another already holds: only to shake a part off, until it has come off
        int same = h->key == key && cb_by_hand(h->kind);
        if (same ? h->kind == CB_DETACH && role_was != CB_ROLE_MOVES : (hold_joined(key, build, wall) & ~(1u << me)) != 0) kind = CB_DETACH;
        else if (same && h->kind == CB_DETACH) h->kind = CB_ULTRAHAND, say_at = 0;   // (its first time stays)
    }
    changed = h->kind != kind || h->key != key;
    if (changed && h->kind != CB_NONE) hold_keeps_locked(h->key, me);
    int timed = h->since > 0;
    cb_clock_start(&g_hold_clock, me, g_role == 1, hold_lowest(wall) == me, wall);
    cb_hold_set(h, kind, key, hold_now(wall), wall);
    g_hold_build[me] = kind != CB_NONE ? build : 0;   // (a build without bonds in the table: another's hold on a part of it is not the only one)
    if (kind != CB_NONE) {   // the point is known a frame after the hold began, its first time once the shared clock is: said at once
        const float d[3] = {grip[0] - h->grip[0], grip[1] - h->grip[1], grip[2] - h->grip[2]};
        if (cb_len(grip) > 0) changed |= cb_len(d) > 0.05f, memcpy(h->grip, grip, sizeof grip);
        changed |= !timed && h->since > 0;
    }
    if (g_hold_say) g_hold_say = 0, say_at = 0;
    for (int i = 0; i < COOP_PLAYERS; i++)
        if (i != me) {
            uint64_t k = g_holds[i].key;
            if (cb_hold_expire(&g_holds[i], wall)) hold_keeps_locked(k, i), expired[nx++] = i;
        }
    if (changed || (kind != CB_NONE && wall >= say_at)) p2_out(line, cb_hold_line(line, sizeof line, me, h)), say_at = wall + CB_HOLD_SAY_S;
    int low = hold_lowest(wall);
    if (wall >= clock_at || low != low_was || g_hold_ask) hold_ask_clock(wall), clock_at = wall + (g_hold_clock.have ? 5 : 0.5), low_was = low, g_hold_ask = 0;
    uint32_t joined = kind == CB_NONE ? 0 : hold_joined(key, build, wall);
    CbRole role = cb_role(g_holds, joined, me);
    // Theirs, but not a part of what is in their hand (they recall it, or it only moves with something of theirs): it will not come off
    if (role == CB_ROLE_WAITS && !(hold_in_build(key, build, wall) >> cb_first(g_holds, joined | 1u << me) & 1)) role = CB_ROLE_LOSES;
    int by = role == CB_ROLE_WAITS || role == CB_ROLE_LOSES ? cb_first(g_holds, joined | 1u << me) : me;
    role_was = role;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nx; i++) rt_log("coop: hold: nothing from player %d for %.0f s: their hold is over", expired[i], CB_HOLD_LOST_S);
    static CbRole was = CB_ROLE_NONE;
    static uint64_t was_key;
    if (role != was || key != was_key) {
        if (role == CB_ROLE_WAITS) rt_log("coop: hold: %016llx is a part of what player %d holds: it can only be shaken off", (unsigned long long)key, by);
        else if (role == CB_ROLE_MOVES && was == CB_ROLE_WAITS && key == was_key) rt_log("coop: hold: %016llx is free of the other's build: ours to move", (unsigned long long)key);
        else if (role == CB_ROLE_LOSES) rt_log("coop: hold: %016llx: player %d had it first: let go here", (unsigned long long)key, by);
        was = role, was_key = key;
    }
    __atomic_store_n(&g_uh_waits, role == CB_ROLE_WAITS || (role == CB_ROLE_LOSES && cb_by_hand(kind)), __ATOMIC_RELEASE);
    if (role == CB_ROLE_LOSES && (cb_by_hand(kind) || kind == CB_RECALL) && (key != drop_key || wall >= drop_at)) {   // asked again if it is still in the hand
        uint64_t link = player_actor();
        static struct { uint32_t to, type; uint8_t flag, pad[7]; } msg;
        memset(&msg, 0, sizeof msg);
        msg.type = kind == CB_RECALL ? RECALL_MSG_END : UH_MSG_DROP;
        if (link && p2_key(actor) == key && (kind == CB_RECALL ? p2_recalled(actor) : held_by_ultrahand(actor)) && rd(link + 0x380, &msg.to, 4))
            rt_call(c, UH_POST_MSG, 3, actor + 0x378, (uint64_t)(uintptr_t)&msg, (uint64_t)0);
        drop_key = key, drop_at = wall + 0.5;
    }
    if (role != CB_ROLE_LOSES) drop_key = 0;
    if (__atomic_exchange_n(&g_uh_refused, 0, __ATOMIC_ACQ_REL)) menu_toast(UI_COOP_HELD, 1800);
    return role;
}

// From coop_hooks.c host_uh_grab (the actor's own update, any game thread): the player's Ultrahand asks for this actor. 1 = no.
int coop_uh_grab_refused(uint64_t actor) {
    if (!g_role || !p2_enabled() || !plausible(actor)) return 0;
    uint64_t key = p2_key_any(actor), build = actor_build(actor);
    if (!key) return 0;   // nobody else has it
    double wall = p2_wall();
    static double said_at;
    plat_mutex_lock(&g_lock);
    int me = my_id(), say = 0, by = -1;
    CbGrab may = CB_GRAB_YES;
    if (!solo_key_skip_locked(key)) {   // (TASK-169: a thing that is each player's own: nobody else's hold is on it)
        uint32_t in = hold_in_build(key, build, wall) & ~(1u << me), any = hold_joined(key, build, wall) & ~(1u << me);
        by = any ? cb_first(g_holds, any) : -1;
        may = by < 0 ? CB_GRAB_YES : in >> by & 1 ? cb_may_grab(g_holds, in, me, key) : CB_GRAB_NO;
    }
    if (may == CB_GRAB_DETACH) __atomic_store_n(&g_uh_waits, 1, __ATOMIC_RELEASE);   // before the first frame of the hold pulls on it
    if (may == CB_GRAB_NO) say = wall - said_at > 0.5, said_at = wall;
    plat_mutex_unlock(&g_lock);
    if (may != CB_GRAB_NO) return 0;
    __atomic_store_n(&g_uh_refused, 1, __ATOMIC_RELEASE);
    if (say) rt_log("coop: hold: grab of %016llx refused: player %d has it", (unsigned long long)key, by);
    return 1;
}
