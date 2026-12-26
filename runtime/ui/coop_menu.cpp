// TASK-152: the co-op line's part of the in-game menu (moved out of ui/menu.cpp, which calls these at its hook points,
// line_hooks.h; runtime/coop_off.c answers for them in a build without co-op): the character row of the Game
// modifications tab, the name tags over the other players and the black of a respawn.
#include <float.h>
#include <stdint.h>
#include <stdio.h>

#include "imgui.h"
#include "ui/option_rows.h"

extern "C" {
#include "cfg.h"
#include "coop_player.h"
#include "line_hooks.h"
#include "ui_text.h"
// host.h does not compile as C++; forward declarations for co-op overlay data
int gfx_world_to_screen(const float world[3], float out[2], float *dist);
int gfx_occlusion(const float (*pts)[3], int n, float *visible);
int coop_p2_pose_get(uint64_t key, float p[3], float q[4], float v[3]);
typedef struct {
    float amount, capacity, extra, inf_timer;
    uint32_t flags;
} CoopBatteryStateUi;
typedef struct {
    uint32_t dye[3];
    uint32_t parasail_pattern;
    uint64_t uh_key;
    uint64_t carrier_key;
    CoopBatteryStateUi batt;
    float feet[3];
} CoopPeerExtUi;
int coop_player_ext(int k, CoopPeerExtUi *out);
typedef struct {
    int active, votes, participants, local_voted, skip_policy, is_ref, remote_active, remote_pid;
    char flow[64];
} CoopCutsceneHudUi;
int coop_cutscene_hud_state(CoopCutsceneHudUi *out);
int coop_menu_countdown(int *total_ms);
}

// The Game modifications tab (ui/menu.cpp tab_gamemods)
extern "C" void coop_menu_rows(void) {
    {   // co-op: who the others see this player as (coop_player.c my_char, tools/char_model.py CHARS)
        static const char *const vals[] = {"link", "zelda", "zelda_dress", "riju", "tulin", "purah", "teba", "yona", "mineru"};
        const char *names[] = {"Link", "Zelda", menu_text(UI_MENU_COOP_CHARACTER_DRESS), "Riju", "Tulin", "Purah", "Teba", "Yona",
                               "Mineru"};
        opt_choice_list("TOTK_COOP_CHARACTER", UI_MENU_COOP_CHARACTER, vals, names, 9, UI_MENU_COOP_CHARACTER_DESC);
    }
    opt_toggle("TOTK_COOP_CUTSCENE_SYNC", UI_MENU_COOP_CUTSCENE_SYNC, UI_MENU_COOP_CUTSCENE_SYNC_DESC);
    {
        static const char *const svals[] = {"vote", "host", "anyone"};
        const char *snames[] = {menu_text(UI_MENU_COOP_CUTSCENE_SKIP_VOTE), menu_text(UI_MENU_COOP_CUTSCENE_SKIP_HOST),
                                menu_text(UI_MENU_COOP_CUTSCENE_SKIP_ANYONE)};
        opt_choice_list("TOTK_COOP_CUTSCENE_SKIP", UI_MENU_COOP_CUTSCENE_SKIP, svals, snames, 3, UI_MENU_COOP_CUTSCENE_SKIP_DESC);
    }
    opt_slider("TOTK_COOP_MENU_TIMEOUT", UI_MENU_COOP_MENU_TIMEOUT, 0, 60, UI_MENU_COOP_MENU_TIMEOUT_DESC, 1, "%g");
    {
        static const char *const bvals[] = {"player", "shared"};
        const char *bnames[] = {menu_text(UI_MENU_COOP_BATTERY_PLAYER), menu_text(UI_MENU_COOP_BATTERY_SHARED)};
        opt_choice_list("TOTK_COOP_BATTERY_MODE", UI_MENU_COOP_BATTERY_MODE, bvals, bnames, 2, UI_MENU_COOP_BATTERY_MODE_DESC);
    }
    opt_toggle("TOTK_COOP_ULTRAHAND_BEAM", UI_MENU_COOP_ULTRAHAND_BEAM, UI_MENU_COOP_ULTRAHAND_BEAM_DESC);
}

// Name tags over the other co-op players (coop_player.c): the name and how far, over the head; faint behind the scene.
static void coop_tags_draw(uint32_t width, uint32_t height, float scale, const CoopTag *tags, int n) {
    ImDrawList *dl = ImGui::GetBackgroundDrawList();   // under the menu's own windows
    ImFont *font = ImGui::GetFont();
    float W = (float)width, H = (float)height, fs = ImGui::GetFontSize() * 0.8f;
    float pts[COOP_PLAYERS][3], vis[COOP_PLAYERS];
    for (int i = 0; i < n; i++) pts[i][0] = tags[i].feet[0], pts[i][1] = tags[i].feet[1] + 1.6f, pts[i][2] = tags[i].feet[2];
    gfx_occlusion(pts, n, vis);
    for (int i = 0; i < n; i++) {
        float head[3] = {tags[i].feet[0], tags[i].feet[1] + 2.05f, tags[i].feet[2]}, h[2];
        if (!gfx_world_to_screen(head, h, NULL)) continue;
        if (h[0] < 0 || h[0] > 1 || h[1] < 0 || h[1] > 1) continue;
        char label[64];
        if (tags[i].dist >= 1000) snprintf(label, sizeof label, "%s  %.1f km", tags[i].name, tags[i].dist / 1000);
        else if (tags[i].dist >= 0) snprintf(label, sizeof label, "%s  %.0f m", tags[i].name, tags[i].dist);
        else snprintf(label, sizeof label, "%s", tags[i].name);
        float a = vis[i] == 0 ? 0.35f : 1.0f;
        ImVec2 ls = font->CalcTextSizeA(fs, FLT_MAX, 0, label);
        ImVec2 lp(h[0] * W - ls.x / 2, h[1] * H - ls.y);
        dl->AddRectFilled(ImVec2(lp.x - 6 * scale, lp.y - 2 * scale), ImVec2(lp.x + ls.x + 6 * scale, lp.y + ls.y + 2 * scale),
                          IM_COL32(0, 0, 0, (int)(150 * a)), 4 * scale);
        dl->AddText(font, fs, lp, IM_COL32(255, 255, 255, (int)(235 * a)), label);
    }
}

// Draw glowing green Ultrahand tether beam & target highlight for remote players holding objects/builds.
static void coop_ultrahand_draw(uint32_t width, uint32_t height, float scale, const CoopTag *tags, int n) {
    if (!cfg_bool("TOTK_COOP_ULTRAHAND_BEAM")) return;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float W = (float)width, H = (float)height;
    for (int i = 0; i < n; i++) {
        CoopPeerExtUi ext;
        if (!coop_player_ext(tags[i].id, &ext) || !ext.uh_key) continue;
        float obj_p[3], obj_q[4];
        if (!coop_p2_pose_get(ext.uh_key, obj_p, obj_q, NULL)) continue;
        float hand[3] = {tags[i].feet[0], tags[i].feet[1] + 1.35f, tags[i].feet[2]};
        float s0[2], s1[2];
        if (!gfx_world_to_screen(hand, s0, NULL) || !gfx_world_to_screen(obj_p, s1, NULL)) continue;
        ImVec2 p0(s0[0] * W, s0[1] * H), p1(s1[0] * W, s1[1] * H);
        // Layered green Ultrahand glow beam + anchor ring on grabbed build
        dl->AddLine(p0, p1, IM_COL32(60, 255, 140, 75), 9.0f * scale);
        dl->AddLine(p0, p1, IM_COL32(130, 255, 175, 195), 3.0f * scale);
        dl->AddCircleFilled(p0, 5.5f * scale, IM_COL32(120, 255, 170, 210), 12);
        dl->AddCircle(p1, 14.0f * scale, IM_COL32(80, 255, 145, 200), 20, 2.5f * scale);
        dl->AddCircleFilled(p1, 5.0f * scale, IM_COL32(160, 255, 195, 220), 12);
    }
}

// The pill of a pre-rendered video several players watch: skipping it together (never an in-engine cutscene). Also a line
// while another player is in a story cutscene.
static void coop_cutscene_hud_draw(uint32_t width, uint32_t height, float scale, const CoopCutsceneHudUi *cs) {
    if (!cs->active && !cs->remote_active) return;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImFont *font = ImGui::GetFont();
    float W = (float)width, H = (float)height, fs = ImGui::GetFontSize() * 0.9f;
    char msg[256];
    if (cs->active) {
        int k = snprintf(msg, sizeof msg, menu_text(UI_COOP_VIDEO_VOTES), cs->votes, cs->participants);
        UiTextId what = cs->skip_policy == 0 ? (cs->local_voted ? UI_COOP_VIDEO_UNVOTE : UI_COOP_VIDEO_VOTE)
                        : cs->skip_policy == 2 ? UI_COOP_VIDEO_ANYONE
                        : cs->is_ref ? UI_COOP_VIDEO_HOST : UI_COOP_VIDEO_WAIT_HOST;
        if (k > 0 && (size_t)k < sizeof msg) snprintf(msg + k, sizeof msg - (size_t)k, "  (%s)", menu_text(what));
    } else {
        snprintf(msg, sizeof msg, menu_text(UI_COOP_SCENE_REMOTE), cs->remote_pid);
    }
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, msg);
    float pad_x = 12 * scale, pad_y = 7 * scale;
    ImVec2 br(W - 24 * scale, H - 28 * scale);
    ImVec2 tl(br.x - ts.x - 2 * pad_x, br.y - ts.y - 2 * pad_y);
    dl->AddRectFilled(tl, br, IM_COL32(14, 22, 18, 195), 6 * scale);
    dl->AddRect(tl, br, IM_COL32(110, 240, 170, 175), 6 * scale, 0, 1.5f * scale);
    dl->AddText(font, fs, ImVec2(tl.x + pad_x, tl.y + pad_y), IM_COL32(235, 255, 245, 245), msg);
}

// The countdown to an idle menu closing by itself (coop_menus.c), bottom centre: a dark pill in the Purah Pad's colours,
// a ring running out around the seconds left and a bar under them; amber, then warm red for the last second and a half.
static void coop_countdown_draw(uint32_t width, uint32_t height, float scale, int left_ms, int total_ms) {
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImFont *font = ImGui::GetFont();
    float part = total_ms > 0 ? (float)left_ms / (float)total_ms : 0, shown = (float)(total_ms - 1000 - left_ms) / 250.0f;
    float a = shown < 0 ? 0 : shown > 1 ? 1 : shown;   // fades in over a quarter of a second
    part = part < 0 ? 0 : part > 1 ? 1 : part;
    bool last = left_ms <= 1500;
    ImU32 tint = last ? IM_COL32(232, 98, 66, (int)(245 * a)) : IM_COL32(226, 178, 82, (int)(240 * a));
    ImVec2 c((float)width * 0.5f, (float)height - 62 * scale);
    float w = 58 * scale, h = 21 * scale, r = 11 * scale;
    ImVec2 tl(c.x - w, c.y - h), br(c.x + w, c.y + h);
    dl->AddRectFilled(ImVec2(tl.x - 2 * scale, tl.y), ImVec2(br.x + 2 * scale, br.y + 4 * scale), IM_COL32(0, 0, 0, (int)(60 * a)), h);
    dl->AddRectFilled(tl, br, IM_COL32(13, 21, 18, (int)(225 * a)), h);
    dl->AddRect(tl, br, IM_COL32(216, 184, 106, (int)(120 * a)), h, 0, 1.2f * scale);
    ImVec2 rc(tl.x + 24 * scale, c.y);
    dl->AddCircle(rc, r, IM_COL32(234, 217, 164, (int)(45 * a)), 32, 2.5f * scale);
    if (part > 0.01f) {
        const float top = -1.5707963f;
        dl->PathArcTo(rc, r, top, top + 6.2831853f * part, 32);
        dl->PathStroke(tint, 0, 2.5f * scale);
    }
    char s[16];
    snprintf(s, sizeof s, "%d", (left_ms + 999) / 1000);
    float fs = ImGui::GetFontSize() * 0.72f;
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, s);
    dl->AddText(font, fs, ImVec2(rc.x - ts.x * 0.5f, rc.y - ts.y * 0.5f), IM_COL32(246, 242, 232, (int)(250 * a)), s);
    float x0 = rc.x + r + 10 * scale, x1 = br.x - 16 * scale, y = c.y - 2 * scale;
    dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + 4 * scale), IM_COL32(234, 217, 164, (int)(45 * a)), 2 * scale);
    dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + (x1 - x0) * part, y + 4 * scale), tint, 2 * scale);
}

// The overlay's frame (ui/menu.cpp menu_overlay_frame, on the present path): the tags, cutscene HUD and respawn fade.
static CoopTag tags[COOP_PLAYERS];
static int ntags;
static float fade;
static CoopCutsceneHudUi cs_hud;
static int has_cs_hud;
static int close_left = -1, close_total;   // an idle menu's countdown (ms)

extern "C" int coop_menu_overlay_begin(void) {
    ntags = coop_player_tags(tags, COOP_PLAYERS);
    fade = coop_fade();
    has_cs_hud = coop_cutscene_hud_state(&cs_hud);
    close_left = coop_menu_countdown(&close_total);
    return ntags || has_cs_hud || close_left >= 0 || !(fade <= 0);
}

extern "C" void coop_menu_overlay_draw(uint32_t width, uint32_t height, float scale, const char **shot) {
    if (ntags) {
        coop_ultrahand_draw(width, height, scale, tags, ntags);
        coop_tags_draw(width, height, scale, tags, ntags);
        // test switch TOTK_COOP_SHOT=<dir>: the window's picture with the tags, every 600 frames they show
        static int shown;
        const char *dir = cfg_get("TOTK_COOP_SHOT");
        static char path[512];
        if (dir && *dir && ++shown % 600 == 0) {
            snprintf(path, sizeof path, "%s/tags-%d.png", dir, shown);
            *shot = path;
        }
    }
    if (has_cs_hud) coop_cutscene_hud_draw(width, height, scale, &cs_hud);
    if (close_left >= 0) coop_countdown_draw(width, height, scale, close_left, close_total);
    if (fade > 0)   // a fallen Link being put back (coop.c respawn_tick): black over everything
        ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)width, (float)height),
                                                      IM_COL32(0, 0, 0, (int)(fade * 255 + 0.5f)));
}
