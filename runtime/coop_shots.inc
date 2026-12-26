// Enemies' shots (part of coop.c). Every shot in the game passes the Shooter's launch 0x1bfbc44 (coop_hooks.c host_shot):
// x0 the Shooter, x1 the pool slot (the projectile's link at +0x20), x3 and x5 the launch's two vectors and w4 a flag; the slot
// keeps them at +0x7c, +0xa0 and bit 3 of +0xd9, and the projectile flies from them by itself. So a copy given its owner's three
// arguments fires its owner's shot: nothing is steered in flight.
//   "j s <owner> <shot> <enemy> <flag> <vec3> <vec3> <name>"   an enemy the owner simulates fired
//   "j p <owner> <shot> <x> <y> <z> <3x3>"                     a ball in flight (for games that show a stand-in)
//   "j e <owner> <shot> <x> <y> <z> <why>"                     it ended (back in its pool; why as coop_shot_why, 0 unknown)
// Pairing (coop_shots.h): the copy's own shot takes the waiting owner's arguments; one fired before its owner's, or never fired by
// the owner, goes back to its pool on the next frame; an owner's shot no copy fires is made: an arrow by the copy's own bow, a
// ball as a display copy that follows the owner's poses. Each game's shots hurt only its own Link: what a copy's shot does to
// anything else is refused at the hit gate (coop_hit_refused), since the owner's game counts it.
static int eshots_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_COOP_ENEMY_SHOTS");
        on = !(e && *e == '0');
        if (!on) rt_log("coop: shots: enemies' shots not shared (TOTK_COOP_ENEMY_SHOTS=0)");
    }
    return on;
}
enum { ESHOT_OWN = 16, ESHOT_KEEP_S = 12, ESHOT_SLEEP = 16 };
static struct { ActorRef ref; uint32_t id; int kind, why; double at; } g_eshot_own[ESHOT_OWN];   // our enemies' shots in flight (g_lock)
static uint32_t g_eshot_next = 1;
static ShotBook g_eshots;                                // the others' (g_lock)
static struct { ActorRef ref; int ball, ended; float at[3], rot[9]; int have_pose; double end_at; } g_eshot_in[SHOTS_IN];   // by place in g_eshots.in
static ActorRef g_eshot_sleep[ESHOT_SLEEP];              // copies' shots to take back (g_lock)
static int g_neshot_sleep;
// (g_eshot_snap, by the hit gate above: the shots standing for an owner's here, read without a lock)
static volatile int g_eshot_waiting;                     // arrows to be fired by a copy (its AI step looks only then)
// The shot this thread is making a copy fire (eshot_ai_step): AI steps run on several of the game's threads.
static __thread struct { uint64_t copy, made; ShotLine s; } t_eshot;
static __thread int t_eshot_place = -1;                  // the owner's shot the launch now running stands for

// The copy's thing of that name already flies where its owner's does ("F" lines: a rock let go of by hand). Under g_lock.
static int eshot_is_part(unsigned long long enemy, const char *name, double t) {
    for (int k = 0; k < FLUX_BLOCKS; k++)
        if (g_flux[k].enemy == enemy && g_flux[k].local && t - g_flux[k].seen < 0.5 && !strcmp(g_flux[k].part, name)) return 1;
    return 0;
}
// The mirror this shooter is the copy of, when its shots follow the owner's. Under g_lock.
static Mirror *eshot_mirror(uint64_t shooter, double t) {
    Mirror *m = mirror_of(shooter);
    return m && !boss_local(m->name) && t - m->seen < 3 ? m : NULL;
}
// The arguments are pointed at our own vectors, never written through: without an aim the game passes its constant zero vector
// (main+0x2d027bc). The launch copies them into the slot.
static void eshot_take_args(const ShotLine *s, uint64_t *start, uint64_t *aim, uint64_t *flag) {
    static __thread float vs[4], va[4];
    memcpy(vs, s->start, 12), memcpy(va, s->aim, 12);
    *start = (uint64_t)(uintptr_t)vs, *aim = (uint64_t)(uintptr_t)va;
    *flag = (*flag & ~1ull) | (uint64_t)s->flag;
}
// Before a launch, on the shooter's thread.
static void eshot_before(uint64_t shooter, uint64_t slot, uint64_t *start, uint64_t *aim, uint64_t *flag) {
    t_eshot_place = -1;
    if (!eshots_on()) return;
    if (t_eshot.copy && t_eshot.copy == shooter) { eshot_take_args(&t_eshot.s, start, aim, flag); return; }
    char name[48] = "";
    uint64_t proj = link_actor(slot + 0x20);
    if (!proj || !actor_name(proj, name) || shot_kind(name) == SHOT_NONE) return;
    double t = now_s();
    plat_mutex_lock(&g_lock);
    Mirror *m = eshot_mirror(shooter, t);
    if (m && !eshot_is_part(m->host_id, name, t)) {
        int k = shot_fired(&g_eshots, m->from, m->host_id, name, t);
        if (k >= 0) {
            memset(&g_eshot_in[k], 0, sizeof g_eshot_in[k]);
            eshot_take_args(&g_eshots.in[k].s, start, aim, flag), t_eshot_place = k;
        }
        static int said;
        if (said++ < 40) rt_log("coop: shots: %s's copy fires %s: %s", m->name, name, k >= 0 ? "its owner's shot" :
                                shot_kind(name) == SHOT_STREAM ? "its own" : "its owner's hasn't: taken back");
        if (k < 0 && shot_kind(name) != SHOT_STREAM) t_eshot_place = -2;
    }
    plat_mutex_unlock(&g_lock);
}
// After it. 1: it was an enemy's.
static int eshot_after(uint64_t shooter, uint64_t slot, const float start[3], const float aim[3], int flag) {
    int place = t_eshot_place;
    t_eshot_place = -1;
    if (!eshots_on()) return 0;
    uint64_t proj = link_actor(slot + 0x20);
    if (t_eshot.copy && t_eshot.copy == shooter) {
        if (!t_eshot.made) t_eshot.made = proj;
        return 1;
    }
    if (place >= 0 || place == -2) {
        plat_mutex_lock(&g_lock);
        if (place >= 0) {
            if (proj) actor_ref_set(&g_eshot_in[place].ref, proj), __atomic_store_n(&g_eshot_snap[place], proj, __ATOMIC_RELAXED);
        } else if (proj && g_neshot_sleep < ESHOT_SLEEP) actor_ref_set(&g_eshot_sleep[g_neshot_sleep++], proj);
        plat_mutex_unlock(&g_lock);
        return 1;
    }
    char en[48], name[48];
    if (!proj || !actor_name(shooter, en) || strncmp(en, "Enemy_", 6)) return 0;
    if (!actor_name(proj, name) || shot_kind(name) == SHOT_NONE) {
        static char seen[24][40];   // which kinds the sync leaves out: once each
        static int n;
        plat_mutex_lock(&g_lock);
        int i = 0;
        while (i < n && strncmp(seen[i], name, 39)) i++;
        if (proj && i == n && n < 24) snprintf(seen[n++], sizeof seen[0], "%.39s", name), rt_log("coop: shots: %s fired %s: not shared (each game's own)", en, name);
        plat_mutex_unlock(&g_lock);
        return 1;
    }
    float p[3];
    if (boss_local(en) || boss_part_name(en) || !rd(shooter + POS_AT, p, 12) || solo_pos(p) >= 0 || !enemy_mine(shooter)) return 1;
    ShotLine s = {.owner = my_id(), .kind = shot_kind(name), .flag = flag, .enemy = shooter};
    memcpy(s.start, start, 12), memcpy(s.aim, aim, 12), snprintf(s.name, sizeof s.name, "%.39s", name);
    char line[320];
    plat_mutex_lock(&g_lock);
    int k = 0, old = 0;
    while (k < ESHOT_OWN && g_eshot_own[k].id) old = g_eshot_own[k].at < g_eshot_own[old].at ? k : old, k++;
    if (k == ESHOT_OWN) k = old;
    memset(&g_eshot_own[k], 0, sizeof g_eshot_own[k]);
    if (!g_eshot_next) g_eshot_next = 1;
    s.id = g_eshot_own[k].id = g_eshot_next++, g_eshot_own[k].kind = s.kind, g_eshot_own[k].at = now_s(), actor_ref_set(&g_eshot_own[k].ref, proj);
    int n = shot_line_make(line, sizeof line, &s);
    if (n) obj_out_put(line, n);
    static int said;
    if (said++ < 40) rt_log("coop: shots: our %s %#llx fired %s (%x): to the others", en, (unsigned long long)shooter, name, s.id);
    plat_mutex_unlock(&g_lock);
    return 1;
}
// A shootable went back to its pool, and why just before it. Under g_lock.
static void eshot_why(uint64_t actor, int reason) {
    for (int k = 0; k < ESHOT_OWN; k++)
        if (g_eshot_own[k].id && g_eshot_own[k].ref.actor == actor) g_eshot_own[k].why = reason;
}
static void eshot_end_line(int k, const float p[3]) {
    char line[128];
    int n = snprintf(line, sizeof line, "j e %d %x %.3f %.3f %.3f %d\n", my_id(), g_eshot_own[k].id, p[0], p[1], p[2], g_eshot_own[k].why);
    if (n > 0 && n < (int)sizeof line) obj_out_put(line, n);
    memset(&g_eshot_own[k], 0, sizeof g_eshot_own[k]);
}
static void eshot_end(uint64_t actor) {
    float p[3];
    for (int k = 0; k < ESHOT_OWN; k++)
        if (g_eshot_own[k].id && g_eshot_own[k].ref.actor == actor && rd(actor + POS_AT, p, 12)) eshot_end_line(k, p);
}
// The send threads: our balls in flight. Under g_lock.
static size_t eshot_lines(char *out, size_t cap) {
    size_t len = 0;
    double t = now_s();
    for (int k = 0; k < ESHOT_OWN; k++) {
        if (!g_eshot_own[k].id) continue;
        float p[3], r[9];
        uint64_t a = g_eshot_own[k].ref.actor;
        if (!actor_ref_valid(&g_eshot_own[k].ref) || t - g_eshot_own[k].at > ESHOT_KEEP_S) { memset(&g_eshot_own[k], 0, sizeof g_eshot_own[k]); continue; }
        if (g_eshot_own[k].kind != SHOT_BALL || len + 200 > cap || !rd(a + POS_AT, p, 12) || !rd(a + ROT_AT, r, 36)) continue;
        len += (size_t)snprintf(out + len, cap - len, "j p %d %x %.3f %.3f %.3f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n", my_id(), g_eshot_own[k].id,
                                p[0], p[1], p[2], r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8]);
    }
    return len;
}
// ---- the others' shots
static uint64_t eshot_item_id(uint32_t id) { return 1ull << 63 | id; }   // the display copy's id: never an actor's address
static CopyItem *eshot_item(int owner, uint32_t id) {
    for (int k = 0; k < ITEMS_MAX; k++)
        if (g_icopy[k].seen > 0 && g_icopy[k].author == owner && g_icopy[k].id == eshot_item_id(id)) return &g_icopy[k];
    return NULL;
}
static void eshot_line(const char *line) {   // a network thread
    if (!eshots_on()) return;
    ShotLine s;
    float p[3], r[9];
    int owner = -1, why = 0;
    uint32_t id = 0;
    double t = now_s();
    if (line[2] == 's') {
        if (!shot_line_read(line, COOP_PLAYERS, &s) || s.owner == my_id()) return;
        plat_mutex_lock(&g_lock);
        int k = shot_came(&g_eshots, &s, t);
        if (k >= 0) {
            memset(&g_eshot_in[k], 0, sizeof g_eshot_in[k]);
            if (s.kind == SHOT_ARROW) g_eshot_waiting = 1;
        }
        plat_mutex_unlock(&g_lock);
    } else if (line[2] == 'p') {
        if (sscanf(line, "j p %d %x %f %f %f %f %f %f %f %f %f %f %f %f", &owner, &id, &p[0], &p[1], &p[2], &r[0], &r[1], &r[2], &r[3], &r[4], &r[5],
                   &r[6], &r[7], &r[8]) != 14 || !shot_num(p, 3, 20000) || !shot_num(r, 9, 1.01f)) return;
        plat_mutex_lock(&g_lock);
        int k = shot_find(&g_eshots, owner, id);
        if (k >= 0) {
            memcpy(g_eshot_in[k].at, p, 12), memcpy(g_eshot_in[k].rot, r, 36), g_eshot_in[k].have_pose = 1;
            CopyItem *ci = g_eshot_in[k].ball ? eshot_item(owner, id) : NULL;
            if (ci && !ci->pend_why) {
                double dt = t - ci->last_at;
                if (dt > 0.008 && dt < 0.5)
                    for (int q = 0; q < 3; q++) ci->vel[q] = (p[q] - ci->pos[q]) / (float)dt;
                if (dt > 0.008) ci->last_at = t;
                memcpy(ci->pos, p, 12), memcpy(ci->rot, r, 36), ci->seen = t;
            }
        }
        plat_mutex_unlock(&g_lock);
    } else if (line[2] == 'e') {
        if (sscanf(line, "j e %d %x %f %f %f %d", &owner, &id, &p[0], &p[1], &p[2], &why) != 6 || !shot_num(p, 3, 20000)) return;
        plat_mutex_lock(&g_lock);
        int k = shot_find(&g_eshots, owner, id);
        if (k >= 0 && g_eshots.in[k].state == SHOT_WAITS && g_eshots.in[k].s.kind == SHOT_BALL) g_eshots.in[k].state = SHOT_FREE;   // over before it was shown
        else if (k >= 0) g_eshot_in[k].ended = why > 0 && why < 5 ? why : 9, memcpy(g_eshot_in[k].at, p, 12);
        plat_mutex_unlock(&g_lock);
    }
}
// The game thread, every frame, no lock held.
static void eshots_tick(Cpu *c, double t) {
    if (!g_role || !eshots_on()) return;
    uint64_t back[ESHOT_SLEEP];
    int nback = 0, waiting = 0;
    struct { uint64_t a; float p[3]; } end[SHOTS_IN];
    int nend = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_neshot_sleep; i++)
        if (actor_ref_valid(&g_eshot_sleep[i])) back[nback++] = g_eshot_sleep[i].actor;
    g_neshot_sleep = 0;
    shots_age(&g_eshots, t, ESHOT_KEEP_S);
    for (int k = 0; k < SHOTS_IN; k++) {
        ShotIn *q = &g_eshots.in[k];
        if (!q->state) { __atomic_store_n(&g_eshot_snap[k], 0, __ATOMIC_RELAXED); continue; }
        if (q->state == SHOT_WAITS && q->s.kind == SHOT_ARROW) waiting = 1;
        if (shot_due(q, t) && q->s.kind == SHOT_BALL) {
            const Mirror *m = NULL;
            for (int j = 0; j < g_nmirror && !m; j++)
                if (g_mirror[j].host_id == q->s.enemy && g_mirror[j].from == q->s.owner && g_mirror[j].local) m = &g_mirror[j];
            if (!m || boss_local(m->name)) { q->state = SHOT_FREE; continue; }   // its enemy isn't shown here
            if (eshot_is_part(q->s.enemy, q->s.name, t)) { q->state = SHOT_SHOWN; continue; }
            if (!g_eshot_in[k].have_pose || solo_pos(g_eshot_in[k].at) >= 0) continue;
            int f = 0;
            while (f < ITEMS_MAX && g_icopy[f].seen > 0) f++;
            if (f == ITEMS_MAX || !items_on()) { q->state = SHOT_FREE; continue; }
            CopyItem *ci = &g_icopy[f];
            memset(ci, 0, sizeof *ci);
            ci->author = q->s.owner, ci->id = eshot_item_id(q->s.id), snprintf(ci->name, sizeof ci->name, "%s", q->s.name);
            memcpy(ci->pos, g_eshot_in[k].at, 12), memcpy(ci->rot, g_eshot_in[k].rot, 36);
            ci->seen = ci->last_at = t, ci->drive = ci->proj = 1;   // items_tick makes it, drives it and plays its end
            q->state = SHOT_SHOWN, q->at = t, g_eshot_in[k].ball = 1;
            static int said;
            if (said++ < 40) rt_log("coop: shots: player %d's %s fired %s: its copy here didn't, a stand-in is shown", q->s.owner, m->name, q->s.name);
        }
        if (q->state != SHOT_SHOWN || !g_eshot_in[k].ended) continue;
        if (g_eshot_in[k].ball) {   // the display copy's end, then it goes
            CopyItem *ci = eshot_item(q->s.owner, q->s.id);
            if (ci && !g_eshot_in[k].end_at) ci->pend_why = g_eshot_in[k].ended, memcpy(ci->pend_pos, g_eshot_in[k].at, 12), memcpy(ci->pos, g_eshot_in[k].at, 12), ci->seen = t;
            if (!g_eshot_in[k].end_at) g_eshot_in[k].end_at = t;
            if (t - g_eshot_in[k].end_at < 0.4) continue;
            if (ci) ci->gone = 1;
        } else if (actor_ref_valid(&g_eshot_in[k].ref)) end[nend].a = g_eshot_in[k].ref.actor, memcpy(end[nend].p, g_eshot_in[k].at, 12), nend++;
        q->state = SHOT_FREE;
    }
    g_eshot_waiting = waiting;
    plat_mutex_unlock(&g_lock);
    for (int i = 0; i < nback; i++) {   // still in flight (state 2, arrow_state): to its pool's sleep, as the game ends one
        uint64_t sh = arrow_sh(back[i]);
        if (sh && arrow_state(back[i]) == 2) rt_call(c, 0x70007307e8ull, 3, sh, (uint64_t)0, (uint64_t)0);
    }
    for (int i = 0; i < nend; i++) arrow_copy_end(c, end[i].a, end[i].p);
}
// A copy's own AI step (coop_ai_step): an arrow of its owner's that it didn't fire by itself. Here, as its own nodes ask
// (OneShotEquipmentUserShootShooterToTargetPos, 0x2529da8: 0x1b769f0(EquipmentUser, vec3 *target, bool velocity, vec3 *velocity),
// which nocks off, shoots and calls the after-shot step itself). The arrow is nocked first when none is (0x1b75888,
// OneShotEquipmentUserPrepareShooter 0x25254d0), and only shot in the pool's Prepare state, as figure_shoot found.
#define BOW_SHOOT_TO 0x7001b769f0ull
#define BOW_PREPARE 0x7001b75888ull
static void eshot_ai_step(Cpu *c, uint64_t actor) {
    if (!g_eshot_waiting || !eshots_on()) return;
    double t = now_s();
    ShotLine s;
    double at = 0;
    int k = -1;
    plat_mutex_lock(&g_lock);
    Mirror *m = eshot_mirror(actor, t);
    if (m)
        for (int i = 0; i < SHOTS_IN; i++)
            if (g_eshots.in[i].s.kind == SHOT_ARROW && shot_due(&g_eshots.in[i], t) && g_eshots.in[i].s.enemy == m->host_id && g_eshots.in[i].s.owner == m->from &&
                (k < 0 || g_eshots.in[i].at < at))
                k = i, at = g_eshots.in[i].at, s = g_eshots.in[i].s;
    plat_mutex_unlock(&g_lock);
    if (k < 0) return;
    uint64_t comps = 0, eu = 0, shooter = 0, flags = 0, bow = 0, bc = 0, bowc = 0;
    int32_t ix = -1;
    uint32_t key = 0;
    if (!rd64(actor + 0x228, &comps) || !plausible(comps) || !rd64(comps + 0x230, &eu) || !plausible(eu) || !rd64(comps + 0x448, &shooter) ||
        !plausible(shooter) || !(bow = link_actor(eu + 0x68)) || !rd64(bow + 0x228, &bc) || !plausible(bc) || !rd64(bc + 0x150, &bowc) || !plausible(bowc) ||
        !rd64(eu + 0x4600, &flags) || (flags & 1u << 24))   // no bow in hand, or a volley still going out: tried again until it is given up
        return;
    rd(eu + 0x3efc, &ix, 4), rd(eu + 0x3ef8, &key, 4);
    if (ix < 0) {
        rt_call(c, BOW_PREPARE, 1, eu);
        return;   // its slot is ready a step later
    }
    uint8_t st = 0xff;
    uint64_t sl = shooter_slot(shooter, key, ix);
    if (!sl || !rd(sl + 0xde, &st, 1) || st != 1) return;
    static __thread float to[4], vel[4];
    memcpy(to, s.start, 12), memcpy(vel, s.aim, 12);
    memset(&t_eshot, 0, sizeof t_eshot);
    t_eshot.copy = actor, t_eshot.s = s;
    rt_call(c, BOW_SHOOT_TO, 4, eu, (uint64_t)(uintptr_t)to, (uint64_t)s.flag, (uint64_t)(uintptr_t)vel);
    uint64_t made = t_eshot.made;
    memset(&t_eshot, 0, sizeof t_eshot);
    if (!made) return;
    plat_mutex_lock(&g_lock);
    if (g_eshots.in[k].state == SHOT_WAITS && g_eshots.in[k].s.id == s.id && g_eshots.in[k].s.owner == s.owner) {
        g_eshots.in[k].state = SHOT_SHOWN;
        actor_ref_set(&g_eshot_in[k].ref, made), __atomic_store_n(&g_eshot_snap[k], made, __ATOMIC_RELAXED);
    } else if (g_neshot_sleep < ESHOT_SLEEP) actor_ref_set(&g_eshot_sleep[g_neshot_sleep++], made);   // forgotten meanwhile
    static int said;
    if (said++ < 40) rt_log("coop: shots: player %d's arrow (%x): its copy %#llx made to fire it", s.owner, s.id, (unsigned long long)actor);
    plat_mutex_unlock(&g_lock);
}
