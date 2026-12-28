// What a character says to one player, shown to the others who stand near as a box over the character's head (drawn by
// ui/coop_menu.cpp; lines, text and timing: coop_talk.h). Each game reads its own dialogue window, so a player gets the
// words in the language the talking player's game speaks.
//
// The window (1.4.3, exefs main) is MessageDialogScreen, layout MessageDialog_00. Its fields, from the code that fills them:
//   +0x1a8  the LetterAnimControl of T_Message_00 (stored at main+0xa9a024): +0x28 its text box, +0x30 the whole page as
//           UTF-16, +0x5c its length (main+0x28f7c30 copies the page there; the text box itself changes while letters appear)
//   +0x204  the window's look (main+0xa9a82c): 0 a character's, 1 a sign's or the system's, both with a name when there is
//           one; 2 and up others without
//   +0x240  the kind of message (main+0x20d1ed4); 5 is a cutscene's (main+0x20d3148)
//   +0x268  the message file's name, "EventFlowMsg/<flow>" for everything said in an event (main+0x24c6558)
// and the dialogue manager [main+0x3a81ae8] keeps a link to the actor that speaks at +0x20 (set at main+0x20d1f84, cleared
// at main+0x20d1ef0 for a message with nobody; 0x215ed68 plays the text's gestures on it).
// The name is the text box T_Name_00 of the layout; the pane walk is coop_hudlabel.c's.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "coop_game.h"
#include "coop_player.h"
#include "coop_talk.h"
#include "host.h"
#include "input.h"
#include "platform/platform.h"

enum {
    SCR_LAYOUT = 0x28, SCR_TEXT = 0x1a8, SCR_LOOK = 0x204, SCR_KIND = 0x240, SCR_FILE = 0x268, LAYOUT_ROOT = 0x18,
    CTL_BOX = 0x28, CTL_PAGE = 0x30, CTL_LEN = 0x5c, KIND_CUTSCENE = 5,
    PANE_KIDS = 0x20, PANE_FLAGS = 0x58, PANE_NAME = 0xb0,
    BOX_STR = 0xd8, BOX_CAP = 0x110, BOX_LEN = 0x112, BOX_WIDE = 0x117,   // coop_hudlabel.c's TextBox; SetString main+0x3e078c
    MGR_SPEAKER = 0x20, TEXT_UNITS = 2048,   // the game formats a message in a buffer of so many (main+0x74a3d0)
};
#define DIALOGUE_MGR 0x7003a81ae8ull
#define NPC_NEAR_M 6.0f       // a message with nobody's name on it is the character's next to Link
#define SAME_SPOT_M 1.0f      // two players at one character: one box

static int on(void) { return cfg_bool("TOTK_COOP_DIALOGUE_SYNC"); }

// Reads a text box's string as plain text; 0 when it is empty or not as expected.
static size_t box_text(uint64_t box, char *out, size_t cap) {
    uint64_t str = 0;
    uint16_t room = 0, len = 0, u[256];
    uint8_t wide = 0;
    out[0] = 0;
    if (!plat_mem_read(box + BOX_STR, &str, 8) || !str || !plat_mem_read(box + BOX_CAP, &room, 2) || !plat_mem_read(box + BOX_LEN, &len, 2) ||
        !plat_mem_read(box + BOX_WIDE, &wide, 1) || wide || !len || len >= room || len > 256 || !plat_mem_read(str, u, 2u * len)) return 0;
    return talk_plain(u, len, out, cap);
}

static void speaker_name(uint64_t root, char out[TALK_WHO]) {
    // a language's own box takes the first one's place when the layout is made (LocalizeReplaceOn, main+0x608138)
    static const char *const kBoxes[] = {"T_Name_00", "T_Name_00_JPja", "T_Name_00_KR", "T_Name_00_CN", "T_Name_00_TW"};
    out[0] = 0;
    for (size_t i = 0; i < sizeof kBoxes / sizeof *kBoxes && !out[0]; i++) {
        uint64_t box = coop_pane_find(root, kBoxes[i]);
        uint8_t f = 0;
        if (box && plat_mem_read(box + PANE_FLAGS, &f, 1) && (f & 1)) box_text(box, out, TALK_WHO);
    }
    for (char *p = out; *p; p++) if (*p == '\n') *p = ' ';
}

// The page the open window shows; 0 when it is not something a character, a sign or a statue says.
static int read_window(uint64_t scr, char who[TALK_WHO], char text[TALK_TEXT], uint64_t *speaker) {
    static uint16_t u[TEXT_UNITS];   // the game thread only
    uint64_t file = 0, ctl = 0, box = 0, page = 0, layout = 0, root = 0, mgr = 0;
    uint32_t look = 0, kind = 0;
    uint16_t len = 0, room = 0;
    char fn[13], nm[12];
    if (!plat_mem_read(scr + SCR_FILE, &file, 8) || !file || !plat_mem_read(file, fn, sizeof fn) || memcmp(fn, "EventFlowMsg/", sizeof fn) ||
        !plat_mem_read(scr + SCR_LOOK, &look, 4) || look > 1 || !plat_mem_read(scr + SCR_KIND, &kind, 4) || kind == KIND_CUTSCENE ||
        !plat_mem_read(scr + SCR_TEXT, &ctl, 8) || !ctl || !plat_mem_read(ctl + CTL_BOX, &box, 8) || !box ||
        !plat_mem_read(box + PANE_NAME, nm, sizeof nm) || memcmp(nm, "T_Message_00", sizeof nm) || !plat_mem_read(box + BOX_CAP, &room, 2) ||
        !plat_mem_read(ctl + CTL_PAGE, &page, 8) || !page || !plat_mem_read(ctl + CTL_LEN, &len, 2) || !len || len >= room || len > TEXT_UNITS ||
        !plat_mem_read(page, u, 2u * len) || !talk_plain(u, len, text, TALK_TEXT)) return 0;
    if (!plat_mem_read(scr + SCR_LAYOUT, &layout, 8) || !layout || !plat_mem_read(layout + LAYOUT_ROOT, &root, 8) || !root) return 0;
    speaker_name(root, who);
    *speaker = plat_mem_read(DIALOGUE_MGR, &mgr, 8) && mgr ? mgr + MGR_SPEAKER : 0;
    return 1;
}

// TOTK_COOP_DIALOGUE_LOG=1: the window's panes, once
static void dump(uint64_t pane, int depth) {
    char nm[25] = "", text[256];
    uint8_t f = 0;
    uint64_t link = 0;
    if (depth > 10 || !plat_mem_read(pane + PANE_NAME, nm, 24) || !plat_mem_read(pane + PANE_FLAGS, &f, 1)) return;
    if (!strncmp(nm, "T_", 2)) box_text(pane, text, sizeof text);
    else text[0] = 0;
    for (char *p = text; *p; p++) if (*p == '\n') *p = '|';
    rt_log("coop: dialogue: %*s%s flags %02x%s%s%s", depth * 2, "", nm, f, text[0] ? " \"" : "", text, text[0] ? "\"" : "");
    if (!plat_mem_read(pane + PANE_KIDS, &link, 8)) return;
    for (int k = 0; k < 64 && link && link != pane + PANE_KIDS; k++) {
        dump(link - 8, depth + 1);
        if (!plat_mem_read(link, &link, 8)) return;
    }
}

// ---- this game's window (the game thread)
static TalkSend g_send;
static PlatMutex g_lock = PLAT_MUTEX_INIT;   // g_peer, g_own_at, g_own_on
static float g_own_at[3];                    // the character this game's player talks to
static int g_own_on;
static struct { Talk t; int on, gone; uint64_t at_ms, since_ms, end_ms; } g_peer[COOP_PLAYERS];

// coop.c coop_tick_body, each frame of a session. The "d" line to send into out (TALK_LINE bytes), its length, else 0.
int coop_dialogue_tick(int my_id, char *out, size_t cap) {
    static uint64_t cache;
    static Talk now;
    uint64_t ms = plat_now_ms(), speaker = 0, scr = on() ? menu_ui_screen("MessageDialog_00", &cache) : 0;
    int shown = 0;
    if (scr) {
        memset(&now, 0, sizeof now);
        if (read_window(scr, now.who, now.text, &speaker)) {
            char actor[48] = "";
            float link[3];
            int known = speaker && coop_actor_spot(speaker, actor, now.at);
            // the event system speaks for itself, and Link's own lines are thoughts: neither is anyone talking
            int nobody = !known || !strcmp(actor, "Player") || strstr(actor, "SystemActor") != NULL;
            if (now.who[0] || !nobody) {
                shown = !nobody || (game_player_pos(link) && (coop_npc_near(link, NPC_NEAR_M, now.at) || (memcpy(now.at, link, 12), 1)));
                if (shown) shown = coop_map_name(now.map);
            }
        }
        static int log = -1;
        if (log < 0) log = cfg_get("TOTK_COOP_DIALOGUE_LOG") && *cfg_get("TOTK_COOP_DIALOGUE_LOG") == '1';
        if (log) {
            uint64_t layout = 0, root = 0;
            char actor[48] = "", file[64] = "";
            float at[3] = {0};
            uint32_t look = 0, kind = 0;
            if (log == 1 && plat_mem_read(scr + SCR_LAYOUT, &layout, 8) && layout && plat_mem_read(layout + LAYOUT_ROOT, &root, 8) && root)
                dump(root, 0), log = 2;
            static char last[TALK_TEXT];
            if (strcmp(last, now.text)) {
                memcpy(last, now.text, sizeof last);
                if (speaker) coop_actor_spot(speaker, actor, at);
                if (plat_mem_read(scr + SCR_FILE, &layout, 8) && layout && !plat_mem_read(layout, file, sizeof file - 1)) file[0] = 0;
                plat_mem_read(scr + SCR_LOOK, &look, 4), plat_mem_read(scr + SCR_KIND, &kind, 4);
                rt_log("coop: dialogue: file %s look %u kind %u speaker %s at %.1f %.1f %.1f name \"%s\": %s: %s", file, look, kind,
                       actor[0] ? actor : "-", at[0], at[1], at[2], now.who, shown ? "shared" : "not shared", now.text);
            }
        }
    }
    plat_mutex_lock(&g_lock);
    g_own_on = shown;
    if (shown) memcpy(g_own_at, now.at, 12);
    plat_mutex_unlock(&g_lock);
    now.pid = my_id;
    int what = talk_step(&g_send, shown ? &now : NULL, ms);
    if (what == 1) return talk_line(&now, out, cap);
    return what == 2 ? snprintf(out, cap, "d e %d\n", my_id) : 0;
}

// ---- the others' (network threads write, the overlay reads)
static void end_locked(int id, uint64_t ms) {
    if (g_peer[id].on && !g_peer[id].gone) g_peer[id].gone = 1, g_peer[id].end_ms = ms;
}

void coop_dialogue_line(const char *line, int my_id) {
    static _Thread_local Talk t;
    char mine[64];
    int id = -1;
    if (!strncmp(line, "d e ", 4)) {
        if (sscanf(line + 4, "%d", &id) != 1 || id < 0 || id >= COOP_PLAYERS || id == my_id) return;
        plat_mutex_lock(&g_lock);
        end_locked(id, plat_now_ms());
        plat_mutex_unlock(&g_lock);
        return;
    }
    if (!talk_read(line, &t) || t.pid < 0 || t.pid >= COOP_PLAYERS || t.pid == my_id) return;
    if (coop_map_name(mine) && strcmp(mine, t.map)) return;   // said in another map
    plat_mutex_lock(&g_lock);
    uint64_t ms = plat_now_ms();
    __typeof__(*g_peer) *p = &g_peer[t.pid];
    if (!p->on || p->gone) p->since_ms = ms;
    p->t = t, p->on = 1, p->gone = 0, p->at_ms = ms;
    plat_mutex_unlock(&g_lock);
}

void coop_dialogue_player_left(int id) {
    if (id < 0 || id >= COOP_PLAYERS) return;
    plat_mutex_lock(&g_lock);
    end_locked(id, plat_now_ms());
    plat_mutex_unlock(&g_lock);
}

void coop_dialogue_reset(void) {
    plat_mutex_lock(&g_lock);
    memset(g_peer, 0, sizeof g_peer);
    plat_mutex_unlock(&g_lock);
}

static float gap2(const float a[3], const float b[3]) {
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
}

int coop_dialogue_boxes(CoopTalkBox *out, int max) {
    int n = 0;
    float me[3];
    if (!on() || !game_player_pos(me)) return 0;
    plat_mutex_lock(&g_lock);
    uint64_t ms = plat_now_ms();   // with the lock held: no line's time is later
    for (int i = 0; i < COOP_PLAYERS && n < max; i++) {
        __typeof__(*g_peer) *p = &g_peer[i];
        if (!p->on) continue;
        if (!p->gone && ms - p->at_ms > TALK_SILENT_MS) end_locked(i, ms);
        if (p->gone && ms - p->end_ms > COOP_TALK_FADE_MS) { p->on = 0; continue; }
        float d2 = gap2(me, p->t.at);
        if (d2 > COOP_TALK_FAR_M * COOP_TALK_FAR_M || (g_own_on && gap2(p->t.at, g_own_at) < SAME_SPOT_M * SAME_SPOT_M)) continue;
        int later = 0;   // another player at the same character: the one who came last
        for (int k = 0; k < COOP_PLAYERS; k++)
            if (k != i && g_peer[k].on && !g_peer[k].gone && (g_peer[k].since_ms > p->since_ms || (g_peer[k].since_ms == p->since_ms && k > i)) &&
                gap2(g_peer[k].t.at, p->t.at) < SAME_SPOT_M * SAME_SPOT_M) later = 1;
        if (later) continue;
        CoopTalkBox *b = &out[n++];
        b->id = i, b->seq = p->t.seq, b->dist = sqrtf(d2);
        memcpy(b->at, p->t.at, 12);
        memcpy(b->who, p->t.who, sizeof b->who), memcpy(b->text, p->t.text, sizeof b->text);
        float in = (float)(ms - p->since_ms) / COOP_TALK_FADE_MS, left = p->gone ? 1 - (float)(ms - p->end_ms) / COOP_TALK_FADE_MS : 1;
        b->alpha = in < left ? in : left;
    }
    plat_mutex_unlock(&g_lock);
    return n;
}
