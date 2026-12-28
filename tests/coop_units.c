// Unit tests of co-op rules that need neither the game nor a network (tests/coop_units_test.py builds and runs them).
// Usage: coop_units            the tests' names, one a line
//        coop_units <name>     runs one; exit 0 when every check held
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_build.h"
#include "coop_game.h"
#include "coop_idle.h"
#include "coop_math.h"
#include "coop_outbox.h"
#include "coop_pause_table.h"
#include "coop_pip.h"
#include "coop_rules.h"
#include "coop_shots.h"
#include "coop_talk.h"
#include "coop_time.h"
#include "input_map.h"
#include "webm.h"

static int g_fails;
#define CHECK(x) ((x) ? (void)0 : (void)(g_fails++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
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

// ---- Ultrahand builds (coop_build.h): a few games that only know what the lines told them
enum { GAMES = 3 };
typedef struct { CbTable t; CbHold h[CB_PLAYERS]; } Game;
static Game g_game[GAMES];
static const float kFrame[12] = {1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0};
static void games_new(void) { memset(g_game, 0, sizeof g_game); }
static void hear(int me, const char *line, double now) {   // as coop_glue.inc takes a line
    CbBond b[CB_UNGLUE_MAX];
    CbHold h;
    int from = -1, n;
    if (line[2] == '+' && cb_glue_parse(line, b, &from) && from != me) cb_put(&g_game[me].t, b, now, NULL);
    else if (line[2] == '-' && (n = cb_unglue_parse(line, b, &from)) && from != me) for (int i = 0; i < n; i++) cb_put(&g_game[me].t, &b[i], now, NULL);
    else if (line[2] == 'h' && cb_hold_parse(line, &from, &h) && from != me) cb_hold_heard(&g_game[me].h[from], &h, now);
}
static CbBond changed(int me, uint64_t ka, uint64_t kb, int on, double now) {   // glued or unglued in game me
    CbBond b = {.ka = ka, .kb = kb, .author = me, .owner = me, .on = on, .ver = cb_next_ver(cb_find(&g_game[me].t, ka, 0, kb, 0), 1000)};
    memcpy(b.t, kFrame, sizeof b.t);
    CHECK(cb_put(&g_game[me].t, &b, now, NULL) == CB_NEWS);
    return b;
}
static void glue_to(char *line, int me, uint64_t ka, uint64_t kb, double now) {
    CbBond b = changed(me, ka, kb, 1, now);
    CHECK(cb_glue_line(line, 400, &b, me) > 0);
}
static void unglue_to(char *line, int me, uint64_t ka, uint64_t kb, double now) {
    CbBond b = changed(me, ka, kb, 0, now);
    CHECK(cb_unglue_line(line, 400, &b, 1, me) > 0);
}
static void everyone(int me, const char *line, double now) { for (int i = 0; i < GAMES; i++) if (i != me) hear(i, line, now); }
static void hold_in(int game, int id, uint64_t key, double since, double now) { cb_hold_set(&g_game[game].h[id], CB_ULTRAHAND, key, since, now); }
static CbRole role_in(int game, int id) {
    return cb_role(g_game[game].h, cb_holders(&g_game[game].t, g_game[game].h, g_game[game].h[id].key), id);
}
static CbGrab may_in(int game, int id, uint64_t key) { return cb_may_grab(g_game[game].h, cb_holders(&g_game[game].t, g_game[game].h, key), id, key); }
static int glued_in(int game, uint64_t ka, uint64_t kb) { CbBond *b = cb_find(&g_game[game].t, ka, 0, kb, 0); return b && b->on; }

static void build_grab_same_part(void) {
    static const struct { double t0, t1; int wins; } kCase[] = {{10.0, 10.3, 0}, {10.3, 10.0, 1}, {10.0, 10.04, 0}, {10.04, 10.0, 0}, {0, 10.0, 1}, {10.0, 0, 0}, {0, 0, 0}};
    for (size_t c = 0; c < sizeof kCase / sizeof *kCase; c++)
        for (int order = 0; order < 2; order++) {   // whichever of the two lines comes first
            games_new();
            for (int k = 0; k < GAMES; k++)
                for (int i = 0; i < 2; i++) { int id = i ^ order; hold_in(k, id, 7, id ? kCase[c].t1 : kCase[c].t0, 11); }
            for (int k = 0; k < GAMES; k++) {   // the two, and a third who watches: the same winner, and the other has to let go
                int w = kCase[c].wins;
                CHECK(role_in(k, w) == CB_ROLE_MOVES && role_in(k, !w) == CB_ROLE_LOSES);
                CHECK(cb_owner(g_game[k].h, cb_holders(&g_game[k].t, g_game[k].h, 7), 2) == w);
            }
        }
    // three in a row, each within a tie of the next: still one winner, the same for all
    games_new();
    hold_in(0, 0, 7, 10.08, 11), hold_in(0, 1, 7, 10.04, 11), hold_in(0, 2, 7, 10.0, 11);
    CHECK(cb_first(g_game[0].h, 7) == 1);
    // a hold from before its player knew the shared time comes last, and still does once the time is known
    games_new();
    hold_in(0, 0, 7, 0, 11), hold_in(0, 1, 7, 10, 11);
    CHECK(role_in(0, 1) == CB_ROLE_MOVES);
    hold_in(0, 0, 7, 11, 11);
    CHECK(g_game[0].h[0].since == 11 && role_in(0, 1) == CB_ROLE_MOVES);
}
static void build_one_sender(void) {
    // Two games send poses of one thing. A watcher follows the winner whichever came first, and does not go back and forth.
    CHECK(cb_follow(-1, 0, 0, 1, 1, -1) == 1 && cb_follow(0, 0.3, 1, 2, 0, 0) == 1);   // the first one; the one before went silent
    for (int mover = -1; mover < 3; mover++)
        for (int held = 0; held < 8; held++) {   // three send at once, some say they hold it: one stays the one followed, and no cycle
            int want = mover, cur = -1, changes = 0;
            for (int i = 0; want < 0 && i < 3; i++) if (held >> i & 1) want = i;
            if (want < 0) want = 0;
            for (int n = 0; n < 300; n++) {
                int id = (n * 7 + n / 5) % 3;
                if (cur != id && cb_follow(cur, 0.01, cur >= 0 && held >> cur & 1, id, held >> id & 1, mover)) cur = id, changes++;
            }
            CHECK(cur == want && changes <= 3);
        }
    // the first time is kept while the hold is said again, and a new hold has its own
    CbHold h = {0};
    cb_hold_set(&h, CB_ULTRAHAND, 7, 10, 1), cb_hold_set(&h, CB_ULTRAHAND, 7, 12, 2);
    CHECK(h.since == 10 && h.heard == 2);
    cb_hold_set(&h, CB_NONE, 0, 0, 3), cb_hold_set(&h, CB_ULTRAHAND, 7, 12, 4);
    CHECK(h.since == 12);
}
static void build_refused_then_free(void) {
    char line[400];
    games_new();
    glue_to(line, 0, 1, 2, 1), everyone(0, line, 1);
    for (int kind = CB_ULTRAHAND; kind < CB_KINDS; kind++) {
        CbHold h = {.kind = kind, .key = 1, .since = 10};
        CHECK(cb_hold_line(line, sizeof line, 0, &h) > 0);
        everyone(0, line, 10);
        CHECK(may_in(1, 1, 1) == CB_GRAB_NO);                                                 // the very part
        CHECK(may_in(1, 1, 2) == (cb_by_hand(kind) ? CB_GRAB_DETACH : CB_GRAB_NO));       // another of its build
        CHECK(may_in(1, 1, 3) == CB_GRAB_YES && may_in(0, 0, 1) == CB_GRAB_YES);
        if (kind == CB_ULTRAHAND) { CHECK(cb_hold_line(line, sizeof line, 0, &(CbHold){0}) > 0); everyone(0, line, 11); }   // let go
        else if (kind == CB_AUTOBUILD) everyone(-1, "g h 0 0 0 0 0 0 0", 11);                       // gone: the relay says it for them
        else {                                                                                // silent
            CHECK(!cb_hold_expire(&g_game[1].h[0], 10 + CB_HOLD_LOST_S - 0.1) && may_in(1, 1, 1) == CB_GRAB_NO);
            CHECK(cb_hold_expire(&g_game[1].h[0], 10 + CB_HOLD_LOST_S + 0.1));
        }
        CHECK(may_in(1, 1, 1) == CB_GRAB_YES && may_in(1, 1, 2) == CB_GRAB_YES);
        memset(g_game[2].h, 0, sizeof g_game[2].h);
    }
}
static void build_detach_grab(void) {
    char line[400];
    games_new();
    for (uint64_t k = 1; k < 5; k++) glue_to(line, 0, k, k + 1, 1), everyone(0, line, 1);   // 1-2-3-4-5
    for (int k = 0; k < GAMES; k++) {
        hold_in(k, 0, 1, 10, 10);
        CHECK(may_in(k, 1, 4) == CB_GRAB_DETACH);
        hold_in(k, 1, 4, 11, 11);
        for (uint64_t p = 1; p <= 5; p++) CHECK(cb_owner(g_game[k].h, cb_holders(&g_game[k].t, g_game[k].h, p), 2) == 0);   // all still player 0's
        CHECK(role_in(k, 0) == CB_ROLE_MOVES && role_in(k, 1) == CB_ROLE_WAITS);
        CHECK(may_in(k, 2, 4) == CB_GRAB_NO && may_in(k, 2, 5) == CB_GRAB_DETACH);   // the part in player 1's hand is taken too
        cb_hold_set(&g_game[k].h[0], CB_STEER, 1, 10, 10);
        CHECK(role_in(k, 1) == CB_ROLE_LOSES);   // nothing is shaken off a build somebody drives
    }
}
static void build_detach_never_moves(void) {
    // Player 0 grips a part a moment after player 1 took the build, knows it, and is within a tie of them or has no shared time yet:
    // player 1 keeps moving it, in every game, also when the time becomes known.
    static const double kSince[] = {0, 10.001, 10.04, 9.99, 11};
    char line[400];
    for (size_t c = 0; c < sizeof kSince / sizeof *kSince; c++) {
        games_new();
        glue_to(line, 1, 1, 2, 1), everyone(1, line, 1);
        for (int k = 0; k < GAMES; k++) {
            CbHold *h = g_game[k].h;
            hold_in(k, 1, 1, 10, 10), cb_hold_set(&h[0], CB_DETACH, 2, kSince[c], 10);
            CHECK(role_in(k, 1) == CB_ROLE_MOVES && role_in(k, 0) == CB_ROLE_WAITS);
            cb_hold_set(&h[0], CB_DETACH, 2, 10.03, 10.5);
            CHECK(role_in(k, 1) == CB_ROLE_MOVES && role_in(k, 0) == CB_ROLE_WAITS);
            CHECK(may_in(k, 2, 2) == CB_GRAB_NO && may_in(k, 2, 1) == CB_GRAB_NO);
            changed(k, 1, 2, 0, 12);
            CHECK(role_in(k, 1) == CB_ROLE_MOVES && role_in(k, 0) == CB_ROLE_MOVES && may_in(k, 2, 2) == CB_GRAB_NO);
        }
    }
}
static void build_labels(void) {
    static CbTable t;   // the longest chain, in the order that is worst for passing labels along
    memset(&t, 0, sizeof t);
    for (int i = 0; i < CB_BONDS; i++) {
        int k = i ? CB_BONDS - i : CB_BONDS;
        CbBond b = {.ka = (uint64_t)k * 4096, .kb = (uint64_t)(k + 1) * 4096, .ver = 5, .on = 1};
        CHECK(cb_put(&t, &b, 1, NULL) == CB_NEWS);
    }
    CHECK(cb_joined(&t, 4096, (CB_BONDS + 1) * 4096ull) && cb_build_of(&t, 4096) == 0);
    CbBond cut = {.ka = 500 * 4096, .kb = 501 * 4096, .ver = 6};
    CHECK(cb_put(&t, &cut, 2, NULL) == CB_NEWS && !cb_joined(&t, 4096, (CB_BONDS + 1) * 4096ull) && cb_joined(&t, 4096, 500 * 4096));
    uint32_t x = 7;
    for (int run = 0; run < 200; run++) {   // random builds against the plain way: pass the lowest number along until nothing changes
        int n = 2 + run % 60, want[64];
        memset(&t, 0, sizeof t);
        for (int i = 0; i < n; i++) {
            CbBond b = {.ver = 5, .on = 1};
            x = x * 1664525u + 1013904223u, b.ka = 1 + (x >> 8) % 50, x = x * 1664525u + 1013904223u, b.kb = 100 + (x >> 8) % 50, x = x * 1664525u + 1013904223u;
            b.on = (x >> 8) % 4 != 0;
            cb_put(&t, &b, 1, NULL);
        }
        for (int i = 0; i < t.n; i++) want[i] = i;
        for (int again = 1; again;) {
            again = 0;
            for (int i = 0; i < t.n; i++)
                for (int j = 0; j < t.n; j++)
                    if (t.b[i].on && t.b[j].on && want[j] > want[i] && (t.b[i].ka == t.b[j].ka || t.b[i].kb == t.b[j].kb)) want[j] = want[i], again = 1;
        }
        cb_label(&t);
        for (int i = 0; i < t.n; i++) CHECK(t.b[i].label == (t.b[i].on ? want[i] : -1));
    }
}
static void build_versions_end(void) {
    char line[400];
    CbBond b = {.ka = 1, .kb = 2, .ver = CB_VER_MAX - 1, .on = 1}, in;
    CbTable *t = &g_game[0].t;
    int from;
    games_new();
    memcpy(b.t, kFrame, sizeof b.t);
    CHECK(cb_glue_line(line, sizeof line, &b, 0) > 0 && cb_glue_parse(line, &in, &from) && cb_put(t, &in, 1, NULL) == CB_NEWS);
    b.ver = cb_next_ver(&in, 1000), b.on = 0;   // the highest glue there is can still be unglued
    CHECK(cb_unglue_line(line, sizeof line, &b, 1, 0) > 0 && cb_unglue_parse(line, &in, &from) == 1 && cb_put(t, &in, 2, NULL) == CB_NEWS);
    for (int order = 0; order < 2; order++) {   // one version, said both ways: removed, whichever comes first
        games_new();
        for (int i = 0; i < 2; i++) b.ver = 7, b.on = i ^ order, cb_put(t, &b, 1, NULL);
        CHECK(t->n == 1 && !t->b[0].on);
    }
}
static void build_split_owners(void) {
    char line[800];
    for (int breaker = 0; breaker < 2; breaker++) {
        games_new();
        for (uint64_t k = 1; k < 5; k++) glue_to(line, 0, k, k + 1, 1), everyone(0, line, 1);   // 1-2-3-4-5
        for (int k = 0; k < GAMES; k++) hold_in(k, 0, 1, 10, 10), hold_in(k, 1, 4, 11, 11);
        uint64_t part = breaker ? 4 : 1;   // a shake takes every bond of the part in the hand, in one line
        CbBond b[2];
        int n = 0;
        if (breaker) b[n++] = changed(1, 3, 4, 0, 12), b[n++] = changed(1, 4, 5, 0, 12);
        else b[n++] = changed(0, 1, 2, 0, 12);
        CHECK(cb_unglue_line(line, sizeof line, b, n, breaker) > 0);
        everyone(breaker, line, 12.05);
        for (int k = 0; k < GAMES; k++) {
            Game *g = &g_game[k];
            for (uint64_t p = 1; p <= 5; p++) {
                int own = cb_owner(g->h, cb_holders(&g->t, g->h, p), breaker);
                CHECK(own == (breaker ? (p <= 3 ? 0 : 1) : p == 1 ? 0 : 1));   // two pieces; or three: 1-2-3, 4 and the loose 5
            }
            CHECK(role_in(k, 0) == CB_ROLE_MOVES && role_in(k, 1) == CB_ROLE_MOVES);
            CHECK(cb_just_split(&g->t, part, 12.1) && !cb_just_split(&g->t, part, 14));
            CHECK(breaker ? !cb_joined(&g->t, 4, 5) && !cb_joined(&g->t, 3, 4) && cb_joined(&g->t, 1, 3) : cb_joined(&g->t, 2, 5) && !cb_joined(&g->t, 1, 2));
        }
    }
}
static void build_same_bonds_everywhere(void) {
    // Player 0 glues, player 1 unglues, player 0 glues again, player 2 unglues at the same moment: every game hears the others' lines
    // in some order, some twice, and all end with the same bond.
    char line[4][400];
    static const int from[4] = {0, 1, 0, 2};
    games_new();
    glue_to(line[0], 0, 1, 2, 1), hear(1, line[0], 1);
    unglue_to(line[1], 1, 1, 2, 2), hear(0, line[1], 2), hear(2, line[1], 2);
    glue_to(line[2], 0, 1, 2, 3);
    unglue_to(line[3], 2, 1, 2, 3);
    CbBond *a = cb_find(&g_game[0].t, 1, 0, 2, 0), *c = cb_find(&g_game[2].t, 1, 0, 2, 0);
    Game was[GAMES];
    int want = cb_newer(a->ver, a->author, c->ver, c->author) ? a->on : c->on, runs = 0;
    memcpy(was, g_game, sizeof was);
    for (int o = 0; o < 4 * 4 * 4 * 4 * 4 * 4; o++) {   // six deliveries, any lines
        int seen = 0, x = o;
        for (int i = 0; i < 6; i++, x /= 4) seen |= 1 << x % 4;
        if (seen != 15) continue;
        memcpy(g_game, was, sizeof was);
        for (int k = 0; k < GAMES; k++) {
            x = o;
            for (int i = 0; i < 6; i++, x /= 4) if (from[x % 4] != k) hear(k, line[x % 4], 4 + i);
            CHECK(glued_in(k, 1, 2) == want && glued_in(k, 2, 1) == want && g_game[k].t.n == 1);
        }
        runs++;
    }
    CHECK(runs > 1000);
}
static void build_stale_glue(void) {
    char glue[400], line[400];
    games_new();
    glue_to(glue, 0, 1, 2, 1), everyone(0, glue, 1);
    unglue_to(line, 1, 1, 2, 2), hear(0, line, 2);
    hear(1, glue, 3);   // player 0 had said the bond again before the unglue reached them
    CHECK(!glued_in(1, 1, 2) && !glued_in(0, 1, 2));
    CbBond b, *e = NULL;
    int from;
    CHECK(cb_glue_parse(glue, &b, &from) && cb_put(&g_game[1].t, &b, 3, &e) == CB_STALE && e && !e->on && e->ver > b.ver);   // the answer: what it is now
    CHECK(glued_in(2, 1, 2));   // player 2 missed the unglue; the answer sets that right
    CHECK(cb_unglue_line(line, sizeof line, e, 1, 1) > 0);
    hear(2, line, 4);
    CHECK(!glued_in(2, 1, 2));
    glue_to(line, 2, 1, 2, 5), everyone(2, line, 5);   // glued anew: that is newer
    for (int k = 0; k < GAMES; k++) CHECK(glued_in(k, 1, 2));
}
static void build_table_full(void) {
    static CbTable t;
    memset(&t, 0, sizeof t);
    CbBond b = {.ver = 5, .on = 1};
    int full = 0;
    for (int i = 0; i < CB_BONDS; i++) b.ka = 2 * i + 1, b.kb = 2 * i + 2, b.on = i != 3 && i != 9, full += cb_put(&t, &b, i == 9 ? 1 : 2, NULL) == CB_NEWS;
    CHECK(full == CB_BONDS);
    b.ka = 5000, b.kb = 5001, b.on = 1;
    CHECK(cb_put(&t, &b, 3, NULL) == CB_NEWS && !cb_find(&t, 19, 0, 20, 0) && cb_find(&t, 7, 0, 8, 0));   // the oldest removed one went
    b.ka = 6000;
    CHECK(cb_put(&t, &b, 4, NULL) == CB_NEWS);
    b.ka = 7000;
    CHECK(cb_put(&t, &b, 5, NULL) == CB_FULL && t.n == CB_BONDS);   // a live bond is never thrown out for another
}
static void build_glue_retries(void) {
    CbTry t = {0};
    double now = 0, last = 0;
    int made = 0, woken = 0;
    CHECK(cb_make_step(&t, CB_PART_AWAY, CB_PART_HERE, now) == CB_DO_WAIT && t.tries == 0);
    for (; now < 60; now += 0.016) {   // one part asleep for a second, then the game refuses the joint
        CbDo d = cb_make_step(&t, CB_PART_HERE, now < 1 ? CB_PART_SCENERY : CB_PART_HERE, now);
        if (d == CB_DO_WAKE) woken++;
        if (d != CB_DO_MAKE) continue;
        made++;
        CHECK(made < 2 || now - last <= 8.1);
        last = now;
    }
    CHECK(woken >= 2 && woken < 5 && made > 6 && made < 14);   // asked again, less and less often, never given up
}
static void build_unload_is_no_unglue(void) {
    CHECK(cb_joint_gone(1, 0, 0, 0, 0) == CB_GONE_BROKEN);      // shaken off: at once
    CHECK(cb_joint_gone(0, 0, 0, 0, 0.1) == CB_GONE_LATER && cb_joint_gone(0, 0, 0, 0, 0.3) == CB_GONE_BROKEN);
    CHECK(cb_joint_gone(0, 1, 0, 0, 0.1) == CB_GONE_UNLOADED && cb_joint_gone(1, 1, 0, 0, 0) == CB_GONE_UNLOADED);
    CHECK(cb_joint_gone(0, 0, 0, 1, 0) == CB_GONE_UNLOADED);
    CHECK(cb_joint_gone(0, 1, 1, 0, 0) == CB_GONE_BROKEN);      // a part was destroyed
    char line[400];
    games_new();
    glue_to(line, 0, 1, 2, 1), everyone(0, line, 1);            // the bond stays while its parts are away, and is made when they return
    CbTry t = {0};
    CHECK(cb_make_step(&t, CB_PART_AWAY, CB_PART_AWAY, 5) == CB_DO_WAIT && glued_in(1, 1, 2));
    CHECK(cb_make_step(&t, CB_PART_HERE, CB_PART_HERE, 900) == CB_DO_MAKE);
}
static void build_late_joiner(void) {
    char line[400];
    games_new();
    glue_to(line, 0, 1, 2, 1), hear(1, line, 1);
    double next = 1 + CB_AGAIN_S;
    int said = 0;
    for (double now = 2; now < 70; now += 0.1)                  // at rest; player 2 joins at 50
        if (cb_again_due(&next, now, now > 49.95 && now < 50.05)) {
            CbBond *b = cb_find(&g_game[0].t, 1, 0, 2, 0);
            CHECK(cb_glue_line(line, sizeof line, b, 0) > 0);
            said++;
            if (now >= 49.9) { hear(2, line, now); break; }
        }
    CHECK(said == 3 && glued_in(2, 1, 2));
}
static void build_clock(void) {
    CbClock c = {0};
    // the reference's clock is 100 s ahead; the answers take 20, 200 and 22 ms
    cb_clock_answer(&c, 0, 10, 110.010, 10.020);
    CHECK(c.have && fabs(c.off - 100) < 1e-6);
    cb_clock_answer(&c, 0, 15, 115.190, 15.200);
    CHECK(fabs(c.off - 100) < 1e-6);                            // the slow one teaches nothing
    cb_clock_answer(&c, 0, 20, 120.011, 20.022);
    CHECK(fabs(c.off - 100) < 1e-6);
    cb_clock_answer(&c, 1, 30, 35, 30.5);
    CHECK(c.ref == 1 && c.off < 6);                             // another reference: its own clock
    cb_clock_answer(&c, 1, 30, NAN, 30.1), cb_clock_answer(&c, 1, 40, 5, 30);
    CHECK(c.off < 6);
}
// Players come and go, also with the lowest id: the shared time runs on, so a hold that was first stays first.
static void build_clock_outlives_its_first(void) {
    CbClock c[3] = {0};
    double ahead[3] = {0, 500, -300};   // what each player's own clock shows more than player 0's
#define ASK(who, whom, t) cb_clock_answer(&c[who], whom, (t) + ahead[who], cb_clock_now(&c[whom], (t) + 0.01 + ahead[whom]), (t) + 0.02 + ahead[who])
    cb_clock_start(&c[1], 1, 0, 1, 1000 + ahead[1]);
    CHECK(!c[1].have);                                      // somebody may be there who has it
    cb_clock_start(&c[1], 1, 0, 1, 1002.5 + ahead[1]);
    CHECK(c[1].have);
    cb_clock_start(&c[2], 2, 0, 0, 1010 + ahead[2]), cb_clock_start(&c[2], 2, 0, 0, 1020 + ahead[2]);
    CHECK(!c[2].have && cb_clock_now(&c[2], 5) == 0);       // not the lowest: it has to be told
    CHECK(ASK(2, 1, 1020) == 0 && c[2].have);
    double held = cb_clock_now(&c[2], 1030 + ahead[2]);     // player 2 takes hold; then player 1 leaves and somebody joins as player 0
    memset(&c[1], 0, sizeof c[1]);
    cb_clock_start(&c[0], 0, 0, 1, 1031);
    CHECK(!c[0].have && fabs(ASK(0, 2, 1031)) < 1e-9 && c[0].have);
    CHECK(fabs(ASK(2, 0, 1040)) < 0.01);                    // now compared with player 0: the same time
    CHECK(cb_clock_now(&c[0], 1041) > held + 10.5 && cb_clock_now(&c[0], 1041) < held + 11.5);
    // two sessions' clocks met after all: the hold moves with the time it was measured in, and by a little noise it does not
    CbHold h = {.kind = CB_ULTRAHAND, .key = 7, .since = 20};
    CHECK(!cb_hold_shift(&h, 0.01) && h.since == 20 && cb_hold_shift(&h, 480) && h.since == 500 && cb_hold_shift(&h, -900) && h.since > 0);
#undef ASK
}
static void build_who_looks_after(void) {
    CHECK(cb_owner_said(0, 2, 1, 1) == 2 && cb_owner_said(1, 2, 1, 0) == 2);   // the owner left; ours walked out of reach
    CHECK(cb_owner_said(1, 2, 1, 1) == 1 && cb_owner_said(2, 1, 2, 1) == 1);   // two at once: the lower id in both games
}
static void build_versions_sane(void) {
    uint64_t now = 1798000000;
    CHECK(cb_ver_ok(now, now) && cb_ver_ok(now + 86400, now) && cb_ver_ok(now, 0) && !cb_ver_ok(CB_VER_MAX - 1, now));
    CHECK(cb_ver_ok(now + CB_VER_AHEAD, now) && !cb_ver_ok(now + CB_VER_AHEAD + 1, now) && cb_ver_ok(now + CB_VER_AHEAD + 1, now + 1));   // the pair is free again a second later
    games_new();   // "glued" of a version said to be removed: we know better, and say so
    CbBond b = {.ka = 1, .kb = 2, .ver = 7}, *e;
    memcpy(b.t, kFrame, sizeof b.t);
    cb_put(&g_game[0].t, &b, 1, NULL), b.on = 1;
    CHECK(cb_put(&g_game[0].t, &b, 2, &e) == CB_STALE && !e->on);
}
static void build_who_may_end(void) {   // cb_may_end(cur, silent, mover, mine, me, id)
    CHECK(cb_may_end(1, 0.01, -1, 0, 0, 1) && cb_may_end(-1, 0, -1, 0, 0, 1) && cb_may_end(1, 0, 1, 0, 0, 1));   // theirs; at rest; in their hand
    CHECK(!cb_may_end(-1, 0, 0, 1, 0, 1) && !cb_may_end(1, 0.01, 0, 0, 0, 1));   // in this player's hand
    CHECK(!cb_may_end(-1, 0, 2, 0, 0, 1) && !cb_may_end(1, 9, 2, 0, 0, 1));      // in a third player's
    CHECK(!cb_may_end(-1, 0, -1, 1, 0, 1) && !cb_may_end(-1, 0, -1, 1, 2, 1));   // this game looks after it, whoever has the lower id
    CHECK(!cb_may_end(1, 0.01, -1, 1, 0, 1) && cb_may_end(1, 0.01, -1, 1, 2, 1));   // both move it: the lower id's
    CHECK(!cb_may_end(2, 0.01, -1, 0, 0, 1) && cb_may_end(2, 5, -1, 0, 0, 1));   // another moves it now; moved long ago
    CbHold h[CB_PLAYERS] = {[1] = {.kind = CB_ULTRAHAND, .key = 1, .since = 10}, [2] = {.kind = CB_DETACH, .key = 2, .since = 5}};
    CHECK(cb_first(h, 1u << 1 | 1u << 2) == 1 && !cb_may_end(-1, 0, cb_first(h, 1u << 1 | 1u << 2), 1, 1, 2));   // they only shake at a part of what is in this hand
}
// Two games joined, each with its own idea of where a thing lies ("y s"): whatever each knew, both end up with the same one.
static void build_said_again(void) {
    CHECK(cb_said_again(-1, 0, 0, 1) && cb_said_again(-1, 0, 1, 1));            // nothing known here: taken
    CHECK(!cb_said_again(1, 2, 0, 1) && cb_said_again(0, 0, 1, 1));             // moved in this session beats left from an earlier one, whoever says it
    for (int a = -1; a <= 1; a++)
        for (int b = -1; b <= 1; b++) {
            int one = b >= 0 && cb_said_again(a, 0, b, 1), two = a >= 0 && cb_said_again(b, 1, a, 0);   // who takes the other's
            CHECK(a < 0 && b < 0 ? !one && !two : one != two);
        }
}
static void names_and_numbers(void) {   // what of another player's line may reach the game
    CHECK(plain_name("Armor_001_Head", 47) && plain_name("a", 1));
    CHECK(!plain_name("", 47) && !plain_name("ab", 1) && !plain_name("Armor 001", 47) && !plain_name("../x", 47) && !plain_name("a\x01", 47) && !plain_name("\xc3\xa9", 47));
    const float ok[3] = {1, -2, 3}, cancels[3] = {1e38f, -1e38f, 0}, nan3[3] = {0, NAN, 0}, inf3[3] = {0, 0, INFINITY};
    CHECK(sane3(ok, 3, 3) && !sane3(ok, 3, 2.9f) && !sane3(cancels, 3, WORLD_M) && !sane3(nan3, 3, WORLD_M) && !sane3(inf3, 3, WORLD_M));
}
static void build_new_id(void) {   // a player comes back under another id
    static CbTable t;
    memset(&t, 0, sizeof t), t.n = 3;
    t.b[0].owner = 1, t.b[1].owner = 2, t.b[2].owner = 0;
    cb_new_id(&t, 1, 2);
    CHECK(t.b[0].owner == 2 && t.b[1].owner == 1 && t.b[2].owner == 0);   // ours stay ours, the old player 2's do not become ours
    cb_new_id(&t, 2, 2), cb_new_id(&t, -1, 0);   // the same id again; no session before
    CHECK(t.b[0].owner == 2 && t.b[1].owner == 1 && t.b[2].owner == 0);
}
static void build_pose_sender(void) {
    CHECK(cb_pose_from("y a001 12.3450 10.0 20.0 30.0 0 0 0 1 0 1 1 2.5 -0.1 4.2 0.0 1.5 0.0 12.1000") == 1);
    CHECK(cb_pose_from("y a001 12.3450 10.0 20.0 30.0 0 0 0 1 0 4\n") == 4 && cb_pose_from("y e a001 7 3") == 3);
    CHECK(cb_pose_from("y s a001 12.3450 10.0 20.0 30.0 0 0 0 1 1 2") == 2 && cb_pose_from("y s a001 12.3450 10.0 20.0 30.0 0 0 0 1 1") < 0);
    CHECK(cb_pose_from("y a001 12 1 2 3 0 0 0 1 0") < 0 && cb_pose_from("y a001 12 1 2 3 0 0 0 1 0 -1") < 0 && cb_pose_from("y e a001 7") < 0);
    CHECK(cb_pose_from("y e 1234\t13\t0 0 2") < 0 && cb_pose_from("y a001\t12\t1 2 3 0 0 0 1 0 0 1 0 0 2") < 0);   // tabs hide whose line it is
    CHECK(cb_pose_from("y  a001 12 1 2 3 0 0 0 1 0 1") < 0 && cb_pose_from("y a001 12 1 2 3 0 0 0 1 0 99") < 0 && cb_pose_from("y") < 0 && cb_pose_from("g a b") < 0);
}
static void build_lines(void) {
    char line[4000];
    int from;
    CbBond b = {.ka = 0xa001, .kb = 0xfffffffffffffffeull, .ia = 1, .ib = 2, .ver = 1ull << 39, .author = 3, .owner = 1, .on = 1}, in, many[CB_UNGLUE_MAX], back[CB_UNGLUE_MAX];
    memcpy(b.t, kFrame, sizeof b.t);
    CHECK(cb_glue_line(line, sizeof line, &b, 2) > 0 && cb_glue_parse(line, &in, &from) && from == 2 && cb_line_from(line) == 2);
    CHECK(in.ka == b.ka && in.kb == b.kb && in.ia == 1 && in.ib == 2 && in.ver == b.ver && in.author == 3 && in.owner == 1 && !memcmp(in.t, b.t, sizeof b.t));
    CHECK(!cb_glue_line(line, 40, &b, 2) && !cb_unglue_line(line, 40, &b, 1, 2));
    for (int i = 0; i < CB_UNGLUE_MAX; i++) many[i] = b, many[i].ka = 0xfffffffffffff000ull + (unsigned)i;
    CHECK(cb_unglue_line(line, sizeof line, many, CB_UNGLUE_MAX, 4) > 0 && strlen(line) < 2600 && cb_unglue_parse(line, back, &from) == CB_UNGLUE_MAX);
    CHECK(from == 4 && back[31].ka == many[31].ka && back[31].ver == b.ver && !back[31].on && cb_line_from(line) == 4);
    CHECK(!cb_unglue_line(line, sizeof line, many, 0, 4) && !cb_unglue_line(line, sizeof line, many, CB_UNGLUE_MAX + 1, 4));
    static const char *const bad[] = {
        "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0", "g + 1 0 1 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g + 0 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0",
        "g + ffffffffffffffff 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g + 1 3 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g + 1 0 2 -1 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0",
        "g + 1 0 2 0 nan 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g + 1 0 2 0 1 0 0 inf 0 1 0 0 0 0 1 0 5 0 0 0", "g + 1 0 2 0 1 0 0 900 0 1 0 0 0 0 1 0 5 0 0 0",
        "g + 1 0 2 0 2 0 0 1 0 2 0 0 0 0 2 0 5 0 0 0", "g + 1 0 2 0 -1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 0 0 0 0",
        "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 32 0 0", "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 -1 0", "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 99",
        "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0 7", "g - 0 1", "g - 0 0", "g - 0 -1", "g - 0 33 1 0 2 0 5 0", "g - 0 2 1 0 2 0 5 0",
        "g - 40 1 1 0 2 0 5 0", "g - 0 1 1 0 2 0 5 0 9", "g - 0 1 1 9 2 0 5 0", "g - 0 99999999999 1 0 2 0 5 0", "g h 0 9 1 5 0 0 0", "g h 0 -1 1 5 0 0 0", "g h 0 1 0 5 0 0 0",
        "g h 0 1 5 nan 0 0 0", "g - 0 4294967297 1 0 2 0 5 0", "g - 4294967296 1 1 0 2 0 5 0", "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 4294967296 0",
        "g + -2 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 -5 0 0 0", "g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 2000000000000 0 0 0",
        "g + 10000000000000001 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g h 0 1 5 10.0 0 0 0 x", "g h 0 1 5 10.0", "g h 0 1 5 10.0 0 nan 0", "g h 0 1 5 10.0 0 900 0", "g c 0 1 10.0 0.0 x", "g h 0 0 0 nan 0 0 0", "g c 0 1 -5 0", "g c 0 1 5 -5",
        "g +1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0", "g h0 1 5 5", "g h  0 1 5 5 0 0 0", "g h 0 1 0x5 5 0 0 0", "g h 0 1 5 5 0 0 0\ng l 0", "g h 0 1 5 -3 0 0 0", "g h 32 1 5 5 0 0 0", "g h", "g c 0 1 nan 0", "g c 0 77 1 0", "g c 0 1 1e300 0", "g c 0 1 5 1e300", "g h 0 1 5 1e300 0 0 0", "g", "g ", "g x", "g +", "g - ", "h h 0 0 0 0"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) if (cb_line_from(bad[i]) >= 0) g_fails++, printf("taken: %s\n", bad[i]);
    CHECK(cb_line_from("g + 1 0 2 0 1 0 0 1 0 1 0 0 0 0 1 0 5 0 0 0") == 0 && cb_line_from("g - 1 1 1 0 2 0 5 0\n") == 1);
    CbString g = {.ka = 0xa001, .kb = 0xfffffffffffffffeull, .ia = 1, .ib = 2}, h;   // a glue string: both ends as they were sent
    memcpy(g.a, kFrame, sizeof g.a), memcpy(g.b, kFrame, sizeof g.b), g.b[3] = -1.25f;
    CHECK(cb_string_line(line, sizeof line, 3, &g) > 0 && strlen(line) < 512 && cb_string_parse(line, &from, &h) && from == 3 && cb_line_from(line) == 3);
    CHECK(cb_string_same(&g, &h) && !cb_string_moved(&g, &h) && fabsf(h.b[3] + 1.25f) < 0.001f);
    h.a[7] += 0.1f;
    CHECK(cb_string_same(&g, &h) && cb_string_moved(&g, &h));
    h.ib = 0;
    CHECK(!cb_string_same(&g, &h) && !cb_string_line(line, 40, 3, &g));
#define FRAME_OK " 1 0 0 0 0 1 0 0 0 0 1 0"
    CHECK(cb_line_from("g s 4 1 0 2 0" FRAME_OK FRAME_OK) == 4 && cb_line_from("g s 4 1 0 2 0" FRAME_OK) < 0 && cb_line_from("g s 4 1 0 2 0" FRAME_OK FRAME_OK " 0") < 0);
    CHECK(cb_line_from("g s 32 1 0 2 0" FRAME_OK FRAME_OK) < 0 && cb_line_from("g s 4 1 0 1 0" FRAME_OK FRAME_OK) < 0 && cb_line_from("g s 4 1 9 2 0" FRAME_OK FRAME_OK) < 0);
    CHECK(cb_line_from("g s 4 1 0 2 0" FRAME_OK " nan 0 0 0 0 1 0 0 0 0 1 0") < 0 && cb_line_from("g s 4 1 0 2 0 1 0 0 900 0 1 0 0 0 0 1 0" FRAME_OK) < 0);
#undef FRAME_OK
    CHECK(cb_line_from("g h 3 0 0 0 0 0 0") == 3 && cb_line_from("g h 3 1 5 12.5 0.5 -1 0") == 3 && cb_line_from("g c 2 0 12.5 0") == 2);
}

// A build of five parts, moved and turned by its owner at 60 poses a second; the copy is driven 0.1 s behind at another frame rate.
// How far each copy is from where the owner had it, and how much the parts pull on their joints (they move freely here).
static void owner_pose(double t, int part, float p[3], float q[4]) {
    float a = 0.9f * (float)t, b = 0.5f * sinf(1.7f * (float)t);   // turning at about 1 rad/s, moving at up to 4 m/s
    const float qa[4] = {0, sinf(a / 2), 0, cosf(a / 2)}, qb[4] = {sinf(b / 2), 0, 0, cosf(b / 2)};
    const float at[3] = {(float)(part - 2) * 1.5f, part == 4 ? 1.0f : 0, part == 0 ? 0.7f : 0};
    float r[9];
    quat_mul(qa, qb, q), quat_to_rot9(q, r);
    const float c[3] = {3 * sinf(1.3f * (float)t), 2 + 0.5f * sinf(2 * (float)t), 2 * cosf(0.9f * (float)t)};
    for (int k = 0; k < 3; k++) p[k] = c[k] + r[3 * k] * at[0] + r[3 * k + 1] * at[1] + r[3 * k + 2] * at[2];
}
static void sampled(double t, int part, float p[3], float q[4]) {   // between two of the owner's poses, as p2_at
    double s = floor(t * 60) / 60, u = (t - s) * 60;
    float p0[3], q0[4], p1[3], q1[4];
    owner_pose(s, part, p0, q0), owner_pose(s + 1.0 / 60, part, p1, q1);
    for (int k = 0; k < 3; k++) p[k] = p0[k] + (p1[k] - p0[k]) * (float)u;
    p2_slerp(q0, q1, (float)u, q);
}
static void build_drive_holds_together(void) {
    static const float kDt[] = {1 / 30.0f, 1 / 47.0f, 1 / 144.0f};
    for (size_t f = 0; f < 3; f++) {
        float p[5][3], q[5][4], dt = kDt[f], worst = 0, joint = 0, start = 0;
        double t = 5;
        // it starts 40 cm and 0.3 rad off, all parts by the same rigid motion
        float o[3], oq[4], off[4] = {0, 0, sinf(0.15f), cosf(0.15f)}, r[9];
        sampled(t, 2, o, oq), quat_to_rot9(off, r);
        for (int i = 0; i < 5; i++) {
            float a[3], b[4];
            sampled(t, i, a, b), quat_mul(off, b, q[i]);
            for (int k = 0; k < 3; k++) p[i][k] = o[k] + (k == 0 ? 0.4f : 0) + r[3 * k] * (a[0] - o[0]) + r[3 * k + 1] * (a[1] - o[1]) + r[3 * k + 2] * (a[2] - o[2]);
        }
        for (double end = t + 8; t < end; t += dt) {
            CbDrive d[5];
            float fits = 1;
            for (int i = 0; i < 5; i++) {
                float a[3], b[4], c[3], e[4];
                sampled(t, i, a, b), sampled(t + dt, i, c, e);
                cb_drive(a, b, c, e, p[i], q[i], dt, &d[i]);
                if (d[i].fits < fits) fits = d[i].fits;
            }
            for (int i = 0; i < 5; i++) {
                float v[3], w[3], a[3], b[4], turned[4];
                cb_drive_out(&d[i], fits, v, w);
                float s = cb_len(w) * dt, k2 = s > 1e-6f ? sinf(s / 2) / s * dt : dt / 2;
                const float dq[4] = {w[0] * k2, w[1] * k2, w[2] * k2, cosf(s / 2)};
                for (int k = 0; k < 3; k++) p[i][k] += v[k] * dt;
                quat_mul(dq, q[i], turned), memcpy(q[i], turned, 16), p2_qnorm(q[i]);
                sampled(t + dt, i, a, b);
                for (int k = 0; k < 3; k++) a[k] -= p[i][k];
                float err = cb_len(a);
                if (t < end - 7) start = err > start ? err : start;
                else worst = err > worst ? err : worst;
            }
            for (int i = 1; i < 5; i++) {   // the distance between two glued parts stays what it is
                float a[3], b[3], qq[4], x[3], y[3];
                owner_pose(0, 0, a, qq), owner_pose(0, i, b, qq);
                for (int k = 0; k < 3; k++) x[k] = a[k] - b[k], y[k] = p[0][k] - p[i][k];
                float s = fabsf(cb_len(x) - cb_len(y));
                joint = s > joint ? s : joint;
            }
        }
        if (worst > 0.05f || joint > 0.06f || start < 0.2f) g_fails++, printf("dt %.4f: err %.3f m, joints %.3f m, start %.3f m\n", dt, worst, joint, start);
    }
    // frames longer than the closing time: it arrives, it does not swing past further each time
    for (float dt = 0.12f; dt < 1.1f; dt += 0.12f) {
        float x[3] = {0.5f, 0, 0}, turn = 0.4f;
        for (int n = 0; n < 6; n++) {
            CbDrive d;
            float v[3], w[3];
            const float q[4] = {0, sinf(turn / 2), 0, cosf(turn / 2)}, o[3] = {0}, oq[4] = {0, 0, 0, 1};
            cb_drive(o, oq, o, oq, x, q, dt, &d), cb_drive_out(&d, d.fits, v, w);
            x[0] += v[0] * dt, turn += w[1] * dt;
        }
        CHECK(fabsf(x[0]) < 0.001f && fabsf(turn) < 0.001f);
    }
    // limits: a copy 5 m off closes at most at CB_PULL_MPS
    CbDrive d;
    float v[3], w[3];
    cb_drive((float[3]){5, 0, 0}, (float[4]){0, 0, 0, 1}, (float[3]){5, 0, 0}, (float[4]){0, 0, 0, 1}, (float[3]){0, 0, 0}, (float[4]){0, 0, 0, -1}, 0.016f, &d);
    cb_drive_out(&d, d.fits, v, w);
    CHECK(fabsf(v[0] - CB_PULL_MPS) < 0.01f && cb_len(w) < 1e-4f);
}

// ---- Slow motion in a session (runtime/coop_time.h)
// The game's table for the rows the rules decide on (1.4.3); 1 where a cell is not set
static const float kWorldRate[CT_CAUSES] = {.1f, .1f, .05f, .05f, .05f, .05f, .05f, .1f, .05f, .2f, .5f, .05f, .05f, .05f, .1f, .1f, .1f};
static const float kLinkRate[CT_CAUSES] = {.1f, .1f, 1, 1, .1f, 1, 1, .1f, .05f, .2f, .5f, .05f, .05f, .05f, .1f, .1f, .1f};
static CtCause time_cause(int k) {
    return (CtCause){k, {[CT_WORLD] = kWorldRate[k], [CT_LINK] = kLinkRate[k], [CT_CAMERA] = .05f, [CT_DEATH] = .35f, [CT_POUCH] = .1f, [CT_CLOTH] = .1f}};
}
static void time_each_cause(void) {
    for (int k = 0; k < CT_CAUSES; k++) {
        CtCause on = time_cause(k);
        int event = k >= CT_EVENT1 && k <= CT_EVENT4, hit = k == CT_HITSTOP || k == CT_GUARD || k == CT_SHATTERED, why = -2;
        CHECK(strcmp(ct_name(k), "none") != 0);
        // alone in a session: the game's own
        for (int s = 0; s < CT_SLOTS; s++) CHECK(ct_target(&on, 1, s, 0, 0, NULL) == on.rate[s]);
        CHECK(ct_target(&on, 1, CT_WORLD, 0, 0, &why) == kWorldRate[k] && why == k);
        // with others the world, and the time a beaten enemy takes to go, never slow
        for (int others = 1; others < 4; others++) {
            CHECK(ct_target(&on, 1, CT_WORLD, others, 0, &why) == 1 && why == -1);
            CHECK(ct_target(&on, 1, CT_DEATH, others, 0, NULL) == 1);
            CHECK(ct_target(&on, 1, CT_LINK, others, 0, NULL) == (hit ? kLinkRate[k] : 1));   // only the short stop of a hit is left on Link
            CHECK(ct_target(&on, 1, CT_CAMERA, others, 0, NULL) == on.rate[CT_CAMERA]);       // his own picture
            CHECK(ct_target(&on, 1, CT_CLOTH, others, 0, NULL) == on.rate[CT_CLOTH]);
            CHECK(ct_target(&on, 1, CT_POUCH, others, 0, NULL) == on.rate[CT_POUCH]);
        }
        // everybody in one scene: an event's slow motion goes on, a player's own does not
        CHECK(ct_target(&on, 1, CT_WORLD, 2, 1, NULL) == (event ? kWorldRate[k] : 1));
        CHECK(ct_target(&on, 1, CT_DEATH, 2, 1, NULL) == (event ? on.rate[CT_DEATH] : 1));
        CHECK(ct_target(&on, 1, CT_LINK, 2, 1, NULL) == (event || hit ? kLinkRate[k] : 1));
    }
    CHECK(ct_target(NULL, 0, CT_WORLD, 0, 0, NULL) == 1);
    CHECK(!ct_world_may_slow(CT_CAUSES, 1, 1) && ct_world_may_slow(CT_CAUSES, 0, 0));   // a cause this list does not know
    CHECK(!strcmp(ct_name(-1), "none") && !strcmp(ct_name(CT_CAUSES), "none"));
}
static void time_two_causes(void) {
    CtCause on[2] = {time_cause(CT_EVENT4), time_cause(CT_BOW)};   // 0.5 everybody shares, 0.05 of this player alone
    int why = -2;
    CHECK(ct_target(on, 2, CT_WORLD, 0, 0, &why) == .05f && why == CT_BOW);
    CHECK(ct_target(on, 2, CT_WORLD, 1, 1, &why) == .5f && why == CT_EVENT4);   // the shared one alone, in either order
    CtCause swapped[2] = {on[1], on[0]};
    CHECK(ct_target(swapped, 2, CT_WORLD, 1, 1, &why) == .5f && why == CT_EVENT4);
    CHECK(ct_target(on, 2, CT_WORLD, 1, 0, &why) == 1 && why == -1);
    CtCause zero = time_cause(CT_BOW);   // the game leaves out what is not above 0
    zero.rate[CT_WORLD] = 0;
    CHECK(ct_target(&zero, 1, CT_WORLD, 0, 0, NULL) == 1);
}
// A bow in mid-air while somebody joins and leaves: the world goes back to 1 and slows again, by the game's own easing, never stuck
static void time_join_and_leave(void) {
    CtCause on = time_cause(CT_BOW);
    float world = 1, would = 1;
    int back = 0;
    for (int f = 0; f < 120; f++) {
        int others = f >= 30 && f < 90, n = f >= 10 && f < 110;
        float was = world;
        world = ct_ease(world, ct_target(&on, n, CT_WORLD, others, 0, NULL), 1);
        would = ct_ease(would, ct_target(&on, n, CT_WORLD, 0, 0, NULL), 1);
        if (f >= 10 && f < 30) CHECK(world == .05f);
        if (f >= 30 && f < 90) {
            CHECK(world >= was && world <= 1);
            if (world == 1 && !back) back = f;
        }
        if (f >= 90 && f < 110) CHECK(world == .05f);
        CHECK(f < 10 || f >= 110 || would == .05f);   // what Link's own state goes by does not change with who is here
    }
    CHECK(back > 30 && back < 40);
    CHECK(world == 1 && would == 1);
    for (int k = 0; k <= CT_CAUSES; k++) CHECK(ct_falls_slowly(k, .05f) == (k == CT_BOW || k == CT_SCOPE));
    CHECK(!ct_falls_slowly(CT_BOW, 1) && !ct_falls_slowly(CT_BOW, 0) && !ct_falls_slowly(CT_BOW, NAN));
    world = ct_ease(.5f, NAN, 1);   // no target: nothing to do
    CHECK(world == .5f);
    CHECK(ct_ease(.001f, 1, .5f) > .0109f);   // at least 0.01 a frame, at any frame rate
}

// ---- The pause table (coop_pause_table.h), on a table made here with the shape of the game's: a CellList of our cells and two that must
// stay paused, each {IsPause: true}. `drop`: this cell left out; `off`: this cell false; `share`: its dictionary is LoadingPause's.
static const char *const kStay[] = {"Custom_PhysicsUpdateWorld___LoadingPause", "Custom_PhysicsUpdateWorld___PostGamePause"};
static void w32(uint8_t *at, size_t v) { uint32_t w = (uint32_t)v; memcpy(at, &w, 4); }
static size_t pause_table(uint8_t *p, const char *drop, const char *off, const char *share) {
    const char *keys[PT_CELLS + 4] = {"CellList", "IsPause"};
    int nk = 2, nc = 0;
    for (int i = 0; i < 2; i++) keys[nk++] = kStay[i];
    for (int i = 0; i < PT_CELLS; i++) if (!drop || strcmp(kPtCells[i].cell, drop)) keys[nk++] = kPtCells[i].cell;
    size_t at = 16;
    memset(p, 0, 16);
    memcpy(p, "YB\7", 3);
    w32(p + 4, at);   // the key table: its offsets, then the strings
    w32(p + at, 0xc2 | (uint32_t)nk << 8);
    size_t str = 4 + 4 * ((size_t)nk + 1);
    for (int i = 0; i < nk; i++) w32(p + at + 4 + 4 * (size_t)i, str), strcpy((char *)p + at + str, keys[i]), str += strlen(keys[i]) + 1;
    w32(p + at + 4 + 4 * (size_t)nk, str);
    at = (at + str + 3) & ~(size_t)3;
    w32(p + 12, at), w32(p + at, 0xc1 | 1 << 8), w32(p + at + 4, 0 | 0xc1u << 24), w32(p + at + 8, at + 12);   // root: {CellList: ...}
    size_t list = at + 12, cell = list + 4 + 8 * (size_t)(nk - 2);
    w32(p + list, 0xc1 | (uint32_t)(nk - 2) << 8);
    for (int i = 2; i < nk; i++, nc++) {
        size_t to = share && !strcmp(keys[i], share) ? list + 4 + 8 * (size_t)(nk - 2) : cell;
        w32(p + list + 4 + 8 * (size_t)nc, (uint32_t)i | 0xc1u << 24), w32(p + list + 8 + 8 * (size_t)nc, to);
        w32(p + cell, 0xc1 | 1 << 8), w32(p + cell + 4, 1 | 0xd0u << 24), w32(p + cell + 8, !(off && !strcmp(keys[i], off)));
        cell += 12;
    }
    return cell;
}
static int paused(uint8_t *p, size_t n, const char *cell) {   // -1: no such cell
    PtTable t;
    uint8_t type;
    size_t v;
    uint32_t c, val;
    if (pt_open(&t, p, n) || !pt_find(&t, t.list, cell, &type, &v) || !pt_u32(p, n, v, &c) || !pt_find(&t, c, "IsPause", &type, &v) || !pt_u32(p, n, v, &val)) return -1;
    return (int)val;
}
static int pause_clear(uint8_t *p, size_t n, int on, const char **bad, const char **why) {   // how many
    const char *cells[PT_CELLS];
    int count = 0;
    PtTable t;
    CHECK(!pt_open(&t, p, n));
    for (int i = 0; i < PT_CELLS; i++) if (pt_goes(&kPtCells[i], on)) cells[count++] = kPtCells[i].cell;
    *bad = pt_clear(&t, cells, count, why);
    return count;
}

static void pause_cells_cleared(void) {
    static uint8_t p[32768], was[sizeof p];
    const char *bad, *why;
    for (int on = 0; on < 4; on++) {
        memset(p, 0xee, sizeof p);
        size_t n = pause_table(p, NULL, NULL, NULL);
        memcpy(was, p, sizeof p);
        int count = pause_clear(p, n, on, &bad, &why), changed = 0;
        CHECK(!bad);
        for (int i = 0; i < PT_CELLS; i++) CHECK(paused(was, n, kPtCells[i].cell) == 1 && paused(p, n, kPtCells[i].cell) == !pt_goes(&kPtCells[i], on));
        for (int i = 0; i < 2; i++) CHECK(paused(p, n, kStay[i]) == 1);
        for (size_t i = 0; i < sizeof p; i++) changed += p[i] != was[i];   // the bools' own bytes and no other: the size stays too
        CHECK(changed == count);
    }
    for (int i = 0; i < PT_CELLS; i++) {
        const char *type = strstr(kPtCells[i].cell, "___");
        CHECK(type && kPtCells[i].with && !(kPtCells[i].with & ~(PT_MENUS | PT_WORLD)));
        // no type that swaps the game's resources, and one frame of PostGamePause only where the menus always had it
        CHECK(type && (!strcmp(type, "___PreGamePause") || !strcmp(type, "___GamePause") || !strcmp(type, "___PostGamePause") || !strcmp(type, "___GamePauseWithoutEvent") ||
                       !strcmp(type, "___ReverseRecorderPause") || !strcmp(type, "___AutoBuilderPause")));
        int ability = type && (!strcmp(type, "___ReverseRecorderPause") || !strcmp(type, "___AutoBuilderPause"));
        CHECK(ability == (kPtCells[i].with == PT_WORLD));   // the menus' switch leaves the abilities alone, and the other way round
        for (int k = 0; k < i; k++) CHECK(strcmp(kPtCells[i].cell, kPtCells[k].cell));
    }
}

// One cell missing, already false or shared with one that stays paused: nothing at all is changed
static void pause_cells_all_or_nothing(void) {
    static uint8_t p[32768], was[sizeof p];
    const char *bad, *why;
    for (int i = 0; i < PT_CELLS; i++)
        for (int how = 0; how < 3; how++) {
            const char *c = kPtCells[i].cell;
            memset(p, 0, sizeof p);
            size_t n = pause_table(p, how == 0 ? c : NULL, how == 1 ? c : NULL, how == 2 ? c : NULL);
            memcpy(was, p, sizeof p);
            pause_clear(p, n, PT_MENUS | PT_WORLD, &bad, &why);
            CHECK(bad && !strcmp(bad, c));
            CHECK(bad && strstr(why, how == 0 ? "not in the table" : how == 1 ? "not an explicit" : "shares"));
            CHECK(!memcmp(p, was, sizeof p));
        }
}

// The same table with its keys at the very end, the shortest last, as another writer may lay it out: a longer name must be looked for past it
static void pause_table_keys_last(void) {
    static uint8_t p[32768], q[65536];
    const char *bad, *why;
    size_t n = pause_table(p, NULL, NULL, NULL), keys = 16;
    uint32_t nk, off, root;
    memcpy(&nk, p + keys, 4), memcpy(&root, p + 12, 4), nk >>= 8;
    memcpy(q, p, n);
    size_t to = n, str = 4 + 4 * ((size_t)nk + 1);
    w32(q + 4, to), w32(q + to, 0xc2 | nk << 8);
    for (int pass = 0; pass < 2; pass++)   // the short strings after the others
        for (uint32_t i = 0; i < nk; i++) {
            memcpy(&off, p + keys + 4 + 4 * (size_t)i, 4);
            const char *s = (const char *)p + keys + off;
            if ((strlen(s) < 24) != pass) continue;
            w32(q + to + 4 + 4 * (size_t)i, str), strcpy((char *)q + to + str, s), str += strlen(s) + 1;
        }
    w32(q + to + 4 + 4 * (size_t)nk, str);
    n = to + str;
    int count = pause_clear(q, n, PT_MENUS | PT_WORLD, &bad, &why), off_now = 0;
    CHECK(!bad && count == PT_CELLS);
    for (int i = 0; i < PT_CELLS; i++) off_now += paused(q, n, kPtCells[i].cell) == 0;
    CHECK(off_now == PT_CELLS && paused(q, n, kStay[0]) == 1);
}
// A cell named twice (TOTK_COOP_PAUSE_EXTRA) is one cell: it does not make up for another that shares its values
static void pause_cells_named_twice(void) {
    static uint8_t p[32768], was[sizeof p];
    const char *c = kPtCells[0].cell, *twice[2] = {c, c}, *why;
    PtTable t;
    size_t n = pause_table(p, NULL, NULL, c);
    memcpy(was, p, sizeof p);
    CHECK(!pt_open(&t, p, n) && pt_clear(&t, twice, 2, &why) && strstr(why, "shares") && !memcmp(p, was, sizeof p));
    n = pause_table(p, NULL, NULL, NULL);
    CHECK(!pt_open(&t, p, n) && !pt_clear(&t, twice, 2, &why) && !paused(p, n, c));
    w32(p + t.list, 0xffffffc1u);   // a list longer than the file
    memcpy(was, p, sizeof p);
    CHECK(pt_clear(&t, twice, 1, &why) && strstr(why, "cut short") && !memcmp(p, was, sizeof p));
}

static void pause_table_damaged(void) {   // cut short or overwritten: refused or cleared, never read outside
    static uint8_t p[32768], was[sizeof p];
    const char *bad, *why;
    size_t n = pause_table(was, NULL, NULL, NULL);
    for (size_t cut = 0; cut < n; cut += 1 + cut / 40) {
        uint8_t *q = malloc(cut ? cut : 1);   // its own block, so the address sanitizer sees a read past the end
        PtTable t;
        memcpy(q, was, cut);
        const char *cells[1] = {kPtCells[PT_CELLS - 1].cell};
        if (!pt_open(&t, q, cut)) { bad = pt_clear(&t, cells, 1, &why); CHECK(bad); }
        free(q);
    }
    for (size_t at = 0; at + 4 <= n; at += 4) {
        memcpy(p, was, n), memset(p + at, 0xff, 4);
        PtTable t;
        const char *cells[1] = {kPtCells[0].cell};
        if (!pt_open(&t, p, n)) pt_clear(&t, cells, 1, &why);
    }
}

// ---- the lines waiting for a slow connection (coop_outbox.h)
static size_t outbox_text(const Outbox *o, char *out) {
    size_t n = 0;
    for (uint32_t i = o->head; i != o->tail; i++)
        if (o->q[i % o->cap].s) memcpy(out + n, o->q[i % o->cap].s, o->q[i % o->cap].n), n += o->q[i % o->cap].n;
    out[n] = 0;
    return n;
}
static int put_text(Outbox *o, const char *s) { return ob_put(o, s, strlen(s), 1 << 20); }

static void outbox_newest_pose(void) {
    static Outbox o;
    static char t[4096];
    CHECK(put_text(&o, "P\t1\ta\nD 11\nP\t2\ta\nP\t1\tb\nW\t1\tx\nP\t1\tc\nW\t1\ty\n"));
    CHECK(outbox_text(&o, t) == o.bytes && !strcmp(t, "D 11\nP\t2\ta\nW\t1\tx\nP\t1\tc\nW\t1\ty\n"));
    CHECK(o.replaced == 2);
    ob_clear(&o);
    // every second player line brings the skeleton: the one after it doesn't take its place, the next one with bones takes both
    put_text(&o, "P\t1\t1\t0\t0\t0\tq\ta\tv\tc\te\tBONES\tg\th\tw\nP\t1\t2\t0\t0\t0\tq\ta\tv\tc\te\t\tg\th\tw\n");
    outbox_text(&o, t);
    CHECK(strstr(t, "P\t1\t1") && strstr(t, "P\t1\t2") > strstr(t, "P\t1\t1"));
    put_text(&o, "P\t1\t3\t0\t0\t0\tq\t\tv\tc\te\tBONES\tg\th\tw\n");
    outbox_text(&o, t);
    CHECK(!strstr(t, "P\t1\t1") && !strstr(t, "P\t1\t2") && strstr(t, "P\t1\t3"));
    ob_clear(&o);
    // a thing's pose by its key and sender; its end stays, and what came before the end is not put after it
    put_text(&o, "y aa 1.0 1 2 3 0 0 0 1 0 1 c 0 0\ny e aa 1 1\ny aa 2.0 1 2 3 0 0 0 1 0 2 c 0 0\ny aa 3.0 1 2 3 0 0 0 1 0 2 c 0 0\n");
    outbox_text(&o, t);
    CHECK(strstr(t, "y aa 1.0") && strstr(t, "y e aa") && !strstr(t, "y aa 2.0") && strstr(t, "y aa 3.0") > strstr(t, "y e aa"));
    ob_clear(&o);
    // shots: in flight replaced, start and end not
    put_text(&o, "j s 1 7 a\nj p 1 7 1\nj p 1 8 1\nj p 1 7 2\nj e 1 7\nj e 1 7\n");
    outbox_text(&o, t);
    CHECK(!strcmp(t, "j s 1 7 a\nj p 1 8 1\nj p 1 7 2\nj e 1 7\nj e 1 7\n"));
    ob_clear(&o);
    free(o.q);
}
static void outbox_enemies(void) {
    static Outbox o;
    static char t[4096];
    put_text(&o, "E s 1e 0 p01 1 1 a\nE p 1e 0 p01 1 1 b\nE p 1e 0 p02 1 1 b\nE p 1e 0 p01 1 1 c\n");
    outbox_text(&o, t);
    CHECK(!strcmp(t, "E s 1e 0 p01 1 1 a\nE p 1e 0 p02 1 1 b\nE p 1e 0 p01 1 1 c\n"));   // a pose never takes a whole state's place
    put_text(&o, "E s 1e 0 p01 1 1 d\nE x 1e 0 p02 1 1 k\nE h 02 0 p02 2 0\nE h 02 0 p02 2 0\nH 01 2 p01 1 5\nH 01 2 p01 1 9\nH 01 2 p01 2 1\n");
    outbox_text(&o, t);
    CHECK(!strcmp(t, "E p 1e 0 p02 1 1 b\nE s 1e 0 p01 1 1 d\nE x 1e 0 p02 1 1 k\nE h 02 0 p02 2 0\nE h 02 0 p02 2 0\nH 01 2 p01 1 9\nH 01 2 p01 2 1\n"));
    ob_clear(&o);
    free(o.q);
}
static void outbox_long(void) {   // a long stall: poses of 40 things for a minute and 5000 lines that must arrive, in order
    static Outbox o;
    static char t[1 << 20];
    char l[96];
    for (int f = 0; f < 3600; f++) {
        for (int i = 0; i < 40; i++) snprintf(l, sizeof l, "E p 1e 0 p%02x 1 1 %d\n", i, f), CHECK(put_text(&o, l));
        if (f < 2500) snprintf(l, sizeof l, "D %d\nG %d 1\n", f, f), CHECK(put_text(&o, l));
    }
    CHECK(o.bytes < 100000 && o.cap < 20000);
    size_t n = outbox_text(&o, t);
    int d = 0, p = 0, last = -1;
    for (char *s = t; s < t + n; s = strchr(s, '\n') + 1) {
        if (*s == 'D') CHECK(atoi(s + 2) == last + 1), last++, d++;
        if (*s == 'E') p++, CHECK(strstr(s, " 3599\n") != NULL);
    }
    CHECK(d == 2500 && p == 40);
    CHECK(!ob_put(&o, "D 1\n", 4, o.bytes + 3) && ob_put(&o, "D 1\n", 4, o.bytes + 4));
    ob_clear(&o);
    free(o.q);
}
static void outbox_socket(void) {   // through a socket that takes little at a time: every byte once, no line cut by a newer one
    int fd[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
    coop_sock_nonblock(fd[0]), coop_sock_nonblock(fd[1]);
    int small = 4096;
    setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
    static Outbox o;
    static char got[4 << 20], pad[3000];
    memset(pad, 'x', sizeof pad - 1);
    size_t have = 0;
    int important = 0;
    char l[4096];
    srand(5);
    for (int f = 0; f < 4000; f++) {
        for (int i = 0; i < 3; i++) snprintf(l, sizeof l, "P\t%d\t%d\t%.*s\n", i, f, rand() % 2900, pad), CHECK(put_text(&o, l));
        if (f % 7 == 0) snprintf(l, sizeof l, "D %d\n", important++), CHECK(put_text(&o, l));
        CHECK(ob_send(&o, fd[0], NULL) >= 0);
        if (rand() % 3 == 0) { ssize_t k = recv(fd[1], got + have, (size_t)(rand() % 3000 + 1), 0); if (k > 0) have += (size_t)k; }
    }
    for (int done = 0; !done;) {
        done = ob_send(&o, fd[0], NULL) == 1;
        ssize_t k;
        while ((k = recv(fd[1], got + have, sizeof got - 1 - have, 0)) > 0) have += (size_t)k;
    }
    got[have] = 0;
    CHECK(o.bytes == 0 && have && got[have - 1] == '\n');
    int next = 0, newest[3] = {-1, -1, -1};
    for (char *s = got, *e; (e = strchr(s, '\n')); s = e + 1) {
        *e = 0;
        int a = -1, b = -1;
        if (*s == 'D') CHECK(atoi(s + 2) == next), next++;
        else if (sscanf(s, "P\t%d\t%d", &a, &b) == 2 && a >= 0 && a < 3) CHECK(b > newest[a]), newest[a] = b, CHECK(strspn(strrchr(s, '\t') + 1, "x") == strlen(strrchr(s, '\t') + 1));
        else CHECK(!"a cut line");
    }
    CHECK(next == important && newest[0] == 3999 && newest[2] == 3999);
    ob_clear(&o);
    free(o.q);
    close(fd[0]), close(fd[1]);
}

static const struct { const char *name; void (*run)(void); } kTests[] = {
    {"outbox_newest_pose", outbox_newest_pose}, {"outbox_enemies", outbox_enemies}, {"outbox_long", outbox_long}, {"outbox_socket", outbox_socket},
    {"build_grab_same_part", build_grab_same_part}, {"build_one_sender", build_one_sender},
    {"build_refused_then_free", build_refused_then_free}, {"build_detach_grab", build_detach_grab},
    {"build_split_owners", build_split_owners}, {"build_detach_never_moves", build_detach_never_moves}, {"build_labels", build_labels},
    {"build_versions_end", build_versions_end}, {"build_same_bonds_everywhere", build_same_bonds_everywhere},
    {"build_stale_glue", build_stale_glue}, {"build_table_full", build_table_full}, {"build_glue_retries", build_glue_retries},
    {"build_unload_is_no_unglue", build_unload_is_no_unglue}, {"build_late_joiner", build_late_joiner}, {"build_clock", build_clock},
    {"build_clock_outlives_its_first", build_clock_outlives_its_first}, {"build_who_looks_after", build_who_looks_after},
    {"build_versions_sane", build_versions_sane}, {"build_pose_sender", build_pose_sender},
    {"build_lines", build_lines}, {"build_drive_holds_together", build_drive_holds_together},
    {"time_each_cause", time_each_cause}, {"time_two_causes", time_two_causes}, {"time_join_and_leave", time_join_and_leave},
    {"pause_cells_cleared", pause_cells_cleared}, {"pause_cells_all_or_nothing", pause_cells_all_or_nothing}, {"pause_table_damaged", pause_table_damaged},
    {"pause_table_keys_last", pause_table_keys_last}, {"pause_cells_named_twice", pause_cells_named_twice},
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
    {"build_who_may_end", build_who_may_end}, {"build_said_again", build_said_again}, {"build_new_id", build_new_id}, {"names_and_numbers", names_and_numbers}, {"idle_strip", idle_strip}, {"idle_waits", idle_waits}, {"idle_popup", idle_popup}, {"popup_protects", popup_protects},
};

int main(int argc, char **argv) {
    for (size_t i = 0; i < sizeof kTests / sizeof *kTests; i++) {
        if (argc < 2) puts(kTests[i].name);
        else if (!strcmp(argv[1], kTests[i].name)) return kTests[i].run(), g_fails != 0;
    }
    return argc < 2 ? 0 : 2;
}
