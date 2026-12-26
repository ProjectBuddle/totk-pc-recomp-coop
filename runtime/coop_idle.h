// When a co-op player's menu closes by itself, and when a popup keeps Link safe: the rules alone, with no reads of the
// game and no clock of their own, so tests/coop_units.c runs them without it. coop_menus.c feeds them.
//
// A menu doesn't stop the world in co-op (coop_pause.c), so one left open leaves Link standing in it. After timeout_ms
// without input a menu is closed the way the player would: B until a full menu is gone, the held D-pad or L let go for a
// strip or the ability wheel, A for an item popup once the game takes it. Real input at any moment ends that and starts
// the time again. Only a popup the player did not ask for (a new item, a new ability) protects Link.
#pragma once
#include <stdint.h>

// The game's screens these rules look at, by layout name (coop_idle_screens), as bits of one frame's open screens
enum {
    IS_GET_WINDOW, IS_POWER_WINDOW,                             // popups
    IS_STRIP, IS_WHEEL, IS_STRIP_BG,                            // a D-pad strip, the ability wheel, their background
    IS_PLUS_BG, IS_MINUS_BG, IS_MINUS_FRAME,                    // the menus of + and of - (map, Purah Pad)
    IS_DIALOGUE, IS_SYSTEM_WINDOW, IS_CAMERA_WINDOW,            // a conversation or message; yes/no windows
    IS_SYSTEM_SAVE, IS_FADE, IS_LOADING, IS_APP_LOADING,
    IS_GAME_OVER, IS_TITLE, IS_SHOP, IS_AMIIBO,
    IS_COUNT
};
extern const char *const coop_idle_screens[IS_COUNT];

enum { IDLE_NONE, IDLE_POPUP, IDLE_STRIP, IDLE_FULL };

typedef struct {
    uint32_t open;         // 1 << IS_*
    int event;             // an event (cutscene, conversation) runs
    int saving;            // a save is being written
    int busy;              // the player is in this program's own menu or text entry
    int popup_ready;       // the popup shows its A button: the game takes A now
} IdleScene;

typedef struct {
    int kind, held, ready;             // of the last scene
    int minus;                         // the full menu is one of -'s
    uint64_t scene_ms;                 // when the last scene came
    uint32_t idle_ms, timeout_ms;      // time without input so far; 0 timeout: never close
    uint64_t press_ms;                 // when the closing presses began, 0 not closing
    int rounds;
    uint64_t raw;                      // the buttons really held at the last read
    uint64_t masked;                   // held buttons the game no longer gets, until they are let go
    int prot;                          // 0 none, 1 a popup is open, 2 just closed
    uint64_t prot_until;
} CoopIdle;

int coop_idle_kind(const IdleScene *s);   // IDLE_*: what is open and may close by itself
// Once a frame: what is on screen now. timeout_ms 0: menus stay open.
void coop_idle_scene(CoopIdle *s, const IdleScene *scene, uint32_t timeout_ms, uint64_t now_ms);
// At each pad read: raw the buttons the player holds, moved: a stick past its dead zone or the mouse moved, buttons what
// the game would get. Returns what it gets instead.
uint64_t coop_idle_input(CoopIdle *s, uint64_t raw, int moved, uint64_t buttons, uint64_t now_ms);
// The time left in ms while it should be shown (a second without input so far), else -1
int coop_idle_left(const CoopIdle *s);
int coop_idle_protected(const CoopIdle *s, uint64_t now_ms);   // Link is safe: a popup is open, or closed a moment ago
