// Menus in a co-op session: closing one the player left open, and keeping Link safe while an item or ability popup he
// didn't ask for is up. The rules are coop_idle.c's; this file reads the game's screens for them once a frame, takes the
// player's input at every pad read (input.c input_poll) and answers other threads from what that frame left.
//
// Popups (1.4.3, exefs main): SeqQueryIsGetWindowClosable (main+0x2012c50) finds UIGetWindowScreen and asks
// main+0x214fab8: b = [[scr+0x208]+0x91], closable when (u8)(b - 1) < 2. [scr+0x208] is the control of the pane
// Pa_Arrow_00 (parts layout PaABtn_00, the A button's prompt), whose pane is at control+0x18, so "closable" is the A
// prompt being shown. UISpecialPowerGetWindowScreen keeps its Pa_Arrow_00 control at +0x1b8 (stored at main+0x21850c4
// from the lookup of that name) and its update main+0x21852f8 takes the button at the same state byte. A popup is
// pressed only when the control's pane really has that name.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "coop_game.h"
#include "coop_idle.h"
#include "fs.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "input_wsys.h"
#include "line_hooks.h"
#include "platform/platform.h"

enum { GET_ARROW = 0x208, POWER_ARROW = 0x1b8, CTL_PANE = 0x18, CTL_SHOWN = 0x91, PANE_NAME = 0xb0 };
#define EVENT_MGR 0x7003ada558ull   // coop_cutscene.c G_EVENTMGR_PTR; the running event at +0x58
#define STICK_MOVED 4096            // of 32767, after the player's dead zone: resting sticks never reach it
#define MOUSE_MOVED 6u              // raw counts in MOUSE_WINDOW_MS (input.c MOUSE_USED): a desk bump doesn't count
#define MOUSE_WINDOW_MS 250u

static PlatMutex g_lock = PLAT_MUTEX_INIT;   // g_idle: written by the game thread's frame and by every pad read
static CoopIdle g_idle;
static int g_on;             // a frame of the session ran and none since says it ended
static volatile int32_t g_left = -1, g_total, g_prot;
static volatile uint64_t g_prot_until;

static int popup_ready(uint64_t scr, uint32_t at) {
    uint64_t ctl = 0, pane = 0;
    uint8_t b = 0;
    char nm[12];
    if (!scr || !plat_mem_read(scr + at, &ctl, 8) || !ctl || !plat_mem_read(ctl + CTL_SHOWN, &b, 1) || (uint8_t)(b - 1) >= 2) return 0;
    return plat_mem_read(ctl + CTL_PANE, &pane, 8) && pane && plat_mem_read(pane + PANE_NAME, nm, sizeof nm) &&
           !memcmp(nm, "Pa_Arrow_00", sizeof nm);
}

static uint32_t timeout_ms(void) {
    static unsigned seen;
    static uint32_t ms;
    unsigned v = cfg_version() + 1;
    if (seen != v) {
        seen = v;
        double s = atof(cfg_value("TOTK_COOP_MENU_TIMEOUT"));
        ms = s > 0 ? (uint32_t)((s < 0.5 ? 0.5 : s > 600 ? 600 : s) * 1000) : 0;
    }
    return ms;
}

static void publish_locked(uint64_t now) {
    __atomic_store_n(&g_left, coop_idle_left(&g_idle), __ATOMIC_RELAXED);
    __atomic_store_n(&g_total, (int32_t)g_idle.timeout_ms, __ATOMIC_RELAXED);
    __atomic_store_n(&g_prot_until, g_idle.prot == 2 ? g_idle.prot_until : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_prot, coop_idle_protected(&g_idle, now), __ATOMIC_RELEASE);
}

// coop.c coop_tick_body, each frame of a session (game thread)
void coop_menus_tick(void) {
    uint64_t scr[IS_COUNT], mgr = 0, ev = 0, now = plat_now_ms();
    IdleScene s = {0};
    if (menu_ui_screens(coop_idle_screens, IS_COUNT, scr))
        for (int i = 0; i < IS_COUNT; i++)
            if (scr[i]) s.open |= 1u << i;
    s.event = plat_mem_read(EVENT_MGR, &mgr, 8) && mgr && plat_mem_read(mgr + 0x58, &ev, 8) && ev;
    s.saving = fs_save_busy();
    s.busy = input_blocked();
    s.popup_ready = scr[IS_GET_WINDOW] ? popup_ready(scr[IS_GET_WINDOW], GET_ARROW) : popup_ready(scr[IS_POWER_WINDOW], POWER_ARROW);
    plat_mutex_lock(&g_lock);
    int was = g_idle.prot == 1;
    coop_idle_scene(&g_idle, &s, timeout_ms(), now);
    g_on = 1;
    publish_locked(now);
    int is = g_idle.prot == 1;
    plat_mutex_unlock(&g_lock);
    static int said;
    if (is != was && said < 40) said++, rt_log("coop: menus: %s", is ? "an item or ability popup is up: Link is safe" : "the popup closed");
}

// input.c input_poll, before coop_cutscene_input_filter presses anything: until here every button is the player's own (keys,
// pad, input script, and menu_cursor.c's A and B for their clicks).
void coop_menu_input_filter(uint64_t *buttons, const int32_t axes[4]) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return;
    static uint32_t travel_from;
    static uint64_t travel_ms;
    uint64_t now = plat_now_ms();
    int moved = 0;
    for (int i = 0; i < 4; i++) moved |= axes[i] > STICK_MOVED || axes[i] < -STICK_MOVED;
    plat_mutex_lock(&g_lock);
    uint32_t travel = ikb_mouse_travel();
    if (now - travel_ms > MOUSE_WINDOW_MS) travel_ms = now, travel_from = travel;
    else if (travel - travel_from >= MOUSE_MOVED) travel_from = travel, moved = 1;
    int closing = g_idle.press_ms != 0;
    uint64_t masked = g_idle.masked;
    *buttons = coop_idle_input(&g_idle, *buttons, moved, *buttons, now);
    int begun = (!closing && g_idle.press_ms) || (g_idle.masked & ~masked), kind = g_idle.kind;
    publish_locked(now);
    plat_mutex_unlock(&g_lock);
    static int said;
    if (begun && said < 40)
        said++, rt_log("coop: menus: no input for %.1f s: closing the %s", g_total / 1000.0,
                       kind == IDLE_FULL ? "menu" : kind == IDLE_STRIP ? "quick menu" : "popup");
}

int coop_popup_protected(void) {
    if (!__atomic_load_n(&g_prot, __ATOMIC_ACQUIRE)) return 0;
    uint64_t until = __atomic_load_n(&g_prot_until, __ATOMIC_RELAXED);
    return !until || plat_now_ms() < until;
}

int coop_menu_countdown(int *total_ms) {
    *total_ms = __atomic_load_n(&g_total, __ATOMIC_RELAXED);
    return __atomic_load_n(&g_left, __ATOMIC_RELAXED);
}
