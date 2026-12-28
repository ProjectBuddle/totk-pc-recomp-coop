// The shared enemies in the game (part of coop.c). coop_enemy.h holds the rules: whose each enemy is, what its life is, where another's is
// shown. Here they get what the game has (which enemy actors are loaded, where they stand, their life), and what they say is done to
// the actors: life written, copies placed, made and removed. docs/coop-sync.md describes the whole.
//
// An actor belongs to a record from the walk that first lists it until the engine's own check says that it is no longer the same live
// actor (ActorRef), never by its address alone. Everything that calls into the game (making and deleting actors) runs after g_lock is
// let go; under it are only reads and writes of memory.
#define EN_COPY_NEAR_M 100.0f   // another player's enemy with no actor here is made when this Link comes this close
#define EN_COPY_FAR_M 150.0f    // and removed when he is this far away
#define EN_COPY_WAIT_MS 2000    // after he came: this game may still be loading its own
enum { EN_COPIES = 48, EN_ASKED = 12, EN_ASK_MS = 20000 };   // made here at once: more would be somebody's mischief

static volatile unsigned g_enemy_session;   // one more at each join (the network thread): what the last session said of enemies is void

static void line_send(const char *line, size_t n) {   // to everyone else, whichever game this is
    sy_out(line, n);
    if (g_role == 1) relay_broadcast(line, n, -1);
    else if (g_joined) guest_put(line, n);
}
static void enemy_send(void *ctx, uint32_t to, const char *line, size_t n) {   // under g_lock; the queues' own locks are taken last
    (void)ctx;
    if (g_role != 1) { sy_out(line, n), guest_put(line, n); return; }
    for (int id = 1; id < COOP_PLAYERS; id++)
        if (to >> id & 1) sy_out(line, n), relay_to(id, line, n);
}
static EnSession g_en = {.me = -1, .send = enemy_send};   // g_lock
typedef struct {
    ActorRef ref;
    uint64_t key;                // the record's, so one given to another enemy is noticed
    Body body;                   // its physics body slots (body.actor != the actor: not found yet)
    double body_tried, since;    // since: bound at
    float last[3], life_said;
    int placed;
    double pin_at;               // clinging since (its pose pinned), 0 not; the hook's count for it then; logged
    uint32_t pin_hits;
    int pin_said;
    double ai_at, hands_at;      // when its AI, and what it holds, was last read (mine)
    const char *form_set;        // the owner's form and brain verb last taken here (a copy)
    int brain_set;
    double form_off, brain_off;  // since when it is in another than its owner's (rule_ai_ask)
    uint64_t near_ms;            // no actor here: since when this Link has been near it
    int waits_said;
} EnHere;
static EnHere g_eh[EN_MAX];              // beside g_en.e
static uint64_t g_en_actor[EN_MAX];      // the actors alone, for the look-ups by actor every AI step makes
static struct { int used, placed; uint64_t key, watch, at; char name[48]; } g_en_ask[EN_ASKED];   // actors asked for (game thread only)
static struct { char name[48]; uint64_t until; } g_en_refused[16];   // names the game made nothing of lately
typedef struct { ActorRef ref; int beaten; char name[48]; const char *why; } EnGo;
static EnGo g_en_go[64];                 // to delete once the lock is let go
static int g_nen_go;

static EnRec *enemy_rec(uint64_t a) {   // under g_lock: what this actor is, NULL not a shared enemy
    if (!a) return NULL;
    for (int i = 0; i < EN_MAX; i++)
        if (g_en_actor[i] == a) return g_en.e[i].used && g_en.e[i].key == g_eh[i].key ? &g_en.e[i] : NULL;
    return NULL;
}
static EnHere *enemy_here(const EnRec *r) { return &g_eh[r - g_en.e]; }
static uint64_t enemy_actor(const EnRec *r) { return g_en_actor[r - g_en.e]; }
static EnRec *enemy_copy(uint64_t a) {   // when it shows another game's enemy
    EnRec *r = enemy_rec(a);
    return r && en_theirs(&g_en, r) ? r : NULL;
}
static EnRec *enemy_shown(int owner, uint64_t key) {   // the enemy this owner calls that, when it stands here
    for (int i = 0; i < EN_MAX; i++)
        if (g_en_actor[i] && g_eh[i].key == key && g_en.e[i].used && g_en.e[i].key == key && en_theirs(&g_en, &g_en.e[i]) && g_en.e[i].owner == owner) return &g_en.e[i];
    return NULL;
}
static const char *enemy_tag(const EnRec *r) { return !r ? "own" : !en_theirs(&g_en, r) ? "own" : r->copy ? "our copy" : "own, bound"; }   // for the test logs
static ActorRef g_en_went[32];   // deleted lately: an actor takes a few frames to go
static void enemy_go(uint64_t a, const char *name, int beaten, const char *why) {
    for (int i = 0; i < 32; i++) if (g_en_went[i].actor == a && actor_ref_valid(&g_en_went[i])) return;
    for (int i = 0; i < g_nen_go; i++) if (g_en_go[i].ref.actor == a) return;
    if (g_nen_go == (int)(sizeof g_en_go / sizeof *g_en_go)) return;   // again next frame
    EnGo *g = &g_en_go[g_nen_go++];
    actor_ref_set(&g->ref, a), g->beaten = beaten, g->why = why, snprintf(g->name, sizeof g->name, "%s", name);
}
static void hits_forget(uint64_t a);
static void enemy_unbind(int i) { if (g_en_actor[i]) hits_forget(g_en_actor[i]); memset(&g_eh[i], 0, sizeof g_eh[i]), g_en_actor[i] = 0; }
static void enemy_bind(EnRec *r, uint64_t a, int copy) {
    int i = (int)(r - g_en.e);
    enemy_unbind(i);
    actor_ref_set(&g_eh[i].ref, a);
    g_eh[i].key = r->key, g_eh[i].brain_set = -1, g_eh[i].since = now_s(), g_en_actor[i] = a, r->copy = (uint8_t)copy;
}
static int enemy_max_life(uint64_t a) {   // the Life component's second counter (life_addr_game), 0 not known
    uint64_t comps = 0, l = 0, ctr = 0;
    int32_t v = 0;
    return rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + LIFE_COMP, &l) && plausible(l) && rd64(l + LIFE_CTR + 8, &ctr) && plausible(ctr) &&
                   rd(ctr + LIFE_CTR_VAL, &v, 4) && v > 0 && v <= LIFE_MAX ? v : 0;
}
static int enemy_pose(uint64_t a, float pos[3], float q[4]) {
    float r[9];
    if (!rd(a + POS_AT, pos, 12) || !rd(a + ROT_AT, r, 36) || !isfinite(pos[0] + pos[1] + pos[2])) return 0;
    mat_quat(r, 0, q);
    if (!isfinite(q[0] + q[1] + q[2] + q[3])) q[0] = q[1] = q[2] = 0, q[3] = 1;
    p2_qnorm(q);
    return 1;
}
// ---- bosses. They are fought locally, in every game, as in single player (a Flux Construct shown at its owner's poses while
// it played its own phases crashed on its Transform): a boss is not placed at its owner's pose, its AI is not synced, its owner decides no hits
// on others and a Flux Construct sends no block lines. Its life is one (coop_enemy.h), so it falls in every game together.
// TOTK_COOP_BOSS_LOCAL=0 treats them like other enemies. The bosses are the actors whose pack has the boss life gauge (Blackboard
// Life_Boss) or the boss battle presentation (BattlePresentationParam/Boss*): game data.
static const char *const kBossActors[] = {
    "Enemy_Army_Manager_005",
    "Enemy_Army_Manager_005_Uncleared",
    "Enemy_Army_Manager_100",
    "Enemy_Army_Manager_101",
    "Enemy_Army_Manager_102",
    "Enemy_Army_Manager_105",
    "Enemy_Army_Manager_107",
    "Enemy_Army_Manager_108",
    "Enemy_Army_Manager_110",
    "Enemy_Army_Manager_111",
    "Enemy_Army_Manager_112",
    "Enemy_Army_Manager_113",
    "Enemy_Army_Manager_115",
    "Enemy_Army_Manager_116",
    "Enemy_Army_Manager_117",
    "Enemy_Army_Manager_118",
    "Enemy_Army_Manager_119",
    "Enemy_Army_Manager_120",
    "Enemy_Army_Manager_121",
    "Enemy_Army_Manager_122",
    "Enemy_Army_Manager_123",
    "Enemy_Assassin_Senior",
    "Enemy_Dragon_Darkness",
    "Enemy_Dragon_Darkness_SecretStone",
    "Enemy_Dragon_Darkness_WeakPoint",
    "Enemy_Drake",
    "Enemy_Drake_Electric",
    "Enemy_Drake_Fire",
    "Enemy_Drake_Ice",
    "Enemy_Drake_Mix",
    "Enemy_DungeonBoss_Gerudo",
    "Enemy_DungeonBoss_Gerudo_Uncleared",
    "Enemy_DungeonBoss_Gerudo_Underground",
    "Enemy_DungeonBoss_Goron",
    "Enemy_DungeonBoss_Goron_Uncleared",
    "Enemy_DungeonBoss_Goron_Underground",
    "Enemy_DungeonBoss_Rito",
    "Enemy_DungeonBoss_Rito_Uncleared",
    "Enemy_DungeonBoss_Rito_Underground",
    "Enemy_DungeonBoss_Zonau",
    "Enemy_DungeonBoss_Zonau_Uncleared",
    "Enemy_DungeonBoss_Zora",
    "Enemy_DungeonBoss_Zora_Uncleared",
    "Enemy_DungeonBoss_Zora_Underground",
    "Enemy_Ganondorf",
    "Enemy_Ganondorf_Miasma",
    "Enemy_Giant_Bone",
    "Enemy_Giant_Bone_AllDay",
    "Enemy_Giant_Bone_Eye",
    "Enemy_Giant_Bone_Eye_AllDay",
    "Enemy_Giant_Junior",
    "Enemy_Giant_Junior_KeyCrystal",
    "Enemy_Giant_Middle",
    "Enemy_Giant_Senior",
    "Enemy_Golem_Fire",
    "Enemy_Golem_Fire_KeyCrystal",
    "Enemy_Golem_Fort_A",
    "Enemy_Golem_Fort_A_Wander",
    "Enemy_Golem_Ice",
    "Enemy_Golem_Ice_KeyCrystal",
    "Enemy_Golem_Junior",
    "Enemy_Golem_Junior_KeyCrystal",
    "Enemy_Golem_Middle",
    "Enemy_Golem_Senior",
    "Enemy_Kohga_Golem",
    "Enemy_Kohga_GolemRider",
    "Enemy_LikeLike_Tar",
    "Enemy_MiddleBoss_Goron",
    "Enemy_Mogurudo_Junior",
    "Enemy_Mogurudo_Middle",
    "Enemy_Mogurudo_Senior",
    "Enemy_PhantomGanon",
    "Enemy_Sandworm",
    "Enemy_Zonau_BlockMaster_Junior",
    "Enemy_Zonau_BlockMaster_Junior_Beginning",
    "Enemy_Zonau_BlockMaster_Middle",
    "Enemy_Zonau_BlockMaster_Senior",
    "Ganondorf_Miasma_Parturition",
    "MiasmaSwarm",
    "MiasmaSwarm_DekuTree",
    "MiasmaSwarm_LastDungeon",
    "Npc_Goron_Yunbo_Sage_Puppet"
};
static int boss_local(const char *name) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_BOSS_LOCAL");
        on = !(e && !strcmp(e, "0"));
        rt_log("coop: bosses %s", on ? "fought locally in each game, life shared (TOTK_COOP_BOSS_LOCAL=0 turns it off)" : "synced like other enemies");
    }
    if (!on || !name) return 0;
    for (size_t i = 0; i < sizeof kBossActors / sizeof kBossActors[0]; i++)
        if (!strcmp(name, kBossActors[i])) return 1;
    return 0;
}
// A second rule for a boss's parts: an unplaced enemy named after a listed boss ("<boss>_...", e.g. Enemy_DungeonBoss_Zora_Bullet_Shark:
// the game's own naming of a boss's parts). The first is who made it (coop_spawn.inc boss_kid_note).
static int boss_part_name(const char *name) {
    if (!boss_local(name) && name) {
        for (size_t i = 0; i < sizeof kBossActors / sizeof kBossActors[0]; i++) {
            size_t n = strlen(kBossActors[i]);
            if (!strncmp(name, kBossActors[i], n) && name[n] == '_') return boss_local(kBossActors[i]);
        }
    }
    return 0;
}

// ---- the enemy walk. Four times a second each game lists every Enemy_ actor in its world (name, place, life, placement hash) into g_walk,
// under g_lock. Whether an actor still exists is asked of this list or of the engine (ActorRef), not of its name: an unloaded actor's
// memory still reads its name, and a copy bound to one went on writing place and life into freed memory. The walk also serves the
// enemies' targets (coop_target.c) and the kills shared both ways.
#define WALK_S 0.25
// This game's own death reload (coop_retry, a game thread): this game lets every enemy go before the world unloads, and makes no copy for
// RELOAD_SPAWN_WAIT_S after it, so the ones its own world loads again are found instead of a copy made now and the own one coming too.
#define RELOAD_SPAWN_WAIT_S 25.0
static volatile int32_t g_reload_flag;   // set at the reservation, taken by the frame
static double g_reload_t = -1;           // world seconds of the last death reload here (-1: none)
enum { WALK_MAX = 256 };
typedef struct { uint64_t a, phash; char name[48]; float pos[3]; int life; } WalkEnemy;
static int roaming_dragon(const char *name);   // coop_travelers.inc
static WalkEnemy g_walk[WALK_MAX], g_walk_prev[WALK_MAX];
static int g_nwalk, g_nwalk_prev;
static double g_walk_at = -1;   // world seconds of the last walk (-1: none yet)
static int walk_one(uint64_t a, const char *name, void *ctx) {
    (void)ctx;
    if (strncmp(name, "Enemy_", 6) || roaming_dragon(name) || g_nwalk >= WALK_MAX) return 0;
    WalkEnemy *w = &g_walk[g_nwalk];
    if (!rd(a + POS_AT, w->pos, 12)) return 0;
    w->a = a, w->phash = placement_hash(a), w->life = life_get(a);
    snprintf(w->name, sizeof w->name, "%s", name);
    g_nwalk++;
    return 0;
}
static const WalkEnemy *walk_find(const WalkEnemy *list, int n, uint64_t a) {
    for (int i = 0; i < n; i++)
        if (list[i].a == a) return &list[i];
    return NULL;
}
#define TARGET_RANGE_M 60.0f
static void target_scan(double t) {   // who the enemies near this Link go for (coop_target.c): after each walk
    uint64_t pl = player_actor();
    float me[3];
    if (!pl || !rd(pl + POS_AT, me, 12)) return;
    coop_target_begin(me, t);
    for (int i = 0; i < g_nwalk; i++)
        if (dist3(g_walk[i].pos, me) < TARGET_RANGE_M) coop_target_enemy(g_walk[i].a, g_walk[i].name, g_walk[i].pos);
    coop_target_end();
}

// The sync's test log (coop_sync_stats.inc): where every enemy near this Link is, on the machine's own clock.
static void sy_track(void) {
    static double every = -1;
    static uint64_t next;
    if (every < 0) { const char *e = cfg_get("TOTK_COOP_SYNC_TRACK"); every = e && atof(e) > 0 ? atof(e) : 0; }
    uint64_t ms = plat_now_ms(), pl;
    float me[3];
    if (every <= 0 || ms < next || !(pl = player_actor()) || !rd(pl + POS_AT, me, 12)) return;
    next = ms + (uint64_t)every;
    rt_log("track %llu link %.3f %.3f %.3f", (unsigned long long)ms, me[0], me[1], me[2]);
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nwalk; i++) {
        const WalkEnemy *w = &g_walk[i];
        float p[3];
        if (!rd(w->a + POS_AT, p, 12) || dist3(p, me) > SY_TRACK_M) continue;
        const EnRec *r = enemy_rec(w->a);
        int theirs = r && en_theirs(&g_en, r);
        rt_log("track %llu enemy %016llx %s %s%d %.3f %.3f %.3f %d", (unsigned long long)ms, (unsigned long long)(r ? r->key : w->phash ? w->phash : w->a), w->name,
               theirs ? "copy" : "own", theirs ? r->owner : my_id(), p[0], p[1], p[2], life_get(w->a));
    }
    plat_mutex_unlock(&g_lock);
}

// ---- which actor is which enemy (after each walk, under g_lock)
static int boss_kid_locked(uint64_t a);   // coop_spawn.inc
static int dead_has(uint64_t h);          // the beaten list
static int beaten_in_this_save(uint64_t h);
static int enemy_left_out(uint64_t a, uint64_t ph, const char *name) {   // a local boss's own part: every game's boss makes its own
    int part = !ph && boss_kid_locked(a) ? 1 : !ph && boss_part_name(name) ? 2 : 0;
    if (!part) return 0;
    static uint64_t said[16];
    static int sn;
    int k = 0;
    while (k < 16 && said[k] != a) k++;
    if (k == 16) said[sn++ & 15] = a, rt_log("coop: %s %#llx: a part of a boss fought here (%s): this game's own, not shared", name, (unsigned long long)a,
                                             part == 1 ? "made by the boss" : "named after the boss");
    return 1;
}
static void enemies_found(uint64_t ms) {
    for (int k = 0; k < g_nwalk; k++) {
        const WalkEnemy *w = &g_walk[k];
        float p[3], q[4];
        EnRec *r = enemy_rec(w->a);
        if (r) {
            if (!w->phash && r->made && !r->maker) r->maker = ekey_of(w->a);   // (its maker's key may be known a moment after it)
            continue;
        }
        if (w->life == 0 || reload_old_has(w->a) || solo_pos(w->pos) >= 0 || enemy_left_out(w->a, w->phash, w->name)) continue;
        if (w->phash && dead_has(w->phash)) continue;   // beaten: dead_tick takes it away
        ActorRef ref;
        actor_ref_set(&ref, w->a);
        if (!actor_ref_valid(&ref) || !enemy_pose(w->a, p, q)) continue;
        int asked = 0;   // perhaps the one we just asked for: its watcher says so in a moment
        for (int i = 0; i < EN_ASKED && !w->phash; i++) asked |= g_en_ask[i].used && !strcmp(g_en_ask[i].name, w->name);
        if (asked) continue;
        if (w->phash) {
            r = en_find(&g_en, 1, w->phash);
            if (r && r->here) {
                if (!r->copy) continue;
                uint64_t old = enemy_actor(r);   // a stand-in for it, and now this game has loaded its own
                if (old) enemy_go(old, r->name, 0, "this game's own is here now");
                enemy_unbind((int)(r - g_en.e)), r->here = 0;
            }
            r = en_seen(&g_en, 1, w->phash, w->name, p, q, w->life, enemy_max_life(w->a), ms);
        } else if ((r = en_make(&g_en, w->name, p, q, w->life, enemy_max_life(w->a), ms))) r->maker = ekey_of(w->a);
        if (!r) {
            static uint64_t said;
            if (ms - said > 60000 || !said) said = ms, rt_log("coop: enemies: more than %d at once: %s and others stay this game's own", EN_MAX, w->name);
            continue;
        }
        r->boss = (uint8_t)boss_local(w->name);
        enemy_bind(r, w->a, 0);
    }
}
// Another player's enemy that this game made too: a nest's, a spawner's, a boss's of an event. Its own becomes that one's copy. Only the
// player with the higher number gives its own up, else both would.
static void enemies_pair(uint64_t ms) {
    for (int i = 0; i < EN_MAX; i++) {
        EnRec *r = &g_en.e[i], *own = NULL;
        if (!r->used || r->placed || r->here || !en_theirs(&g_en, r) || r->owner > g_en.me) continue;
        float best = r->boss ? 150.0f : bind_radius(r->name);   // (a boss is where each game's own fight has taken it)
        for (int k = 0; k < EN_MAX; k++) {
            EnRec *o = &g_en.e[k];
            if (!g_en_actor[k] || !o->used || o->placed || !o->made || !en_mine(&g_en, o) || o->shown == 0 || strcmp(o->name, r->name) || o->maker != r->maker) continue;
            float d = dist3(o->pos, r->pos);
            if (r->maker ? own == NULL : d < best) best = d, own = o;
        }
        if (!own) continue;
        uint64_t a = enemy_actor(own);
        float p[3], q[4];
        int life = life_get(a);
        if (!enemy_pose(a, p, q)) continue;
        enemy_unbind((int)(own - g_en.e)), en_drop(&g_en, own);
        if (!en_seen(&g_en, 0, r->key, r->name, p, q, life, 0, ms)) continue;
        enemy_bind(r, a, 0);
        rt_log("coop: %s: player %d's %016llx is %#llx here, already in this world (%s, %.1f m off)", r->name, r->owner, (unsigned long long)r->key,
               (unsigned long long)a, r->maker ? "the same maker" : "the same kind", dist3(p, r->pos));
    }
}
// Another player's enemy near this Link that this world has no actor for. A placed one loads by itself, so it is waited for, except where
// this game's own save has it beaten and it never will.
static int enemy_wanted(const EnRec *r, EnHere *h, const float *me, double t, uint64_t ms) {
    if (!r->used || r->here || !en_theirs(&g_en, r) || r->boss || en_left(r) == 0 || solo_pos(r->pos) >= 0) return 0;
    if (h->key != r->key) memset(h, 0, sizeof *h), h->key = r->key;
    if (!me || dist3(me, r->pos) > EN_COPY_NEAR_M || en_ago(ms, r->heard_ms) > 3000) { h->near_ms = 0; return 0; }
    if (!h->near_ms) h->near_ms = ms;
    if (en_ago(ms, h->near_ms) < EN_COPY_WAIT_MS || (g_reload_t >= 0 && t - g_reload_t < RELOAD_SPAWN_WAIT_S)) return 0;
    if (r->placed && (dead_has(r->key) || !beaten_in_this_save(r->key))) {
        if (!h->waits_said) h->waits_said = 1, rt_log("coop: %s (player %d's, placement %016llx): waiting for this world's own to load", r->name, r->owner, (unsigned long long)r->key);
        return 0;
    }
    if (!r->placed && r->maker)   // ours of that maker: its player's game takes it for this one's twin, or ours has been given up already
        for (int k = 0; k < EN_MAX; k++)
            if (g_en_actor[k] && g_en.e[k].used && g_en.e[k].maker == r->maker) return 0;
    return 1;
}
static void spawn_hands(const char *hands);   // below
static uint64_t eu_dyn_piece(uint64_t eu, int slot);   // coop.c: an EquipmentUser's piece, and what is fused to one
static uint64_t weapon_fused_part(uint64_t weapon);
static void enemies_ask(Cpu *c, double t, uint64_t ms) {   // the game thread, no lock held
    struct { int placed; uint64_t key; char name[48], hands[EN_HANDS]; float pos[3]; } want[EN_ASKED];
    int n = 0, copies = 0, room = 0;
    float me[3];
    uint64_t link = player_actor();
    int have_me = link && rd(link + POS_AT, me, 12);
    for (int i = 0; i < EN_ASKED; i++) room += !g_en_ask[i].used;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < EN_MAX; i++) copies += g_en_actor[i] && g_en.e[i].copy;
    for (int i = 0; i < EN_MAX && n < room; i++) {
        const EnRec *r = &g_en.e[i];
        if (!enemy_wanted(r, &g_eh[i], have_me ? me : NULL, t, ms)) continue;
        int skip = copies + n + EN_ASKED - room >= EN_COPIES;
        for (int k = 0; k < EN_ASKED; k++) skip |= g_en_ask[k].used && g_en_ask[k].key == r->key;
        for (int k = 0; k < 16; k++) skip |= ms < g_en_refused[k].until && !strcmp(g_en_refused[k].name, r->name);
        if (skip) continue;
        want[n].placed = r->placed, want[n].key = r->key, memcpy(want[n].pos, r->pos, 12), snprintf(want[n].name, sizeof want[n].name, "%s", r->name);
        memcpy(want[n++].hands, r->hands, sizeof r->hands);
    }
    plat_mutex_unlock(&g_lock);
    for (int i = 0, k = 0; i < n; i++, k++) {
        while (g_en_ask[k].used) k++;
        g_en_ask[k].watch = 0;
        spawn_hands(want[i].hands);
        int ok = spawn_w(c, want[i].name, want[i].pos, &g_en_ask[k].watch) == 1 && g_en_ask[k].watch;
        if (!ok) {
            static int next;
            snprintf(g_en_refused[next].name, sizeof g_en_refused[0].name, "%s", want[i].name), g_en_refused[next].until = ms + 60000, next = (next + 1) % 16;
            continue;
        }
        g_en_ask[k].used = 1, g_en_ask[k].placed = want[i].placed, g_en_ask[k].key = want[i].key, g_en_ask[k].at = ms;
        snprintf(g_en_ask[k].name, sizeof g_en_ask[k].name, "%s", want[i].name);
    }
}
static void enemies_made(Cpu *c, uint64_t ms) {   // the ones asked for, each frame; no lock held
    for (int i = 0; i < EN_ASKED; i++) {
        if (!g_en_ask[i].used) continue;
        uint64_t a = watch_poll(c, &g_en_ask[i].watch, g_en_ask[i].name);
        if (!a && en_ago(ms, g_en_ask[i].at) < EN_ASK_MS) continue;
        if (!a) watch_cancel(c, &g_en_ask[i].watch);
        g_en_ask[i].used = 0;
        if (!a || a == (uint64_t)-1) continue;
        float p[3], q[4];
        plat_mutex_lock(&g_lock);
        EnRec *r = en_find(&g_en, g_en_ask[i].placed, g_en_ask[i].key);
        if (r && !r->here && en_theirs(&g_en, r) && enemy_pose(a, p, q) && en_seen(&g_en, r->placed, r->key, r->name, p, q, life_get(a), 0, ms)) {
            enemy_bind(r, a, 1);
            rt_log("coop: %s: player %d's %016llx is %#llx here, made %.1f s after it was asked for", r->name, r->owner, (unsigned long long)r->key,
                   (unsigned long long)a, (double)(en_ago(ms, g_en_ask[i].at)) / 1000);
        } else enemy_go(a, g_en_ask[i].name, 0, "no longer wanted");
        plat_mutex_unlock(&g_lock);
    }
}
static int dead_mark_actor(Cpu *c, uint64_t a);   // the game's own record of a placed enemy's death
static void enemies_go(Cpu *c) {   // no lock held
    for (int i = 0; i < g_nen_go; i++) {
        EnGo *g = &g_en_go[i];
        if (!actor_ref_valid(&g->ref)) continue;
        static int next;
        g_en_went[next] = g->ref, next = (next + 1) % 32;
        int marked = g->beaten && dead_mark_actor(c, g->ref.actor);   // first, so its camp counts it
        rt_log("coop: %s %#llx: %s: %s%s", g->name, (unsigned long long)g->ref.actor, g->why, marked ? "recorded beaten here (state, camp logic, key), " : "",
               actor_delete(c, g->ref.actor) ? "deleted" : "not deleted");
    }
    g_nen_go = 0;
}

// ---- pins
// Pinned actors' poses for the body -> actor sync hook (coop_hooks.c host_pose_sync, job worker threads): the game thread
// writes, the workers read; a worker only takes the lock for an actor that is listed ().
enum { PIN_MAX = 128 };
static struct { uint64_t actor; float m[12]; double at; } g_pin[PIN_MAX];
static volatile uint64_t g_pin_actor[PIN_MAX];
static volatile uint32_t g_pin_hits[PIN_MAX];   // how often the hook drew it at its pinned pose
static uint32_t pin_hits(uint64_t actor) {
    for (int i = 0; i < PIN_MAX; i++)
        if (g_pin_actor[i] == actor) return __atomic_load_n(&g_pin_hits[i], __ATOMIC_RELAXED);
    return 0;
}
static int g_npin;   // entries ever filled (atomic): 0 = nothing pinned in this game, the hook's whole cost is this load
static PlatMutex g_pin_lock = PLAT_MUTEX_INIT;
static void pin_set(uint64_t actor, const float p[3], const float r[9]) {   // under g_lock (game thread)
    if (!actor) return;
    double t = now_s();
    plat_mutex_lock(&g_pin_lock);
    int k = -1, fr = -1;
    for (int i = 0; i < PIN_MAX && k < 0; i++) {
        if (g_pin[i].actor == actor) k = i;
        else if (fr < 0 && (!g_pin[i].actor || t - g_pin[i].at > 0.5)) fr = i;
    }
    if (k < 0) k = fr;
    if (k >= 0) {
        for (int i = 0; i < 3; i++) g_pin[k].m[i * 4] = r[i * 3], g_pin[k].m[i * 4 + 1] = r[i * 3 + 1], g_pin[k].m[i * 4 + 2] = r[i * 3 + 2],
                                     g_pin[k].m[i * 4 + 3] = p[i];
        g_pin[k].actor = actor, g_pin[k].at = t, g_pin_actor[k] = actor;
        if (k + 1 > __atomic_load_n(&g_npin, __ATOMIC_RELAXED)) __atomic_store_n(&g_npin, k + 1, __ATOMIC_RELEASE);
    }
    plat_mutex_unlock(&g_pin_lock);
}
int coop_pose_pinned(uint64_t actor) {
    int n = __atomic_load_n(&g_npin, __ATOMIC_ACQUIRE);
    if (!n || !actor) return 0;
    for (int i = 0; i < n; i++)
        if (g_pin_actor[i] == actor) return 1;
    return 0;
}
void coop_pose_override(uint64_t actor, uint64_t m34) {
    if (!g_role || !actor || !m34) return;
    int hit = -1, n = __atomic_load_n(&g_npin, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && hit < 0; i++)
        if (g_pin_actor[i] == actor) hit = i;
    if (hit < 0) return;
    float m[12];
    int ok = 0;
    plat_mutex_lock(&g_pin_lock);
    if (g_pin[hit].actor == actor && now_s() - g_pin[hit].at < 0.25) memcpy(m, g_pin[hit].m, sizeof m), ok = 1;
    plat_mutex_unlock(&g_pin_lock);
    if (ok) wr(m34, m, sizeof m), __atomic_add_fetch(&g_pin_hits[hit], 1, __ATOMIC_RELAXED);
}

// ---- each frame
static uint64_t g_world_stopped;   // how long this game's world has stood still, ms (coop_pause_watch; the game thread)
static uint32_t enemy_map_hash(const char *map) {
    uint32_t h = 2166136261u;
    for (; *map; map++) h = (h ^ (unsigned char)*map) * 16777619u;
    return h ? h : 1;
}
static void enemies_session(double t, uint64_t ms) {   // which session, which map, who is here and where. Under g_lock
    if (!g_en.nonce) {
        en_init(&g_en, (plat_now_ns() * 0x9e3779b97f4a7c15ull >> 24 & 0xffffffffffull) | 1);
        const char *m = cfg_get("TOTK_COOP_OWN_RELEASE"), *h = cfg_get("TOTK_COOP_OWN_HOLD");   // (test runs: hand over sooner)
        if (m && atof(m) > 0) g_en.keep_m = (float)atof(m);
        if (h && atof(h) > 0) g_en.hold_ms = (int)(atof(h) * 1000);
    }
    g_en.stopped = g_world_stopped ? en_ago(ms, g_world_stopped) : 0;
    static unsigned session_was;
    int me = g_role == 1 ? 0 : g_joined && g_have_id ? g_my_id : -1;
    unsigned session = g_role == 1 ? 0 : g_enemy_session;
    if (me != g_en.me || session != session_was) session_was = session, en_join(&g_en, me, ms);
    if (g_map[0]) en_map(&g_en, enemy_map_hash(g_map), ms);
    uint64_t link = player_actor();
    float p[3] = {0};
    CoopTag tag[COOP_PLAYERS];
    int n = coop_player_tags(tag, COOP_PLAYERS);
    for (int id = 0; id < COOP_PLAYERS; id++) {
        if (id == me) { en_player(&g_en, id, link != 0, link && rd(link + POS_AT, p, 12), p, ms); continue; }
        const float *at = NULL;
        for (int k = 0; k < n; k++) if (tag[k].id == id) at = tag[k].feet;
        en_player(&g_en, id, me >= 0 && player_in_my_map_locked(id, t), at != NULL, at, ms);
    }
}
static int no_enemy_body(void);   // a test switch (coop.c)
// An enemy knocked down or thrown goes limp: its ragdoll's bodies fly by the physics, and its capsule and place follow them, so holding the
// capsule alone holds nothing (up to 5 m off in two-game runs). The whole figure is moved instead, all bodies by the same way: how it
// tumbles stays this game's, where it is comes from its owner. Found with a probe on a Soldier Construct in flight, 2026-12-28:
//   character controller c = [[[actor+0x228]+0x50]+0x20]; ragdoll g = [[[c+0xd8]+0x18]+0x178], vtable main+0x3927348;
//   [g+0x150] how many bodies, [g+0x158] their entries of 0x98 bytes, the rigid body at +0x28 (vtable main+0x392d8c8);
//   [body+0x68] & 0xffff is 0x9408 while the physics moves it and 0 while the animation does.
enum { RAG_BODIES = 32 };
static int ragdoll_slots(uint64_t actor, uint64_t arr, int slot[RAG_BODIES]) {   // the bodies the physics moves now
    uint64_t c = 0, g = 0, vt = 0, e = 0;
    uint32_t n = 0;
    int k = 0;
    if (!rd64(actor + 0x228, &c) || !plausible(c) || !rd64(c + 0x50, &c) || !plausible(c) || !rd64(c + 0x20, &c) || !plausible(c) || !rd64(c + 0xd8, &g) ||
        !plausible(g) || !rd64(g + 0x18, &g) || !plausible(g) || !rd64(g + 0x178, &g) || !plausible(g) || !rd64(g, &vt) || vt != kMain + 0x3927348 ||
        !rd(g + 0x150, &n, 4) || !n || n > RAG_BODIES || !rd64(g + 0x158, &e) || !plausible(e))
        return 0;
    uint8_t all[RAG_BODIES * 0x98];
    if (!rd(e, all, n * 0x98ull)) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t rb = 0;
        uint32_t fl = 0;
        memcpy(&rb, all + i * 0x98ull + 0x28, 8);
        if (!plausible(rb) || !rd(rb + 0x68, &fl, 4) || (fl & 0xffff) != 0x9408 || !rd64(rb, &vt) || vt != kMain + 0x392d8c8) continue;
        if ((slot[k] = rb_slot(rb, arr)) >= 0) k++;
    }
    return k;
}
static int ragdoll_move(uint64_t actor, const float here[3], const float at[3]) {   // 0: it isn't limp
    uint64_t arr = body_array();
    int slot[RAG_BODIES], n = arr ? ragdoll_slots(actor, arr, slot) : 0;
    for (int i = 0; i < n; i++) {
        uint64_t s = arr + (uint64_t)slot[i] * BODY_SLOT + BODY_POS;
        double c[3];
        if (!rd(s, c, 24)) return 0;
        int its = 1;   // a part of this figure, not a body that got the slot meanwhile
        for (int k = 0; k < 3; k++) its &= fabs(c[k] - here[k]) < 10, c[k] += (double)at[k] - here[k];
        if (its) wr(s, c, 24);
    }
    return n;
}
static void enemy_copy_place(EnRec *r, EnHere *h, uint64_t a, double t, uint64_t ms) {
    float at[3], q[4], turn[9], here[3];
    if (!en_show(&g_en, r, ms, at, q)) { h->placed = 0; return; }
    // Without its body the engine puts the actor back each step. A new actor gets it some frames after it is listed, so it is looked for often
    // at first (each look reads the body array).
    if (h->body.actor != a && t - h->body_tried > (t - h->since < 5 ? 0.1 : 2) && !no_enemy_body() && !body_find(a, &h->body, r->name)) h->body_tried = t;
    quat_to_rot9(q, turn);
    if (h->placed && sy_player(r->owner) && rd(a + POS_AT, here, 12)) {
        float off = dist3(here, h->last);
        static uint64_t said;
        uint64_t arr = off > SY_SNAP_M ? body_array() : 0;
        // Not held although its body was written: the game may have given it another one since (its physics made anew). Its own word for which
        // one it is decides, not the place: the old slot stays where it was put for ever.
        int slot = arr && h->body.actor == a ? body_slot_of(a, arr) : -1, other = slot >= 0 && slot != h->body.slot[0] && (h->body.n < 2 || slot != h->body.slot[1]);
        if (off > SY_SNAP_M && ms - said > 1000) {
            double at_slot[3] = {0};
            uint32_t state = 0;
            if (slot >= 0) rd(arr + (uint64_t)slot * BODY_SLOT + BODY_POS, at_slot, 24);
            rd(a + STATE_AT, &state, 4);
            said = ms, rt_log("sync: %s %016llx was %.1f m from where it was put a frame ago (at %.1f %.1f %.1f, put at %.1f %.1f %.1f; body %s, slot %d, its own %d at %.1f %.1f %.1f; "
                              "state %u, %.0f ms in, life %d)", r->name, (unsigned long long)r->key, off, here[0], here[1], here[2], h->last[0], h->last[1], h->last[2],
                              h->body.actor == a ? "held" : "not found", h->body.actor == a ? h->body.slot[0] : -1, slot, at_slot[0], at_slot[1], at_slot[2], state, (double)(en_ago(ms, r->here_ms)), r->shown);
        }
        if (other) h->body.actor = 0, h->body_tried = 0;
        sy_error(r->owner, off);
    }
    if (rd(a + POS_AT, here, 12) && dist3(here, at) > 0.002f) ragdoll_move(a, here, at);
    h->placed = 1, memcpy(h->last, at, 12);
    // Enemy copies stay on body_place: a copy's own AI and character controller drive its body every step, so it is never asleep and the
    // slot write holds it; placed through the engine's set-transform instead, its AI's velocity carried it 10-16 m off between frames.
    if (h->body.actor == a && !body_place(&h->body, at, turn)) {   // find again
        h->body.actor = 0;
        // a multi-body kind's capsule goes back to where its own parts are at the next physics step when they are elsewhere: look again
        // after the usual wait, not every frame (each look reads the body array)
        if (multi_body(r->name)) h->body_tried = t;
    }
    place(a, at);
    wr(a + ROT_AT, turn, 36);
    if (rot_tipped(turn)) {   // on a ceiling or a wall: drawn there after the physics step too, whatever its controller did
        pin_set(a, at, turn);
        if (!h->pin_at) h->pin_at = t, h->pin_hits = pin_hits(a);
        else if (!h->pin_said && t - h->pin_at > 2)
            h->pin_said = 1, rt_log("coop: %s's copy %#llx clings: its pose held %u times in %.1f s by the pose hook%s", r->name, (unsigned long long)a,
                                    pin_hits(a) - h->pin_hits, t - h->pin_at, pin_hits(a) == h->pin_hits ? " (this kind does not pass it: only its body is held)" : "");
    } else h->pin_at = 0;
}
static void enemy_ai_read(uint64_t a, EnRec *r);   // below
static void enemy_hands_read(uint64_t a, EnRec *r);
static void enemies_actors(double t, uint64_t ms) {   // every bound actor: is it still there, where, its life. Under g_lock
    float me[3];
    uint64_t link = player_actor();
    int have_me = link && rd(link + POS_AT, me, 12);
    for (int i = 0; i < EN_MAX; i++) {
        uint64_t a = g_en_actor[i];
        if (!a) continue;
        EnRec *r = &g_en.e[i];
        EnHere *h = &g_eh[i];
        if (!r->used || r->key != h->key || !r->here) {   // (another map, a session that ended): the next walk sees the actor anew
            if (r->used && r->key == h->key && r->copy) enemy_go(a, r->name, 0, "its record is gone");
            enemy_unbind(i);
            continue;
        }
        float p[3], q[4];
        if (!actor_ref_valid(&h->ref) || !enemy_pose(a, p, q)) { en_gone(&g_en, r, ms), enemy_unbind(i); continue; }
        if (solo_pos(p) >= 0) {   // into a single-player area: every game runs its own there
            if (r->copy) enemy_go(a, r->name, 0, "in a single-player area");
            en_gone(&g_en, r, ms), r->used = 0, enemy_unbind(i);
            continue;
        }
        if (!en_theirs(&g_en, r)) en_pose_in(r, p, q, ms);
        uint64_t la = life_addr(a);
        int32_t life = -1;
        if (la && rd(la, &life, 4) && life >= 0) {
            int ran = en_mine(&g_en, r) || r->owner < 0, was_end = r->end, owner = r->owner, mine = g_en.me >= 0 ? r->dealt[g_en.me] : 0;
            int32_t want = en_life(&g_en, r, life, ms);
            if (!ran && r->dealt[g_en.me] > mine) rt_log("coop: hit %s (player %d's) for %d, %d ms after the blow (life here %d)", r->name, owner, r->dealt[g_en.me] - mine,
                                                                        (int)en_ago(ms, r->own_ms), want);
            if (want != life) {
                wr(la, &want, 4);
                if (ran && want < life) rt_log("coop: other players' hits on %s %016llx: life %d -> %d", r->name, (unsigned long long)r->key, life, want);
            }
            if (r->end == EN_KILLED && was_end == EN_ALIVE) rt_log("coop: %s %016llx beaten (%s)", r->name, (unsigned long long)r->key, ran ? "ours" : "another player's");
            if (want == 0 && !h->life_said) {   // its defeat is counted by the game that ran it
                h->life_said = 1;
                if (!en_counts(&g_en, r, was_end)) coop_progress_copy_defeated(r->name);
            }
        }
        if (r->end == EN_KILLED && r->late) {   // it was beaten before this game loaded it
            enemy_go(a, r->name, r->placed && !r->copy, "beaten before it loaded here");
            en_gone(&g_en, r, ms), enemy_unbind(i);
            continue;
        }
        if (r->end == EN_RELEASED && !r->copy) { r->used = 0, enemy_unbind(i); continue; }   // given up as another's twin: this game's own again
        int away = r->copy && have_me && dist3(me, p) > EN_COPY_FAR_M;
        if (en_leftover(&g_en, r) || away) {
            enemy_go(a, r->name, 0, away ? "our copy, far from this Link" : "our copy of an enemy nobody has any more");
            if (r->owner >= 0 && !away) g_en.st[r->owner].stale++;
            en_gone(&g_en, r, ms), enemy_unbind(i);
            continue;
        }
        if (en_mine(&g_en, r) && t - h->ai_at >= 0.05) {
            h->ai_at = t, enemy_ai_read(a, r);
            if (t - h->hands_at >= 1) h->hands_at = t, enemy_hands_read(a, r);
        } else if (en_theirs(&g_en, r) && !r->boss) enemy_copy_place(r, h, a, t, ms);
        if (!en_theirs(&g_en, r)) h->placed = 0, h->form_set = NULL, h->brain_set = -1;
    }
}
static void enemies_stats(void) {   // for the "sync:" lines. Under g_lock
    static EnStats was[EN_PLAYERS];
    for (int id = 0; id < EN_PLAYERS && sy_every() > 0; id++) {
        const EnStats *n = &g_en.st[id], *o = &was[id];
        SyPlayer *s = &g_sy[id];
        s->hits_sent += n->hits - o->hits, s->hits_ok += n->confirmed - o->confirmed, s->hits_again += n->repeated - o->repeated;
        s->owner_changes += n->owner_changes - o->owner_changes, s->stale += n->stale - o->stale, s->snaps += n->snaps - o->snaps;
        s->bad += n->bad - o->bad, s->double_ms += n->both_ms - o->both_ms;
        was[id] = *n;
    }
}
static void enemies_reload(double t, uint64_t ms) {   // under g_lock: this game's world is about to unload (a death, a save)
    if (!__atomic_exchange_n(&g_reload_flag, 0, __ATOMIC_ACQ_REL)) return;
    int n = 0;
    for (int i = 0; i < EN_MAX; i++)
        if (g_en_actor[i]) {
            if (g_en.e[i].used && g_en.e[i].key == g_eh[i].key) en_gone(&g_en, &g_en.e[i], ms);
            enemy_unbind(i), n++;
        }
    g_reload_t = t, g_nreload_old = 0;
    for (int i = 0; i < g_nwalk && g_nreload_old < (int)(sizeof g_reload_old / sizeof g_reload_old[0]); i++) g_reload_old[g_nreload_old++] = g_walk[i].a;
    if (n) rt_log("coop: this game's death reload: %d enemies let go", n);
}
static void parts_send(double t);   // below: the enemies' things
static size_t eshot_lines(char *out, size_t cap);   // coop_shots.inc
static void eshots_tick(Cpu *c, double t);
// The frame's part, no lock held. walked: this frame listed the actors anew.
// ---- hits. The game gathers what touched an actor in one place (coop_hooks.c: gate, fill, list), on job threads.
// Each enemy's actor, its weapon, what is fused to that and its shield, written every frame and read without a lock: fixed places, so that
// an actor never changes its place while it is looked for. The low bit: it shows another's enemy.
enum { ATT_EACH = 4 };
static uint64_t g_en_attackers[EN_MAX * ATT_EACH];
static int enemy_attacks(uint64_t att) {   // 0 not an enemy's, 1 of one this game runs (or a boss's), 2 of a copy
    for (int i = 0; i < EN_MAX * ATT_EACH; i++) {
        uint64_t a = __atomic_load_n(&g_en_attackers[i], __ATOMIC_RELAXED);
        if (a && (a & ~1ull) == att) return 1 + (int)(a & 1);
    }
    return 0;
}
static int enemy_copy_attacks(uint64_t att) { return enemy_attacks(att) == 2; }   // its attack on anything but Link counts in its owner's world
static void enemies_copies(void) {   // under g_lock
    for (int i = 0; i < EN_MAX; i++) {
        uint64_t a = g_en.e[i].used ? g_en_actor[i] : 0, comps = 0, eu = 0, all[ATT_EACH] = {a}, copy = a && en_theirs(&g_en, &g_en.e[i]) && !g_en.e[i].boss;
        if (a && rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x230, &eu) && plausible(eu)) {
            if ((all[1] = eu_dyn_piece(eu, 0))) all[2] = weapon_fused_part(all[1]);
            all[3] = eu_dyn_piece(eu, 4);
        }
        for (int k = 0; k < ATT_EACH; k++) __atomic_store_n(&g_en_attackers[i * ATT_EACH + k], all[k] ? all[k] | copy : 0, __ATOMIC_RELAXED);
    }
}
// A hit record's fields (main+0x1a56360 writes them from the attack sensor; the same offsets as Link's, hit_hook.c)
enum { HR_DIR = 0x0c, HR_PART = 0x18, HR_AT = 0x40, HR_VEL = 0x4c, HR_TYPE = 0x90, HR_ELEM = 0x96, HR_POWER = 0xa0, HR_FACTOR = 0xa4, HR_IMPULSE = 0xa8,
       HR_FROM = 0xb0, HR_ATTR = 0x1b0, HR_TAG = 0x1b8, HR_SIZE = 0x1c0 };
// Was it this player's own attack? Not another enemy's blow, and not a thing that every game has (a device, a barrel, a build): those hit
// the enemy in its owner's world as well, and would count twice.
static int sp_kind_ok(const char *name);   // coop_spawn.inc
static int fused_attached(uint64_t a);     // coop.c
static uint64_t p2_key_any(uint64_t a);    // coop_phys2.inc
static int enemy_hit_own(uint64_t att) {
    char nm[48] = "";
    if (att == g_player || !actor_name(att, nm)) return 1;
    if (enemy_attacks(att) || !strncmp(nm, "Enemy_", 6)) return 0;
    if (!sp_kind_ok(nm) || fused_attached(att) || !p2_key_any(att)) return 1;   // a weapon, an arrow, something thrown, a part on a weapon
    static uint64_t last;   // (several threads; a line too many is no harm)
    static int said;
    if (__atomic_exchange_n(&last, att, __ATOMIC_RELAXED) != att && __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 60) rt_log("coop: hits: %s touched an enemy here: it counts in the game that runs the enemy", nm);
    return 0;
}
static void enemy_hit_filled(const uint8_t *r, uint64_t att, uint64_t tgt) {   // something of this world hit tgt
    int known = 0;
    for (int i = 0; i < EN_MAX && !known; i++) known = (__atomic_load_n(&g_en_attackers[i * ATT_EACH], __ATOMIC_RELAXED) & ~1ull) == tgt;
    if (!known || !enemy_hit_own(att)) return;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < EN_MAX; i++) {
        if (g_en_actor[i] != tgt || !g_en.e[i].used) continue;
        EnRec *e = &g_en.e[i];
        EnHit h = {.type = r[HR_TYPE], .intensity = r[HR_TYPE + 1], .heavy = r[HR_TYPE + 2], .knock = r[HR_TYPE + 3], .elem = r[HR_ELEM] | r[HR_ELEM + 1] << 8};
        float at[3], p[3];
        memcpy(&h.tag, r + HR_TAG, 4), memcpy(&h.attr, r + HR_ATTR, 8), memcpy(&h.impulse, r + HR_IMPULSE, 4);
        memcpy(&h.part[0], r + HR_PART, 4), memcpy(&h.part[1], r + HR_PART + 8, 4);
        memcpy(h.dir, r + HR_DIR, 12), memcpy(at, r + HR_AT, 12), memcpy(h.vel, r + HR_VEL, 12), memcpy(h.from, r + HR_FROM, 12);
        int ok = rd(tgt + POS_AT, p, 12) && sane3(at, 3, WORLD_M) && sane3(h.vel, 3, 1000) && sane3(h.from, 3, WORLD_M) && sane3(h.dir, 3, 1.01f) && sane3(&h.impulse, 1, 1e5f);
        for (int k = 0; ok && k < 3; k++) h.at[k] = at[k] - p[k], ok = fabsf(h.at[k]) < 50;
        en_own_hit(&g_en, e, ok ? &h : NULL, plat_now_ms());
        break;
    }
    plat_mutex_unlock(&g_lock);
}
static PlatMutex g_hitin_lock = PLAT_MUTEX_INIT;
static struct { ActorRef ref; uint64_t ms; EnHit h; } g_hitin[EN_HITS];   // others' attacks on the enemies here, for the damage step
static int g_nhitin;
static void hits_forget(uint64_t a) {   // under g_lock: a is no enemy of the session any more
    plat_mutex_lock(&g_hitin_lock);
    int n = 0;
    for (int i = 0; i < g_nhitin; i++) if (g_hitin[i].ref.actor != a) g_hitin[n++] = g_hitin[i];
    __atomic_store_n(&g_nhitin, n, __ATOMIC_RELEASE);
    plat_mutex_unlock(&g_hitin_lock);
}
static void enemies_hits_in(uint64_t ms) {   // under g_lock
    EnHit h;
    for (EnRec *r; (r = en_hit_next(&g_en, &h)) != NULL;) {
        int i = (int)(r - g_en.e);
        if (!g_en_actor[i]) continue;
        plat_mutex_lock(&g_hitin_lock);
        if (g_nhitin < EN_HITS) g_hitin[g_nhitin].ref = g_eh[i].ref, g_hitin[g_nhitin].ms = ms, g_hitin[g_nhitin].h = h, __atomic_store_n(&g_nhitin, g_nhitin + 1, __ATOMIC_RELEASE);
        plat_mutex_unlock(&g_hitin_lock);
        static int said;
        if (said++ < 200) rt_log("coop: another player's hit on %s: type %d, strength %d, knock-back %d, elements %#x", r->name, h.type, h.intensity, h.knock, h.elem);
    }
    plat_mutex_lock(&g_hitin_lock);   // an actor that takes no step any more never fetches its own
    int n = 0;
    for (int i = 0; i < g_nhitin; i++) if (en_ago(ms, g_hitin[i].ms) < 500) g_hitin[n++] = g_hitin[i];
    __atomic_store_n(&g_nhitin, n, __ATOMIC_RELEASE);
    plat_mutex_unlock(&g_hitin_lock);
}
void coop_hits_add(uint64_t actor, uint64_t list) {   // the actor's own damage step, a job thread
    if (!__atomic_load_n(&g_nhitin, __ATOMIC_ACQUIRE)) return;
    EnHit h[4];
    int n = 0;
    plat_mutex_lock(&g_hitin_lock);
    for (int i = 0; i < g_nhitin && n < 4;) {
        if (g_hitin[i].ref.actor != actor) { i++; continue; }
        if (actor_ref_valid(&g_hitin[i].ref)) h[n++] = g_hitin[i].h;   // (else another actor has that place in memory now)
        g_hitin[i] = g_hitin[g_nhitin - 1], __atomic_store_n(&g_nhitin, g_nhitin - 1, __ATOMIC_RELEASE);
    }
    plat_mutex_unlock(&g_hitin_lock);
    uint32_t cap = 0, count = 0;
    uint64_t recs = 0;
    float p[3];
    if (!n || !rd(list + 8, &cap, 4) || !rd(list + 0x10, &recs, 8) || !rd(list + 0x18, &count, 4) || !plausible(recs) || cap > 64 || !rd(actor + POS_AT, p, 12)) return;
    for (int i = 0; i < n && count < cap; i++) {   // the slot is as the game cleared it after the last step (main+0x1a550d4): no actor, no shape
        uint64_t slot = recs + (uint64_t)count * HR_SIZE;
        uint8_t r[HR_SIZE];
        if (!rd(slot, r, sizeof r)) break;
        float at[3] = {p[0] + h[i].at[0], p[1] + h[i].at[1], p[2] + h[i].at[2]}, one = 1;
        int32_t none = 0;   // the life it took comes with the totals
        r[10] = 0;
        memcpy(r + HR_PART, &h[i].part[0], 4), memcpy(r + HR_PART + 8, &h[i].part[1], 4);
        r[HR_TYPE] = (uint8_t)h[i].type, r[HR_TYPE + 1] = (uint8_t)h[i].intensity, r[HR_TYPE + 2] = (uint8_t)h[i].heavy, r[HR_TYPE + 3] = (uint8_t)h[i].knock;
        r[HR_ELEM] = (uint8_t)h[i].elem, r[HR_ELEM + 1] = (uint8_t)(h[i].elem >> 8);
        memcpy(r + HR_DIR, h[i].dir, 12), memcpy(r + HR_AT, at, 12), memcpy(r + HR_VEL, h[i].vel, 12), memcpy(r + HR_FROM, h[i].from, 12);
        memcpy(r + HR_POWER, &none, 4), memcpy(r + HR_FACTOR, &one, 4), memcpy(r + HR_IMPULSE, &h[i].impulse, 4);
        memcpy(r + HR_ATTR, &h[i].attr, 8), memcpy(r + HR_TAG, &h[i].tag, 4);
        wr(slot, r, sizeof r), count++;
    }
    wr(list + 0x18, &count, 4);
}
static void enemies_tick(Cpu *c, double t, int walked) {
    enemies_made(c, plat_now_ms());
    plat_mutex_lock(&g_lock);
    uint64_t ms = plat_now_ms();
    enemies_reload(t, ms);
    enemies_session(t, ms);
    enemies_actors(t, ms), enemies_copies(), enemies_hits_in(ms);
    if (walked) enemies_found(ms), enemies_pair(ms);
    en_tick(&g_en, ms);
    enemies_stats();
    static uint64_t next;
    if (ms >= next && en_others(&g_en)) {
        next = ms + 33;
        parts_send(t);
        char out[2048];
        size_t n = eshot_lines(out, sizeof out);
        if (n) line_send(out, n);
    }
    plat_mutex_unlock(&g_lock);
    if (walked) enemies_ask(c, t, plat_now_ms());
    enemies_go(c);
}
// Lines of other games (the network threads). from: whose connection, -1 not known here (the relay checked the line's own word).
static void enemy_line(const char *line, int from) {
    plat_mutex_lock(&g_lock);
    en_line(&g_en, line, from, plat_now_ms());
    plat_mutex_unlock(&g_lock);
}
static void enemy_heard(int id) {   // any line of theirs
    plat_mutex_lock(&g_lock);
    en_heard(&g_en, id, plat_now_ms());
    plat_mutex_unlock(&g_lock);
}
static void enemy_player_left(int id) {
    plat_mutex_lock(&g_lock);
    en_player_gone(&g_en, id, plat_now_ms());
    plat_mutex_unlock(&g_lock);
}
// ---- the owner's AI taken by the copies. An enemy's AI ("BSA", found by a static read of the code, confirmed live on a Flux Construct) has
// three layers: a brain picks a BrainVerb (u32 bsa+0x58; bsa = [[actor+0x228]+0x158]), a scheduler runs an action sequence for it, and five
// action slots each run an ActionVerb. Every E s line carries the owner's brain verb, the form its AI is in and its transform ints; the
// copy takes those, and its own scheduler picks the same kind of action. (Asking a copy for the owner's single actions crashed it: a
// Construct's Transform frees a node its own AI step still uses.) Copying the AI's memory is not possible: pointers and timers.
#define BSA_BRAIN_SET 0x7000ad9844ull
#define FORM_SET 0x700088d524ull     // (bsa+0x1a88, const char **key, 1): the game's form change
#define FORM_APPLY 0x700088d794ull   // (bsa): the form's brain/action verb attributes
#define BRAIN_VERBS 1024     // above every brain verb: a number past it is no verb
static const char *const kTransformInts[3] = {"PrevTransformType", "NextTransformType", "RequestTransformType"};
static uint64_t ai_bsa(uint64_t a) {
    uint64_t comps = 0, bsa = 0;
    return rd(a + 0x228, &comps, 8) && comps && rd(comps + 0x158, &bsa, 8) ? bsa : 0;
}
// The form key an AI is in ([bsa+0x2628], a string), "" when it can't be read. A Horriblin's are Creeping, Hanging and
// HangingUpsideDown, with the game's own default (cReservedDefaultFormChangeKey) for on its feet: the FormChangeActionSeqContainers
// of its BSA/SchedulerParam. So the form is also whether it clings, and its copy gets the ceiling's actions with it.
static void ai_form_key(uint64_t bsa, char out[48]) {
    uint64_t kp = 0;
    char tmp[48];
    out[0] = 0;
    if (!rd(bsa + 0x2628, &kp, 8) || !kp || !rd(kp, tmp, sizeof tmp)) return;
    tmp[47] = 0;
    if (rule_ai_key(tmp)) memcpy(out, tmp, 48);
}
static int ai_sync_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_AI_SYNC");
        on = !(e && *e == '0');
        rt_log("coop: AI sync %s", on ? "on: another player's enemies here do what their owner's do (TOTK_COOP_AI_SYNC=0 turns it off)"
                                      : "off (TOTK_COOP_AI_SYNC=0): each game's enemies choose for themselves");
    }
    return on;
}
// An int of an actor's AI blackboard by name: bb = [[[actor+0x228]+0]+0x10], ints: count u32 [bb+0x98], names char*[] at
// [bb+0xa0], values i32[] at [bb+0xb0]. Address of the value (0 when not there), and the value into *v.
static uint64_t ai_bb_int(uint64_t a, const char *name, int *v) {
    uint64_t comps = 0, ai = 0, bb = 0, names = 0, vals = 0;
    uint32_t n = 0;
    if (!rd(a + 0x228, &comps, 8) || !comps || !rd(comps, &ai, 8) || !ai || !rd(ai + 0x10, &bb, 8) || !bb || !rd(bb + 0x98, &n, 4) ||
        n > 256 || !rd(bb + 0xa0, &names, 8) || !names || !rd(bb + 0xb0, &vals, 8) || !vals)
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t sp = 0;
        char nm[40] = "";
        if (!rd(names + 8 * i, &sp, 8) || !sp || !rd(sp, nm, sizeof nm - 1)) continue;
        nm[39] = 0;
        if (strcmp(nm, name)) continue;
        uint64_t at = vals + 4 * i;
        int32_t x;
        if (!rd(at, &x, 4)) return 0;
        if (v) *v = x;
        return at;
    }
    return 0;
}
static void enemy_ai_read(uint64_t a, EnRec *r) {   // one this game runs: what its lines say of its AI. Under g_lock
    EnAi ai = {.brain = -1, .tr = {-9, -9, -9}};
    uint64_t bsa = ai_sync_on() && !r->boss ? ai_bsa(a) : 0;
    uint32_t v;
    if (bsa) {
        if (rd(bsa + 0x58, &v, 4) && v < BRAIN_VERBS) ai.brain = (int)v;
        ai_form_key(bsa, ai.form);
        if (!en_plain(ai.form)) ai.form[0] = 0;
        if (!strncmp(r->name, "Enemy_Zonau_", 12))   // only Constructs have them
            for (int q = 0; q < 3; q++) if (!ai_bb_int(a, kTransformInts[q], &ai.tr[q]) || ai.tr[q] < -9 || ai.tr[q] > 63) ai.tr[q] = -9;
    }
    if (ai.brain != r->ai.brain || strcmp(ai.form, r->ai.form) || memcmp(ai.tr, r->ai.tr, sizeof ai.tr)) r->dirty = 1;
    r->ai = ai;
}
// What an enemy of this game holds (EquipmentUser dynamic slots 0 weapon, 3 bow, 4 shield, and what is fused to each), so that a copy made
// for a game whose world does not have it holds the same.
static void enemy_hands_read(uint64_t a, EnRec *r) {   // under g_lock
    static const int slot[3] = {0, 3, 4};
    uint64_t comps = 0, eu = 0;
    char all[EN_HANDS] = "";
    size_t n = 0;
    int have = rd64(a + 0x228, &comps) && plausible(comps) && rd64(comps + 0x230, &eu) && plausible(eu);
    for (int i = 0; i < 3; i++) {
        char nm[48] = "", fu[48] = "";
        uint64_t piece = have ? eu_dyn_piece(eu, slot[i]) : 0, part = piece ? weapon_fused_part(piece) : 0;
        if (!piece || !actor_name(piece, nm) || !en_plain(nm)) snprintf(nm, sizeof nm, "-");
        else if (!part || !actor_name(part, fu) || !en_plain(fu)) fu[0] = 0;
        n += (size_t)snprintf(all + n, sizeof all - n, "%s%s%s%s", i ? "," : "", nm, fu[0] ? "+" : "", fu);
        if (n >= sizeof all) return;
    }
    if (strcmp(all, r->hands)) snprintf(r->hands, sizeof r->hands, "%s", all), r->dirty = 1;
}
static void spawn_hands(const char *hands) {   // for the next spawn_w: by the blackboard's own names for them
    static const char *const kSlot[3] = {"Weapon", "Bow", "Shield"};
    for (int i = 0; i < 3; i++) {
        char nm[48], fu[48], key[48];
        if (!hands[0] || !en_hand(hands, i, nm, fu) || strncmp(nm, "Weapon_", 7)) continue;
        snprintf(key, sizeof key, "EquipmentUser_%s", kSlot[i]), spawn_bb_str(key, nm);
        snprintf(key, sizeof key, "EquipmentUser_Attachment_%s", kSlot[i]);
        if (fu[0] && i != 1) spawn_bb_str(key, fu);   // (nothing is fused to a bow)
    }
}
static const char *const *ai_intern(const char *s) {   // a string the game may keep a pointer to, and where that pointer is: neither ever changes
    static const char *pool[256];
    static int n;
    for (int i = 0; i < n; i++)
        if (!strcmp(pool[i], s)) return &pool[i];
    if (n == 256) return NULL;
    pool[n] = strdup(s);
    return &pool[n++];
}
// The copy's own AI step (coop_hooks.c host_ai_step, main+0x43c7d4, x0 = its BSA). Here, inside its own AI step, as the game's own nodes
// ask: from the frame hook the requests raced its AI tick and the copy crashed on a freed node.
static void eshot_ai_step(Cpu *c, uint64_t actor);   // coop_shots.inc
void coop_ai_step(Cpu *c, uint64_t bsa) {
    uint64_t actor = 0;
    if (!g_role || !rd(bsa + 0x18, &actor, 8) || !actor) return;
    eshot_ai_step(c, actor);
    if (!ai_sync_on()) return;
    int tr[3], want = -1, ask_form = 0, ask_brain = 0;
    const char *form = NULL, *const *slot = NULL;   // slot: where the form string is kept for good
    char name[48], key[48];
    uint32_t brain = 0;
    ai_form_key(bsa, key);
    if (!rd(bsa + 0x58, &brain, 4)) return;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    EnRec *r = enemy_copy(actor);
    if (r && (r->boss || r->end != EN_ALIVE || r->shown == 0 || !r->n)) r = NULL;   // a beaten one dies its own way
    if (r) {
        EnHere *h = enemy_here(r);
        snprintf(name, sizeof name, "%s", r->name);
        slot = r->ai.form[0] ? ai_intern(r->ai.form) : NULL, form = slot ? *slot : NULL, memcpy(tr, r->ai.tr, sizeof tr), want = r->ai.brain;
        ask_form = form && key[0] && rule_ai_ask(!strcmp(form, key), form != h->form_set, &h->form_off, t);
        if (form) h->form_set = form;
        if (want >= 0 && want < BRAIN_VERBS) ask_brain = rule_ai_ask(brain == (uint32_t)want, want != h->brain_set, &h->brain_off, t), h->brain_set = want;
    }
    plat_mutex_unlock(&g_lock);
    if (!r) return;
    if (ask_form) {
        // The form through the game's own setter: 0x88d524(bsa+0x1a88, &key, 1) sets the key (+0x2628, compared by pointer with the default
        // literal, then by content: our interned string is fine), the form-changed flag and each brain verb's per-form ActionSeq container;
        // 0x88d794(bsa) applies the form's verb attributes; then [bsa+0x24] |= 0x4000, as the game's callers do (0x1860e08..). Poking
        // +0x2628 alone left the old form's containers: every real Construct command crashed the copy.
        rt_call(c, FORM_SET, 3, bsa + 0x1a88, (uint64_t)(uintptr_t)slot, (uint64_t)1);
        rt_call(c, FORM_APPLY, 1, bsa);
        uint32_t f24 = 0;
        if (rd(bsa + 0x24, &f24, 4)) f24 |= 0x4000, wr(bsa + 0x24, &f24, 4);
        static unsigned said;
        if (said++ < 60) rt_log("coop: AI sync: %s %#llx: form %s, was %s (the game's form change)", name, (unsigned long long)actor, form, key);
    }
    if (tr[0] != -9 || tr[1] != -9 || tr[2] != -9)
        for (int q = 0; q < 3; q++) {
            int cur;
            uint64_t at = ai_bb_int(actor, kTransformInts[q], &cur);
            if (at && cur != tr[q] && tr[q] != -9) wr(at, &tr[q], 4);
        }
    if (ask_brain) {
        rt_call(c, BSA_BRAIN_SET, 3, bsa, (uint64_t)(uint32_t)want, (uint64_t)1);
        static int said;
        if (said++ < 40) rt_log("coop: AI sync: %s %#llx: its own brain on the owner's (verb %d, was %u)", name, (unsigned long long)actor, want, brain);
    }
}

// ---- an ordinary enemy's things: what it holds, throws or fires (a Bokoblin's rock, a Construct's rocket) follow the owner's.
#define PART_DELAY_S 0.12   // a thing is shown this far behind, between the owner's last two poses
enum { PART_POSES = 96 };
typedef struct { int owner; uint64_t enemy, id; float pos[3], rot[9], prev_pos[3], prev_rot[9]; double seen, prev_seen; int have_prev; uint64_t local; Body body; double body_tried;
                 char part[40]; } PartPose;   // part: the thing's name
static PartPose g_part[PART_POSES];   // the owners' things (g_lock)
// The Construct's own parts in their own order: the game keeps {parent, child} links (16 bytes each) in a table reached as
// [[core+0x168]+0x2c8]; the core's links, in table order, are its blocks (27 for a Flux Construct I, the same order in
// every game; a slot keeps its index when the Construct makes that block again). Found in a running game:
// stable over time, exactly the Construct's blocks. FLUX_LINKS_SPAN bytes of the table are read.
#define FLUX_LINKS_SPAN 0x4000
static int flux_children(uint64_t core, uint64_t *out, int max) {
    uint64_t c1 = 0, P = 0;
    if (!rd(core + 0x168, &c1, 8) || !c1 || !rd(c1 + 0x2c8, &P, 8) || !P) return 0;
    static __thread uint64_t buf[FLUX_LINKS_SPAN / 8];
    if (!rd(P, buf, sizeof buf)) return 0;
    int n = 0;
    for (int i = 0; i + 1 < FLUX_LINKS_SPAN / 8 && n < max; i++)
        if (buf[i] == core && buf[i + 1] > 0x100000000ull && buf[i + 1] < 0x800000000000ull) out[n++] = buf[i + 1], i++;
    return n;
}


// They are found by the game's own links: the enemy's {parent, child} entries in the link table
// (flux_children), kept for the thing's lifetime by address + name (a thrown rock leaves the link list when it is let go:
// ), so each enemy has its things in the order first seen. The owner sends each thing while it is let go (out of the
// enemy's live links: in flight, lying, burning) as "F <owner> <enemy> <n> <name> <pose>", n = its number among the enemy's things of
// that name; the other games pin the same-numbered thing of that name of their copy of the enemy to it (parts_follow),
// so the copy's own rock leaves its hand and flies where the owner's does. Never a loose copy: a game whose copy has no
// such thing shows none (counted: "no thing of its own"). Things held in the hand follow the hand (both games' enemy
// bodies already match), so they are not sent. Enemies (a Moblin's thrown Bokoblin) and placed things are not parts.
// TOTK_COOP_PARTS=0 turns it off.
#define PARTS_ENEMIES 32
#define PARTS_PER 16
static struct { uint64_t enemy; uint64_t a[PARTS_PER]; char nm[PARTS_PER][40]; int n; double seen; } g_ekids[PARTS_ENEMIES];
static int parts_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_PARTS");
        on = !(e && *e == '0');
    }
    return on;
}
// An enemy's things, kept (sticky); returns the entry, or -1. live/nlive: its links now.
static int parts_kept(uint64_t enemy, uint64_t *live, int *nlive) {
    double t = now_s();
    int k = -1, fr = -1;
    for (int i = 0; i < PARTS_ENEMIES && k < 0; i++) {
        if (g_ekids[i].enemy == enemy) k = i;
        else if (fr < 0 && (!g_ekids[i].enemy || t - g_ekids[i].seen > 10)) fr = i;
    }
    *nlive = flux_children(enemy, live, PARTS_PER * 2);
    if (k < 0) {
        if (fr < 0 || *nlive <= 0) return -1;
        k = fr, memset(&g_ekids[k], 0, sizeof g_ekids[k]), g_ekids[k].enemy = enemy;
    }
    g_ekids[k].seen = t;
    for (int i = 0; i < g_ekids[k].n; i++) {   // a thing gone (freed, the address reused by another) leaves its number empty
        char nm[48];
        if (g_ekids[k].a[i] && !(actor_name(g_ekids[k].a[i], nm) && !strncmp(nm, g_ekids[k].nm[i], sizeof g_ekids[k].nm[i] - 1)))
            g_ekids[k].a[i] = 0;
    }
    for (int j = 0; j < *nlive; j++) {
        int dup = 0;
        for (int q = 0; q < g_ekids[k].n && !dup; q++) dup = g_ekids[k].a[q] == live[j];
        char nm[48];
        if (dup || !actor_name(live[j], nm) || !strncmp(nm, "Enemy_", 6) || !strcmp(nm, "Player") || placement_hash(live[j])) continue;
        if (g_ekids[k].n < PARTS_PER) {
            g_ekids[k].a[g_ekids[k].n] = live[j], snprintf(g_ekids[k].nm[g_ekids[k].n], sizeof g_ekids[k].nm[0], "%s", nm);
            g_ekids[k].n++;
        }
    }
    return k;
}
// The n-th (0-based) kept thing named nm of an enemy, or 0.
static uint64_t part_by_number(uint64_t enemy, const char *nm, int n) {
    uint64_t live[PARTS_PER * 2];
    int nl = 0, k = parts_kept(enemy, live, &nl);
    if (k < 0) return 0;
    for (int i = 0, c = 0; i < g_ekids[k].n; i++)
        if (!strcmp(g_ekids[k].nm[i], nm) && c++ == n) return g_ekids[k].a[i];
    return 0;
}
static void parts_send(double t) {   // the enemies this game runs that somebody else is near. Under g_lock
    (void)t;
    if (!parts_on()) return;
    static unsigned long nsent;
    for (int i = 0; i < EN_MAX; i++) {
        const EnRec *r = &g_en.e[i];
        uint64_t e = g_en_actor[i], live[PARTS_PER * 2];
        int nl = 0;
        if (!e || !r->used || !en_mine(&g_en, r) || r->boss || !en_in_range(&g_en, r->pos, EN_RANGE_M)) continue;
        if (!strncmp(r->name, "Enemy_Zonau_BlockMaster", 23)) continue;
        int k = parts_kept(e, live, &nl);
        if (k < 0) continue;
        for (int j = 0; j < g_ekids[k].n; j++) {
            uint64_t a = g_ekids[k].a[j];
            float p[3], m[9];
            if (shot_kind(g_ekids[k].nm[j]) == SHOT_ARROW) continue;   // an arrow: coop_shots.inc
            if (!a || in_set(live, nl, a) || !rd(a + POS_AT, p, 12) || !rd(a + ROT_AT, m, 36)) continue;   // still held: follows the hand
            int num = 0;
            for (int q = 0; q < j; q++) num += !strcmp(g_ekids[k].nm[q], g_ekids[k].nm[j]);
            char line[320];
            int n = snprintf(line, sizeof line, "F %d %llx %d %s %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n", g_en.me, (unsigned long long)r->key, num,
                             g_ekids[k].nm[j], p[0], p[1], p[2], m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8]);
            if (n > 0 && n < (int)sizeof line) line_send(line, (size_t)n);
            if (nsent++ % 600 == 0) rt_log("coop: parts: %s %#llx: its %s #%d let go: sent to the others", r->name, (unsigned long long)e,
                                          g_ekids[k].nm[j], num);
        }
    }
}

static void part_line(const char *line) {   // a network thread: a thing of another game's enemy
    unsigned long long e = 0, id = 0;
    int idx = -1, owner = -1;
    float p[3], r[9];
    char part[40];
    if (sscanf(line, "F %d %llx %d %39s %f %f %f %f %f %f %f %f %f %f %f %f", &owner, &e, &idx, part, &p[0], &p[1], &p[2], &r[0], &r[1], &r[2], &r[3], &r[4],
               &r[5], &r[6], &r[7], &r[8]) != 16 || !e || owner < 0 || owner >= COOP_PLAYERS || idx < 0 || idx >= PARTS_PER || !shot_num(p, 3, 20000) || !shot_num(r, 9, 1.01f))
        return;
    id = (unsigned long long)idx + 1;   // (0 is an empty entry)
    double t = now_s();
    plat_mutex_lock(&g_lock);
    int k = 0, free_k = -1;
    for (; k < PART_POSES && !(g_part[k].owner == owner && g_part[k].enemy == e && g_part[k].id == id && !strcmp(g_part[k].part, part)); k++)
        if (free_k < 0 && (!g_part[k].id || t - g_part[k].seen > 5)) free_k = k;
    if (k == PART_POSES && free_k >= 0)
        k = free_k, memset(&g_part[k], 0, sizeof g_part[k]), g_part[k].owner = owner, g_part[k].enemy = e, g_part[k].id = id, snprintf(g_part[k].part, sizeof g_part[k].part, "%s", part);
    if (k < PART_POSES) {
        PartPose *b = &g_part[k];
        if (b->seen > 0 && t > b->seen) memcpy(b->prev_pos, b->pos, 12), memcpy(b->prev_rot, b->rot, 36), b->prev_seen = b->seen, b->have_prev = 1;
        memcpy(b->pos, p, 12), memcpy(b->rot, r, 36), b->seen = t;
    }
    plat_mutex_unlock(&g_lock);
}

// The game thread, every frame: each thing of another game's enemy seen lately is bound to the
// same-numbered thing of this game's copy, then pinned to the owner's pose: actor place, rotation, body.
static void parts_follow(double t) {
    if (!g_role) return;
    plat_mutex_lock(&g_lock);
    for (int k = 0; k < PART_POSES; k++) {
        PartPose *b = &g_part[k];
        if (!b->part[0] || !b->id || t - b->seen > 0.5) continue;
        const EnRec *m = enemy_shown(b->owner, b->enemy);
        if (!m) continue;
        char nm[48];
        if (b->part[0]) {   // the same-numbered thing of that name of this game's copy
            uint64_t want = part_by_number(enemy_actor(m), b->part, (int)b->id - 1);
            static int said_none, said_part;
            if (!want && said_none++ < 20)
                rt_log("coop: parts: their %s #%d of %#llx: no thing of its own here (shown as none)", b->part, (int)b->id - 1,
                       (unsigned long long)b->enemy);
            if (want != b->local) {
                if (want && said_part++ < 40) rt_log("coop: parts: their %s #%d is %#llx here", b->part, (int)b->id - 1, (unsigned long long)want);
                b->local = want, b->body.actor = 0, b->body.near = 0;
            }
            if (!b->local) continue;
        }
        if (b->body.actor != b->local && t - b->body_tried > 1) {
            actor_name(b->local, nm);
            if (!body_find_near(b->local, &b->body, nm, 1.5, NULL)) b->body_tried = t;
        }
        float sp[3], sr[9];   // between the last two poses, PART_DELAY_S behind (no jump interpolated over 5 m)
        memcpy(sp, b->pos, 12), memcpy(sr, b->rot, 36);
        if (b->have_prev && b->seen > b->prev_seen) {
            double f = (t - PART_DELAY_S - b->prev_seen) / (b->seen - b->prev_seen);
            float dx = b->pos[0] - b->prev_pos[0], dy = b->pos[1] - b->prev_pos[1], dz = b->pos[2] - b->prev_pos[2];
            if (f < 1 && dx * dx + dy * dy + dz * dz < 25) {
                if (f < 0) f = 0;
                for (int i = 0; i < 3; i++) sp[i] = b->prev_pos[i] + (float)f * (b->pos[i] - b->prev_pos[i]);
                rot_between(b->prev_rot, b->rot, (float)f, sr);
            }
        }
        pin_set(b->local, sp, sr);   // drawn at this pose after the physics step too (coop_pose_override)
        b->body.turn = 1;
        if (b->body.actor == b->local && !body_place(&b->body, sp, sr)) b->body.actor = 0;
        place(b->local, sp);
        wr(b->local + ROT_AT, sr, 36);
    }
    plat_mutex_unlock(&g_lock);
}
