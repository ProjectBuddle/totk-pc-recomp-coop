// Unit tests of co-op rules that need neither the game nor a network (tests/coop_units_test.py builds and runs them).
// Usage: coop_units            the tests' names, one a line
//        coop_units <name>     runs one; exit 0 when every check held
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_game.h"
#include "coop_idle.h"
#include "coop_math.h"
#include "coop_pip.h"
#include "coop_rules.h"
#include "coop_shots.h"
#include "coop_talk.h"
#include "input_map.h"
#include "webm.h"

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

// ---- rotations and where a body sits (coop_math.h)
static void turn(float ax, float ay, float az, float deg, float r[9]) {
    float n = sqrtf(ax * ax + ay * ay + az * az), a = deg * (float)M_PI / 360, s = sinf(a) / n;
    float q[4] = {ax * s, ay * s, az * s, cosf(a)};
    quat_to_rot9(q, r);
}
static float rot_off(const float a[9], const float b[9]) {
    float m = 0;
    for (int i = 0; i < 9; i++) m = fmaxf(m, fabsf(a[i] - b[i]));
    return m;
}
static int is_rotation(const float r[9]) {
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            float d = r[3 * i] * r[3 * j] + r[3 * i + 1] * r[3 * j + 1] + r[3 * i + 2] * r[3 * j + 2];
            if (!(fabsf(d - (i == j)) < 1e-4f)) return 0;
        }
    return r[0] * (r[4] * r[8] - r[5] * r[7]) - r[1] * (r[3] * r[8] - r[5] * r[6]) + r[2] * (r[3] * r[7] - r[4] * r[6]) > 0;
}
static const float kAxes[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {-1, 2, 3}, {3, -1, -2}};
static void math_quat_round_trip(void) {   // mat_quat and quat_to_rot9 are of one convention, at every turn
    for (size_t a = 0; a < sizeof kAxes / sizeof *kAxes; a++)
        for (int deg = -180; deg <= 180; deg += 15) {
            float r[9], q[4], b[9], tr[9], qt[4];
            turn(kAxes[a][0], kAxes[a][1], kAxes[a][2], (float)deg, r);
            mat_quat(r, 0, q), quat_to_rot9(q, b);
            CHECK(is_rotation(r) && rot_off(r, b) < 1e-4f);
            mat_quat(r, 1, qt), quat_to_rot9(qt, b);   // transposed: the turn back
            for (int i = 0; i < 9; i++) tr[i] = r[(i % 3) * 3 + i / 3];
            CHECK(rot_off(tr, b) < 1e-4f);
        }
    float r[9];
    turn(0, 1, 0, 90, r);
    CHECK(fabsf(r[2] - 1) < 1e-5f && fabsf(r[8]) < 1e-5f);   // a quarter turn left: it faces +x (the third column)
}
static void math_rot_between(void) {
    for (size_t a = 0; a < sizeof kAxes / sizeof *kAxes; a++) {
        float from[9], to[9], mid[9], want[9];
        turn(kAxes[a][0], kAxes[a][1], kAxes[a][2], 20, from), turn(kAxes[a][0], kAxes[a][1], kAxes[a][2], 140, to);
        for (int i = 0; i <= 10; i++) {   // at a steady rate
            rot_between(from, to, (float)i / 10, mid);
            turn(kAxes[a][0], kAxes[a][1], kAxes[a][2], 20 + 12.0f * (float)i, want);
            CHECK(rot_off(mid, want) < 1e-3f);
        }
        float up[9], down[9];   // dropping off a ceiling: a half turn, always a rotation, never nothing
        turn(0, 1, 0, 0, up), turn(kAxes[a][0], kAxes[a][1], kAxes[a][2], 180, down);
        for (int i = 0; i <= 20; i++) {
            rot_between(down, up, (float)i / 20, mid);
            CHECK(is_rotation(mid));
        }
        rot_between(down, up, 0, mid);
        CHECK(rot_off(mid, down) < 1e-3f);
        rot_between(down, up, 1, mid);
        CHECK(rot_off(mid, up) < 1e-3f);
    }
    const float zero[9] = {0};
    float up[9], out[9];
    turn(0, 1, 0, 0, up);
    rot_between(zero, up, 0.5f, out);
    for (int i = 0; i < 9; i++) CHECK(isfinite(out[i]));
}
static void math_body_in_own_frame(void) {
    const float id[4] = {0, 0, 0, 1};
    BodyFit f;
    float up[9], hang[9], wall[9];
    turn(0, 1, 0, 70, up), turn(0, 0, 1, 180, hang), turn(1, 0, 0, 90, wall);
    CHECK(body_fit(up, (double[3]){0, 0.9, 0}, id, &f) && !body_fit(up, (double[3]){0, -0.9, 0}, id, &f));
    CHECK(body_fit(hang, (double[3]){0, -0.9, 0}, id, &f) && fabs(f.loc[1] - 0.9) < 1e-5);   // a Horriblin on the ceiling
    CHECK(!body_fit(hang, (double[3]){0, 0.9, 0}, id, &f));
    CHECK(body_fit(wall, (double[3]){0, 0, 0.9}, id, &f) && !body_fit(wall, (double[3]){0, 0.9, 0}, id, &f));
    CHECK(!body_fit(up, (double[3]){0.2, 0.9, 0}, id, &f) && !body_fit(up, (double[3]){0, 2.1, 0}, id, &f));   // the limits stay
    CHECK(rot_tipped(hang) && rot_tipped(wall) && !rot_tipped(up));
}
static void math_body_follows(void) {   // found hanging, put standing elsewhere: each body keeps its own place and turn on the actor
    float hang[9], stand[9], q[2][4], rel[2][9], b[9], want[9];
    turn(0, 0, 1, 180, hang), turn(0, 1, 0, 35, stand);
    turn(0, 1, 0, 90, rel[0]), turn(1, 0, 0, 50, rel[1]);   // neither is turned as the actor
    const double up[2] = {0.5, 1.4};
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < 2; k++) {
            float qa[4], qr[4];
            mat_quat(hang, t, qa), mat_quat(rel[k], 0, qr), quat_mul(qa, qr, q[k]);   // the body's quaternion in either convention
            BodyFit f;
            CHECK(body_fit(hang, (double[3]){0, -up[k], 0}, q[k], &f));
            double pos[3];
            float got[4], to[3] = {10, 20, 30};
            body_pose(&f, to, hang, pos, got);
            CHECK(quat_diff(got, q[k]) < 1e-3f && fabs(pos[1] - (20 - up[k])) < 1e-5);
            body_pose(&f, to, stand, pos, got);
            CHECK(fabs(pos[0] - 10) < 1e-5 && fabs(pos[1] - (20 + up[k])) < 1e-5 && fabs(pos[2] - 30) < 1e-5);
            if (f.t) continue;
            quat_to_rot9(got, b), quat_to_rot9(q[k], want);
            float d[2][3];   // the same direction on the actor before and after
            for (int i = 0; i < 3; i++) {
                double v0[3] = {want[1], want[4], want[7]}, v1[3] = {b[1], b[4], b[7]}, o0[3], o1[3];
                mat_apply(hang, 0, v0, o0, 1), mat_apply(stand, 0, v1, o1, 1);
                d[0][i] = (float)o0[i], d[1][i] = (float)o1[i];
                CHECK(fabsf(d[0][i] - d[1][i]) < 1e-3f);
            }
        }
}

// ---- another player's enemy follows its owner's AI (coop_rules.h)
static void ai_keys(void) {
    CHECK(rule_ai_key("HangingUpsideDown") && rule_ai_key("cReservedDefaultFormChangeKey"));
    CHECK(!rule_ai_key("") && !rule_ai_key("-") && !rule_ai_key("a b") && !rule_ai_key("a%s") && !rule_ai_key("\xff"));
    CHECK(rule_ai_key("abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstu") && !rule_ai_key("abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuv"));
}
static void ai_asked_once(void) {
    double off = 0;
    CHECK(rule_ai_ask(0, 1, &off, 10));               // the owner's changed: at once
    CHECK(!rule_ai_ask(1, 0, &off, 10.1));            // there
    CHECK(!rule_ai_ask(1, 1, &off, 10.2));            // changed to what it does already: left alone
    CHECK(!rule_ai_ask(0, 0, &off, 11));              // done a little before its owner: no second attack
    CHECK(!rule_ai_ask(0, 0, &off, 11.9));
    CHECK(!rule_ai_ask(1, 0, &off, 11.95) && !rule_ai_ask(0, 0, &off, 12.1));   // back in between: the wait starts again
    CHECK(rule_ai_ask(0, 0, &off, 13.2));             // off on its own for a second: asked again
    CHECK(!rule_ai_ask(0, 0, &off, 13.3));            // and not every frame
    CHECK(rule_ai_ask(0, 1, &off, 13.4));
}

// ---- enemies' shots (coop_shots.h)
static ShotLine shot_of(int owner, uint32_t id, unsigned long long enemy, const char *name) {
    ShotLine s = {.owner = owner, .id = id, .enemy = enemy, .flag = 1, .start = {1, 2, 3}, .aim = {0.5f, -0.25f, 9}};
    snprintf(s.name, sizeof s.name, "%s", name), s.kind = shot_kind(name);
    return s;
}
static void shots_lines(void) {
    char l[320];
    ShotLine s = shot_of(2, 0xabc, 0x5000001230ull, "NormalArrow"), r;
    CHECK(shot_line_make(l, sizeof l, &s) > 0 && shot_line_read(l, 5, &r));
    CHECK(r.owner == 2 && r.id == 0xabc && r.enemy == s.enemy && r.flag == 1 && r.kind == SHOT_ARROW && !strcmp(r.name, "NormalArrow"));
    CHECK(fabsf(r.start[2] - 3) < 1e-4f && fabsf(r.aim[1] + 0.25f) < 1e-4f);
    CHECK(!shot_line_make(l, 20, &s));
    static const char *const bad[] = {"j s 9 1 10 0 1 2 3 4 5 6 NormalArrow", "j s -1 1 10 0 1 2 3 4 5 6 NormalArrow", "j s 1 1 10 2 1 2 3 4 5 6 NormalArrow",
                                      "j s 1 1 0 0 1 2 3 4 5 6 NormalArrow", "j s 1 1 10 0 nan 2 3 4 5 6 NormalArrow", "j s 1 1 10 0 1 2 3 inf 5 6 NormalArrow",
                                      "j s 1 1 10 0 1 1e9 3 4 5 6 NormalArrow", "j s 1 1 10 0 1 2 3 4 5 6 Enemy_Ganondorf", "j s 1 1 10 0 1 2 3 4 5 6", "j s"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!shot_line_read(bad[i], 5, &r));
    CHECK(shot_kind("Octarock_Bullet") == SHOT_BALL && shot_kind("LynelFlame") == SHOT_STREAM && shot_kind("EnemyShockWave") == SHOT_NONE);
}
static void shots_copy_after_owner(void) {
    static ShotBook b;
    memset(&b, 0, sizeof b);
    ShotLine s = shot_of(1, 7, 0x10, "NormalArrow");
    int k = shot_came(&b, &s, 5);
    CHECK(k >= 0 && shot_came(&b, &s, 5) == -1);            // the same line twice: once
    CHECK(!shot_due(&b.in[k], 5.2));                         // the copy gets its chance
    CHECK(shot_fired(&b, 1, 0x20, "NormalArrow", 5.1) == -1 && shot_fired(&b, 2, 0x10, "NormalArrow", 5.1) == -1);   // another enemy, another owner's
    CHECK(shot_fired(&b, 1, 0x10, "NormalArrow", 5.2) == k); // its own shot is the owner's
    CHECK(!shot_due(&b.in[k], 6) && shot_find(&b, 1, 7) == k);
    CHECK(shot_fired(&b, 1, 0x10, "NormalArrow", 5.3) == -1);   // a second one from the copy has no owner's: taken back
}
static void shots_copy_silent(void) {
    static ShotBook b;
    memset(&b, 0, sizeof b);
    ShotLine s = shot_of(1, 8, 0x10, "Octarock_Bullet");
    int k = shot_came(&b, &s, 5);
    CHECK(k >= 0 && !shot_due(&b.in[k], 5.29) && shot_due(&b.in[k], 5.31));   // made after a moment
    b.in[k].state = SHOT_SHOWN, b.in[k].at = 5.31;
    CHECK(shot_fired(&b, 1, 0x10, "Octarock_Bullet", 5.4) == -1);   // the copy's comes late: not a second one
    shots_age(&b, 10, 12);
    CHECK(b.in[k].state == SHOT_SHOWN);
    shots_age(&b, 18, 12);
    CHECK(b.in[k].state == SHOT_FREE);
    k = shot_came(&b, &s, 20);
    shots_age(&b, 21.4, 12);
    CHECK(b.in[k].state == SHOT_FREE);     // never could be made: given up
}
static void shots_copy_first(void) {
    static ShotBook b;
    memset(&b, 0, sizeof b);
    CHECK(shot_fired(&b, 1, 0x10, "NormalArrow", 5) == -1);   // taken back, remembered
    ShotLine s = shot_of(1, 9, 0x10, "NormalArrow"), s2 = shot_of(1, 10, 0x10, "NormalArrow");
    int k = shot_came(&b, &s, 5.2), k2 = shot_came(&b, &s2, 5.25);
    CHECK(k >= 0 && shot_due(&b.in[k], 5.2));                 // that attack is over here: made at once
    CHECK(k2 >= 0 && !shot_due(&b.in[k2], 5.3));              // only for one of them
    CHECK(shot_fired(&b, 1, 0x30, "NormalArrow", 5) == -1);
    ShotLine s3 = shot_of(1, 11, 0x30, "NormalArrow");
    int k3 = shot_came(&b, &s3, 6);
    CHECK(k3 >= 0 && !shot_due(&b.in[k3], 6.1));              // too long ago: another attack
}
static void shots_streams_and_room(void) {
    static ShotBook b;
    memset(&b, 0, sizeof b);
    ShotLine s = shot_of(1, 1, 0x10, "LynelFlame");
    int k = shot_came(&b, &s, 5);
    CHECK(k >= 0 && !shot_due(&b.in[k], 6));                  // never made, only paired
    CHECK(shot_fired(&b, 1, 0x10, "LynelFlame", 5.1) == k && shot_fired(&b, 1, 0x10, "LynelFlame", 5.1) == -1);
    int n = 0;
    for (int i = 0; i < SHOTS_EARLY; i++) n += b.early[i].used;
    CHECK(n == 0);                                            // the copy's own are not taken back
    memset(&b, 0, sizeof b);
    for (uint32_t i = 0; i < 100; i++) {
        s = shot_of(1, i + 1, 0x10, "NormalArrow");
        CHECK((shot_came(&b, &s, 5) >= 0) == (i < SHOTS_IN));
        shot_fired(&b, 1, 0x40 + i, "NormalArrow", 5 + i * 0.001);
    }
    CHECK(shot_fired(&b, 1, 0x10, "NormalArrow", 5.1) == 0);  // the oldest first
}

// ---- what characters say (coop_talk.h)
#define U16(...) (const uint16_t[]){__VA_ARGS__}, sizeof((uint16_t[]){__VA_ARGS__}) / 2
static int plain_is(const uint16_t *s, size_t n, size_t cap, const char *want) {
    char out[64];
    memset(out, 0x55, sizeof out);
    // a copy of exactly n units, so that a read past them is caught
    uint16_t *own = malloc(n * 2 + 1);
    memcpy(own, s, n * 2);
    size_t k = talk_plain(own, n, out, cap);
    free(own);
    int ok = k == strlen(want) && !strcmp(out, want) && (unsigned char)out[cap] == 0x55;
    if (!ok) printf("got \"%s\" (%zu), wanted \"%s\"\n", out, k, want);
    return ok;
}
static void talk_text(void) {
    CHECK(plain_is(U16('H', 0xe9, '!', 0), 32, "H\xc3\xa9!"));
    CHECK(plain_is(U16(0x3053, 0x3093, 0xd55c), 32, "\xe3\x81\x93\xe3\x82\x93\xed\x95\x9c"));
    CHECK(plain_is(U16('a', 0xd83d, 0xde00, 'b'), 32, "a\xf0\x9f\x98\x80" "b"));
    CHECK(plain_is(U16('a', 0xd83d, 'b', 0xde00, 'c'), 32, "abc"));      // halves of a pair
    CHECK(plain_is(U16('a', 0xd83d), 32, "a"));
    CHECK(plain_is(U16('a', 0xe000, 0x07, 0x85, 'b', '\r'), 32, "ab"));   // a button's picture, control codes
    CHECK(plain_is(U16(' ', '\n', 'o', 'n', 'e', '\n', 't', 'w', 'o', ' ', '\n'), 32, "one\ntwo"));
    CHECK(plain_is(U16(0xe9, 0xe9, 0xe9), 6, "\xc3\xa9\xc3\xa9"));        // no half of a character at the end
    CHECK(plain_is(U16('a', 'b', 'c'), 3, "ab"));
    CHECK(plain_is(U16('a'), 1, ""));
}
static void talk_tags(void) {
    // colour (2 bytes), a tag with an odd number of bytes, a closing one; two units of a tag's data look like text
    CHECK(plain_is(U16(0x0e, 0, 3, 2, 1, 'R', 'e', 'd', 0x0e, 0, 3, 2, 0xffff, '.'), 32, "Red."));
    CHECK(plain_is(U16('a', 0x0e, 5, 1, 3, 'x', 'y', 'b'), 32, "ab"));
    CHECK(plain_is(U16('a', 0x0e, 3, 0, 0, 'b', 0x0f, 3, 0, 'c'), 32, "abc"));
    CHECK(plain_is(U16(0x0e, 0, 0x80, 2, 1, 'H', 0x0e, 0, 0x80, 2, 0x7f01, 'i'), 32, "Hi"));   // letters appearing (0x28f7ae8)
    // cut off inside a tag: what came before it stays, nothing after it is read
    CHECK(plain_is(U16('a', 'b', 0x0e), 32, "ab"));
    CHECK(plain_is(U16('a', 'b', 0x0e, 0, 3), 32, "ab"));
    CHECK(plain_is(U16('a', 'b', 0x0e, 0, 3, 2), 32, "ab"));
    CHECK(plain_is(U16('a', 'b', 0x0e, 0, 3, 0xffff, 'c'), 32, "ab"));
    CHECK(plain_is(U16('a', 'b', 0x0f, 1), 32, "ab"));
    CHECK(plain_is(U16('a', 'b', 0, 'c'), 32, "ab"));
}
static void talk_lines(void) {
    static Talk a, b;
    static char line[TALK_LINE];
    a = (Talk){.pid = 2, .seq = 7, .map = "MainField", .at = {10.5f, -3.25f, 4000}};
    strcpy(a.who, "Lady @ Impa"), strcpy(a.text, "Mail me: x@MinusField y\n100% \xe3\x81\x82 -");
    int n = talk_line(&a, line, sizeof line);
    CHECK(n == (int)strlen(line) && line[n - 1] == '\n' && strchr(line, '\n') == line + n - 1);
    CHECK(strchr(line, '@') == strrchr(line, '@') && !strncmp(strchr(line, '@'), "@MainField ", 11));   // the relay reads the map there
    line[n - 1] = 0;
    CHECK(talk_read(line, &b) && b.pid == 2 && b.seq == 7 && !strcmp(b.map, a.map) && !strcmp(b.who, a.who) && !strcmp(b.text, a.text));
    CHECK(b.at[0] == 10.5f && b.at[1] == -3.25f && b.at[2] == 4000);
    a.who[0] = 0, strcpy(a.text, "-");   // a sign: no name
    CHECK(talk_line(&a, line, sizeof line) && strstr(line, " - %2D\n") && talk_read(line, &b) && !b.who[0] && !strcmp(b.text, "-"));
    memset(a.text, '@', sizeof a.text - 1), memset(a.who, ' ', sizeof a.who - 1), a.who[0] = 'w', a.who[62] = 'w';   // the longest line there is
    n = talk_line(&a, line, sizeof line);
    CHECK(n > 2400 && n < 8192 - 2 && talk_read(line, &b) && !strcmp(a.text, b.text) && !strcmp(a.who, b.who));
    CHECK(!talk_line(&a, line, 500));
    strcpy(a.map, "Main@Field");
    CHECK(!talk_line(&a, line, sizeof line));
}
static void talk_bad_lines(void) {   // another game's lines are not trusted
    static Talk t;
    static char big[8192];
    static const char *const kBad[] = {"d s", "d s 1 2 @M 0 0 0", "d s 1 2 @M 0 0 0 name", "d s 1 2 @M nan 0 0 n t", "d s 1 2 @M 1e30 0 0 n t",
                                       "d s 1 2 M 0 0 0 n t", "d s 1 2 @M 0 0 0 n ", "d s 1 2 @M 0 0 0 n -", "d s 1 2 @M 0 0 0 n %01%7f"};
    for (size_t i = 0; i < sizeof kBad / sizeof *kBad; i++) CHECK(!talk_read(kBad[i], &t));
    CHECK(talk_read("d s 1 2 @M 0 0 0 n%0Am %41%4%zz%\xff\xe3\x81.%", &t));
    CHECK(!strcmp(t.text, "A4zz.") && !strcmp(t.who, "n m"));
    int n = snprintf(big, sizeof big, "d s 1 2 @M 0 0 0 ");
    memset(big + n, 'n', 3000), n += 3000, big[n++] = ' ';
    while (n < (int)sizeof big - 4) memcpy(big + n, "\xe3\x81\x82", 3), n += 3;
    big[n] = 0;
    CHECK(talk_read(big, &t) && strlen(t.who) == TALK_WHO - 1);
    CHECK(strlen(t.text) == (TALK_TEXT - 1) / 3 * 3);   // only whole characters
}
static void talk_when(void) {
    static TalkSend s;
    static Talk now;
    now = (Talk){.map = "M", .text = "Hello"};
    uint64_t t = 5000;
    CHECK(talk_step(&s, NULL, t) == 0);
    CHECK(talk_step(&s, &now, t) == 1 && now.seq == 1);
    CHECK(talk_step(&s, &now, t + 33) == 0);
    CHECK(talk_step(&s, &now, t += 1000) == 1 && now.seq == 1);          // still there
    now.at[0] = 0.2f;
    CHECK(talk_step(&s, &now, t += 33) == 0);
    now.at[0] = 0.4f;
    CHECK(talk_step(&s, &now, t += 33) == 1 && now.seq == 1);            // walked
    CHECK(talk_step(&s, NULL, t += 200) == 0);                            // between two messages
    strcpy(now.text, "And bye");
    CHECK(talk_step(&s, &now, t += 33) == 1 && now.seq == 2);
    CHECK(talk_step(&s, NULL, t += 399) == 0);
    CHECK(talk_step(&s, NULL, t += 33) == 2);
    CHECK(talk_step(&s, NULL, t += 33) == 0);
    CHECK(talk_step(&s, &now, t += 33) == 1 && now.seq == 3);            // the same words again
}

// ---- WebM files (webm.c): made here, 10 clusters of 1 s with 30 frames each, a frame's bytes naming it
typedef struct { uint8_t d[65536]; uint32_t n, asked; } File;
static void put(File *f, uint32_t id, const void *p, uint32_t n) {   // an element, its size in 4 bytes
    for (int i = 3; i >= 0; i--) if (id >> 8 * i) f->d[f->n++] = (uint8_t)(id >> 8 * i);
    f->d[f->n++] = (uint8_t)(0x10 | n >> 24);
    for (int i = 2; i >= 0; i--) f->d[f->n++] = (uint8_t)(n >> 8 * i);
    if (p) memcpy(f->d + f->n, p, n), f->n += n;
}
static void num(File *f, uint32_t id, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (56 - 8 * i));
    put(f, id, b, 8);
}
static uint32_t begin(File *f, uint32_t id) { put(f, id, NULL, 0); return f->n; }
static void end(File *f, uint32_t at) {   // the size of what was put since begin
    uint32_t n = f->n - at;
    f->d[at - 4] = (uint8_t)(0x10 | n >> 24), f->d[at - 3] = (uint8_t)(n >> 16), f->d[at - 2] = (uint8_t)(n >> 8), f->d[at - 1] = (uint8_t)n;
}
enum { NO_CUES = 1, UNKNOWN_SIZES = 2, GROUPS = 4, BAD_CUES = 8, LACED = 16 };
static File webm_file(int how) {
    static File f;
    memset(&f, 0, sizeof f);
    uint32_t e = begin(&f, 0x1A45DFA3), segment, a, b, c, seekpos = 0, clusters[10];
    put(&f, 0x4282, "webm", 4);
    end(&f, e);
    segment = begin(&f, 0x18538067);
    if (!(how & NO_CUES)) {
        a = begin(&f, 0x114D9B74), b = begin(&f, 0x4DBB);
        put(&f, 0x53AB, "\x1C\x53\xBB\x6B", 4);
        num(&f, 0x53AC, 0);
        seekpos = f.n - 8;
        end(&f, b), end(&f, a);
    }
    put(&f, 0xEC, "\0\0\0\0", 4);
    a = begin(&f, 0x1549A966);
    num(&f, 0x2AD7B1, 1000000);
    put(&f, 0x4489, "\x46\x1C\x40\x00", 4);   // 10000 ms as a float
    end(&f, a);
    a = begin(&f, 0x1654AE6B), b = begin(&f, 0xAE);
    num(&f, 0xD7, 1), put(&f, 0x86, "A_OPUS", 6);
    end(&f, b), b = begin(&f, 0xAE);
    num(&f, 0xD7, 2), put(&f, 0x86, "V_VP9", 5);
    c = begin(&f, 0xE0), num(&f, 0xB0, 1920), num(&f, 0xBA, 1080);
    end(&f, c), end(&f, b), end(&f, a);
    for (int k = 0; k < 10; k++) {
        clusters[k] = f.n;
        a = begin(&f, 0x1F43B675);
        num(&f, 0xE7, (uint64_t)k * 1000);
        for (int i = 0; i < 30; i++) {
            int ms = i * 1000 / 30;
            uint8_t s[24] = {0x82, (uint8_t)(ms >> 8), (uint8_t)ms, i ? 0 : 0x80, (uint8_t)k, (uint8_t)i}, sound[8] = {0x81, 0, 0, 0x80};
            if (how & LACED && k == 3 && i == 5) s[3] |= 2;
            if (how & GROUPS) b = begin(&f, 0xA0), put(&f, 0xA1, s, sizeof s), end(&f, b);
            else put(&f, 0xA3, s, sizeof s);
            put(&f, 0xA3, sound, sizeof sound);
        }
        end(&f, a);
        if (how & UNKNOWN_SIZES) f.d[a - 4] = 0x1F, f.d[a - 3] = f.d[a - 2] = f.d[a - 1] = 0xFF;
    }
    if (!(how & NO_CUES)) {
        uint32_t cues = f.n - segment;
        for (int i = 0; i < 4; i++) f.d[seekpos + 4 + (uint32_t)i] = (uint8_t)(cues >> (24 - 8 * i));
        a = begin(&f, 0x1C53BB6B);
        for (int k = 0; k < 10; k++) {
            b = begin(&f, 0xBB), num(&f, 0xB3, (uint64_t)k * 1000), c = begin(&f, 0xB7);
            num(&f, 0xF7, 2), num(&f, 0xF1, how & BAD_CUES ? 77777777 + (uint64_t)k : clusters[k] - segment);
            end(&f, c), end(&f, b);
        }
        end(&f, a);
    }
    end(&f, segment);
    if (how & UNKNOWN_SIZES) f.d[segment - 4] = 0x1F, f.d[segment - 3] = f.d[segment - 2] = f.d[segment - 1] = 0xFF;
    return f;
}
static int64_t file_read(void *ctx, void *buf, uint32_t n, uint64_t off) {
    File *f = ctx;
    if (off > f->n || n > f->n - off) return g_fails++, printf("read of %u at %llu of %u\n", n, (unsigned long long)off, f->n), -1;
    memcpy(buf, f->d + off, n);
    f->asked += n;
    return n;
}
static int frame_no(const File *f, const WebmFrame *w) {   // counted from the start; -1 not the bytes of one
    return w->size == 20 && w->off + 20 <= f->n ? f->d[w->off] * 30 + f->d[w->off + 1] : -1;
}
static void webm_frames(void) {
    static Webm w;
    WebmFrame v;
    for (int how = 0; how < 8; how++) {
        File f = webm_file(how);
        CHECK(webm_open(&w, file_read, &f, f.n));
        CHECK(!strcmp(w.codec, "V_VP9") && w.w == 1920 && w.h == 1080 && w.duration == 10000000 && w.ncue == (how & NO_CUES ? 0 : 10));
        int n = 0;
        while (webm_next(&w, &v) == 1) {
            CHECK(frame_no(&f, &v) == n && v.pts == (n / 30 * 1000 + n % 30 * 1000 / 30) * 1000ll);
            CHECK(v.key == (!(how & GROUPS) && n % 30 == 0));
            n++;
        }
        CHECK(n == 300 && !w.err && webm_next(&w, &v) == 0);
        webm_close(&w);
    }
}
static void webm_seeks(void) {
    static Webm w;
    WebmFrame v;
    for (int how = 0; how < 16; how++) {
        if (how & BAD_CUES && how & NO_CUES) continue;
        File f = webm_file(how);
        CHECK(webm_open(&w, file_read, &f, f.n));
        int cues = !(how & (NO_CUES | BAD_CUES));
        CHECK(webm_seek_point(&w, 7999999) == (cues ? 7000000 : -1));
        f.asked = 0;
        CHECK(webm_seek(&w, 7600000) && webm_next(&w, &v) == 1);
        // Without an index, clusters of unknown size cannot be passed over: from the start then
        int want = cues || !(how & UNKNOWN_SIZES) ? 210 : 0;
        CHECK(frame_no(&f, &v) == want);
        if (cues) CHECK(f.asked <= 2 * 4096);
        CHECK(webm_next(&w, &v) == 1 && frame_no(&f, &v) == want + 1);
        CHECK(webm_seek(&w, 0) && webm_next(&w, &v) == 1 && frame_no(&f, &v) == 0);
        CHECK(webm_seek(&w, 999999999999) && webm_next(&w, &v) == 1 && frame_no(&f, &v) == (want ? 270 : 0));
        webm_close(&w);
    }
}
static void webm_cut_short(void) {   // a file that ends anywhere: the frames before that place, nothing past the end
    static Webm w;
    static const int kHow[] = {0, NO_CUES, UNKNOWN_SIZES | GROUPS};
    for (int h = 0; h < 3; h++) {
        File whole = webm_file(kHow[h]);
        for (uint32_t n = 0; n < whole.n; n += n < 700 ? 1 : 37) {
            File f = whole;
            f.n = n;
            WebmFrame v;
            if (webm_open(&w, file_read, &f, n)) {
                int k = 0, got;
                for (; (got = webm_next(&w, &v)) == 1; k++) CHECK(frame_no(&f, &v) == k);
                CHECK(got == (w.err ? -1 : 0) && k < 301);
                w.err = NULL;
                webm_seek(&w, 5000000);
                for (k = 0; k < 400 && webm_next(&w, &v) == 1; k++) CHECK(v.off + v.size <= n);
            } else CHECK(w.err != NULL);
            webm_close(&w);
        }
    }
}
static void webm_bad_sizes(void) {
    static Webm w;
    WebmFrame v;
    File f = webm_file(LACED);
    int n = 0;
    CHECK(webm_open(&w, file_read, &f, f.n));
    while (webm_next(&w, &v) == 1) n++;
    CHECK(n == 95 && w.err && webm_next(&w, &v) == -1);
    webm_close(&w);
    unsigned r = 12345;
    for (int round = 0; round < 4000; round++) {   // any bytes changed: no read past the end, no endless loop
        f = webm_file(round % 8);
        for (int i = 0; i < 1 + round % 5; i++) {
            r = r * 1103515245 + 12345;
            uint32_t at = r >> 8, near = round & 1 ? 400 : f.n;
            r = r * 1103515245 + 12345;
            f.d[at % near] = r >> 28 < 6 ? 0xFF : r >> 28 < 10 ? 0x01 : (uint8_t)(r >> 16);
        }
        if (webm_open(&w, file_read, &f, f.n)) {
            for (n = 0; webm_next(&w, &v) == 1; n++) CHECK(v.off + v.size <= f.n && n < 70000);
            w.err = NULL;
            webm_seek(&w, (int64_t)(r >> 8) * 10);
            for (n = 0; webm_next(&w, &v) == 1; n++) CHECK(v.off + v.size <= f.n && n < 70000);
        }
        webm_close(&w);
    }
}

// ---- the small window with another player's video (coop_pip.h)
static void pip_comes_and_goes(void) {
    Pip p = {0};
    PipWatch w[2] = {{.id = 2, .name = "A.webm", .pts_ms = 100, .since_ms = 10}, {.id = 3, .name = "B.webm", .since_ms = 20}};
    uint64_t t = 1000;
    pip_step(&p, w, 1, "", "", t);
    CHECK(p.state == PIP_HIDDEN && !strcmp(p.name, "A.webm"));    // made ready first
    pip_step(&p, w, 1, "", "B.webm", t += 16);
    CHECK(p.state == PIP_HIDDEN && pip_look(&p, t).card == 0);
    pip_step(&p, w, 1, "", "A.webm", t += 16);
    CHECK(p.state == PIP_FADE_IN);
    CHECK(fabsf(pip_look(&p, t + 125).card - 0.5f) < 0.01f);
    pip_step(&p, w, 2, "", "A.webm", t += 250);
    CHECK(p.state == PIP_SHOWN && p.id == 2 && p.pts_ms == 100);  // stays with the first
    pip_step(&p, w + 1, 1, "", "A.webm", t += 1000);              // who stopped: the next one after a fade
    CHECK(p.state == PIP_FADE_OUT && !strcmp(p.name, "A.webm"));
    pip_step(&p, w + 1, 1, "", "A.webm", t += 250);
    CHECK(p.state == PIP_HIDDEN);
    pip_step(&p, w + 1, 1, "", "A.webm", t += 16);
    CHECK(p.state == PIP_HIDDEN && !strcmp(p.name, "B.webm") && p.id == 3);
    pip_step(&p, w + 1, 1, "", "B.webm", t += 16);
    CHECK(p.state == PIP_FADE_IN);
    pip_step(&p, w + 1, 1, "C.webm", "B.webm", t += 125);         // another video here: gone, from where it was
    CHECK(p.state == PIP_FADE_OUT && fabsf(pip_look(&p, t).card - 0.5f) < 0.01f);
    pip_step(&p, w + 1, 1, "C.webm", "B.webm", t += 250);
    pip_step(&p, w + 1, 1, "C.webm", "B.webm", t += 16);
    CHECK(p.state == PIP_HIDDEN && !*p.name);
    PipWatch both[3] = {{.id = 1, .name = "A.webm", .since_ms = 5}, {.id = 2, .name = "B.webm", .since_ms = 50}, {.id = 3, .name = "B.webm", .since_ms = 9}};
    pip_step(&p, both, 3, "", "", t += 16);
    CHECK(p.id == 2 && !strcmp(p.name, "B.webm"));                // the one that began last
    pip_step(&p, both, 3, "", "B.webm", t += 16);
    PipWatch left[2] = {both[0], both[2]};
    pip_step(&p, left, 2, "", "B.webm", t += 16);
    CHECK(p.state == PIP_FADE_IN && p.id == 3);                   // the same video goes on with who still watches it
}
static void pip_grows(void) {
    Pip p = {0};
    PipWatch w = {.id = 2, .name = "A.webm", .since_ms = 10};
    uint64_t t = 1000;
    pip_step(&p, &w, 1, "", "A.webm", t);
    pip_step(&p, &w, 1, "", "A.webm", t += 300);
    CHECK(p.state == PIP_SHOWN);
    pip_step(&p, &w, 1, "A.webm", "A.webm", t += 16);
    CHECK(p.state == PIP_EXPANDING);
    PipLook a = pip_look(&p, t), b = pip_look(&p, t + 141), c = pip_look(&p, t + 262), d = pip_look(&p, t + 350);
    CHECK(a.card == 1 && a.picture == 1 && a.grow == 0);
    CHECK(b.card == 0 && b.picture == 1 && b.grow > 0.7f);        // the frame went in the first two fifths
    CHECK(c.picture > 0.95f && c.grow > b.grow);
    CHECK(d.picture == 0 && d.grow == 1);
    pip_step(&p, &w, 1, "A.webm", "A.webm", t += 350);
    CHECK(p.state == PIP_HIDDEN);
    pip_step(&p, &w, 1, "A.webm", "A.webm", t += 16);
    CHECK(!*p.name);
}
static void pip_keeps_up(void) {
    CHECK(pip_sync(-1, 5000000, 0) == PIP_SEEK);
    CHECK(pip_sync(5000000, 5040000, 0) == PIP_PLAY && pip_sync(5040001, 5040000, 0) == PIP_WAIT);
    CHECK(pip_sync(4300000, 5000000, 4900000) == PIP_PLAY);       // within three quarters of a second: plays on
    CHECK(pip_sync(4200000, 5000000, 4900000) == PIP_SEEK);
    CHECK(pip_sync(4200000, 5000000, 4000000) == PIP_PLAY);       // no nearer place to go to
    CHECK(pip_sync(5700000, 5000000, 0) == PIP_WAIT && pip_sync(5800000, 5000000, 0) == PIP_SEEK);
}
static void pip_small_picture(void) {
    static uint8_t out[PIP_W * PIP_H * 4];
    static const struct { int w, h; } kSize[] = {{1920, 1080}, {1280, 720}, {641, 361}, {320, 180}, {1, 1}};
    static const struct { uint8_t yuv[3], rgb[3]; } kColour[] = {
        {{16, 128, 128}, {0, 0, 0}}, {{235, 128, 128}, {255, 255, 255}}, {{63, 102, 240}, {255, 0, 0}}, {{32, 240, 118}, {0, 0, 255}}, {{126, 128, 128}, {128, 128, 128}}};
    for (size_t s = 0; s < 5; s++)
        for (size_t c = 0; c < 5; c++) {
            int w = kSize[s].w, h = kSize[s].h, cw = (w + 1) / 2, ch = (h + 1) / 2;
            uint8_t *y = malloc((size_t)w * h), *u = malloc((size_t)cw * ch), *v = malloc((size_t)cw * ch);   // exact: no byte past them is read
            memset(y, kColour[c].yuv[0], (size_t)w * h), memset(u, kColour[c].yuv[1], (size_t)cw * ch), memset(v, kColour[c].yuv[2], (size_t)cw * ch);
            pip_shrink(out, (const uint8_t *const[3]){y, u, v}, (const int[3]){w, cw, cw}, w, h);
            int worst = 0;
            for (int i = 0; i < PIP_W * PIP_H; i++)
                for (int k = 0; k < 4; k++) {
                    int d = abs(out[4 * i + k] - (k < 3 ? kColour[c].rgb[k] : 255));
                    if (d > worst) worst = d;
                }
            CHECK(worst <= 3);
            free(y), free(u), free(v);
        }
}

static const struct { const char *name; void (*run)(void); } kTests[] = {
    {"webm_frames", webm_frames}, {"webm_seeks", webm_seeks}, {"webm_cut_short", webm_cut_short}, {"webm_bad_sizes", webm_bad_sizes},
    {"pip_comes_and_goes", pip_comes_and_goes}, {"pip_grows", pip_grows}, {"pip_keeps_up", pip_keeps_up}, {"pip_small_picture", pip_small_picture},
    {"talk_text", talk_text}, {"talk_tags", talk_tags}, {"talk_lines", talk_lines}, {"talk_bad_lines", talk_bad_lines}, {"talk_when", talk_when},
    {"shots_lines", shots_lines}, {"shots_copy_after_owner", shots_copy_after_owner}, {"shots_copy_silent", shots_copy_silent},
    {"shots_copy_first", shots_copy_first}, {"shots_streams_and_room", shots_streams_and_room},
    {"ai_keys", ai_keys}, {"ai_asked_once", ai_asked_once},
    {"math_quat_round_trip", math_quat_round_trip}, {"math_rot_between", math_rot_between},
    {"math_body_in_own_frame", math_body_in_own_frame}, {"math_body_follows", math_body_follows},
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
