// The rules of coop_idle.h.
#include "coop_idle.h"

#include "coop_game.h"
#include "input_map.h"

#define SHOW_AFTER_MS 1000u      // no countdown in the first second
#define FRAME_MAX_MS 100u        // a stall counts as one long frame, not as time the player let pass
#define SCENE_OLD_MS 500u        // no frame for so long (loading): nothing is pressed
#define PULSE_MS 150u            // one press and its release
#define PULSE_DOWN_MS 70u        // of which held: longer than a frame at 20 fps
#define TRIES 8u                 // B presses before the menu's own button
#define ROUND_MS (TRIES * PULSE_MS + PULSE_MS + 700u)
#define ROUNDS 3                 // then it is left alone until the player does something

const char *const coop_idle_screens[IS_COUNT] = {
    [IS_GET_WINDOW] = "GetWindow_00", [IS_POWER_WINDOW] = "SpecialPowerGetWindow_00",
    [IS_STRIP] = "ShortCut_00", [IS_WHEEL] = "ShortCutMainItem_00", [IS_STRIP_BG] = "ShortCutBG_00",
    [IS_PLUS_BG] = "PauseMenuBG_00", [IS_MINUS_BG] = "AppMenuBG_00", [IS_MINUS_FRAME] = "AppMenuOverlay_00",
    [IS_DIALOGUE] = "MessageDialog_00", [IS_SYSTEM_WINDOW] = "SystemWindow_00", [IS_CAMERA_WINDOW] = "CameraSystemWindow_00",
    [IS_SYSTEM_SAVE] = "SystemSaveLoad_00", [IS_FADE] = "EventFade_00",
    [IS_LOADING] = "LoadingFade_00", [IS_APP_LOADING] = "AppLoadingMessage_00", [IS_GAME_OVER] = "GameOver_00",
    [IS_TITLE] = "Title_00", [IS_SHOP] = "ShopMenu_00", [IS_AMIIBO] = "AmiiboWindow_00",
};

#define BIT(i) (1u << (i))
#define POPUPS (BIT(IS_GET_WINDOW) | BIT(IS_POWER_WINDOW))
#define FULL (BIT(IS_PLUS_BG) | BIT(IS_MINUS_BG))          // the frame alone is the Scope or the camera: play goes on
#define STRIPS (BIT(IS_STRIP) | BIT(IS_WHEEL))
#define ASKED_FOR (FULL | STRIPS | BIT(IS_STRIP_BG) | BIT(IS_MINUS_FRAME))
// A question a press could answer, a save, a load, the end or the title: neither timed nor pressed into
#define WAIT (BIT(IS_DIALOGUE) | BIT(IS_SYSTEM_WINDOW) | BIT(IS_CAMERA_WINDOW) | BIT(IS_SYSTEM_SAVE) | \
              BIT(IS_FADE) | BIT(IS_LOADING) | BIT(IS_APP_LOADING) | BIT(IS_GAME_OVER) | BIT(IS_TITLE) | \
              BIT(IS_SHOP) | BIT(IS_AMIIBO))

#define B(b) (1ull << (b))
#define STRIP_BUTTONS (B(B_LEFT) | B(B_UP) | B(B_RIGHT) | B(B_DOWN) | B(B_L))

int coop_idle_kind(const IdleScene *s) {
    if (s->open & FULL) return s->event ? IDLE_NONE : IDLE_FULL;   // a menu an event opened (a shop's) belongs to it
    if (s->open & STRIPS) return s->event ? IDLE_NONE : IDLE_STRIP;
    return s->open & POPUPS ? IDLE_POPUP : IDLE_NONE;   // a chest's popup is part of the event of opening it
}

static void restart(CoopIdle *s) { s->idle_ms = 0, s->press_ms = 0, s->rounds = 0; }

void coop_idle_scene(CoopIdle *s, const IdleScene *scene, uint32_t timeout_ms, uint64_t now) {
    uint64_t dt = s->scene_ms && now > s->scene_ms ? now - s->scene_ms : 0;
    int kind = coop_idle_kind(scene), ready = kind != IDLE_POPUP || scene->popup_ready;
    s->scene_ms = now;
    if (kind != s->kind || (ready && !s->ready)) restart(s);   // another menu, or a popup's next page
    s->kind = kind, s->ready = ready;
    s->minus = (scene->open & BIT(IS_MINUS_BG)) != 0;
    s->held = (scene->open & WAIT) || scene->saving || scene->busy || !ready;
    s->timeout_ms = timeout_ms;
    if (kind == IDLE_NONE || !timeout_ms) restart(s);
    else if (s->held) s->press_ms = 0;   // goes on, from its first press, once that is over
    else if (s->idle_ms < timeout_ms) s->idle_ms += (uint32_t)(dt < FRAME_MAX_MS ? dt : FRAME_MAX_MS);

    int popup = (scene->open & POPUPS) && !(scene->open & ASKED_FOR);
    if (popup) s->prot = 1;
    else if (scene->open & ASKED_FOR) s->prot = 0;   // a menu opened over or right after it: the player chose that
    else if (s->prot == 1) s->prot = 2, s->prot_until = now + PROTECT_GRACE_MS;
}

uint64_t coop_idle_input(CoopIdle *s, uint64_t raw, int moved, uint64_t buttons, uint64_t now) {
    uint64_t pressed = raw & ~s->raw;
    s->raw = raw;
    s->masked &= raw;
    if (pressed || moved) restart(s);
    buttons &= ~s->masked;
    if (s->kind == IDLE_NONE || s->held || !s->timeout_ms || s->idle_ms < s->timeout_ms || now - s->scene_ms > SCENE_OLD_MS)
        return buttons;
    if (s->kind == IDLE_STRIP) {   // let go for the player; the hold itself can neither open it again nor act
        s->masked |= raw & STRIP_BUTTONS;
        return buttons & ~s->masked;
    }
    if (s->rounds >= ROUNDS) return buttons;
    if (!s->press_ms) s->press_ms = now;
    uint64_t at = now - s->press_ms;
    if (at >= ROUND_MS) {
        s->rounds++, s->press_ms = now;
        return buttons;
    }
    uint64_t n = at / PULSE_MS, bit;
    if (n < TRIES) bit = s->kind == IDLE_POPUP ? B(B_A) : B(B_B);
    else if (n == TRIES && s->kind == IDLE_FULL) bit = s->minus ? B(B_MINUS) : B(B_PLUS);
    else return buttons;
    return at % PULSE_MS < PULSE_DOWN_MS ? buttons | bit : buttons & ~bit;   // also a press for one the player holds
}

int coop_idle_left(const CoopIdle *s) {
    if (s->kind == IDLE_NONE || s->held || s->idle_ms < SHOW_AFTER_MS || s->idle_ms >= s->timeout_ms) return -1;
    return (int)(s->timeout_ms - s->idle_ms);
}

int coop_idle_protected(const CoopIdle *s, uint64_t now) {
    return s->prot == 1 || (s->prot == 2 && now < s->prot_until);
}
