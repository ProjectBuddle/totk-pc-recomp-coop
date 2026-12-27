// Which pauses stop the world in co-op: the cells of the game's pause table that coop_pause.c clears, and the clearing itself. Pure
// (no game memory, no settings), so tests/coop_units.c checks it on a table of its own making.
//
// The table is a BYML, Default_engine__system__PauseConfig: CellList has one dictionary per "<row>___<pause type>", with a bool IsPause.
// Every cell here is an explicit IsPause true in the 1.4.3 table, so a change is the bool's value word in place: no offset moves and the
// size stays as it is.
#pragma once
#include <stdint.h>
#include <string.h>

enum { PT_MENUS = 1, PT_WORLD = 2 };   // what a cell goes with: menus (TOTK_COOP_MENU_PAUSE), one player's time stops (TOTK_COOP_WORLD_TIME)
typedef struct { uint8_t with; const char *cell; } PtCell;   // cleared when everything it goes with is on

static const PtCell kPtCells[] = {
    // ---- Menus: PreGamePause while one opens, GamePause while it is open
    // coop-nopause (Saito's J-004 set): the world goes on
    {PT_MENUS, "Custom_WorldMgr___PreGamePause"}, {PT_MENUS, "Custom_WorldMgr___GamePause"},                     // clock, weather, sky
    {PT_MENUS, "Custom_PhysicsUpdateWorld___PreGamePause"}, {PT_MENUS, "Custom_PhysicsUpdateWorld___GamePause"}, // the physics step
    {PT_MENUS, "Custom_ActorCalcDrawExceptPouchActor___PreGamePause"},                                           // every actor's update
    {PT_MENUS, "Custom_ActorCalcDrawExceptPouchActor___GamePause"},                                              //   and draw
    {PT_MENUS, "Custom_ActorRenderingProxy___PreGamePause"}, {PT_MENUS, "Custom_ActorRenderingProxy___GamePause"},
    {PT_MENUS, "Custom_ASGlobalFrame___PreGamePause"}, {PT_MENUS, "Custom_ASGlobalFrame___GamePause"},           // animation frame
    {PT_MENUS, "Custom_TimerMgr___PreGamePause"}, {PT_MENUS, "Custom_TimerMgr___GamePause"},
    {PT_MENUS, "Custom_AutoPlacementMgr___PreGamePause"}, {PT_MENUS, "Custom_AutoPlacementMgr___GamePause"},     // spawning
    {PT_MENUS, "Custom_PerceptionCalc___PreGamePause"}, {PT_MENUS, "Custom_PerceptionCalc___GamePause"},         // enemies see and hear
    {PT_MENUS, "Custom_AttentionSystem___PreGamePause"}, {PT_MENUS, "Custom_AttentionSystem___GamePause"},
    {PT_MENUS, "Custom_Chemical___PreGamePause"}, {PT_MENUS, "Custom_Chemical___GamePause"},                     // fire, electricity, water
    {PT_MENUS, "Reaction___PreGamePause"}, {PT_MENUS, "Reaction___GamePause"},                                   // hit reactions
    // actors move (coop-tests 40-45)
    {PT_MENUS, "Custom_AllowStartScript___PreGamePause"}, {PT_MENUS, "Custom_AllowStartScript___GamePause"},
    {PT_MENUS, "Custom_AllowStartScript___PostGamePause"}, {PT_MENUS, "Custom_AllowStartScript___GamePauseWithoutEvent"},
    // enemies keep attacking (coop-tests 47-55)
    {PT_MENUS, "Custom_GameBalance___PreGamePause"}, {PT_MENUS, "Custom_GameBalance___GamePause"},
    {PT_MENUS, "Custom_GameBalance___PostGamePause"}, {PT_MENUS, "Custom_GameBalance___GamePauseWithoutEvent"},
    // effects go on, the Depths fog among them (TASK-126, coop-tests 246: with a strip open and the scene drawn, the fog
    // and sky were gone until this row ran; its PreGamePause and PostGamePause cells are an explicit false already)
    {PT_MENUS, "Custom_GameEffect___GamePause"}, {PT_MENUS, "Custom_GameEffect___GamePauseWithoutEvent"},

    // ---- The map or the Adventure Log opened while an event plays: Sequence/Map, ChallengeLog and MinusMenuToMain then ask for
    // GamePauseWithoutEvent in place of GamePause (their SeqQueryIsPlayingMainEvent), for as long as the player looks at it. The same rows
    // as GamePause above. PostGamePause's own world rows stay paused: it holds for one frame as a menu closes (0.02 s in each of 12
    // closings measured), and that frame changes Link's equipment with every other actor held still (Custom_ActorCalcExceptPlayerEquipment).
    {PT_MENUS | PT_WORLD, "Custom_WorldMgr___GamePauseWithoutEvent"}, {PT_MENUS | PT_WORLD, "Custom_PhysicsUpdateWorld___GamePauseWithoutEvent"},
    {PT_MENUS | PT_WORLD, "Custom_ActorCalcDrawExceptPouchActor___GamePauseWithoutEvent"},
    {PT_MENUS | PT_WORLD, "Custom_ActorRenderingProxy___GamePauseWithoutEvent"}, {PT_MENUS | PT_WORLD, "Custom_ASGlobalFrame___GamePauseWithoutEvent"},
    {PT_MENUS | PT_WORLD, "Custom_TimerMgr___GamePauseWithoutEvent"}, {PT_MENUS | PT_WORLD, "Custom_AutoPlacementMgr___GamePauseWithoutEvent"},
    {PT_MENUS | PT_WORLD, "Custom_PerceptionCalc___GamePauseWithoutEvent"}, {PT_MENUS | PT_WORLD, "Custom_AttentionSystem___GamePauseWithoutEvent"},
    {PT_MENUS | PT_WORLD, "Custom_Chemical___GamePauseWithoutEvent"}, {PT_MENUS | PT_WORLD, "Reaction___GamePauseWithoutEvent"},

    // ---- Recall, from the moment it is opened until a target is picked or it is closed (Link's update asks for the pause at
    // main+0x4c7b48). Left paused:
    //   Custom_ReverseRecorder: it must stay. The game asks this row whether Recall is open and takes back its request for the pause only
    //     then (main+0xcfee20 for main+0xcfec4c and 0x1bcb170, main+0x1bcb078 for 0x1bcb0d4: Link hit or moved elsewhere while choosing).
    //     Cleared, that request would never end. Nor does the row stop the recording: a target that moved for the 9 s Recall was open went
    //     back exactly the way it had come, those 9 s included.
    //   Custom_EffectReverseRecorder: the ability's own view. Cleared, the path of the target under the reticle is gone.
    //   Custom_EnergyGaugeMgr, Custom_DragonMgr, Custom_LightBallBudMgr, Custom_ChallengeFollowerMgr, CSharp, Blackboard: the menus leave
    //     them paused too (GamePause above), so the world has long run in exactly this state. The dragons' places are shared anyway
    //     (coop_travelers.inc).
    {PT_WORLD, "Custom_ActorCalcExceptPlayer___ReverseRecorderPause"}, {PT_WORLD, "Custom_PhysicsUpdateWorld___ReverseRecorderPause"},
    {PT_WORLD, "Custom_WorldMgr___ReverseRecorderPause"}, {PT_WORLD, "Custom_TimerMgr___ReverseRecorderPause"},
    {PT_WORLD, "Custom_Chemical___ReverseRecorderPause"}, {PT_WORLD, "Custom_PerceptionCalc___ReverseRecorderPause"},
    {PT_WORLD, "Custom_AttentionSystem___ReverseRecorderPause"}, {PT_WORLD, "Custom_AutoPlacementMgr___ReverseRecorderPause"},
    {PT_WORLD, "Custom_GameBalance___ReverseRecorderPause"}, {PT_WORLD, "Custom_AllowStartScript___ReverseRecorderPause"},
    {PT_WORLD, "Reaction___ReverseRecorderPause"},

    // ---- Autobuild, while its list of designs is open (Sequence/AutoBuilderShortcut). The preview comes after it: the game itself lets
    // the world run while a build is placed. Left paused: Custom_EffectAutoBuild (the ability's own view) and the rows Recall leaves.
    {PT_WORLD, "Custom_ActorCalcExceptAutoBuilderActor___AutoBuilderPause"}, {PT_WORLD, "Custom_ASGlobalFrame___AutoBuilderPause"},
    {PT_WORLD, "Custom_PhysicsUpdateWorld___AutoBuilderPause"}, {PT_WORLD, "Custom_WorldMgr___AutoBuilderPause"},
    {PT_WORLD, "Custom_TimerMgr___AutoBuilderPause"}, {PT_WORLD, "Custom_Chemical___AutoBuilderPause"},
    {PT_WORLD, "Custom_PerceptionCalc___AutoBuilderPause"}, {PT_WORLD, "Custom_AttentionSystem___AutoBuilderPause"},
    {PT_WORLD, "Custom_AutoPlacementMgr___AutoBuilderPause"}, {PT_WORLD, "Custom_GameBalance___AutoBuilderPause"},

    // ---- Not here, on purpose: GameOverPause. It is part of loading, not of dying: the Game Over screen itself is an event with the world
    // running behind it, and the pause is asked for only once Retry is pressed, until the map change is done (1.6 s, behind the fade).
    // coop.c's coop_retry_pause and death_hold_tick count on it. The pauses of loading and of films stay for the same reason.
};
enum { PT_CELLS = sizeof kPtCells / sizeof *kPtCells };

static inline int pt_goes(const PtCell *c, int on) { return (c->with & on) == c->with; }

static inline int pt_u32(const uint8_t *p, size_t n, size_t off, uint32_t *v) {
    if (off > n || n - off < 4) return 0;
    memcpy(v, p + off, 4);
    return 1;
}

typedef struct { uint8_t *p; size_t n; uint32_t keys, nkeys, list; } PtTable;   // the BYML, its key table, its CellList

// The value of key `name` in the BYML dictionary at d: its type byte and the offset of its value word; 0 when absent.
static inline int pt_find(const PtTable *t, uint32_t d, const char *name, uint8_t *type, size_t *val) {
    uint32_t head;
    if (!pt_u32(t->p, t->n, d, &head) || (head & 0xff) != 0xc1) return 0;
    size_t len = strlen(name);
    for (uint32_t i = 0; i < head >> 8; i++) {
        uint32_t e, at, v;
        if (!pt_u32(t->p, t->n, d + 4 + 8 * (size_t)i, &e) || !pt_u32(t->p, t->n, d + 8 + 8 * (size_t)i, &v) || (e & 0xffffff) >= t->nkeys ||
            !pt_u32(t->p, t->n, t->keys + 4 + 4 * (size_t)(e & 0xffffff), &at) || t->keys + (size_t)at >= t->n)
            return 0;
        if (t->n - t->keys - at < len + 1 || memcmp(t->p + t->keys + at, name, len + 1)) continue;
        *type = (uint8_t)(e >> 24);
        *val = d + 8 + 8 * (size_t)i;
        return 1;
    }
    return 0;
}

// The table in p[0..n): NULL when it reads as one, else why not
static inline const char *pt_open(PtTable *t, uint8_t *p, size_t n) {
    uint32_t root, head;
    uint8_t type;
    size_t v;
    *t = (PtTable){p, n, 0, 0, 0};
    if (n < 16 || memcmp(p, "YB", 2) || !pt_u32(p, n, 4, &t->keys) || !pt_u32(p, n, 12, &root) || !pt_u32(p, n, t->keys, &head) || (head & 0xff) != 0xc2)
        return "not a BYML with a key table";
    t->nkeys = head >> 8;
    if (!pt_find(t, root, "CellList", &type, &v) || type != 0xc1 || !pt_u32(p, n, v, &t->list)) return "no CellList";
    return NULL;
}

// Sets IsPause to false in every one of these cells, all or nothing: NULL when that is done, else the first cell that stops it (nothing is
// changed then), *why saying how. A dictionary two cells point at counts as a stop unless both are ours: BYML writers may store equal
// nodes once (the game's own table does not; a mod's repacked one could), and clearing a menu's cell there would let the world run while
// a level loads. A cell named twice is one cell.
static inline const char *pt_clear(const PtTable *t, const char *const *cells, int count, const char **why) {
    uint32_t lh = 0, at[256];
    size_t from[256];   // the cell's own entry in the list
    if (count <= 0) return NULL;
    if (count > 256) return *why = "is one of too many", cells[0];
    if (!pt_u32(t->p, t->n, t->list, &lh) || (lh & 0xff) != 0xc1 || t->list + 4 + 8 * (size_t)(lh >> 8) > t->n) return *why = "is in a list that is cut short", cells[0];
    for (int i = 0; i < count; i++) {
        uint32_t val;
        uint8_t type;
        size_t v;
        if (!pt_find(t, t->list, cells[i], &type, &v) || type != 0xc1 || !pt_u32(t->p, t->n, v, &at[i])) return *why = "is not in the table", cells[i];
        from[i] = v;
        if (!pt_find(t, at[i], "IsPause", &type, &v) || type != 0xd0 || !pt_u32(t->p, t->n, v, &val) || val != 1)
            return *why = "is not an explicit IsPause true (another game version?)", cells[i];
    }
    for (int i = 0; i < count; i++) {
        int uses = 0, ours = 0;
        for (uint32_t k = 0; k < lh >> 8; k++) {
            uint32_t to;
            uses += pt_u32(t->p, t->n, t->list + 8 + 8 * (size_t)k, &to) && to == at[i];
        }
        for (int k = 0; k < count; k++) {
            int again = 0;
            for (int m = 0; m < k; m++) again |= from[m] == from[k];
            ours += at[k] == at[i] && !again;
        }
        if (uses > ours) return *why = "shares its values with a cell that stays paused", cells[i];
    }
    for (int i = 0; i < count; i++) {
        uint8_t type;
        size_t v;
        if (pt_find(t, at[i], "IsPause", &type, &v)) memset(t->p + v, 0, 4);
    }
    return NULL;
}
