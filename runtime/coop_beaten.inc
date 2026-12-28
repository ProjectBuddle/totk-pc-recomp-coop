// Included by coop.c after coop_enemies.inc: which placed enemies are beaten, in every game and in this save.
// ---- enemy kills shared both ways (TASK-030; DECISIONS 2026-11-25 "Enemy kills shared both ways", Josh). A game that sees
// one of its own *placed* enemies die (life > 0 in the last walk, 0 now; placement hash [[actor+0x370]+0x88] known; no
// mirror's copy here) sends "D <placement hash hex>" (guest -> host, who passes it on to the other guests; host -> every
// guest). Every game keeps the beaten placement hashes of this session in g_dead and deletes (not kills: no second drop)
// its own twin of one whenever it is loaded and alive, so a camp one player cleared stays cleared when another comes, and
// a deleted twin that loads again with its area goes again (coop-tests 26). A twin that is a copy of a host enemy here (a
// mirror's local) is left alone: that death arrives through its life already. A Blood Moon (the game's own respawn,
// F_BLOOD_NOW coming on in this game's clock, or Sequence_ControlInEvent leaving BloodyMoon) empties the list. Not kept across sessions (a restart brings them back).
enum { DEAD_MAX = 1024, DEAD_RETRY_S = 2 };
// GameData enum Sequence_ControlInEvent and its Blood Moon values (murmur3 of the names; gd_names.py's table)
#define SEQ_CONTROL_IN_EVENT 0x8c1bbe2fu
#define SEQ_BLOODY_MOON 0xc48d003eu
#define SEQ_MEMORY_BLOODY_MOON 0x25d4866bu
static uint64_t g_dead[DEAD_MAX];   // under g_lock
static int g_ndead;
// TASK-087: what the game itself keeps for a beaten placed enemy, and what its camp reads. A camp's chest
// (TBox_Field_Enemy*) is unlocked by the camp's logic graph (Banc AiGroups, Logic/SetEnemySpot_*_AllDeath: every member's
// actor-logic node output "Dead", ANDed, -> BreakeBase -> the chest's Unlock). The game refreshes that output in each
// logic update (main+0x38f70, inlined in main+0x1948d80) as: bit 0 of the placement's state word ([actor+0x370]+0x98) OR
// the GameData Bool64bitKey of the placement hash ([actor+0x370]+0x88; the manager's sorted table, 16-byte entries
// {key, reset type, value at +0xc}, count at +0xc58, entries at +0xc60, built from GameDataList by main+0x796110, so
// every placed enemy with a save flag is in it). A death here sets both through main+0x195321c(actor, save) (the state
// bit, the logic's notice main+0x38e30, and the key by main+0x2ab6dcc unless GameData bool 0x2e23f646 is on). A twin
// beaten elsewhere was only deleted here, so neither was ever set: this game's camp never saw its members dead and the
// chest stayed locked (and the enemy came back with its area, to be deleted again). So the same record is made here
// for every enemy another game beat: main+0x195321c on the loaded twin before it is deleted, and the key itself for
// one that is not loaded (the game then leaves it out at load and its camp counts it, as on a return to a camp cleared
// alone). The game's own Blood Moon resets the keys by their reset type, in every game, and the list is emptied then.
// Each game's chest keeps its own "opened" key: everyone gets the contents.
enum { B64_COUNT_AT = 0xc58, B64_ENTRIES_AT = 0xc60, B64_QCAP_AT = 0xc68, B64_QUEUED_AT = 0xc78, B64_ENTRY = 16, B64_VALUE_AT = 0xc,
       B64_SETS_PER_WALK = 16 };
#define GD_NO_PLACEMENT_SAVE 0x2e23f646u   // the bool main+0x195321c checks before it writes a placement's key (name not resolved)
static const uint64_t kGameDataPP = 0x395dff0, kB64Set = 0x2ab6dcc, kMarkDead = 0x195321c;
static const uint32_t kB64SetEntry[4] = {0xb40003c2, 0xaa0003e8, 0x91316000, 0xb940000a};
static const uint32_t kMarkDeadEntry[4] = {0xd10103ff, 0xa9017bfd, 0xf90013f5, 0xa9034ff4};
// Beside g_dead (under g_lock): other = beaten in another game or session (an own kill's record is the game's own, at
// the end of its death); idx = the key's place in the game's table (-1 not looked up yet, -2 not in it: no save flag);
// asked = when the key was last set here (again after DEAD_RETRY_S if it still reads 0: a loaded older save).
static struct { int32_t idx; uint8_t other, said; double asked; } g_dead_x[DEAD_MAX];
static int g_dead_replay = -1;   // guest: the next g_dead entry to send after a (re)join (-1: none); under g_lock
static struct { uint64_t a; double at; } g_dead_asked[32];   // twins asked to go lately (not asked again for DEAD_RETRY_S)
// The keys to write once g_lock is let go (keys_put): the write is a call into the game.
static struct { uint64_t key; int value; } g_key_put[B64_SETS_PER_WALK * 2];
static int g_nkey_put;
// TASK-174: placed enemies another game killed just now (a live D, not a join's replay "D <h> r"). A twin of one of them alive here
// within DEAD_KILL_M of this game's Link dies (its life set to 0, as a mirror's copy dies) and so drops its own loot, as every
// mirror does; before, it was deleted ("vanished, no drops": a fight both games ran as their own). Farther or later: deleted.
enum { DEAD_LIVE_MAX = 32 };
#define DEAD_LIVE_S 10.0
#define DEAD_KILL_M 100.0f
static struct { uint64_t ph; double at; } g_dead_live[DEAD_LIVE_MAX];   // under g_lock
static int dead_live(uint64_t ph, double t) {
    for (int k = 0; k < DEAD_LIVE_MAX; k++)
        if (g_dead_live[k].ph == ph && t - g_dead_live[k].at < DEAD_LIVE_S) return 1;
    return 0;
}
static int dead_has(uint64_t h) {
    for (int i = 0; i < g_ndead; i++)
        if (g_dead[i] == h) return 1;
    return 0;
}
// TASK-047 (Josh, 2026-11-26): the beaten list is kept in the co-op save. <profile>/coop-beaten.txt (one placement hash in hex
// per line) is read at start (the launcher, coop_session.py, puts the world's list there at start/join), each new entry is
// appended, and a Blood Moon empties it (guests' kills reach the host as D lines). It stays in the profile: since TASK-109
// nothing copies a shared list in or out (a --new-game starts it empty); '#' lines (an older launcher's) are skipped.
static void beaten_file(char *path, size_t n) { snprintf(path, n, "%s/coop-beaten.txt", rt_config()->profile); }
// TASK-157 (Saito, 2026-12-03): an enemy placed in a shrine is never shared as beaten. A shrine is a map of its own that the
// game makes again on each visit; with its enemies kept beaten (here, in every game, on the server) a shrine beaten once
// came back without them and could not be finished, even alone: a co-op Retry reloaded the shrine and this game's own kills
// were deleted as "beaten in another game" (Saito's log, Dungeon083). Known by the placement hash (kShrineEnemies, from the
// game's shrine bancs: no map read, so an incoming D and an old list are judged the same way as an own kill). Not stored,
// not sent, a D for one ignored, dropped from the lists at start; the game's own kill behaves as in single player.
#include "coop_shrine_enemies.h"
// Keys to clear (g_unset): the game keys of entries co-op forgets that the game will not reset itself. Co-op set the key of
// every enemy in its list (TASK-087), so (1) a shrine entry dropped from a list has its key cleared once (Saito: "clear per
// dropped entry"), and (2) at a Blood Moon every entry of the list being emptied has its key cleared: the game resets the
// keys by their reset type, and Zonai constructs (type 208 = 16|64|128) have no Blood Moon bit, so a construct another
// game beat stayed away here past the Blood Moon that emptied the list (Saito 2026-12-03: "the full beaten list reset on
// Blood Moon"; one-time story bosses are behind quest flags). A key already 0 (the game reset it) needs nothing. Kept in
// <profile>/coop-key-repair.txt until the game has saved with every one of them clear (a save loaded before that brings
// the keys back: they are cleared again). Under g_lock.
#define BROKEN_MAX 512   // TASK-058's staying breaks (g_broken below); here for g_unset's room (TASK-171)
static uint64_t g_unset[DEAD_MAX + sizeof kShrineEnemies / sizeof kShrineEnemies[0] + BROKEN_MAX];
static uint8_t g_unset_break[sizeof g_unset / sizeof g_unset[0]];   // TASK-171: 1 a staying break's key (for the log line only)
static int g_nunset;
static void unset_file(char *path, size_t n) { snprintf(path, n, "%s/coop-key-repair.txt", rt_config()->profile); }
static void unset_add(uint64_t h) {
    for (int i = 0; i < g_nunset; i++)
        if (g_unset[i] == h) return;
    if (g_nunset < (int)(sizeof g_unset / sizeof g_unset[0])) g_unset_break[g_nunset] = 0, g_unset[g_nunset++] = h;
}
static void unset_save(void) {   // the file follows the list (removed when empty)
    char path[1024];
    unset_file(path, sizeof path);
    if (!g_nunset) {
        remove(path);
        return;
    }
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < g_nunset; i++) fprintf(f, "%016llx\n", (unsigned long long)g_unset[i]);
    fclose(f);
}
static void beaten_file_restart(const char *path) {   // empty (a Blood Moon)
    FILE *f = fopen(path, "w");
    if (f) fclose(f);
}
static void beaten_file_add(uint64_t h) {
    char path[1024];
    beaten_file(path, sizeof path);
    FILE *f = fopen(path, "a");
    if (f) fprintf(f, "%016llx\n", (unsigned long long)h), fclose(f);
}
static int dead_add(uint64_t h, int other) {   // 1 if new; other: beaten in another game (TASK-087)
    if (!h || shrine_enemy(h) || dead_has(h)) return 0;   // TASK-157: never a shrine's
    if (g_ndead == DEAD_MAX) {   // forget the oldest
        memmove(g_dead, g_dead + 1, (DEAD_MAX - 1) * sizeof g_dead[0]);
        memmove(g_dead_x, g_dead_x + 1, (DEAD_MAX - 1) * sizeof g_dead_x[0]), g_ndead--;
    }
    g_dead_x[g_ndead] = (typeof(g_dead_x[0])){-1, (uint8_t)(other != 0), 0, -1e9};
    g_dead[g_ndead++] = h;
    beaten_file_add(h);
    return 1;
}
// TASK-109 (Saito, 2026-11-30): no shared co-op save. Each profile's coop-beaten.txt is that save's own list, read here
// as it is; what another game beats arrives live ("D" lines, and the host's list at a join). A guest's join replay sends
// only its own kills (below): its file's older entries may be another session's or another group's, never the host's world.
static void beaten_file_read(void) {   // at start: the co-op world's list (under g_lock)
    char path[1024], line[64];
    beaten_file(path, sizeof path);
    char fix[1024];   // TASK-157: an earlier start's keys to clear, not finished yet (the game had not saved since)
    unset_file(fix, sizeof fix);
    FILE *f = fopen(fix, "r");
    while (f && fgets(line, sizeof line, f)) {
        uint64_t h = strtoull(line, NULL, 16);
        if (h) unset_add(h);
    }
    if (f) fclose(f);
    int was_fix = g_nunset, n = 0, shrine = 0;
    if ((f = fopen(path, "r"))) {
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '#') continue;
            uint64_t h = strtoull(line, NULL, 16);
            if (h && shrine_enemy(h)) shrine++, unset_add(h);   // TASK-157: dropped, its key cleared (unset_tick)
            else if (h && !dead_has(h) && g_ndead < DEAD_MAX)
                g_dead_x[g_ndead] = (typeof(g_dead_x[0])){-1, 1, 0, -1e9}, g_dead[g_ndead++] = h, n++;   // an earlier session's: this save may not have it
        }
        fclose(f);
    }
    if (shrine) {   // the list without them (written before the repair file: a crash in between leaves both, read again next start)
        unset_save();
        char tmp[1100];
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE *w = fopen(tmp, "w");
        for (int i = 0; w && i < g_ndead; i++) fprintf(w, "%016llx\n", (unsigned long long)g_dead[i]);
        if (w && !fclose(w)) rename(tmp, path);
        rt_log("coop: %d shrine enemies dropped from this save's beaten list (%s): shrines are never shared as beaten (TASK-157); "
               "their keys are cleared once (%d to clear)", shrine, path, g_nunset);
    } else if (was_fix) rt_log("coop: %d enemy keys still to clear from an earlier start (%s)", was_fix, fix);
    if (n) rt_log("coop: %d beaten placed enemies in this save's list (%s): they stay beaten until a Blood Moon", n, path);
}
// "D <hash>" from another game (network threads; the host has already passed a guest's on to the other guests)
static void dead_line(const char *line) {
    unsigned long long h;
    if (sscanf(line, "D %llx", &h) != 1 || !h) return;
    if (shrine_enemy(h)) {   // TASK-157: an older game's or server's
        rt_log("coop: placed enemy %016llx beaten in another game is a shrine's: ignored (shrines are never shared as beaten)", h);
        return;
    }
    plat_mutex_lock(&g_lock);
    int fresh = dead_add(h, 1), now = !strstr(line, " r");
    en_beaten(&g_en, h, now, plat_now_ms());
    if (fresh && now) {   // TASK-174: a kill just now (not a join's replay): a twin in view here dies with its loot
        int k = 0;
        for (int j = 1; j < DEAD_LIVE_MAX; j++)
            if (g_dead_live[j].at < g_dead_live[k].at) k = j;
        g_dead_live[k].ph = h, g_dead_live[k].at = now_s();
    }
    plat_mutex_unlock(&g_lock);
    if (fresh) rt_log("coop: placed enemy %016llx beaten in another game: its twin here goes when loaded", h);
}

// TASK-087: the game's own record of a beaten placed enemy (see g_dead_x above). The game's thread, under g_lock.
static uint64_t b64_mgr(void) {   // the GameData manager once its placement-key table is there (0: not yet)
    uint64_t pp = 0, mgr = 0;
    uint32_t n = 0;
    return rd64(kMain + kGameDataPP, &pp) && rd64(pp, &mgr) && mgr && rd(mgr + B64_COUNT_AT, &n, 4) && n ? mgr : 0;
}
static int32_t b64_index(uint64_t mgr, uint64_t key) {   // the key's place in the table (sorted by key), -2 if not in it
    uint64_t ents = 0, k = 0;
    uint32_t n = 0;
    if (!rd(mgr + B64_COUNT_AT, &n, 4) || !rd64(mgr + B64_ENTRIES_AT, &ents) || !ents) return -1;
    int32_t lo = 0, hi = (int32_t)n - 1;
    while (lo <= hi) {
        int32_t mid = lo + (hi - lo) / 2;
        if (!rd64(ents + (uint64_t)B64_ENTRY * (uint32_t)mid, &k)) return -1;
        if (k == key) return mid;
        if (k < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return -2;
}
static int b64_value(uint64_t mgr, int32_t idx, uint64_t key) {   // 1/0 the key's value, -1 if idx is not this key's place
    uint64_t ents = 0, k = 0;
    uint32_t n = 0;
    uint8_t v = 0;
    if (idx < 0 || !rd(mgr + B64_COUNT_AT, &n, 4) || (uint32_t)idx >= n || !rd64(mgr + B64_ENTRIES_AT, &ents) || !ents ||
        !rd64(ents + (uint64_t)B64_ENTRY * (uint32_t)idx, &k) || k != key || !rd(ents + (uint64_t)B64_ENTRY * (uint32_t)idx + B64_VALUE_AT, &v, 1))
        return -1;
    return v != 0;
}
static int game_fn_is(uint64_t at, const uint32_t *want, const char *what) {   // 1.4.3's function is there
    uint32_t got[4];
    static int said;
    if (rd(kMain + at, got, sizeof got) && !memcmp(got, want, sizeof got)) return 1;
    if (!(said++ & 0xff)) rt_log("coop: %s is not where 1.4.3 has it (main+%#llx): camp chests may stay locked for an away player", what, (unsigned long long)at);
    return 0;
}
// The twin of an enemy beaten elsewhere is loaded and about to be deleted: the game's own record of a death first
// (state bit, the camp logic's notice, the saved key), without the death itself (no second drop).
static int dead_mark_actor(Cpu *c, uint64_t a) {
    if (!game_fn_is(kMarkDead, kMarkDeadEntry, "the placed actor's death record")) return 0;
    rt_call(c, kMain + kMarkDead, 2, a, (uint64_t)1);
    return 1;
}
static int key_put(uint64_t key, int value) {   // under g_lock; 0: no more this walk
    if (g_nkey_put == (int)(sizeof g_key_put / sizeof *g_key_put)) return 0;
    g_key_put[g_nkey_put].key = key, g_key_put[g_nkey_put++].value = value;
    return 1;
}
static void keys_put(Cpu *c) {   // the game thread, no lock held
    uint64_t mgr = g_nkey_put ? b64_mgr() : 0;
    for (int i = 0; mgr && i < g_nkey_put; i++) rt_call(c, kMain + kB64Set, 3, mgr, (uint64_t)g_key_put[i].value, g_key_put[i].key);
    g_nkey_put = 0;
}
// 1: this game's own save has that placed enemy beaten, so its world will not load it.
static int beaten_in_this_save(uint64_t h) {
    uint64_t mgr = b64_mgr();
    int32_t idx = mgr ? b64_index(mgr, h) : -1;
    return idx >= 0 && b64_value(mgr, idx, h) == 1;
}
// Each walk: the keys of the enemies beaten elsewhere whose twin is not loaded here. Not while a Blood Moon runs (the
// game is resetting them; the list is emptied when it ends), and not past half of the game's own queue of key writes.
static void dead_keys_tick(double t, int blood_moon) {
    uint64_t mgr = blood_moon || !g_ndead ? 0 : b64_mgr();
    static uint64_t no_save_at;
    uint32_t qcap = 0, queued = 0;
    uint8_t no_save = 0;
    if (!mgr || !rd(mgr + B64_QCAP_AT, &qcap, 4) || !rd(mgr + B64_QUEUED_AT, &queued, 4)) return;
    if (!no_save_at) no_save_at = game_flag_value_at(GD_NO_PLACEMENT_SAVE, 'B');
    if (no_save_at && rd(no_save_at, &no_save, 1) && no_save) return;   // as the game's own record does
    queued &= 0xfffff;
    int sets = 0;
    for (int i = 0; i < g_ndead && sets < B64_SETS_PER_WALK && (queued + (uint32_t)sets) * 2 < qcap; i++) {
        if (!g_dead_x[i].other || g_dead_x[i].idx == -2) continue;
        int v = b64_value(mgr, g_dead_x[i].idx, g_dead[i]);
        if (v < 0) {
            g_dead_x[i].idx = b64_index(mgr, g_dead[i]);
            if (g_dead_x[i].idx == -2)
                rt_log("coop: placed enemy %016llx beaten in another game has no key in this game's table (no save flag): its loaded twin's record only",
                       (unsigned long long)g_dead[i]);
            if ((v = b64_value(mgr, g_dead_x[i].idx, g_dead[i])) < 0) continue;
        }
        if (v || t - g_dead_x[i].asked < DEAD_RETRY_S) continue;
        int loaded = 0;   // its twin (or the owner's copy) is here: recorded when it goes (dead_tick), or by its own death
        for (int k = 0; k < g_nwalk && !loaded; k++) loaded = g_walk[k].phash == g_dead[i];
        if (loaded || !game_fn_is(kB64Set, kB64SetEntry, "the placement key write") || !key_put(g_dead[i], 1)) continue;
        g_dead_x[i].asked = t, sets++;
        if (!g_dead_x[i].said)
            g_dead_x[i].said = 1,
            rt_log("coop: placed enemy %016llx beaten in another game: its key set in this game (not loaded here: it stays away and its camp counts it beaten)",
                   (unsigned long long)g_dead[i]);
    }
}

// TASK-157: each walk (under g_lock): every key in g_unset that reads 1 is cleared (the same queued key write as
// dead_keys_tick, value 0); once a save is loaded and the game has saved while every one of them read 0, they are done
// and the file goes. A key the game does not have (no save flag) needs nothing. Not while a Blood Moon runs.
static void unset_tick(int busy) {
    static uint32_t clear_at = UINT32_MAX;   // the save commits when every key last read 0 (UINT32_MAX: not all clear)
    static int said;
    uint64_t mgr = !g_nunset || busy || !fs_save_load_count() ? 0 : b64_mgr();
    uint32_t qcap = 0, queued = 0;
    if (!mgr || !rd(mgr + B64_QCAP_AT, &qcap, 4) || !rd(mgr + B64_QUEUED_AT, &queued, 4)) return;
    queued &= 0xfffff;
    int all_clear = 1, sets = 0;
    for (int i = 0; i < g_nunset; i++) {
        uint64_t h = g_unset[i];
        int32_t idx = b64_index(mgr, h);
        if (idx == -2) {   // no key: nothing to undo
            g_unset_break[i] = g_unset_break[g_nunset - 1], g_unset[i--] = g_unset[--g_nunset];
            continue;
        }
        int v = b64_value(mgr, idx, h);
        if (v == 0) continue;
        all_clear = 0;
        if (v < 0 || sets >= B64_SETS_PER_WALK || (queued + (uint32_t)sets) * 2 >= qcap || !game_fn_is(kB64Set, kB64SetEntry, "the placement key write") || !key_put(h, 0))
            continue;
        sets++;
        if (said < 64) said++, rt_log("coop: placement %016llx: its key cleared (%s)", (unsigned long long)h,
                                      g_unset_break[i]     ? "a staying break that comes back, forgotten by co-op; TASK-171"
                                      : shrine_enemy(h) ? "a shrine enemy, co-op had kept it beaten; TASK-157"
                                                        : "a placed enemy, the beaten list was emptied by a Blood Moon; TASK-157");
    }
    uint32_t commits = fs_save_commit_count();
    if (!all_clear) clear_at = UINT32_MAX;
    else if (clear_at == UINT32_MAX) clear_at = commits;
    else if (commits != clear_at || !g_nunset) {
        rt_log("coop: enemy keys co-op had set are clear and saved (TASK-157)");
        g_nunset = 0, clear_at = UINT32_MAX;
    } else return;
    if (!g_nunset) unset_save();
}

// Each walk (every game, under g_lock): tell the others of placed enemies beaten here, let twins beaten elsewhere go, forget at a Blood
// Moon. What calls into the game waits in g_en_go and g_key_put until the lock is let go.
static void broken_blood_moon_locked(const char *why);   // TASK-171 (the breaks section)
static void dead_tick(double t) {
    static int blood_was, seq_was;
    uint32_t fl = 0;
    int blood = g_clock && rd(g_clock - FLAGS_BEFORE, &fl, 4) && (fl & F_BLOOD_NOW);
    // The game's own state (Saito 2026-11-29): GameData Sequence_ControlInEvent (runtime only) is BloodyMoon while the
    // Blood Moon's respawn runs, and MemoryShortageBloodyMoon for the one the game does on its own when memory runs short;
    // back to Idle when it is over. The clock flag above needs the clock found, which often fails in play (play-test
    // logs: "clock: not found; again at the next hour"), and then the list was never emptied.
    static uint64_t seq_at;
    if (!seq_at) seq_at = game_flag_value_at(SEQ_CONTROL_IN_EVENT, 'E');
    uint32_t sv = 0;
    int seq = seq_at && rd(seq_at, &sv, 4) && (sv == SEQ_BLOODY_MOON || sv == SEQ_MEMORY_BLOODY_MOON);
    int ended = seq_was && !seq;   // the respawn is over: the enemies are back
    if (seq != seq_was) rt_log("coop: Blood Moon %s (Sequence_ControlInEvent %s)", seq ? "under way" : "over", seq ? (sv == SEQ_BLOODY_MOON ? "BloodyMoon" : "MemoryShortageBloodyMoon") : "back from it");
    seq_was = seq;
    if ((blood && !blood_was) || ended) kb_clear_locked(ended ? "Blood Moon over" : "Blood Moon (the clock)");   // TASK-097 (dead_tick runs under g_lock)
    if ((blood && !blood_was) || ended) broken_blood_moon_locked(ended ? "Blood Moon over" : "Blood Moon (the clock)");   // TASK-171
    if ((blood && !blood_was) || ended) en_blood_moon(&g_en);
    if (((blood && !blood_was) || ended) && g_ndead) {
        for (int i = 0; i < g_ndead; i++) unset_add(g_dead[i]);   // TASK-157: their keys too (constructs: no Blood Moon bit)
        unset_save();
        rt_log("coop: Blood Moon%s: %d beaten placed enemies may come back (their keys cleared where the game keeps them)", ended ? " over" : " (the clock)", g_ndead), g_ndead = 0;
        char path[1024];   // TASK-047: the co-op save's list too
        beaten_file(path, sizeof path);
        beaten_file_restart(path);
    }
    blood_was = blood;
    for (int i = 0; i < g_nwalk; i++) {
        const WalkEnemy *w = &g_walk[i];
        if (!w->phash) continue;   // made during play: known by the shared enemies only
        if (w->life == 0) {
            const WalkEnemy *was = walk_find(g_walk_prev, g_nwalk_prev, w->a);
            if (!was || was->phash != w->phash || was->life <= 0) continue;
            if (shrine_enemy(w->phash)) {   // TASK-157
                rt_log("coop: %s %#llx (placed %016llx) beaten here in a shrine: not shared (it comes back as the game decides)", w->name,
                       (unsigned long long)w->a, (unsigned long long)w->phash);
                continue;
            }
            if (solo_pos(w->pos) >= 0) {   // TASK-169
                rt_log("coop: %s %#llx (placed %016llx) beaten here in single-player area '%s': not shared", w->name, (unsigned long long)w->a,
                       (unsigned long long)w->phash, g_solo[solo_pos(w->pos)].name);
                continue;
            }
            if (!dead_add(w->phash, 0)) continue;
            rt_log("coop: %s %#llx (placed %016llx) beaten here: told the others", w->name, (unsigned long long)w->a,
                   (unsigned long long)w->phash);
            if (g_role == 1 || g_joined) {
                char line[40];
                line_send(line, (size_t)snprintf(line, sizeof line, "D %llx\n", (unsigned long long)w->phash));
            }
        } else if (w->life > 0 && dead_has(w->phash)) {
            int k = 0, free_k = -1;
            for (; k < (int)(sizeof g_dead_asked / sizeof g_dead_asked[0]); k++) {
                if (g_dead_asked[k].a == w->a && t - g_dead_asked[k].at < DEAD_RETRY_S) break;
                if (free_k < 0 && t - g_dead_asked[k].at >= DEAD_RETRY_S) free_k = k;
            }
            if (k < (int)(sizeof g_dead_asked / sizeof g_dead_asked[0])) continue;   // asked lately
            if (free_k >= 0) g_dead_asked[free_k].a = w->a, g_dead_asked[free_k].at = t;
            float me[3];
            uint64_t link = player_actor(), la = life_addr(w->a);
            if (dead_live(w->phash, t) && la && link && rd(link + POS_AT, me, 12) &&
                (me[0] - w->pos[0]) * (me[0] - w->pos[0]) + (me[1] - w->pos[1]) * (me[1] - w->pos[1]) + (me[2] - w->pos[2]) * (me[2] - w->pos[2]) <=
                    DEAD_KILL_M * DEAD_KILL_M) {   // TASK-174: in view, killed just now: it dies here too, with its loot
                int32_t zero = 0;
                wr(la, &zero, 4);
                rt_log("coop: %s %#llx (placed %016llx) was beaten in another game just now, in view here: dies here too (its own loot)", w->name,
                       (unsigned long long)w->a, (unsigned long long)w->phash);
                continue;
            }
            enemy_go(w->a, w->name, 1, "beaten in another game");   // the game's own record of a death first, so its camp counts it
        }
    }
    dead_keys_tick(t, blood || seq);   // TASK-087: the ones not loaded here
    unset_tick(seq);   // TASK-157/171: keys co-op had set that the game will not reset itself. Not while the respawn runs; on the
                          // Blood Moon's evening (the clock's flag) yes, so a key cleared then is clear for the respawn's reload
}
