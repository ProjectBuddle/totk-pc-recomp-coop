// Unit tests of co-op rules that need neither the game nor a network (tests/coop_units_test.py builds and runs them).
// Usage: coop_units            the tests' names, one a line
//        coop_units <name>     runs one; exit 0 when every check held
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "coop_game.h"
#include "coop_idle.h"
#include "coop_rules.h"
#include "input_map.h"

static int g_fails;
#define CHECK(x) do { if (!(x)) g_fails++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } while (0)
#define BTN(b) (1ull << (b))
#define SCR(i) (1u << (i))

// ---- idle menus (coop_idle.c): a game at 30 fps that reads the pad once a frame
typedef struct { CoopIdle s; IdleScene scene; uint64_t now, held, got; int moved; uint32_t timeout; int presses[16]; } Play;
static void frames(Play *p, int ms) {
    for (int t = 0; t < ms; t += 33) {
        p->now += 33;
        coop_idle_scene(&p->s, &p->scene, p->timeout, p->now);
        uint64_t b = coop_idle_input(&p->s, p->held, p->moved, p->held, p->now);
        for (int i = 0; i < 16; i++) p->presses[i] += (b & ~p->got) >> i & 1;
        p->got = b;
    }
}
static Play play(uint32_t open) { return (Play){.scene = {.open = open, .popup_ready = 1}, .now = 1000, .timeout = 5000}; }
static int none(const Play *p) {
    for (int i = 0; i < 16; i++) if (p->presses[i]) return 0;
    return 1;
}

static void idle_full_menu(void) {
    Play p = play(SCR(IS_PLUS_BG));
    frames(&p, 900);
    CHECK(coop_idle_left(&p.s) < 0);            // nothing shown in the first second
    frames(&p, 300);
    CHECK(coop_idle_left(&p.s) > 3500);
    frames(&p, 3600);
    CHECK(none(&p));
    frames(&p, 600);                            // past 5 s: B, again and again (nested pages)
    CHECK(p.presses[B_B] >= 2 && p.presses[B_B] <= 4 && !p.presses[B_PLUS]);
    p.scene.open = 0;                           // closed: nothing more, at once
    int n = p.presses[B_B];
    frames(&p, 2000);
    CHECK(p.presses[B_B] == n && !p.got);
}
static void idle_input_restarts(void) {
    Play p = play(SCR(IS_MINUS_BG) | SCR(IS_MINUS_FRAME));
    frames(&p, 4500);
    p.held = BTN(B_A);
    frames(&p, 100);                            // a press starts the time again
    CHECK(coop_idle_left(&p.s) < 0);
    frames(&p, 3000);                           // held on: not activity
    CHECK(coop_idle_left(&p.s) > 0 && !p.presses[B_B]);
    frames(&p, 2500);
    CHECK(p.presses[B_B] > 0);                  // so it closes with A still held
    p = play(SCR(IS_MINUS_BG));
    frames(&p, 4500);
    p.moved = 1, frames(&p, 40), p.moved = 0;   // a stick or the mouse
    frames(&p, 4500);
    CHECK(none(&p));
    frames(&p, 1000);
    CHECK(p.presses[B_B] > 0);                  // its own presses never count as the player's
    int n = p.presses[B_B];
    p.held = BTN(B_DOWN), frames(&p, 40);       // the player is back: stops, and the time starts again
    frames(&p, 4000);
    CHECK(p.presses[B_B] == n);
}
static void idle_menu_button(void) {
    Play p = play(SCR(IS_PLUS_BG));
    frames(&p, 6600);
    CHECK(p.presses[B_B] >= 7 && p.presses[B_PLUS] == 1 && !p.presses[B_MINUS]);
    p = play(SCR(IS_MINUS_BG));
    frames(&p, 6600);
    CHECK(p.presses[B_MINUS] == 1 && !p.presses[B_PLUS]);
    frames(&p, 30000);                          // a menu that will not close is left alone in the end
    int n = p.presses[B_B];
    frames(&p, 10000);
    CHECK(p.presses[B_B] == n && n <= 24);
}
static void idle_strip(void) {
    Play p = play(SCR(IS_STRIP) | SCR(IS_STRIP_BG));
    p.held = BTN(B_RIGHT) | BTN(B_R);           // R: a weapon ready to throw
    frames(&p, 4800);
    CHECK(p.got == p.held);
    frames(&p, 400);
    CHECK(p.got == BTN(B_R));                   // the D-pad let go for the player, R untouched
    p.scene.open = 0;
    frames(&p, 3000);
    CHECK(p.got == BTN(B_R) && p.presses[B_RIGHT] == 1);   // and it can't open it again
    p.held = BTN(B_R), frames(&p, 40);
    p.held = BTN(B_R) | BTN(B_RIGHT), frames(&p, 40);
    CHECK(p.got == p.held && !p.presses[B_B] && !p.presses[B_A]);   // let go and pressed: the player's again
    p = play(SCR(IS_WHEEL));
    p.held = BTN(B_L);
    frames(&p, 5300);
    CHECK(!p.got);
}
static void idle_waits(void) {
    static const int waits[] = {IS_DIALOGUE, IS_SYSTEM_WINDOW, IS_CAMERA_WINDOW, IS_SYSTEM_SAVE, IS_FADE, IS_LOADING, IS_GAME_OVER, IS_TITLE, IS_SHOP};
    for (size_t i = 0; i < sizeof waits / sizeof *waits; i++) {
        Play p = play(SCR(IS_PLUS_BG) | SCR(waits[i]));
        frames(&p, 20000);
        CHECK(none(&p) && coop_idle_left(&p.s) < 0);
    }
    Play p = play(SCR(IS_PLUS_BG));
    frames(&p, 5300);
    int n = p.presses[B_B];
    CHECK(n > 0);
    p.scene.saving = 1;                         // leaving Options saves: waits, then goes on
    p.got = 0, frames(&p, 3000);
    CHECK(p.presses[B_B] == n);
    p.scene.saving = 0, frames(&p, 400);
    CHECK(p.presses[B_B] > n);
    p = play(SCR(IS_PLUS_BG)), p.scene.event = 1;    // a shop's or a cutscene's
    frames(&p, 20000);
    CHECK(none(&p));
    p = play(SCR(IS_PLUS_BG)), p.scene.busy = 1;     // this program's own menu
    frames(&p, 20000);
    CHECK(none(&p));
    p = play(SCR(IS_PLUS_BG)), p.timeout = 0;        // switched off
    frames(&p, 20000);
    CHECK(none(&p) && coop_idle_left(&p.s) < 0);
    p = play(0), frames(&p, 20000);
    CHECK(none(&p));
    p = play(SCR(IS_MINUS_FRAME)), frames(&p, 20000);   // the Scope or the camera
    CHECK(none(&p));
}
static void idle_popup(void) {
    Play p = play(SCR(IS_GET_WINDOW));
    p.scene.popup_ready = 0, p.scene.event = 1;      // a chest: part of an event
    frames(&p, 8000);
    CHECK(none(&p));                            // never before the game takes A
    p.scene.popup_ready = 1;
    frames(&p, 4800);
    CHECK(none(&p) && coop_idle_left(&p.s) > 0);
    frames(&p, 300);
    CHECK(p.presses[B_A] >= 1 && !p.presses[B_B]);
    int n = p.presses[B_A];
    p.scene.popup_ready = 0, frames(&p, 200);        // the next page: its own time
    p.scene.popup_ready = 1, frames(&p, 4500);
    CHECK(p.presses[B_A] == n);
    p = play(SCR(IS_POWER_WINDOW));
    frames(&p, 20000);
    CHECK(p.presses[B_A] && !p.presses[B_B] && !p.presses[B_PLUS] && !p.presses[B_MINUS]);
}
static void popup_protects(void) {
    static const uint32_t menus[] = {SCR(IS_PLUS_BG), SCR(IS_MINUS_BG) | SCR(IS_MINUS_FRAME), SCR(IS_STRIP) | SCR(IS_STRIP_BG), SCR(IS_WHEEL),
                                     SCR(IS_MINUS_FRAME)};
    for (int w = IS_GET_WINDOW; w <= IS_POWER_WINDOW; w++) {
        Play p = play(SCR(w));
        frames(&p, 100);
        CHECK(coop_idle_protected(&p.s, p.now));
        p.scene.open = 0, frames(&p, 1000);
        CHECK(coop_idle_protected(&p.s, p.now));     // a moment on
        frames(&p, (int)PROTECT_GRACE_MS);
        CHECK(!coop_idle_protected(&p.s, p.now));
    }
    for (size_t i = 0; i < sizeof menus / sizeof *menus; i++) {
        Play p = play(menus[i]);
        frames(&p, 200);
        CHECK(!coop_idle_protected(&p.s, p.now));
        p.scene.open = 0, frames(&p, 100);
        CHECK(!coop_idle_protected(&p.s, p.now));    // closing one gives nothing
        p = play(menus[i] | SCR(IS_GET_WINDOW)), frames(&p, 100);
        CHECK(!coop_idle_protected(&p.s, p.now));    // a popup over a menu
        p = play(SCR(IS_GET_WINDOW)), frames(&p, 100);
        p.scene.open = menus[i], frames(&p, 100);
        CHECK(!coop_idle_protected(&p.s, p.now));    // + from a popup into the inventory
    }
}

// ---- gear (coop_rules.h)
static void gear_placed_is_everyones(void) {
    char line[64];
    CHECK(!rule_fuse_line(line, sizeof line, "Weapon_Sword_001", 1, 0x1234));   // a placed weapon, shield or bow: nothing sent
    CHECK(!rule_fuse_line(line, sizeof line, "Weapon_Shield_022", 1, 0x1234));
    CHECK(!rule_fuse_line(line, sizeof line, "Weapon_Bow_001", 1, 0x1234));
    CHECK(rule_fuse_line(line, sizeof line, "FldObj_PushRock_A_M_01", 1, 0x1234) && !strcmp(line, "b k 1234 0 3 0 0 1\n"));
    CHECK(!rule_fuse_line(line, sizeof line, "FldObj_PushRock_A_M_01", 0, 0x1234));   // an enemy's fuse
    CHECK(!rule_fuse_line(line, sizeof line, "FldObj_PushRock_A_M_01", 1, 0));        // not placed
    CHECK(!rule_fuse_line(line, 8, "FldObj_PushRock_A_M_01", 1, 0x1234));             // no half line
}
static void gear_not_a_world_thing(void) {
    GearState loose = {.equip = -1}, lying = {.equip = 0};
    CHECK(!rule_not_loose(&loose) && !rule_not_loose(&lying));   // still sent: moved by Ultrahand, Recall, Autobuild, a hit
    for (int i = 0; i < 5; i++) {
        GearState g = {.fused = i == 0, .equip = i == 1 ? 1 : i == 2 ? 2 : 0, .owned = i == 3, .item = i == 4};
        CHECK(rule_not_loose(&g));
    }
}
static ActorRef piece(uint64_t a) { return (ActorRef){a, a + 1, (uint32_t)a}; }
static int due(PieceWatch *w, double t, uint64_t *sum) {
    ActorRef r;
    int n = 0;
    while (rule_piece_due(w, t, &r)) n++, *sum += r.actor;
    return n;
}
static void gear_swapped_pieces_go(void) {
    PieceWatch w = {0};
    ActorRef cur[3] = {piece(10)}, sp;
    uint64_t sum = 0;
    double t = 0;
    for (uint64_t a = 11; a <= 14; a++) {        // four swaps faster than one is finished with
        rule_pieces_seen(&w, cur, t += 0.033, &sp);
        cur[0] = piece(a);
    }
    rule_pieces_seen(&w, cur, t += 0.033, &sp);
    CHECK(due(&w, t, &sum) == 0);
    CHECK(due(&w, t + 1, &sum) == 4 && sum == 10 + 11 + 12 + 13);
    cur[0] = (ActorRef){0};                       // put away: the last one goes too
    rule_pieces_seen(&w, cur, t += 1, &sp), sum = 0;
    CHECK(due(&w, t + 1, &sum) == 1 && sum == 14);
    cur[0] = piece(20), rule_pieces_seen(&w, cur, t += 1, &sp);
    cur[0] = (ActorRef){0}, rule_pieces_seen(&w, cur, t += 0.1, &sp);
    cur[0] = piece(20), rule_pieces_seen(&w, cur, t += 0.1, &sp);   // back at once: worn, not left over
    CHECK(due(&w, t + 9, &sum) == 0 && w.n == 0);
    int spilled = 0;
    for (uint64_t a = 100; a < 130; a++) cur[1] = piece(a), spilled += rule_pieces_seen(&w, cur, t, &sp);
    CHECK(spilled == 13 && w.n == PIECE_OLD_MAX && sp.actor == 112);   // never more than it holds, none lost
}

static const struct { const char *name; void (*run)(void); } kTests[] = {
    {"gear_placed_is_everyones", gear_placed_is_everyones}, {"gear_not_a_world_thing", gear_not_a_world_thing},
    {"gear_swapped_pieces_go", gear_swapped_pieces_go},
    {"idle_full_menu", idle_full_menu}, {"idle_input_restarts", idle_input_restarts}, {"idle_menu_button", idle_menu_button},
    {"idle_strip", idle_strip}, {"idle_waits", idle_waits}, {"idle_popup", idle_popup}, {"popup_protects", popup_protects},
};

int main(int argc, char **argv) {
    for (size_t i = 0; i < sizeof kTests / sizeof *kTests; i++) {
        if (argc < 2) puts(kTests[i].name);
        else if (!strcmp(argv[1], kTests[i].name)) return kTests[i].run(), g_fails != 0;
    }
    return argc < 2 ? 0 : 2;
}
