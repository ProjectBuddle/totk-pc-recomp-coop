// PROP-010 (TASK-089's fix; Saito's design, 2026-11-29): the other co-op players are real game actors in every game, instead of
// the removed Vulkan figure (whose 24-figure cap turned them into a T-posed Link). Per remote player (coop_player.c's lines):
// - an actor CoopPeer_link or CoopPeer_<character> (mod CoopPeer, build_coop_peer.py: PouchPlayer's look on a world body, its
//   own model project, LOD without calc skip), spawned with a create watcher and bound by identity, placed every frame;
// - posed from the network: the sender's skeleton, written into the copy's skeleton locals by the world-calc hook just before
//   its world matrices are made (bones mapped by name; a character keeps her own bone lengths);
// - armour and base layers (Link only), weapons/shield/bow with fused parts by name, their drawn/sheathed state, bow charge
//   and arrow, Zonai devices on/off, fused-part triggers, the battery's cells;
// - a live area: its position is one of the engine's load-position centres (slots 2..5), so the world around every player is
//   created and kept running in every game.
// Rules (Saito): deterministic pointer paths and engine links only, no memory searches; hooks over heuristics.
// Details and every address: the project's PROP-010 (remote players as real game actors).

// The player's equip wrapper main+0xc48ac0(eu, slot, &name, variant, 0, 1): the route of the game's default equipment and of
// the Armor Sets plugin's slot re-read 0xc4a5f4; its pieces bind and draw (armour slots 9/10/11, base clothing 15/16, Rauru's arm
// 19, quiver 6, Pad 17, battery 18).
static const uint64_t kEquipWrap = 0x7000c48ac0ull;
// Weapons through the game's weapon equip main+0xaf100c(eu, slot 0 weapon / 7 bow / 8 shield, &FixedSafeString name, first
// EquipmentState, Life_InitLife, Life_InitExtraLife, &FixedSafeString material, 1; stack 0, 0, 0, ...): Fable's read, the
// material goes into the piece's blackboard as Equipment_Attachment (the weapon builds its fused part itself).
static const uint64_t kWeaponEquip = 0x7000af100cull;

static uint64_t pose_locals(uint64_t m, uint64_t *unit) {
    uint64_t b = 0, a = 0, sk = 0, loc = 0;
    if (!plausible(m) || !rd64(m + 0x40, &b) || !plausible(b) || !rd64(b + 0xe8, &a) || !plausible(a) || !rd64(a + 0x110, &sk) ||
        !plausible(sk) || !rd64(sk + 0x18, &loc) || !plausible(loc)) return 0;
    if (unit) *unit = a;
    return loc;
}
static void peer_world_players(uint64_t model);
static void peer_world_players(uint64_t model);
// The world-calc hooks (coop_hooks.c host_world_calc2 at main+0x245964 `bl 0x24cc30`, and host_world_calc at 0x43642c):
// a model's world matrices are about to be made from its skeleton locals, on a job worker thread, for every model.
void coop_peer_world_calc(uint64_t model) { peer_world_players(model); }

// ======== PROP-010: remote players as actors (the combine step, Saito 2026-11-29: skeleton over the network, figure removed,
// Link first). Per remote player k (coop_player_actor: feet, rotation, skeleton, armour), on the game's thread, both roles:
// a CoopPeer_link actor is asked for near them (spawn), bound when it appears (the unbound CoopPeer_link nearest them), placed
// every frame (set-transform), given the base layers (hair, Rauru's arm) once and their armour when it changes (the player's
// equip wrapper), and posed: the skeleton is turned into skeleton entries in a per-player buffer that the world-calc hook
// (coop_peer_world_calc, job threads) copies into the actor's model just before its world matrices are made. Out of range
// (PEER_RANGE_M) or gone: deleted.
enum { PEER_N = 4 };   // the engine's load-centre slots 2..5: one per other player
// TASK-116: peer slot k holds player id k, except slot 0: player 0 (a hosting game) or player 4 (a server's fourth player).
// The two never meet: a hosting game takes guests 1..3, a server has no player 0.
static int peer_slot(int id) { return id >= 0 && id < COOP_PLAYERS ? id % PEER_N : -1; }
static int peer_id(int k) { return k ? k : coop_player_seen(4) ? 4 : 0; }
#define PEER_RANGE_M 1500.0f      // farther than this from this game's Link: no actor (LOD calc skip off since cp4: kept live at any distance)
#define PEER_RESPAWN_S 6.0        // an asked-for actor not seen by then: asked again
static const char *const kPeerActor = "CoopPeer_link";
typedef struct {
    uint64_t actor, model;
    uint64_t wslot;          // the create watcher of our spawn for it (bound by identity: watch_poll)
    ActorRef ref;            // the actor as the engine identifies it (actor_ref_valid)
    double asked;
    int base_done;
    char worn[3][48];
    uint32_t worn_dye[3];    // ColorVariation enum hash last equipped per armor slot
    char armed[3][64];       // weapon[+fused], shield[+fused], bow as last equipped
    double arm_retry_at[3];  // retry failed weapon equips instead of permanently marking them armed
    int gst[3];              // their state as last applied (weapon, shield, bow: 1 drawn, 2 sheathed)
    int nocked, shooter_said, zon[2];
    double gst_at[3];        // TASK-134: when a draw/sheath was last asked per piece (the figure's own state is compared)
    int batt_on;             // the copy wears a battery (slot 18, Accessory_Battery)
    char chr[32];            // the character its actor is ("" Link): CoopPeer_<chr>, else CoopPeer_link
    int spawn_fails;         // consecutive spawn failures: falls back to CoopPeer_link if custom character pack missing
    int16_t map[127];        // a character copy: Link's bone i is its skeleton's map[i] (by name; game_skeleton_map)
    int mapped;              // 0 not yet, 1 identity (Link), 2 by name (a character)
    float hip_scale;         // a character: her standing hip over Link's (0.977 m), for Skl_Root's translation
    float pos[3];
} PeerActor;
static PeerActor g_pa[PEER_N];
enum { PEER_BONES_MAX = 400 };   // a character's skeleton: her bones + Link's appended (char_model.py)
// 3-slot triple buffer with embedded bone count per slot: eliminates game-thread vs job-worker-thread tearing
typedef struct { uint32_t nb; uint8_t data[PEER_BONES_MAX * 0x60]; } PeerPoseBuf;
static PeerPoseBuf g_pa_pose[PEER_N][3];
static uint32_t g_pa_cur[PEER_N];
static uint64_t g_pa_m[PEER_N];          // the actor's body model the hook looks for (0 none)
static int g_pa_hand_bone[PEER_N];       // the bone of its right hand (coop_peer_world_done), set before g_pa_m

// The equip wrapper (armour, base layers, arm; see peer_equip_tick) for one slot by actor name and ColorVariation hash (0xffffffff = default).
static int peer_equip_one(Cpu *c, uint64_t eu, int slot, const char *name, uint32_t variant) {
    static char nm[64];
    static const char *ref;
    snprintf(nm, sizeof nm, "%s", name), ref = nm;
    return (int)(rt_call(c, kEquipWrap, 6, eu, (uint64_t)slot, (uint64_t)(uintptr_t)&ref, (uint64_t)variant, (uint64_t)0, (uint64_t)1) & 1);
}

// The copy's body model: the only object with the vtable of Link's body model reachable from it (not through +8: other
// actors), checked to sit where the copy is (pose_model_of_copy's search, per actor).
// An actor's body model, deterministically (Saito 2026-11-29: no memory searches): its model component [[actor+0x228]+8] and the
// body model [component+0x28] (Fable's static read of the actor calc f_700041bb20: M = [modelComponent+0x28]). Checked, not
// searched: M's vtable must be that of Link's body model ([[Link+0x238]+0x3e0], read at run time; the path itself confirmed on
// Link and a copy by the one-off probe mp1). 0: none.
static uint64_t peer_model_of(uint64_t a) {
    uint64_t comps = 0, mc = 0, m = 0, vt = 0, pl = player_actor(), lu = 0, lm = 0, lvt = 0;
    if (!pl || !rd64(pl + 0x238, &lu) || !rd64(lu + 0x3e0, &lm) || !rd64(lm, &lvt) || !lvt) return 0;
    if (!a || !rd64(a + 0x228, &comps) || !plausible(comps) || !rd64(comps + 8, &mc) || !plausible(mc) || !rd64(mc + 0x28, &m) ||
        !plausible(m) || !rd64(m, &vt) || vt != lvt) return 0;
    return m;
}

static void peer_pose_publish(int k, uint64_t model, float skel[127][7]) {
    PeerActor *p = &g_pa[k];
    uint64_t a = 0, loc = pose_locals(model, &a), sk = 0, res = 0;
    uint16_t nb = 0;
    if (!loc || !rd64(a + 0x110, &sk) || !rd64(sk, &res) || !rd(res + 0x38, &nb, 2) || nb < 127 || nb > PEER_BONES_MAX) return;
    static uint8_t own[PEER_BONES_MAX * 0x60];
    if (!rd(loc, own, (size_t)nb * 0x60)) return;
    if (!p->mapped) {   // Link's bones in the copy's skeleton by name, for every copy (hp15: a Link copy got a character's model)
        {
            int found = game_skeleton_map(sk, p->map);
            float ty = 0;
            if (p->map[1] >= 0) memcpy(&ty, own + p->map[1] * 0x60 + 0x54, 4);
            p->hip_scale = ty > 0.2f && ty < 3 ? ty / 0.977f : 1;
            p->mapped = p->chr[0] ? 2 : 1;   // Link: his translations as sent; a character: her own lengths
            rt_log("peer: player %d's %s copy: %d of Link's 127 bones in its %u, hip scale %.3f", peer_id(k), p->chr, found, nb, p->hip_scale);
        }
    }
    uint32_t nxt = (__atomic_load_n(&g_pa_cur[k], __ATOMIC_RELAXED) + 1u) % 3u;
    uint8_t *e = g_pa_pose[k][nxt].data;
    memcpy(e, own, (size_t)nb * 0x60);   // its own entries first: Root, Weapon_Root, its own extra bones, the flags' other bits
    for (int i = 1; i < 126; i++) {
        int j = p->map[i];
        if (j < 1 || j >= nb) continue;
        uint8_t *d = e + j * 0x60;
        uint32_t fl;
        memcpy(&fl, d, 4);
        fl &= ~0x0f000000u;   // "is identity" hints (Fable's read of the world calc 0x2840528): not true for a pose from outside
        memcpy(d, &fl, 4);
        float r[9], sc[4] = {1, 1, 1, 0}, col[4];
        quat_to_rot9(skel[i], r);
        memcpy(d + 0x10, sc, 16);
        for (int c = 0; c < 3; c++) col[0] = r[c], col[1] = r[3 + c], col[2] = r[6 + c], col[3] = 0, memcpy(d + 0x20 + 0x10 * c, col, 16);
        if (p->mapped == 1) memcpy(d + 0x50, &skel[i][4], 12);   // Link: his translations (incl. the hip under Root)
        else if (i == 1) {   // a character keeps her own bone lengths; only the hip moves, scaled to her size (crouch, jump)
            float t[3] = {skel[1][4] * p->hip_scale, skel[1][5] * p->hip_scale, skel[1][6] * p->hip_scale};
            memcpy(d + 0x50, t, 12);
        }
    }
    g_pa_pose[k][nxt].nb = nb;
    __atomic_store_n(&g_pa_cur[k], nxt, __ATOMIC_RELEASE);
    static int palm = -1, wrist = -1;   // the knuckle in the middle of the palm; the wrist when the character has none
    for (int i = 0; wrist < 0 && i < 127; i++) if (!strcmp(kLinkBones[i], "Finger_C_1_R")) palm = i;
    for (int i = 0; wrist < 0 && i < 127; i++) if (!strcmp(kLinkBones[i], "Wrist_R")) wrist = i;
    __atomic_store_n(&g_pa_hand_bone[k], palm >= 0 && p->map[palm] > 0 ? p->map[palm] : wrist >= 0 && p->map[wrist] > 0 ? p->map[wrist] : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pa_m[k], model, __ATOMIC_RELEASE);
}

// The live area around every player (Saito 2026-11-29: "keep a live area around every player and simulated for every player";
// Fable's static read): the engine's six load-position centres, holder = [[main+0x3ad7450]] + 8; slot 0 is this game's Link,
// slot 1 special-cased, 2..5 unused by the game (cp4: NaN throughout). Remote player k gets slot 2 + k through the holder's own
// setPos main+0x1f35ba0(holder, &pos, slot) every frame and clear main+0x1f35c28(holder, slot) when they leave or are out of
// the world. Read by the PreActor cell update 0x3bd860, the PreActor per-record update 0x59f3e0 and the delete judge 0x634680.
static uint64_t centre_holder(void) {
    uint64_t hp = 0, h = 0, vt = 0;
    if (!rd64(kMain + 0x3ad7450, &hp) || !plausible(hp) || !rd64(hp, &h) || !plausible(h) || !rd64(h + 8, &vt) || vt != kMain + 0x36cce88) return 0;
    return h + 8;
}
static void centre_set(Cpu *c, int slot, const float pos[3]) {
    static float at[3];
    uint64_t h = centre_holder();
    if (!h) return;
    memcpy(at, pos, sizeof at);
    rt_call(c, 0x7001f35ba0ull, 3, h, (uint64_t)(uintptr_t)at, (uint64_t)slot);
}
static void centre_clear(Cpu *c, int slot) {
    uint64_t h = centre_holder();
    if (h) rt_call(c, 0x7001f35c28ull, 2, h, (uint64_t)slot);
}
// Whether player k's live area centre may be in the engine now (teleport / shrine hang, 2026-12-04): only while this game is on
// the overworld (its ground manager's scene MainField, coop_ground.inc g_my_field 1 or 2) and that player says it is too (their
// "f" line, coop.c field_line). A player in a shrine or a cave map, or one not heard from lately, has coordinates of another map;
// and this game's own fade or loading screen (scene '') unloads everything. The engine's delete judge 0x634680 reads the centres.
// Correction 2026-12-05: the centres were not what kept cave entries (Cave_*, Well_*) in "leaving" (state 7) for good; they only
// decide how many caves are alive. The engine's cave environment-mask ring holds 32, and a cave past 32 can never be deleted, so
// UnloadBanc's SeqExecuteDeleteAllActor (update 0xea8aec) waited forever (fixed in recomp/patches-v143.d/coop.txt, "Cave / well
// environment-mask ring"). These rules stay: a centre with another map's coordinates is wrong on its own.
static int centre_allowed(int k, double t) {
    if (__atomic_load_n(&g_my_field, __ATOMIC_RELAXED) <= 0) return 0;
    int pid = peer_id(k), f = 0;
    plat_mutex_lock(&g_lock);
    if (pid >= 0 && pid < COOP_PLAYERS && g_peer_field[pid].at && t - g_peer_field[pid].at < MAP_KNOWN_S) f = g_peer_field[pid].field;
    plat_mutex_unlock(&g_lock);
    return f > 0;
}
static int g_centre_on[PEER_N];
static void centre_off(Cpu *c, int k, const char *why) {
    if (!g_centre_on[k]) return;
    centre_clear(c, 2 + k), g_centre_on[k] = 0;
    rt_log("peer: player %d: live area centre (slot %d) cleared (%s)", peer_id(k), 2 + k, why);
}

// One weapon / shield / bow by actor name (+ fused object) through the game's weapon equip 0xaf100c (peer_weapons' call).
static int peer_weapon_one(Cpu *c, uint64_t eu, int slot, const char *spec, int state) {
    typedef struct { const char *p; uint32_t cap; char buf[68]; } PeerStr;
    static PeerStr nm, mt;
    char name[64], mat[64] = "";
    snprintf(name, sizeof name, "%s", spec);
    char *plus = strchr(name, '+');
    if (plus) snprintf(mat, sizeof mat, "%s", plus + 1), *plus = 0;
    snprintf(nm.buf, sizeof nm.buf, "%s", name), nm.p = nm.buf, nm.cap = 0x40;
    snprintf(mt.buf, sizeof mt.buf, "%s", mat), mt.p = mt.buf, mt.cap = 0x40;
    uint32_t fuse = mat[0] ? 0x17u : 0xffffffffu;
    uint64_t sp = c->sp, base = (sp - 128) & ~15ull;
    uint64_t st[6] = {0, 0, 0, fuse, 0, slot == 7 ? 0xffffffffull : 0};
    memcpy((void *)(uintptr_t)base, st, sizeof st);
    c->sp = base;
    // w3 = the piece's first EquipmentState (Fable: stored at eu+0x43a8+slot*8+4, applied by 0x4f3834): 1 drawn, 2 sheathed
    uint64_t r = rt_call(c, kWeaponEquip, 8, eu, (uint64_t)slot, (uint64_t)(uintptr_t)&nm, (uint64_t)(state == 1 ? 1 : 2), (uint64_t)0x18, (uint64_t)fuse,
                         (uint64_t)(uintptr_t)&mt, (uint64_t)1);
    c->sp = sp;
    return (int)(r & 1);
}

// "i f" (coop.c fused_died): the remote player's fused part triggered in their game: the same death request on the copy's own fused
// part, deterministically the part linked from the copy's piece (dynamic slot 0 weapon / 4 shield, its equipment component +0xb0),
// its no-death bit lifted first (TASK-057's guard, if set). Its own AI then sets it off the vanilla way (smoke, flash, blast ...).
static uint64_t actor_eu(uint64_t a);
static void peer_fused_bursts(Cpu *c) {
    plat_mutex_lock(&g_lock);
    int n = g_nfburst;
    typeof(g_fburst) q;
    memcpy(q, g_fburst, sizeof q), g_nfburst = 0;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++) {
        int k = peer_slot(q[i].author);
        if (k < 0 || !g_pa[k].actor || !actor_ref_valid(&g_pa[k].ref)) continue;
        uint64_t part = weapon_fused_part(eu_dyn_piece(actor_eu(g_pa[k].actor), q[i].slot ? 4 : 0)), comps = 0, life = 0;
        if (!part || !rd64(part + 0x228, &comps) || !plausible(comps) || !rd64(comps + LIFE_COMP_AT, &life) || !plausible(life)) {
            rt_log("peer: player %d's fused %s triggered, but the copy's %s has no fused part", q[i].author, q[i].name, q[i].slot ? "shield" : "weapon");
            continue;
        }
        uint16_t f = 0;
        if (rd(life + LIFE_NO_DEATH_AT, &f, 2) && (f & 0x80)) f &= ~0x80, wr(life + LIFE_NO_DEATH_AT, &f, 2);
        rt_call(c, DEATH_REQUEST, 4, life, (uint64_t)q[i].reason, (uint64_t)0, (uint64_t)0);
        rt_log("peer: player %d's fused %s triggered (reason %d): the copy's set off too", q[i].author, q[i].name, q[i].reason);
    }
}

// ---- Zonai battery sync (visual belt cells + lockout/overcharge flags + optional Shared Co-op Battery Pool).
// Verified EnergyGaugeMgr offsets (TOTK 1.4.3 main_0078.c:f_700067a284, main_0284.c:f_7001fa50d4; c->x[20] at HOST_BATTERY 0x67a370):
//   +0x50 u8 bit 0: isEmptyLockout (x21 |= 0x08)
//   +0x54 float:    currentEnergy (s8)
//   +0x58 float:    extraEnergy (yellow Zonai Charge)
//   +0x70 float:    infiniteEnergyTimer (Large Zonai Charge buff; > 0 sets x21 |= 0x40)
//   +0xd4 float:    pending frame drain accumulator
//   +0xe8 u8 bit 3: isInfiniteEnergy (x21 |= 0x04)
static PlatMutex g_batt_lock = PLAT_MUTEX_INIT;
static CoopBatteryState g_batt_own_ext;
static double g_batt_own_at;
static uint64_t g_batt_actor[PEER_N];                  // atomic load/store (cleared on every peer teardown)
static CoopBatteryState g_batt_remote_ext[PEER_N];     // under g_batt_lock
// Shared Co-op Battery Pool state (under g_batt_lock, active when TOTK_COOP_BATTERY_MODE == "shared")
static struct {
    int have_pool;
    CoopBatteryState pool;
    float pending_drain;     // ref: accumulated peer drain deltas to subtract from EnergyGaugeMgr
    float pending_refill;    // ref: accumulated peer refill deltas (Zonai Charge)
    float pending_extra;     // ref: accumulated peer yellow extraEnergy additions
    float pending_inf;       // ref: max Large Zonai Charge timer from peers
    float last_local_amt;    // non-ref: last EnergyGaugeMgr amount to compute local drain delta
    float last_local_extra;
    float last_local_inf;
    int have_last_local;
    double last_send;
    char out[512];
    size_t nout;
} g_batt_shared;

static int battery_shared_mode(void) {
    const char *e = cfg_get("TOTK_COOP_BATTERY_MODE");
    return e && !strcmp(e, "shared");
}
void coop_battery_reset(void) {
    plat_mutex_lock(&g_batt_lock);
    memset(&g_batt_shared, 0, sizeof g_batt_shared);
    memset(g_batt_remote_ext, 0, sizeof g_batt_remote_ext);
    plat_mutex_unlock(&g_batt_lock);
}
void coop_battery_set_remote_ext(int k, const CoopBatteryState *st) {
    if (k < 0 || k >= PEER_N || !st) return;
    plat_mutex_lock(&g_batt_lock);
    g_batt_remote_ext[k] = *st;
    plat_mutex_unlock(&g_batt_lock);
}
int coop_battery_own_ext(CoopBatteryState *out) {
    if (!out) return 0;
    plat_mutex_lock(&g_batt_lock);
    int ok = g_batt_own_at > 0 && now_s() - g_batt_own_at <= 2.0 && g_batt_own_ext.capacity > 0;
    if (ok) *out = g_batt_own_ext;
    else memset(out, 0, sizeof *out);
    plat_mutex_unlock(&g_batt_lock);
    return ok;
}
size_t coop_battery_lines(char *out, size_t cap, int my_id, int is_ref) {
    if (!battery_shared_mode()) return 0;
    size_t n = 0;
    double t = now_s();
    plat_mutex_lock(&g_batt_lock);
    if (is_ref && g_batt_own_at > 0 && t - g_batt_own_at <= 2.0 && g_batt_own_ext.capacity > 0 && t - g_batt_shared.last_send >= 0.066) {
        g_batt_shared.last_send = t;
        int k = snprintf(out, cap, "k s %.2f %.2f %.2f %.2f %u %d\n",
                         g_batt_own_ext.amount, g_batt_own_ext.capacity, g_batt_own_ext.extra,
                         g_batt_own_ext.inf_timer, g_batt_own_ext.flags, my_id);
        if (k > 0 && (size_t)k < cap) n = (size_t)k;
    }
    if (g_batt_shared.nout && n + g_batt_shared.nout < cap) {
        memcpy(out + n, g_batt_shared.out, g_batt_shared.nout);
        n += g_batt_shared.nout;
        g_batt_shared.nout = 0;
    }
    plat_mutex_unlock(&g_batt_lock);
    return n;
}
void coop_battery_line(const char *line, int my_id, int is_ref) {
    if (!line || line[0] != 'k' || line[1] != ' ' || !line[2] || line[3] != ' ' || !battery_shared_mode()) return;
    int sender = -1;
    if (line[2] == 's') {
        CoopBatteryState st;
        unsigned fl = 0;
        if (sscanf(line + 4, "%f %f %f %f %u %d", &st.amount, &st.capacity, &st.extra, &st.inf_timer, &fl, &sender) == 6 &&
            sender != my_id && !is_ref && 
            st.capacity > 0 && st.capacity <= 1e6f && st.amount >= 0 && st.amount <= 1e6f && st.extra >= 0 && st.extra <= 1e6f && st.inf_timer >= 0 && st.inf_timer <= 1e4f) {
            st.flags = fl;
            plat_mutex_lock(&g_batt_lock);
            g_batt_shared.pool = st;
            g_batt_shared.have_pool = 1;
            plat_mutex_unlock(&g_batt_lock);
        }
    } else if (line[2] == 'd' && is_ref) {
        float dr = 0, rf = 0, ex = 0, inf = 0;
        if (sscanf(line + 4, "%f %f %f %f %d", &dr, &rf, &ex, &inf, &sender) == 5 &&
            sender != my_id) {
            plat_mutex_lock(&g_batt_lock);
            if (dr > 0 && dr < 24000.0f) g_batt_shared.pending_drain = fminf(g_batt_shared.pending_drain + dr, 1e6f);
            if (rf > 0 && rf < 24000.0f) g_batt_shared.pending_refill = fminf(g_batt_shared.pending_refill + rf, 1e6f);
            if (ex > 0 && ex < 24000.0f) g_batt_shared.pending_extra = fminf(g_batt_shared.pending_extra + ex, 1e6f);
            if (inf > g_batt_shared.pending_inf && inf < 120.0f) g_batt_shared.pending_inf = inf;
            plat_mutex_unlock(&g_batt_lock);
        }
    }
}
static uint64_t eu_static_actor(uint64_t eu, int idx) {
    uint64_t e = eu + 0xe0 + 0x18 * (uint64_t)idx, holder = 0, a = 0;
    uint32_t id = 0, hid = 1;
    if (!rd64(e + 8, &holder) || !plausible(holder) || !rd(e + 0x10, &id, 4) || !rd(holder + 0x48, &hid, 4) || id != hid ||
        !rd64(holder + 0x40, &a) || !plausible(a)) return 0;
    return a;
}
static uint64_t actor_eu(uint64_t a) {
    uint64_t comps = 0, eu = 0;
    return a && rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x230, &eu) && plausible(eu) ? eu : 0;
}
// TASK-131 (Saito 2026-12-02: the other player's figure's shield and bow could be picked up, a free copy): the figure's pieces are
// real weapon actors (peer_weapon_one, the game's equip call), so the game offers them like any item. A piece the figure wears, or its
// fused part, is never loot here: (1) one of its dynamic slots 0 weapon / 3 bow / 4 shield (eu_dyn_piece) or that piece's fused part;
// (2) any piece whose equipment component c = [a+0x228]+0x208 names the figure as its owner (link at c+0x20, the game's getter
// 0x2fb468 reads it; coop/re/fuse/report.md), a piece no longer in a slot included; (3) a fused part (attachment state 4) whose weapon
// is such a piece. Called from the pick-up and fuse-request hooks (any thread: plain reads only).
// TASK-131: 1 = the actor is one of the other players' figures (coop_hooks.c host_pouch_player_sync, the game thread; plain reads).
int coop_is_figure(uint64_t actor) {
    for (int k = 0; actor && k < PEER_N; k++)
        if (__atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED) == actor) return 1;
    return 0;
}
static uint64_t piece_owner(uint64_t a) {
    uint64_t comps = 0, ec = 0;
    return a && rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x208, &ec) && plausible(ec) ? link_actor(ec + 0x20) : 0;
}
// TASK-174 (a player took the other's weapon out of the figure's hand): every piece a figure has worn and its fused part, by the
// engine's own identity (ActorRef: the same actor while its id matches; a new actor at a reused address is not one of them). A piece
// left over after a swap, or after the figure itself went (a death, a load, out of range), lost the slot and maybe the owner link the
// checks below rely on; it stays no loot while it lives.
enum { PIECES_MAX = 128 };
static ActorRef g_pieces[PIECES_MAX];   // game thread writes; the hooks read (plain reads)
static int g_npieces_next;
static void piece_note(uint64_t a) {
    if (!a) return;
    for (int i = 0; i < PIECES_MAX; i++)
        if (g_pieces[i].actor == a && actor_ref_valid(&g_pieces[i])) return;
    actor_ref_set(&g_pieces[g_npieces_next], a), g_npieces_next = (g_npieces_next + 1) % PIECES_MAX;
}
static int piece_known(uint64_t a) {
    for (int i = 0; a && i < PIECES_MAX; i++)
        if (g_pieces[i].actor == a && actor_ref_valid(&g_pieces[i])) return 1;
    return 0;
}
// A figure's weapon, shield and bow that left its slots: the game drops the link and leaves the actor standing. Read after every
// change, for each figure slot, also with no figure (it took its pieces along, or left them). Game thread.
static PieceWatch g_pieces_of[PEER_N];
static void piece_delete(Cpu *c, int k, const ActorRef *r) {
    if (!actor_ref_valid(r)) return;   // the game deleted it itself; the address may be somebody else's now
    uint64_t part = weapon_fused_part(r->actor);
    if (part) actor_delete(c, part);
    if (actor_delete(c, r->actor)) rt_log("peer: player %d: a piece it no longer wears (0x%llx) removed", peer_id(k), (unsigned long long)r->actor);
}
// What a figure holds hits nothing here but this game's Link (coop.c coop_hit_refused): a device on its weapon runs in its player's game too.
static uint64_t g_figure_gear[PEER_N * 6];   // each figure's weapon, shield and bow and what is fused to them; written each frame, read without a lock
static int figure_gear_attacks(uint64_t att) {
    for (int i = 0; att && i < PEER_N * 6; i++) if (__atomic_load_n(&g_figure_gear[i], __ATOMIC_RELAXED) == att) return 1;
    return 0;
}
static void peer_pieces_tick(Cpu *c, int k, double t) {
    static const int dyn[3] = {0, 4, 3};
    uint64_t eu = g_pa[k].actor && actor_ref_valid(&g_pa[k].ref) ? actor_eu(g_pa[k].actor) : 0;
    ActorRef cur[3], old;
    for (int s = 0; s < 3; s++) {
        uint64_t piece = eu ? eu_dyn_piece(eu, dyn[s]) : 0;
        actor_ref_set(&cur[s], piece);
        __atomic_store_n(&g_figure_gear[k * 6 + s * 2], piece, __ATOMIC_RELAXED);
        __atomic_store_n(&g_figure_gear[k * 6 + s * 2 + 1], piece ? weapon_fused_part(piece) : 0, __ATOMIC_RELAXED);
    }
    if (rule_pieces_seen(&g_pieces_of[k], cur, t, &old)) piece_delete(c, k, &old);
    while (rule_piece_due(&g_pieces_of[k], t, &old)) piece_delete(c, k, &old);
}
// a is somebody's or an item, not a loose thing of the world (coop_rules.h rule_not_loose). Equipment component [[a+0x228]+0x208],
// its state u32 +0x3d4 (1 drawn, 2 sheathed: coop_gear_dropped), its owner's link +0x20 (piece_owner). Game thread.
static int gear_not_loose(uint64_t a) {
    uint64_t comps = 0, ec = 0;
    uint32_t st = 0;
    GearState g = {.equip = -1, .fused = fused_attached(a), .item = own_item_slot(a) >= 0 || display_copy_slot(a) >= 0};
    if (rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x208, &ec) && plausible(ec) && rd(ec + 0x3d4, &st, 4)) {
        uint64_t owner = link_actor(ec + 0x20);
        g.equip = (int)st, g.owned = (owner && owner == player_actor()) || peer_gear(a);
    }
    return rule_not_loose(&g);
}
static int peer_gear(uint64_t a) {
    if (!a) return 0;
    if (piece_known(a)) return 1;   // TASK-174
    uint64_t owner = piece_owner(a), w = 0, comps = 0, att = 0;
    if (fused_attached(a) && rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + ATT_COMP_AT, &att) && plausible(att))
        w = link_actor(att + ATT_OWNER_LINK);
    uint64_t wowner = w ? piece_owner(w) : 0;
    for (int k = 0; k < PEER_N; k++) {
        uint64_t f = __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED);
        if (!f) continue;
        if (owner == f || (w && (wowner == f))) return 1;
        uint64_t eu = actor_eu(f);
        static const int dyn[3] = {0, 3, 4};
        for (int s = 0; eu && s < 3; s++) {
            uint64_t piece = eu_dyn_piece(eu, dyn[s]);
            if (piece && (piece == a || piece == w || weapon_fused_part(piece) == a)) return 1;
        }
    }
    return 0;
}
void coop_battery_values(Cpu *c) {
    uint64_t n8 = 0, n88 = 0, actor = 0, x19 = c->x[19], mgr = c->x[20];
    if (!rd64(x19 + 8, &n8) || !rd64(n8 + 8, &n88) || !rd64(n88 + 0x1f8, &actor) || !actor) return;
    uint64_t pl = player_actor(), pe = actor_eu(pl);
    if (pe && eu_static_actor(pe, 11) == actor) {
        float v8 = 0, v9 = 0, extra = 0, inf_t = 0, drain = 0;
        uint8_t b50 = 0, be8 = 0;
        memcpy(&v8, &c->v[8], 4), memcpy(&v9, &c->v[9], 4);
        if (plausible(mgr)) {
            rd(mgr + 0x58, &extra, 4);
            rd(mgr + 0x70, &inf_t, 4);
            rd(mgr + 0xd4, &drain, 4);
            rd(mgr + 0x50, &b50, 1);
            rd(mgr + 0xe8, &be8, 1);
            if (!isfinite(extra) || extra < 0) extra = 0;
            if (!isfinite(inf_t) || inf_t < 0) inf_t = 0;
            if (!isfinite(drain)) drain = 0;
        }
        uint32_t flags = ((b50 & 1u) ? 1u : 0u) | (((be8 & 8u) || inf_t > 1e-4f) ? 2u : 0u) | (drain > 1e-4f ? 4u : 0u);
        // Optional Shared Co-op Battery Pool (TOTK_COOP_BATTERY_MODE=shared)
        if (g_role && battery_shared_mode() && plausible(mgr)) {
            int is_ref = world_ref();
            plat_mutex_lock(&g_batt_lock);
            if (is_ref) {
                float p_dr = g_batt_shared.pending_drain, p_rf = g_batt_shared.pending_refill;
                float p_ex = g_batt_shared.pending_extra, p_inf = g_batt_shared.pending_inf;
                g_batt_shared.pending_drain = g_batt_shared.pending_refill = g_batt_shared.pending_extra = g_batt_shared.pending_inf = 0;
                plat_mutex_unlock(&g_batt_lock);
                if (p_dr > 0 || p_rf > 0 || p_ex > 0 || p_inf > 0) {
                    if (p_ex > 0) {
                        extra += p_ex;
                        if (extra > v9) extra = v9;
                        wr(mgr + 0x58, &extra, 4);
                    }
                    if (p_inf > inf_t) {
                        inf_t = p_inf;
                        wr(mgr + 0x70, &inf_t, 4);
                    }
                    if (p_rf > 0) {
                        v8 += p_rf;
                        if (v8 > v9) v8 = v9;
                    }
                    if (p_dr > 0 && !(be8 & 8u) && inf_t <= 1e-4f) {
                        if (extra >= p_dr) { extra -= p_dr, p_dr = 0; wr(mgr + 0x58, &extra, 4); }
                        else if (extra > 0) { p_dr -= extra, extra = 0; wr(mgr + 0x58, &extra, 4); }
                        v8 -= p_dr;
                        if (v8 <= 0) {
                            v8 = 0;
                            b50 |= 1u;
                            wr(mgr + 0x50, &b50, 1);
                        }
                    }
                    wr(mgr + 0x54, &v8, 4);
                    uint32_t u8;
                    memcpy(&u8, &v8, 4);
                    c->v[8] = (__uint128_t)u8;
                }
            } else {
                // Non-ref: measure local drain / Zonai Charge changes, transmit delta, and apply authoritative pool state
                float d_dr = 0, d_rf = 0, d_ex = 0, d_inf = 0;
                if (g_batt_shared.have_last_local) {
                    float diff = v8 - g_batt_shared.last_local_amt;
                    if (diff < -0.5f && diff > -5000.0f) d_dr = -diff;
                    else if (diff > 50.0f) d_rf = diff;
                    if (extra > g_batt_shared.last_local_extra + 5.0f) d_ex = extra - g_batt_shared.last_local_extra;
                    if (inf_t > g_batt_shared.last_local_inf + 0.5f) d_inf = inf_t;
                }
                if (d_dr > 0.5f || d_rf > 0 || d_ex > 0 || d_inf > 0) {
                    int n = snprintf(g_batt_shared.out + g_batt_shared.nout, sizeof g_batt_shared.out - g_batt_shared.nout,
                                     "k d %.2f %.2f %.2f %.2f %d\n", d_dr, d_rf, d_ex, d_inf, my_id());
                    if (n > 0 && g_batt_shared.nout + (size_t)n < sizeof g_batt_shared.out) g_batt_shared.nout += (size_t)n;
                }
                int have_pool = g_batt_shared.have_pool;
                CoopBatteryState pool = g_batt_shared.pool;
                plat_mutex_unlock(&g_batt_lock);
                if (have_pool && pool.capacity > 0) {
                    // Scale pool amount proportionally to local capacity if capacities differ, or apply directly
                    float target_amt = pool.amount;
                    if (target_amt > v9) target_amt = v9;
                    if (target_amt < 0) target_amt = 0;
                    v8 = target_amt;
                    extra = pool.extra;
                    inf_t = pool.inf_timer;
                    uint8_t nb50 = (uint8_t)((b50 & ~1u) | (pool.flags & 1u));
                    wr(mgr + 0x54, &v8, 4);
                    wr(mgr + 0x58, &extra, 4);
                    wr(mgr + 0x70, &inf_t, 4);
                    wr(mgr + 0x50, &nb50, 1);
                    uint32_t u8;
                    memcpy(&u8, &v8, 4);
                    c->v[8] = (__uint128_t)u8;
                    if (pool.flags & 1u) c->x[21] |= 0x08ull; else c->x[21] &= ~0x08ull;
                    if (pool.flags & 2u) c->x[21] |= 0x04ull; else c->x[21] &= ~0x04ull;
                }
                plat_mutex_lock(&g_batt_lock);
                g_batt_shared.last_local_amt = v8;
                g_batt_shared.last_local_extra = extra;
                g_batt_shared.last_local_inf = inf_t;
                g_batt_shared.have_last_local = 1;
                plat_mutex_unlock(&g_batt_lock);
            }
        }
        plat_mutex_lock(&g_batt_lock);
        g_batt_own_ext.amount = v8;
        g_batt_own_ext.capacity = v9;
        g_batt_own_ext.extra = extra;
        g_batt_own_ext.inf_timer = inf_t;
        g_batt_own_ext.flags = flags;
        g_batt_own_at = now_s();
        plat_mutex_unlock(&g_batt_lock);
        return;
    }
    for (int k = 0; k < PEER_N; k++) {
        if (__atomic_load_n(&g_batt_actor[k], __ATOMIC_ACQUIRE) != actor) continue;
        CoopBatteryState st;
        plat_mutex_lock(&g_batt_lock);
        st = g_batt_remote_ext[k];
        plat_mutex_unlock(&g_batt_lock);
        if (!(st.capacity > 0)) return;
        uint32_t a8, a9;
        float f8 = st.amount, f9 = st.capacity;
        memcpy(&a8, &f8, 4), memcpy(&a9, &f9, 4);
        c->v[8] = (__uint128_t)a8, c->v[9] = (__uint128_t)a9;
        // Override lockout (bit 3 = 0x08) and infinite/Large Zonai Charge (bit 2 = 0x04, bit 6 = 0x40) so local state never leaks onto peer belts!
        c->x[21] &= ~(0x04ull | 0x08ull | 0x40ull);
        if (st.flags & 1u) c->x[21] |= 0x08ull;
        if (st.flags & 2u) c->x[21] |= 0x04ull;
        if (st.inf_timer > 1e-4f) c->x[21] |= 0x40ull;
        return;
    }
}
static void horse_tick(Cpu *c, double t);
static void glider_tick(Cpu *c, double t);
static void glider_world(uint64_t model);
static int horse_carries(int k, uint64_t fig);
static void peer_actors_tick(Cpu *c, double t) {
    peer_fused_bursts(c);
    for (int k = 0; k < PEER_N; k++) peer_pieces_tick(c, k, t);
    horse_tick(c, t);   // TASK-139: this game's horse for the others, and theirs as display copies
    glider_tick(c, t);   // TASK-177: this game's open glider for the others, and theirs as copies
    static float skel[127][7];
    static char look[3][48], equip[200];
    int gst[6] = {0};
    float charge = 0, batt[2] = {0, 0};
    uint64_t pl = player_actor();
    float me[3] = {0};
    if (!pl || !rd(pl + POS_AT, me, 12)) {   // no Link: a fade, a loading screen, a death; the others' centres go too
        for (int k = 0; k < PEER_N; k++) centre_off(c, k, "this game has no Link");
        return;
    }
    for (int k = 0; k < PEER_N; k++) {
        PeerActor *p = &g_pa[k];
        float pos[3], rot[4];
        static char chr[32];
        int id = peer_id(k);
        int have = coop_player_actor(id, pos, rot, skel, look, equip, gst, &charge, chr, batt);
        CoopPeerExt ext;
        int have_ext = have && coop_player_ext(id, &ext);
        if (have && (p->actor || p->wslot) && strcmp(chr, p->chr)) {   // drawn as another character now: a new actor of that kind
            rt_log("peer: player %d is now drawn as %s: actor replaced", id, chr[0] ? chr : "Link");
            if (p->wslot) watch_cancel(c, &p->wslot);
            __atomic_store_n(&g_batt_actor[k], 0, __ATOMIC_RELEASE);
            if (p->actor) __atomic_store_n(&g_pa_m[k], 0, __ATOMIC_RELEASE), actor_delete(c, p->actor);
            memset(p, 0, sizeof *p);
        }
        if (have && !p->actor && !p->wslot) snprintf(p->chr, sizeof p->chr, "%s", chr);
        float d = have ? sqrtf((pos[0] - me[0]) * (pos[0] - me[0]) + (pos[1] - me[1]) * (pos[1] - me[1]) + (pos[2] - me[2]) * (pos[2] - me[2])) : 0;
        int want = have && d < PEER_RANGE_M;
        const char *cs = cfg_get("TOTK_PEER_CENTRES");
        int on_map = have && centre_allowed(k, t);
        if (on_map && !(cs && *cs == '0')) {
            if (!g_centre_on[k]) rt_log("peer: player %d: live area centre in slot %d", id, 2 + k);
            centre_set(c, 2 + k, pos), g_centre_on[k] = 1;
        } else
            centre_off(c, k, !have ? "gone" : !on_map ? "not both on the overworld" : "TOTK_PEER_CENTRES=0");
        if (p->actor && !actor_ref_valid(&p->ref)) {   // still there? (the engine's id check)
            rt_log("peer: player %d's actor 0x%llx is gone", id, (unsigned long long)p->actor);
            __atomic_store_n(&g_pa_m[k], 0, __ATOMIC_RELEASE);
            __atomic_store_n(&g_batt_actor[k], 0, __ATOMIC_RELEASE);
            uint64_t w = p->wslot;
            memset(p, 0, sizeof *p), p->wslot = w;
        }
        if (!want) {
            if (p->wslot) watch_cancel(c, &p->wslot);
            __atomic_store_n(&g_batt_actor[k], 0, __ATOMIC_RELEASE);
            if (p->actor) {
                rt_log("peer: player %d %s: actor 0x%llx deleted", id, have ? "out of range" : "gone", (unsigned long long)p->actor);
                __atomic_store_n(&g_pa_m[k], 0, __ATOMIC_RELEASE);
                actor_delete(c, p->actor);
                memset(p, 0, sizeof *p);
            }
            continue;
        }
        memcpy(p->pos, pos, sizeof pos);
        if (!p->actor) {   // asked for with a create watcher, taken by identity when it is created
            if (p->wslot) {
                uint64_t a = watch_poll(c, &p->wslot, kPeerActor);
                if (a && a != (uint64_t)-1) {
                    p->actor = a, actor_ref_set(&p->ref, a), p->spawn_fails = 0;
                    rt_log("peer: player %d -> actor 0x%llx (bound by its create watcher)", id, (unsigned long long)a);
                } else if (a == (uint64_t)-1) {
                    p->asked = 0;
                    if (p->chr[0] && ++p->spawn_fails >= 2) {
                        rt_log("peer: player %d: CoopPeer_%s pack missing here: falling back to Link", id, p->chr);
                        p->chr[0] = 0, p->spawn_fails = 0;
                    }
                } else if (t - p->asked > PEER_RESPAWN_S) {
                    watch_cancel(c, &p->wslot), p->asked = 0;
                    if (p->chr[0] && ++p->spawn_fails >= 2) {
                        rt_log("peer: player %d: CoopPeer_%s timed out twice: falling back to Link", id, p->chr);
                        p->chr[0] = 0, p->spawn_fails = 0;
                    } else rt_log("peer: player %d: our actor was not created in %.0f s: cancelled, asked again", id, PEER_RESPAWN_S);
                }
            } else if (!p->asked || t - p->asked > PEER_RESPAWN_S) {
                p->asked = t;
                char an[48];   // CoopPeer_<character> (build_coop_peer.py makes one per character built), else CoopPeer_link
                snprintf(an, sizeof an, "%s%s", p->chr[0] ? "CoopPeer_" : kPeerActor, p->chr);
                spawn_w(c, an, pos, &p->wslot);
            }
            if (!p->actor) continue;
        }
        float r9[9];
        quat_to_rot9(rot, r9);
        if (!horse_carries(k, p->actor) && !actor_set_transform(c, p->actor, pos, r9)) wr(p->actor + POS_AT, pos, 12), wr(p->actor + ROT_AT, r9, 36);
        uint64_t comps = 0, eu = 0;
        if (rd64(p->actor + 0x228, &comps) && plausible(comps) && rd64(comps + 0x230, &eu) && plausible(eu)) {
            if (!p->base_done && p->chr[0]) p->base_done = 1;   // a character: no Link hair/clothing layers (char_model.c hides them too)
            if (!p->base_done) {
                p->base_done = 1;
                int ok = peer_equip_one(c, eu, 15, "Armor_Default_Extra_00", 0xffffffffu) +
                         peer_equip_one(c, eu, 16, "Armor_Default_Extra_01", 0xffffffffu) +
                         peer_equip_one(c, eu, 19, "PlayerRaulHand", 0xffffffffu);
                rt_log("peer: player %d: base layers (hair, Rauru's arm): %d of 3", id, ok);
            }
            static const int wslot[3] = {0, 8, 7};   // weapon, shield, bow (0xaf100c's slots)
            char spec[3][64] = {"", "", ""};
            for (int s = 0, i = 0; s < 3; s++) {   // "<weapon>[+f]|<shield>[+f]|<bow>"
                size_t n = 0;
                while (equip[i] && equip[i] != '|') { if (n < 63) spec[s][n++] = equip[i]; i++; }
                spec[s][n] = 0;
                if (equip[i] == '|') i++;
            }
            static const int dyn[3] = {0, 4, 3};
            int want_st[3] = {gst[0], gst[2], gst[1]};
            for (int s = 0; s < 3; s++) {   // TASK-174: what the figure wears now is noted (what it no longer does goes: peer_pieces_tick)
                uint64_t cur = eu_dyn_piece(eu, dyn[s]);
                if (cur) piece_note(cur), piece_note(weapon_fused_part(cur));
            }
            for (int s = 0; s < 3; s++) {
                if (strcmp(spec[s], p->armed[s]) && spec[s][0]) {   // new or swapped (retry if equip returned 0!)
                    if (t < p->arm_retry_at[s]) continue;
                    int ok = peer_weapon_one(c, eu, wslot[s], spec[s], want_st[s]);
                    rt_log("peer: player %d armed with %s (slot %d, %s): %d", id, spec[s], wslot[s], want_st[s] == 1 ? "drawn" : "sheathed", ok);
                    if (ok) {
                        snprintf(p->armed[s], sizeof p->armed[s], "%s", spec[s]);
                        p->gst[s] = want_st[s] == 1 ? 1 : 2;
                        p->arm_retry_at[s] = 0;
                    } else {
                        p->arm_retry_at[s] = t + 0.75;   // retry cleanly once actor finishes init
                    }
                } else if (!spec[s][0] && p->armed[s][0] && equip[0]) {   // emptied (broken, put away)
                    uint64_t part = weapon_fused_part(eu_dyn_piece(eu, dyn[s]));
                    rt_call(c, 0x7001b70a04ull, 7, eu, (uint64_t)dyn[s], (uint64_t)0, (uint64_t)0, (uint64_t)0, (uint64_t)0, (uint64_t)1);
                    if (part) actor_delete(c, part);
                    rt_log("peer: player %d no longer has %s (dynamic slot %d removed)", id, p->armed[s], dyn[s]);
                    p->armed[s][0] = 0, p->gst[s] = 0, p->arm_retry_at[s] = 0;
                } else if (p->armed[s][0] && gst[3] && (want_st[s] == 1 || want_st[s] == 2)) {
                    uint32_t own = 0;
                    rd(eu + 0x3ec4 + 4 * (uint64_t)dyn[s], &own, 4);
                    int have = own == 4 ? 2 : (int)own;
                    double tn = now_s();
                    if ((have == 1 || have == 2) && want_st[s] != have && (want_st[s] != p->gst[s] || tn - p->gst_at[s] >= 0.5)) {
                        rt_call(c, 0x70004f59ecull, 3, eu, (uint64_t)dyn[s], (uint64_t)want_st[s]);
                        static int said;
                        if (said < 40) said++, rt_log("peer: player %d %s %s (its own state was %u)", id, want_st[s] == 1 ? "draws" : "sheathes", p->armed[s], own);
                        p->gst[s] = want_st[s], p->gst_at[s] = tn;
                    }
                }
            }
            if (p->armed[2][0] && gst[3]) {   // the bow: its charge (eu+0x3f00, fed to the bow's own animation) and the arrow
                float ch = gst[1] == 1 ? charge : 0;
                wr(eu + 0x3f00, &ch, 4);
                int want_n = gst[3] == 2 && gst[1] == 1;
                uint64_t shooter = 0;
                rd64(comps + 0x448, &shooter);
                int32_t ix = -1;
                rd(eu + 0x3efc, &ix, 4);
                p->nocked = ix >= 0;
                if (want_n != p->nocked) {
                    if (!plausible(shooter)) {
                        if (!p->shooter_said++) rt_log("peer: player %d: the copy has no Shooter component: no arrow on its string", id);
                    } else {
                        if (want_n) figure_plain_arrows(p->actor);
                        rt_call(c, want_n ? 0x7001b75888ull : 0x70006c54d0ull, 1, eu);
                        rd(eu + 0x3efc, &ix, 4);
                        static int said_n;
                        if (said_n < 20) said_n++, rt_log("peer: player %d: arrow %s (slot %d)", id, want_n ? "nocked" : "taken off", ix);
                    }
                    p->nocked = ix >= 0;
                }
            }
            for (int s = 0; s < 2; s++) {   // a Zonai device fused to the weapon / shield: on/off as theirs
                int want_z = gst[4 + s];
                if (p->armed[s][0] && gst[3] && want_z != p->zon[s]) {
                    static uint8_t on = 1;
                    if (want_z) rt_call(c, 0x7001b6f608ull, 3, eu, (uint64_t)(uintptr_t)&on, (uint64_t)dyn[s]);
                    else rt_call(c, 0x7001b6f674ull, 2, eu, (uint64_t)dyn[s]);
                    rt_log("peer: player %d's fused device on the %s switched %s", id, s ? "shield" : "weapon", want_z ? "on" : "off");
                    p->zon[s] = want_z;
                }
            }
            // the battery: worn when they have one (capacity sent), full state (cells + lockout + overcharge) swapped in by coop_battery_values
            int want_b = batt[1] > 0;
            if (want_b && !p->batt_on) {
                int ok = peer_equip_one(c, eu, 18, "Accessory_Battery", 0xffffffffu);
                rt_log("peer: player %d's battery on the copy (%.0f / %.0f energy): %d", id, batt[0], batt[1], ok);
                p->batt_on = 1;
            } else if (!want_b && p->batt_on && gst[3]) {
                rt_call(c, 0x7001b7c028ull, 3, eu, (uint64_t)11, (uint64_t)0);
                rt_log("peer: player %d has no battery: the copy's taken off", id);
                p->batt_on = 0;
            }
            CoopBatteryState rbst;
            if (have_ext && ext.batt.capacity > 0) rbst = ext.batt;
            else { memset(&rbst, 0, sizeof rbst); rbst.amount = batt[0], rbst.capacity = batt[1]; }
            coop_battery_set_remote_ext(k, &rbst);
            __atomic_store_n(&g_batt_actor[k], p->batt_on ? eu_static_actor(eu, 11) : 0, __ATOMIC_RELEASE);
            // Armour + ColorVariation dye (never on a character): head, upper, lower (slots 9, 10, 11)
            static const char *const empty_piece[3] = {"Armor_999_Head", "Armor_Default_Upper", "Armor_Default_Lower"};
            for (int s = 0; s < 3 && !p->chr[0] && equip[0]; s++) {
                const char *want = look[s][0] ? look[s] : empty_piece[s];
                uint32_t want_dye = (look[s][0] && have_ext && ext.dye[s]) ? ext.dye[s] : 0xffffffffu;
                if (!strcmp(want, p->worn[s]) && want_dye == p->worn_dye[s]) continue;
                int ok = peer_equip_one(c, eu, 9 + s, want, want_dye);
                if (look[s][0]) rt_log("peer: player %d wears %s (slot %d, dye %08x): %d", id, want, 9 + s, want_dye, ok);
                else rt_log("peer: player %d wears nothing in slot %d%s%s: the game's %s: %d", id, 9 + s, p->worn[s][0] ? ", took off " : "",
                            p->worn[s], want, ok);
                snprintf(p->worn[s], sizeof p->worn[s], "%s", want);
                p->worn_dye[s] = want_dye;
            }
        }
        if (!p->model) p->model = peer_model_of(p->actor);
        if (p->model) peer_pose_publish(k, p->model, skel);
    }
}

// The world-calc hook's part for the remote players' actors (job threads): reads the published triple-buffer slot atomically.
static void horse_world(uint64_t model);
static void peer_world_players(uint64_t model) {
    horse_world(model);   // TASK-139: the horse copies
    glider_world(model);   // TASK-177: the glider copies
    for (int k = 0; k < PEER_N; k++) {
        if (!model || __atomic_load_n(&g_pa_m[k], __ATOMIC_ACQUIRE) != model) continue;
        uint64_t a = 0, dst = pose_locals(model, &a);
        if (!dst) return;
        uint32_t slot = __atomic_load_n(&g_pa_cur[k], __ATOMIC_ACQUIRE) % 3u;
        const PeerPoseBuf *buf = &g_pa_pose[k][slot];
        uint32_t nb = buf->nb;
        if (nb < 127 || nb > PEER_BONES_MAX) return;
        wr(dst + 1 * 0x60, buf->data + 1 * 0x60, (size_t)(nb - 1) * 0x60);
        uint16_t f = 0;
        if (rd(a + 0x12, &f, 2)) f |= 0x100, wr(a + 0x12, &f, 2);
        return;
    }
}

// The right hand of each remote player's figure in the world, for the Ultrahand beam: read right after its world matrices are made (job
// threads; one writer per figure). The matrices: main+0x28408a0 (nn::g3d's skeleton calc) reads locals at [skel+0x18] (0x60 a bone) and
// writes worlds at [skel+0x20], 0x40 a bone: three axis columns and the translation at +0x30, the parent's already multiplied in. Far from
// the world's middle the update takes a grid point off the root first (main+0x24cc30: bit 7 of [unit+0x2fc] asks for it, bit 8 says it was
// done, the point is at [unit+0x2e0]); every reader adds it again, as main+0x24cc30 itself does for a model attached to a bone.
static struct { uint32_t seq; float at[3]; uint64_t ms; } g_pa_hand[PEER_N];
void coop_peer_world_done(uint64_t model) {
    for (int k = 0; k < PEER_N; k++) {
        if (!model || __atomic_load_n(&g_pa_m[k], __ATOMIC_ACQUIRE) != model) continue;
        int j = __atomic_load_n(&g_pa_hand_bone[k], __ATOMIC_ACQUIRE);
        uint64_t a = 0, sk = 0, res = 0, worlds = 0;
        uint16_t nb = 0, fl = 0;
        float at[3], grid[3];
        if (!pose_locals(model, &a) || !rd64(a + 0x110, &sk) || !rd64(sk, &res) || !rd(res + 0x38, &nb, 2) || j < 1 || j >= nb ||
            !rd64(sk + 0x20, &worlds) || !plausible(worlds) || !rd(worlds + (uint64_t)j * 0x40 + 0x30, at, 12) || !rd(a + 0x2fc, &fl, 2)) return;
        if (fl & 0x100) {
            if (!rd(a + 0x2e0, grid, 12)) return;
            for (int i = 0; i < 3; i++) at[i] += grid[i];
        }
        if (!isfinite(at[0] + at[1] + at[2])) return;
        __atomic_fetch_add(&g_pa_hand[k].seq, 1, __ATOMIC_ACQ_REL);
        for (int i = 0; i < 3; i++) __atomic_store(&g_pa_hand[k].at[i], &at[i], __ATOMIC_RELAXED);
        __atomic_store_n(&g_pa_hand[k].ms, plat_now_ms(), __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_pa_hand[k].seq, 1, __ATOMIC_ACQ_REL);
        return;
    }
}
int coop_peer_hand(int id, float at[3]) {   // any thread; 0: no figure of theirs drawn lately
    for (int k = 0; k < PEER_N; k++) {
        if (peer_id(k) != id) continue;
        for (int tries = 0; tries < 4; tries++) {
            uint32_t s0 = __atomic_load_n(&g_pa_hand[k].seq, __ATOMIC_ACQUIRE);
            for (int i = 0; i < 3; i++) __atomic_load(&g_pa_hand[k].at[i], &at[i], __ATOMIC_RELAXED);
            uint64_t ms = __atomic_load_n(&g_pa_hand[k].ms, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (!(s0 & 1) && s0 == __atomic_load_n(&g_pa_hand[k].seq, __ATOMIC_RELAXED)) return ms && plat_now_ms() - ms < 500;
        }
    }
    return 0;
}

// coop_player.c: Link's battery as last shown (amount, capacity in energy units); 0 none (no battery, or not shown for 2 s).
int coop_battery_own(float out[2]) {
    CoopBatteryState st;
    if (!coop_battery_own_ext(&st)) return 0;
    out[0] = st.amount, out[1] = st.capacity;
    return 1;
}



// ======== TASK-139 (Saito 2026-12-02): every player sees the others' horses, as display copies (horses stay each player's own).
// Shown: the horse a player rides, and their horse while it is out after they got off (the last one ridden while it exists, else
// the owned horse taken out of the stable): runs off, whistle-called, dies. Every horse on Horse_Link's 47-bone rig (normal and wild,
// giant, giant white, Epona, golden, royal white, spotted); stalhorse / Lord of the Mountain (other rigs) not yet. Silent.
// Static reads (coop/re/task139-rider, task139-horse; docs/notes/shown-horses.md):
// - riding: Link's Rider component R = [[player+0x228]+0x410], state u32 [R+0x38] == 1, the ridden actor = engine link at R+0x20
//   (the game's own test 0x619514);
// - the owned horse taken out: the OwnedHorse manager (system 21 of the module's list, cast as 0x89f9b0's callers do: vtable[0]
//   with the type 0xc1eb70()) keeps its link at mgr+0x98 (SelectorPlayerSchedulerMain 0xd3c324 resolves it with 0x1afbe4);
// - a horse: horse component hc = [[h+0x228]+0x2d0] (the game's test), ColorType [hc+0x20], FootType [hc+0x24], nature 0xb1eaa8(hc);
//   tack = EquipmentUser [[h+0x228]+0x230] links mane +0x188, reins +0x1a0, saddle +0x1b8;
// - the copy: CoopPeer_horse[_<type>] (build_coop_peer.py: the game's own display horse Animal_Horse_A[_<type>] without target
//   sensors, chemistry, navmesh, affiliation; PouchPlayer's LOD; the figures' capsule body), created with the look as the owned-horse
//   spawn 0x1fbdb90 passes it (blackboard EquipmentUser_Accessory1/2/3, OverwriteColorType/FootType/NatureType), placed every frame
//   and posed with the sender's 47 bone locals by the world-calc hook, as the figures are;
// - the rider: while they ride, their figure is bound to the copy's Saddle_Root by its ModelBind as the game binds Link (horse_bind),
//   and the copy's reins ends follow the figure's hands as the reins AI does on a ridden horse (horse_reins).
// The horse is sent with Link on the same clock (P line's 14th field). Every read is a fixed pointer path (no searches); the owned
// horse is asked twice a second; game calls that change state (bind, order, links) run on a change only.
#define HORSE_COMP_AT 0x2d0
// The reins' bind entries (coop/re/task139-reins, static read 2026-12-02): the reins' ModelBind [comps+0x18] in mode 5 (MultiBone,
// u32 [mb+0x1a0]) with u32 [mb+0x1a8] entries of 0xc0 at [mb+0x1b0]: 0 Reins_5_L -> horse Spine_2, 1 Reins_5_R -> Spine_2,
// 2 Reins_5_L -> rider Weapon_L, 3 Reins_5_R -> Weapon_R. Each entry starts with its parent link (data +8, id +0x10; id -1 = off) and
// caches the parent bone at u32 +0x50 (-1 = look up again). The reins AI (ExecuteHorseReinsUpdate 0x85edb4) switches 0/2 and 1/3 as
// the rider's hands take or let go of the reins (the rider's AS flags ReleaseReinsL/R).
static uint64_t reins_entries(uint64_t reins) {
    uint64_t comps = 0, mb = 0, E = 0;
    uint32_t mode = 0, n = 0;
    if (!reins || !rd64(reins + 0x228, &comps) || !plausible(comps) || !rd64(comps + 0x18, &mb) || !plausible(mb)) return 0;
    return rd(mb + 0x1a0, &mode, 4) && mode == 5 && rd(mb + 0x1a8, &n, 4) && n >= 4 && rd64(mb + 0x1b0, &E) && plausible(E) ? E : 0;
}
static uint64_t horse_comp(uint64_t a) {
    uint64_t comps = 0, hc = 0;
    return a && rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + HORSE_COMP_AT, &hc) && plausible(hc) ? hc : 0;
}
// An actor's body model ([[a+0x228]+8]+0x28, as peer_model_of) and its bone count; 0 none.
static uint64_t model_bones(uint64_t a, uint16_t *nb) {
    uint64_t comps = 0, mc = 0, m = 0, unit = 0, sk = 0, res = 0;
    *nb = 0;
    if (!a || !rd64(a + 0x228, &comps) || !plausible(comps) || !rd64(comps + 8, &mc) || !plausible(mc) || !rd64(mc + 0x28, &m) ||
        !plausible(m) || !pose_locals(m, &unit) || !rd64(unit + 0x110, &sk) || !rd64(sk, &res) || !plausible(res) || !rd(res + 0x38, nb, 2))
        return 0;
    return m;
}
static uint64_t rider_horse(uint64_t pl) {
    uint64_t comps = 0, r = 0;
    uint32_t st = 0;
    if (!pl || !rd64(pl + 0x228, &comps) || !plausible(comps) || !rd64(comps + 0x410, &r) || !plausible(r) || !rd(r + 0x38, &st, 4) || st != 1)
        return 0;
    return link_actor(r + 0x20);
}
static uint64_t owned_horse(Cpu *c, uint64_t *mgr_out) {
    uint64_t module = 0, scene = 0, list = 0, sys = 0, vt = 0, fn = 0;
    int32_t cnt = 0;
    *mgr_out = 0;
    if (!rd64(kMain + 0x3add238, &module) || !plausible(module) || !rd64(module + 0x1e8, &scene) || !plausible(scene) ||
        !rd(scene + 0x50, &cnt, 4) || cnt <= 0x15 || !rd64(scene + 0x58, &list) || !plausible(list) || !rd64(list + 0x15 * 8, &sys) ||
        !plausible(sys) || !rd64(sys, &vt) || !plausible(vt) || !rd64(vt, &fn) || !fn) return 0;
    uint64_t type = rt_call(c, 0x7000c1eb70ull, 0), mgr = rt_call(c, fn, 2, sys, type);
    if (!plausible(mgr)) return 0;
    *mgr_out = mgr;
    return link_actor(mgr + 0x98);
}

// Test switch TOTK_COOP_HORSE_TEST=<horse actor>[@<s>] (with TOTK_COOP_ECHO=1, one game): that horse is created 4 m east of Link
// <s> seconds (default 20) after the first tick, with saddle and reins, and taken as his own (not ridden), so the echo shows its
// copy without riding. TOTK_COOP_HORSE_RIDE=1 sends it as ridden (bind local identity, both hands on the reins): the echo figure
// gets bound to the copy's saddle and the copy's reins to its hands.
static uint64_t test_horse(Cpu *c, double t) {
    static ActorRef ref;
    static uint64_t ws;
    static double t0 = -1;
    static int done;
    const char *s = cfg_get("TOTK_COOP_HORSE_TEST");
    if (!s || !*s) return 0;
    if (t0 < 0) t0 = t;
    if (actor_ref_valid(&ref)) return ref.actor;
    char name[48];
    const char *at = strchr(s, '@');
    snprintf(name, sizeof name, "%.*s", at ? (int)(at - s) : (int)strlen(s), s);
    if (ws) {
        uint64_t a = watch_poll(c, &ws, name);
        if (a && a != (uint64_t)-1) actor_ref_set(&ref, a), rt_log("coop: horse test: %s created (0x%llx)", name, (unsigned long long)a);
        return ref.actor;
    }
    uint64_t pl = player_actor();
    float p[3];
    if (!done && t - t0 >= (at ? atof(at + 1) : 20) && pl && rd(pl + POS_AT, p, 12)) {
        done = 1, p[0] += 4;
        spawn_bb_str("EquipmentUser_Accessory2", "GameRomHorseReins_01");   // tacked, so the copy's saddle and reins get tested too
        spawn_bb_str("EquipmentUser_Accessory3", "GameRomHorseSaddle_01");
        spawn_w(c, name, p, &ws);
    }
    return 0;
}

static void my_horse_tick(Cpu *c, double t) {
    static ActorRef last, owned;
    static double owned_at;
    static uint64_t shown, mgr, said_h, nature_of;
    static int said_bones, nature;
    static uint8_t raw[HORSE_BONES * 0x60];
    uint64_t pl = player_actor(), h = rider_horse(pl), th = test_horse(c, t);
    int ridden = h && horse_comp(h);
    if (!ridden) h = 0;
    if (h && last.actor != h) actor_ref_set(&last, h);
    if (t - owned_at > 0.5) {   // the owned horse taken out (whistle-called, standing near), asked twice a second
        owned_at = t;
        uint64_t a = owned_horse(c, &mgr);
        if (a && horse_comp(a)) { if (owned.actor != a) actor_ref_set(&owned, a); }
        else memset(&owned, 0, sizeof owned);
    }
    // the first that is drawn (has its skeleton: a horse far off has none, run t139 c) of: the ridden one; the last ridden while it
    // exists (got off); the owned horse taken out; the test horse
    if (!h) {
        uint64_t cand[3] = {actor_ref_valid(&last) ? last.actor : 0, actor_ref_valid(&owned) ? owned.actor : 0, th};
        for (int i = 0; i < 3 && !h; i++) {
            uint16_t cn = 0;
            uint64_t cm = horse_comp(cand[i]) ? model_bones(cand[i], &cn) : 0;
            if (cm && cn == HORSE_BONES && pose_locals(cm, NULL)) h = cand[i];
        }
    }
    uint64_t hc = horse_comp(h), eu = actor_eu(h);
    uint16_t nb = 0;
    uint64_t m = hc ? model_bones(h, &nb) : 0, loc = m ? pose_locals(m, NULL) : 0;
    CoopHorseLook lk;
    memset(&lk, 0, sizeof lk);
    float pos[3], r9[9];
    if (!hc || !eu || !loc || nb != HORSE_BONES || !actor_name(h, lk.name) || !rd(h + POS_AT, pos, 12) || !rd(h + ROT_AT, r9, 36) ||
        !rd(loc, raw, sizeof raw)) {
        if (hc && m && nb != HORSE_BONES && said_bones++ < 3) rt_log("coop: horse 0x%llx has %u bones, not Horse_Link's %d: not shown to the others", (unsigned long long)h, nb, HORSE_BONES);
        else if (h && h != said_h)   // once per horse
            said_h = h, rt_log("coop: horse 0x%llx not sent (horse component 0x%llx, equipment 0x%llx, model 0x%llx, %u bones, locals 0x%llx)",
                               (unsigned long long)h, (unsigned long long)hc, (unsigned long long)eu, (unsigned long long)m, nb, (unsigned long long)loc);
        if (shown) rt_log("coop: no horse shown to the others any more"), shown = 0;
        coop_player_set_horse(NULL, NULL, NULL, NULL);
        return;
    }
    rd(hc + 0x20, &lk.color, 4), rd(hc + 0x24, &lk.foot, 4);
    if (h != nature_of) nature_of = h, nature = (int)(uint32_t)rt_call(c, 0x7000b1eaa8ull, 1, hc);   // a game call: once per horse
    lk.nature = nature;
    lk.ridden = ridden;
    { const char *tr = cfg_get("TOTK_COOP_HORSE_RIDE");   // test switch: the test horse sent as ridden, bind local = identity
      if (h == th && th && tr && *tr == '1') {
          static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
          lk.ridden = 1, lk.has_bind = 1, memcpy(lk.bind, ident, sizeof ident);
      } }
    if (ridden) {   // Link's ModelBind (comps+0x18): his local to the saddle bone (Rider update 0x467e30 refreshes it every frame)
        uint64_t comps = 0, mb = 0;
        lk.has_bind = rd64(pl + 0x228, &comps) && plausible(comps) && rd64(comps + 0x18, &mb) && plausible(mb) && rd(mb + 0x40, lk.bind, sizeof lk.bind);
    }
    static const uint32_t tack_at[3] = {0x188, 0x1a0, 0x1b8};   // mane, reins, saddle
    uint64_t reins = 0;
    for (int i = 0; i < 3; i++) {
        uint64_t a = link_actor(eu + tack_at[i]);
        if (!a || !actor_name(a, lk.tack[i])) lk.tack[i][0] = 0;
        if (i == 1) reins = a;
    }
    lk.hands = -1;
    if (lk.ridden) {   // which hands hold the reins: the reins' MultiBone bind entries 2/3 (Weapon_L/R) linked, as its AI set them
        uint64_t E = reins_entries(reins);
        uint32_t l = 0, r = 0;
        if (E && rd(E + 2 * 0xc0 + 0x10, &l, 4) && rd(E + 3 * 0xc0 + 0x10, &r, 4)) lk.hands = (l != 0xffffffffu) | (r != 0xffffffffu) << 1;
        const char *tr = cfg_get("TOTK_COOP_HORSE_RIDE");
        if (h == th && th && tr && *tr == '1') lk.hands = 3;   // the test ride: both hands on the reins
    }
    coop_player_set_horse(&lk, pos, r9, raw);
    static int last_ridden = -1;
    if (h != shown || ridden != last_ridden) {
        rt_log("coop: horse %s (0x%llx) shown to the others, %s: colour %d foot %d nature %d, mane '%s' reins '%s' saddle '%s'", lk.name,
               (unsigned long long)h, ridden ? "ridden" : h == owned.actor ? "the owned horse, not ridden" : h == th ? "the test horse" : "got off",
               lk.color, lk.foot, lk.nature, lk.tack[0], lk.tack[1], lk.tack[2]);
        shown = h, last_ridden = ridden;
    }
}

// ---- their horses as display copies
typedef struct {
    uint64_t actor, wslot, model;
    ActorRef ref;
    double asked;
    char key[256];   // the look the copy was made with (a new coat, or a piece of tack added or taken off: a new copy)
    int said_place;   // logged once: bit 0 how it is placed, bit 1 wrong bone count
    uint64_t reins_fig, reins_actor;   // the figure the copy's reins are bound to (calc order figure before reins registered), 0 none
    int reins_hands;
    uint64_t dep_horse;   // the copy registered as calculated before bound_fig (0x5b811c), 0 none
    uint64_t bound_fig;   // the figure bound to this copy's saddle (its ModelBind), 0 none
    struct { uint64_t a0, data; uint32_t id; uint8_t flag, pad[3]; } link;   // an engine link to the copy (0x1b0614's source)
    char tack[3][48];   // mane, reins, saddle on the copy now (a piece swapped: re-equipped, run t139 d: the game's own mane swap
                        // Horse_Link_Mane -> Horse_Link_Mane_Reduction, HorseTackParam.SwitchActorFileName)
} HorseCopy;
static HorseCopy g_ph[PEER_N];
static uint8_t g_ph_pose[PEER_N][3][HORSE_BONES * 0x60];   // 3-slot triple buffer
static uint32_t g_ph_cur[PEER_N];
static uint64_t g_ph_m[PEER_N];   // the copy's model the world-calc hook poses, 0 none

// The copy pack for a horse actor (build_coop_peer.py HORSES); NULL: not shown (another rig).
static const char *horse_pack(const char *n) {
    static const char *const special[][2] = {{"00L", "CoopPeer_horse_00L"}, {"01L", "CoopPeer_horse_01L"}, {"Epona", "CoopPeer_horse_Epona"},
                                             {"Gold", "CoopPeer_horse_Gold"}, {"Zelda", "CoopPeer_horse_Zelda"},
                                             {"SpPattern", "CoopPeer_horse_SpPattern"}};
    if (strncmp(n, "GameRomHorse", 12)) return NULL;
    const char *r = n + 12;
    for (size_t i = 0; i < sizeof special / sizeof *special; i++)
        if (!strcmp(r, special[i][0])) return special[i][1];
    if (!*r || (r[0] >= '0' && r[0] <= '9' && r[1] >= '0' && r[1] <= '9' && (!r[2] || (r[2] == 'S' && !r[3])))) return "CoopPeer_horse";
    return NULL;   // GameRomHorseBone*, Nushi, tack ...
}

// Bones from the network into the copy's own skeleton entries (its flags, scale 1, axes from q, translation), bone 0 (Root) left to
// the placement; published for the world-calc hook (as peer_pose_publish).
static void horse_publish(int k, uint64_t model, float (*bones)[7]) {
    uint64_t loc = pose_locals(model, NULL);
    uint32_t nxt = (__atomic_load_n(&g_ph_cur[k], __ATOMIC_RELAXED) + 1u) % 3u;
    uint8_t *e = g_ph_pose[k][nxt];
    if (!loc || !rd(loc, e, sizeof g_ph_pose[k][nxt])) return;
    for (int i = 1; i < HORSE_BONES; i++) {
        uint8_t *d = e + i * 0x60;
        uint32_t fl;
        memcpy(&fl, d, 4), fl &= ~0x0f000000u, memcpy(d, &fl, 4);
        float r[9], sc[4] = {1, 1, 1, 0}, col[4];
        quat_to_rot9(bones[i], r);
        memcpy(d + 0x10, sc, 16);
        for (int c = 0; c < 3; c++) col[0] = r[c], col[1] = r[3 + c], col[2] = r[6 + c], col[3] = 0, memcpy(d + 0x20 + 0x10 * c, col, 16);
        memcpy(d + 0x50, &bones[i][4], 12);
    }
    __atomic_store_n(&g_ph_cur[k], nxt, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ph_m[k], model, __ATOMIC_RELEASE);
}
// The rider on the copy's saddle (Saito 2026-12-02, run t139 j: placed on its own the figure floated against the copy): the figure's
// own ModelBind [[figure+0x228]+0x18] filled the way Rider::ride fills Link's (0x5033a8..0x503474): bind link mb+0x70 = the copy
// (0x1b0614(mb+0x70, &link, 0)), bone cache [mb+0x38] = -1, bone name "Saddle_Root" into the buffer [mb+0x88] (capacity [mb+0x90]),
// [mb+0x1a4] bit 0 set, local 3x4 mb+0x40 = the sender's (written every frame, as the Rider update does for Link). The engine's
// place function 0x257310 then puts the figure on the copy's saddle bone every frame, before physics (no set-transform while bound).
// Unbound with 0x954074(mb) + 0x9f7344(mb) (Rider::getOff, mode 1).
static uint64_t fig_mb(uint64_t fig) {
    uint64_t comps = 0, mb = 0;
    return fig && rd64(fig + 0x228, &comps) && plausible(comps) && rd64(comps + 0x18, &mb) && plausible(mb) ? mb : 0;
}
// Calc order: the place function only takes the bind when 0x24c6c4(mb, child, 3) returns the parent, which (in the calc stage) needs
// the child registered as depending on the parent (0x281168 / 0x2808f0). The game registers such pairs with 0x5b811c(mgr, first, then)
// on the dependency manager [main+0x3ad6d80] (the reins AI: rider before reins, 0x85f7d8) and removes them with 0xbaeb7c (0x2ae6cf4).
static uint64_t calc_dep_mgr(void) { uint64_t m = 0; return rd64(0x7003ad6d80ull, &m) && plausible(m) ? m : 0; }
// The copy's reins ends in the figure's hands, as the reins AI does on a ridden horse: held hand i (0 left, 1 right): entry i+2 linked
// to the figure (0x155ec(E, actor, 0)), entry i emptied (0x1b0614 from an empty link {id -1, +0x14 = 1}); let go: entry i back on the
// copy, entry i+2 empty; bone caches +0x50 reset. Calc order figure before reins (0x5b811c, as 0x85f7d8). The copy's own reins AI never
// touches the entries after its init (no Ridable on the copy), so they are written on a change and re-checked by id every tick.
static void reins_link(Cpu *c, uint64_t e, uint64_t actor) {
    struct { uint64_t vt, data; uint32_t id; uint8_t usable, pad[3]; } empty = {0, 0, 0xffffffffu, 1, {0}};
    if (actor) rt_call(c, 0x70000155ecull, 3, e, actor, (uint64_t)0);
    else rt_call(c, 0x70001b0614ull, 3, e, (uint64_t)(uintptr_t)&empty, (uint64_t)0);
    uint32_t neg = 0xffffffffu;
    wr(e + 0x50, &neg, 4);
}
static void horse_reins(Cpu *c, int k, uint64_t fig, int hands) {   // fig 0 / hands <= 0: both ends back on the copy
    HorseCopy *p = &g_ph[k];
    uint64_t ra = link_actor(actor_eu(p->actor) + 0x1a0), E = reins_entries(ra), dm = calc_dep_mgr();
    if (p->reins_fig && (p->reins_fig != fig || p->reins_actor != ra || !fig)) {   // order request off first
        if (dm && __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED) == p->reins_fig && p->reins_actor) rt_call(c, 0x7000baeb7cull, 3, dm, p->reins_fig, p->reins_actor);
        p->reins_fig = 0, p->reins_actor = 0;
    }
    if (!E) return;
    if (!fig || hands < 0) hands = 0;
    if (fig && hands && !p->reins_fig && dm) {
        rt_call(c, 0x70005b811cull, 3, dm, fig, ra);
        p->reins_fig = fig, p->reins_actor = ra;
    }
    uint32_t fid = 0, cid = 0;
    if (fig) rd(fig + 0x10, &fid, 4);
    rd(p->actor + 0x10, &cid, 4);
    for (int i = 0; i < 2; i++) {
        int held = hands >> i & 1;
        uint64_t ei = E + (uint64_t)i * 0xc0, ej = E + (uint64_t)(i + 2) * 0xc0;
        uint32_t ii = 0, ij = 0;
        rd(ei + 0x10, &ii, 4), rd(ej + 0x10, &ij, 4);
        if (held ? (ij == fid && ii == 0xffffffffu) : (ii == cid && ij == 0xffffffffu)) continue;
        reins_link(c, ej, held ? fig : 0);
        reins_link(c, ei, held ? 0 : p->actor);
    }
    if (hands != p->reins_hands)
        rt_log("peer: player %d's horse copy's reins: %s", peer_id(k), hands == 3 ? "both hands" : hands == 1 ? "left hand" : hands == 2 ? "right hand" : "on the horse");
    p->reins_hands = hands;
}
static void horse_unbind(Cpu *c, int k, const char *why) {
    HorseCopy *p = &g_ph[k];
    if (!p->bound_fig) return;
    horse_reins(c, k, 0, 0);
    uint64_t mb = fig_mb(p->bound_fig);
    if (mb && __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED) == p->bound_fig) {
        uint64_t dm = calc_dep_mgr();
        if (dm && p->dep_horse) rt_call(c, 0x7000baeb7cull, 3, dm, p->dep_horse, p->bound_fig);
        rt_call(c, 0x7000954074ull, 1, mb);
        rt_call(c, 0x70009f7344ull, 1, mb);
        uint64_t buf = 0;   // the name back to its unbound "Root" (as Link's reads while not riding), bone cache cleared
        uint32_t cap = 0, neg = 0xffffffffu;
        if (rd64(mb + 0x88, &buf) && buf >= mb && buf < mb + 0x200 && rd(mb + 0x90, &cap, 4) && cap > 5) wr(buf, "Root", 5);
        wr(mb + 0x38, &neg, 4);
    }
    rt_log("peer: player %d's figure off the horse copy's saddle (%s)", peer_id(k), why);
    p->bound_fig = 0, p->dep_horse = 0;
}
static void horse_bind(Cpu *c, int k, uint64_t fig, const float local[12]) {
    HorseCopy *p = &g_ph[k];
    uint64_t mb = fig_mb(fig);
    if (!mb) {
        static int said;
        if (!said++) rt_log("peer: player %d's figure has no ModelBind: not bound to the horse copy", peer_id(k));
        return;
    }
    if (p->bound_fig != fig) {
        memset(&p->link, 0, sizeof p->link);
        p->link.data = p->ref.data, p->link.id = p->ref.id;
        rt_call(c, 0x70001b0614ull, 3, mb + 0x70, (uint64_t)(uintptr_t)&p->link, (uint64_t)0);
        uint32_t neg = 0xffffffffu;
        wr(mb + 0x38, &neg, 4);
        static const char bone[] = "Saddle_Root";   // the horse's RidableParam Seats[0].SaddleBoneName (bone 3 of the rig)
        uint64_t buf = 0;
        uint32_t cap = 0;
        // The name is an inline string (pointer [mb+0x88] = mb+0x94, capacity u32 [mb+0x90] = 0x100, default "Root"): the buffer is only
        // 4-byte aligned, so it is checked against mb itself, not with plausible() (8-aligned; run t139 m).
        if (rd64(mb + 0x88, &buf) && buf >= mb && buf < mb + 0x200 && rd(mb + 0x90, &cap, 4) && cap > sizeof bone) wr(buf, bone, sizeof bone);
        uint8_t f = 0;
        if (rd(mb + 0x1a4, &f, 1)) f |= 1, wr(mb + 0x1a4, &f, 1);
        uint64_t dm = calc_dep_mgr();
        if (dm) rt_call(c, 0x70005b811cull, 3, dm, p->actor, fig);
        p->dep_horse = dm ? p->actor : 0;
        p->bound_fig = fig;
        rt_log("peer: player %d's figure on the horse copy's saddle%s", peer_id(k), dm ? "" : " (no calc order manager: it may not follow)");
    }
    wr(mb + 0x40, local, 48);   // the sender's local to the saddle, every frame (as the Rider update does for Link)
}
// For the figure loop: is player slot k's figure on its horse copy's saddle (not placed by set-transform then)?
static int horse_carries(int k, uint64_t fig) { return fig && g_ph[k].bound_fig == fig && g_ph[k].actor; }

static void horse_copy_drop(Cpu *c, int k, const char *why) {
    HorseCopy *p = &g_ph[k];
    horse_unbind(c, k, why);
    if (p->wslot) watch_cancel(c, &p->wslot);
    __atomic_store_n(&g_ph_m[k], 0, __ATOMIC_RELEASE);
    if (p->actor) {
        rt_log("peer: player %d's horse copy 0x%llx deleted (%s)", peer_id(k), (unsigned long long)p->actor, why);
        actor_delete(c, p->actor);
    }
    memset(p, 0, sizeof *p);
}
static void horse_tick(Cpu *c, double t) {
    my_horse_tick(c, t);
    static CoopHorseLook lk;
    static float bones[HORSE_BONES][7];
    float me[3], pos[3], rot[4];
    uint64_t pl = player_actor();
    if (!pl || !rd(pl + POS_AT, me, 12)) return;
    for (int k = 0; k < PEER_N; k++) {
        HorseCopy *p = &g_ph[k];
        int id = peer_id(k);
        int have = coop_player_horse(id, &lk, pos, rot, bones);
        const char *pack = have ? horse_pack(lk.name) : NULL;
        float dx = pos[0] - me[0], dy = pos[1] - me[1], dz = pos[2] - me[2];
        int want = pack && sqrtf(dx * dx + dy * dy + dz * dz) < PEER_RANGE_M;
        char key[256] = "";
        if (want) snprintf(key, sizeof key, "%s|%d|%d|%d|%d%d%d", pack, lk.color, lk.foot, lk.nature, !!lk.tack[0][0], !!lk.tack[1][0], !!lk.tack[2][0]);
        if (p->actor && !actor_ref_valid(&p->ref)) {
            rt_log("peer: player %d's horse copy 0x%llx is gone", id, (unsigned long long)p->actor);
            p->actor = 0, horse_copy_drop(c, k, "gone");
        }
        if ((p->actor || p->wslot) && (!want || strcmp(key, p->key))) horse_copy_drop(c, k, !want ? (have ? "out of range or not shown" : "no horse") : "new look");
        if (!want) continue;
        if (!p->actor) {
            if (p->wslot) {
                uint64_t a = watch_poll(c, &p->wslot, pack);
                if (a && a != (uint64_t)-1) {
                    p->actor = a, actor_ref_set(&p->ref, a);
                    rt_log("peer: player %d's horse %s -> copy 0x%llx (%s; mane '%s' reins '%s' saddle '%s')", id, lk.name, (unsigned long long)a,
                           key, p->tack[0], p->tack[1], p->tack[2]);
                } else if (a == (uint64_t)-1) p->asked = 0;
                else if (t - p->asked > PEER_RESPAWN_S) watch_cancel(c, &p->wslot), p->asked = 0;
            } else if (!p->asked || t - p->asked > PEER_RESPAWN_S) {
                p->asked = t;
                snprintf(p->key, sizeof p->key, "%s", key);
                memcpy(p->tack, lk.tack, sizeof p->tack);
                spawn_bb_str("EquipmentUser_Accessory1", lk.tack[0]);
                spawn_bb_str("EquipmentUser_Accessory2", lk.tack[1]);
                spawn_bb_str("EquipmentUser_Accessory3", lk.tack[2]);
                spawn_bb_s32("OverwriteColorType", lk.color);
                spawn_bb_s32("OverwriteFootType", lk.foot);
                spawn_bb_s32("OverwriteNatureType", lk.nature);
                spawn_w(c, pack, pos, &p->wslot);
            }
            if (!p->actor) continue;
        }
        float r9[9];
        quat_to_rot9(rot, r9);
        int placed = actor_set_transform(c, p->actor, pos, r9);
        if (!placed) wr(p->actor + POS_AT, pos, 12), wr(p->actor + ROT_AT, r9, 36);
        if (!(p->said_place & 1)) p->said_place |= 1, rt_log("peer: player %d's horse copy placed %s", id, placed ? "through its physics object" : "by its actor matrix only (no physics object)");
        for (int i = 0; i < 3; i++)   // a piece of tack swapped (same slots as the horse component's init: 0xf mane, 0x10 reins, 0x11 saddle)
            if (lk.tack[i][0] && strcmp(lk.tack[i], p->tack[i])) {
                uint64_t ceu = actor_eu(p->actor);
                int ok = ceu ? peer_equip_one(c, ceu, 0xf + i, lk.tack[i], 0xffffffffu) : 0;
                rt_log("peer: player %d's horse copy: %s %s -> %s: %d", id, i == 0 ? "mane" : i == 1 ? "reins" : "saddle", p->tack[i], lk.tack[i], ok);
                snprintf(p->tack[i], sizeof p->tack[i], "%s", lk.tack[i]);
            }
        uint16_t nb = 0;
        if (!p->model) {
            p->model = model_bones(p->actor, &nb);
            if (p->model && nb != HORSE_BONES) {
                if (!(p->said_place & 2)) p->said_place |= 2, rt_log("peer: player %d's horse copy has %u bones, not %d: not posed", id, nb, HORSE_BONES);
                p->model = 0;
            }
        }
        if (p->model) horse_publish(k, p->model, bones);
        uint64_t fig = __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED);
        if (lk.ridden && lk.has_bind && fig && p->model) horse_bind(c, k, fig, lk.bind), horse_reins(c, k, fig, lk.hands);
        else if (p->bound_fig) horse_unbind(c, k, lk.ridden ? "their figure changed" : "got off");
    }
}
// The world-calc hook's part for the horse copies (job threads), as peer_world_players.
static void horse_world(uint64_t model) {
    for (int k = 0; model && k < PEER_N; k++) {
        if (__atomic_load_n(&g_ph_m[k], __ATOMIC_ACQUIRE) != model) continue;
        uint64_t a = 0, dst = pose_locals(model, &a);
        if (!dst) return;
        const uint8_t *src = g_ph_pose[k][__atomic_load_n(&g_ph_cur[k], __ATOMIC_ACQUIRE) % 3u];
        wr(dst + 0x60, src + 0x60, (HORSE_BONES - 1) * 0x60);   // bone 0 (Root) is the placement's
        uint16_t f = 0;
        if (rd(a + 0x12, &f, 2)) f |= 0x100, wr(a + 0x12, &f, 2);
        return;
    }
}

// ======== TASK-177 (report 2026-12-07: "Paragliders are invisible to eachother"): the others' open gliders, as copies.
// The glider is its own actor, Parasail (Pack/Actor/Parasail.pack.zs), not one of Link's EquipmentUser slots: the game creates it
// when the glider opens and deletes it when it closes (probe 320e8313..c219baca: it exists only while gliding, 1.9 m above Link; no
// link to it from Link's actor or components). So it is caught where it is made: the create hook (coop_spawn.inc coop_actor_created,
// a worker thread) notes a Parasail whose creator is this game's Player (the copies here are made by us, creator none); the game
// thread binds it by identity (ActorRef). While it lives its transform and bones go out in the P line's 15th field (coop_player.c),
// on Link's clock. The others show a Parasail made by us at that place, posed with those bones by the world-calc hook (as the horse
// copies), deleted when the field stops.
// TASK-177: the glider (Parasail actor) a player has open, shown in the others' games as a copy (coop_peer.inc). Declared in
// coop_player.c and coop_peer.inc (coop_player.h is the core line's): keep both copies the same.
#ifndef GLIDER_BONES_MAX
#define GLIDER_BONES_MAX 32
// The game thread: this game's open glider (its transform, nb skeleton entries of 0x60 bytes); pos NULL: none open.
// bone / bind: its ModelBind to Link (the bone name and the 3x4 local, rows), "" / NULL: not bound.
void coop_player_set_glider(const float pos[3], const float rot9[9], const uint8_t *skel, int nb, const char *bone, const float bind[12]);
// Player k's open glider at the moment their figure is shown: place, rotation (x, y, z, w), bones (q + metres), bone count; bone
// and bind its ModelBind to their Link (bone "" when not sent). 0: none.
int coop_player_glider(int k, float pos[3], float rot[4], float skel[GLIDER_BONES_MAX][7], int *nb, char bone[32], float bind[12]);
#endif
typedef struct { uint64_t actor, wslot, model; ActorRef ref; double asked; int nb, said; uint64_t bound_fig, dep; uint32_t pat_logged; } GliderCopy;
static GliderCopy g_pg[PEER_N];
typedef struct { uint32_t nb; uint8_t data[GLIDER_BONES_MAX * 0x60]; } GliderPoseBuf;
static GliderPoseBuf g_pg_pose[PEER_N][3];
static uint32_t g_pg_cur[PEER_N];
static uint64_t g_pg_m[PEER_N];
static ActorRef g_glider;   // this game's open glider (game thread)
static volatile uint64_t g_glide_actor;   // who the glide node runs for while the glider is open (0 closed): coop_hooks.c, any thread
static volatile uint32_t g_glide_gen;     // counts opens
void coop_glide(uint64_t actor, int on) {
    __atomic_store_n(&g_glide_actor, on ? actor : 0, __ATOMIC_RELEASE);
    if (on) __atomic_add_fetch(&g_glide_gen, 1, __ATOMIC_RELEASE);
}
static int glider_is_copy(uint64_t a) {
    for (int k = 0; k < PEER_N; k++) if (a && g_pg[k].actor == a) return 1;
    return 0;
}
static int is_own_parasail(uint64_t a, const char *name, void *ctx) { (void)ctx; return !strcmp(name, "Parasail") && !glider_is_copy(a); }
static void my_glider_tick(double t) {
    (void)t;
    static uint64_t said;
    static uint8_t raw[GLIDER_BONES_MAX * 0x60];
    static uint32_t gen_seen;
    static int tries;
    uint64_t pl = player_actor(), on = __atomic_load_n(&g_glide_actor, __ATOMIC_ACQUIRE);
    uint32_t gen = __atomic_load_n(&g_glide_gen, __ATOMIC_ACQUIRE);
    if (!on || on != pl) memset(&g_glider, 0, sizeof g_glider);   // closed (or not Link's): nothing to send
    else {
        if (gen != gen_seen) gen_seen = gen, tries = 30, memset(&g_glider, 0, sizeof g_glider);   // a new open
        // the glider actor, looked up in the actor list once per open (it may appear a frame or two after the node's enter)
        if (!g_glider.actor && tries > 0) {
            tries--;
            uint64_t a = each_actor(is_own_parasail, NULL);
            if (a) actor_ref_set(&g_glider, a), rt_log("coop: glider open: 0x%llx", (unsigned long long)a);
            else if (!tries) rt_log("coop: glider open, but no Parasail actor in the list");
        }
    }
    uint16_t nb = 0;
    uint64_t g = actor_ref_valid(&g_glider) ? g_glider.actor : 0, m = g ? model_bones(g, &nb) : 0, loc = m ? pose_locals(m, NULL) : 0;
    float pos[3], r9[9];
    if (!g || !loc || nb == 0 || nb > GLIDER_BONES_MAX || !rd(g + POS_AT, pos, 12) || !rd(g + ROT_AT, r9, 36) || !rd(loc, raw, (size_t)nb * 0x60)) {
        if (g && g != said) said = g, rt_log("coop: glider 0x%llx not sent yet (model 0x%llx, %u bones, locals 0x%llx)", (unsigned long long)g,
                                             (unsigned long long)m, nb, (unsigned long long)loc);
        if (said && !on) said = 0, rt_log("coop: glider closed");
        coop_player_set_glider(NULL, NULL, NULL, 0, NULL, NULL);
        return;
    }
    // its ModelBind [[g+0x228]+0x18] (as the figures' and the reins'): the bone of Link it hangs from and the local to it
    uint64_t gmb = fig_mb(g), buf = 0, par = gmb ? link_actor(gmb + 0x70) : 0;
    uint32_t cap = 0, mode = 0;
    char bone[32] = "";
    float bind[12];
    int bound = par == pl && gmb && rd64(gmb + 0x88, &buf) && buf >= gmb && buf < gmb + 0x200 && rd(gmb + 0x90, &cap, 4) && cap > 1 &&
                rd(buf, bone, sizeof bone - 1) && bone[0] && rd(gmb + 0x40, bind, sizeof bind);
    bone[sizeof bone - 1] = 0;
    if (gmb) rd(gmb + 0x1a0, &mode, 4);
    if (g != said) {
        char pn[48] = "";
        actor_name(par, pn);
        said = g, rt_log("coop: glider 0x%llx shown to the others (%u bones; bind mode %u to %s 0x%llx, bone '%s'%s)", (unsigned long long)g, nb, mode,
                         pn[0] ? pn : "nothing", (unsigned long long)par, bone, bound ? "" : ": not sent, not bound to Link");
    }
    coop_player_set_glider(pos, r9, raw, nb, bound ? bone : NULL, bound ? bind : NULL);
}
// The copy hung from the figure as the game hangs Link's glider from Link: the copy's ModelBind (fig_mb) linked to the figure
// (0x1b0614(mb+0x70, &link, 0)), bone cache [mb+0x38] = -1, the bone name into its inline buffer, [mb+0x1a4] bit 0, the local mb+0x40
// every frame; calc order figure before copy (0x5b811c), as horse_bind does for the rider on the saddle.
static void glider_bind(Cpu *c, int k, uint64_t fig, const char *bone, const float local[12]) {
    GliderCopy *p = &g_pg[k];
    uint64_t mb = fig_mb(p->actor);
    if (!mb) { if (!(p->said & 4)) p->said |= 4, rt_log("peer: player %d's glider copy has no ModelBind: placed only", peer_id(k)); return; }
    if (p->bound_fig != fig) {
        struct { uint64_t a0, data; uint32_t id; uint8_t flag, pad[3]; } link;
        memset(&link, 0, sizeof link);
        link.data = g_pa[k].ref.data, link.id = g_pa[k].ref.id;
        rt_call(c, 0x70001b0614ull, 3, mb + 0x70, (uint64_t)(uintptr_t)&link, (uint64_t)0);
        uint32_t neg = 0xffffffffu, cap = 0;
        wr(mb + 0x38, &neg, 4);
        uint64_t buf = 0;
        size_t bl = strlen(bone) + 1;
        if (rd64(mb + 0x88, &buf) && buf >= mb && buf < mb + 0x200 && rd(mb + 0x90, &cap, 4) && cap > bl) wr(buf, bone, bl);
        uint8_t f = 0;
        if (rd(mb + 0x1a4, &f, 1)) f |= 1, wr(mb + 0x1a4, &f, 1);
        uint64_t dm = calc_dep_mgr();
        if (dm) rt_call(c, 0x70005b811cull, 3, dm, fig, p->actor);
        p->dep = dm ? fig : 0;
        p->bound_fig = fig;
        rt_log("peer: player %d's glider copy hung from their figure's %s%s", peer_id(k), bone, dm ? "" : " (no calc order manager)");
    }
    wr(mb + 0x40, local, 48);
}
static void glider_copy_drop(Cpu *c, int k, const char *why) {
    GliderCopy *p = &g_pg[k];
    { uint64_t dm = calc_dep_mgr();
      if (dm && p->dep && p->actor && __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED) == p->dep) rt_call(c, 0x7000baeb7cull, 3, dm, p->dep, p->actor); }
    if (p->wslot) watch_cancel(c, &p->wslot);
    __atomic_store_n(&g_pg_m[k], 0, __ATOMIC_RELEASE);
    if (p->actor) {
        rt_log("peer: player %d's glider copy 0x%llx deleted (%s)", peer_id(k), (unsigned long long)p->actor, why);
        actor_delete(c, p->actor);
    }
    memset(p, 0, sizeof *p);
}
static void glider_publish(int k, uint64_t model, int nb, float (*bones)[7]) {   // 3-slot triple buffer with embedded nb
    uint64_t loc = pose_locals(model, NULL);
    uint32_t nxt = (__atomic_load_n(&g_pg_cur[k], __ATOMIC_RELAXED) + 1u) % 3u;
    uint8_t *e = g_pg_pose[k][nxt].data;
    if (!loc || !rd(loc, e, (size_t)nb * 0x60)) return;
    for (int i = 1; i < nb; i++) {
        uint8_t *d = e + i * 0x60;
        uint32_t fl;
        memcpy(&fl, d, 4), fl &= ~0x0f000000u, memcpy(d, &fl, 4);
        float r[9], sc[4] = {1, 1, 1, 0}, col[4];
        quat_to_rot9(bones[i], r);
        memcpy(d + 0x10, sc, 16);
        for (int c = 0; c < 3; c++) col[0] = r[c], col[1] = r[3 + c], col[2] = r[6 + c], col[3] = 0, memcpy(d + 0x20 + 0x10 * c, col, 16);
        memcpy(d + 0x50, &bones[i][4], 12);
    }
    g_pg_pose[k][nxt].nb = (uint32_t)nb;
    __atomic_store_n(&g_pg_cur[k], nxt, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pg_m[k], model, __ATOMIC_RELEASE);
}
static void glider_tick(Cpu *c, double t) {
    my_glider_tick(t);
    static float bones[GLIDER_BONES_MAX][7];
    float me[3], pos[3], rot[4];
    uint64_t pl = player_actor();
    if (!pl || !rd(pl + POS_AT, me, 12)) return;
    for (int k = 0; k < PEER_N; k++) {
        GliderCopy *p = &g_pg[k];
        int id = peer_id(k), nb = 0;
        char bone[32] = "";
        float bind[12];
        int have = coop_player_glider(id, pos, rot, bones, &nb, bone, bind);
        float dx = pos[0] - me[0], dy = pos[1] - me[1], dz = pos[2] - me[2];
        int want = have && sqrtf(dx * dx + dy * dy + dz * dz) < PEER_RANGE_M;
        if (p->actor && !actor_ref_valid(&p->ref)) rt_log("peer: player %d's glider copy 0x%llx is gone", id, (unsigned long long)p->actor), p->actor = 0, glider_copy_drop(c, k, "gone");
        if ((p->actor || p->wslot) && !want) glider_copy_drop(c, k, have ? "out of range" : "closed");
        if (!want) continue;
        if (!p->actor) {
            if (p->wslot) {
                uint64_t a = watch_poll(c, &p->wslot, "Parasail");
                if (a && a != (uint64_t)-1) p->actor = a, actor_ref_set(&p->ref, a), rt_log("peer: player %d's glider -> copy 0x%llx", id, (unsigned long long)a);
                else if (a == (uint64_t)-1) p->asked = 0;
                else if (t - p->asked > PEER_RESPAWN_S) watch_cancel(c, &p->wslot), p->asked = 0;
            } else if (!p->asked || t - p->asked > PEER_RESPAWN_S) p->asked = t, spawn_w(c, "Parasail", pos, &p->wslot);
            if (!p->actor) continue;
        }
        {   // Diagnostic probe for Parasail fabric pattern sync (TOTK_COOP_PROBE_PARASAIL=1)
            CoopPeerExt ext;
            if (coop_player_ext(id, &ext) && ext.parasail_pattern && ext.parasail_pattern != p->pat_logged) {
                p->pat_logged = ext.parasail_pattern;
                static int probe_ps = -1;
                if (probe_ps < 0) { const char *e = getenv("TOTK_COOP_PROBE_PARASAIL"); probe_ps = e && atoi(e) > 0; }
                if (probe_ps) rt_log("coop: parasail probe: player %d pattern %08x on copy actor %#llx", id, ext.parasail_pattern, (unsigned long long)p->actor);
            }
        }
        uint64_t fig = __atomic_load_n(&g_pa[k].actor, __ATOMIC_RELAXED);
        if (bone[0] && fig) glider_bind(c, k, fig, bone, bind);   // hung from the figure: the engine places it
        else {
            float r9[9];
            quat_to_rot9(rot, r9);
            if (!actor_set_transform(c, p->actor, pos, r9)) wr(p->actor + POS_AT, pos, 12), wr(p->actor + ROT_AT, r9, 36);
        }
        uint16_t mnb = 0;
        if (!p->model) {
            p->model = model_bones(p->actor, &mnb);
            if (p->model && mnb != nb) {
                if (!(p->said & 2)) p->said |= 2, rt_log("peer: player %d's glider copy has %u bones, theirs %d: not posed", id, mnb, nb);
                p->model = 0;
            } else if (p->model) p->nb = nb;
            if (p->model && !(p->said & 1)) p->said |= 1, rt_log("peer: player %d's glider copy posed (%d bones)", id, nb);
        }
        if (p->model && nb == p->nb && pose_locals(p->model, NULL)) glider_publish(k, p->model, nb, bones);
    }
}
static void glider_world(uint64_t model) {   // the world-calc hook's part (job threads), triple-buffered with embedded nb
    for (int k = 0; model && k < PEER_N; k++) {
        if (__atomic_load_n(&g_pg_m[k], __ATOMIC_ACQUIRE) != model) continue;
        uint64_t a = 0, dst = pose_locals(model, &a);
        uint32_t slot = __atomic_load_n(&g_pg_cur[k], __ATOMIC_ACQUIRE) % 3u;
        const GliderPoseBuf *buf = &g_pg_pose[k][slot];
        uint32_t nb = buf->nb;
        if (!dst || nb < 2 || nb > GLIDER_BONES_MAX) return;
        wr(dst + 0x60, buf->data + 0x60, (size_t)(nb - 1) * 0x60);
        uint16_t f = 0;
        if (rd(a + 0x12, &f, 2)) f |= 0x100, wr(a + 0x12, &f, 2);
        return;
    }
}
