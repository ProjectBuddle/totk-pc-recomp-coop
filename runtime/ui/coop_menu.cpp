// TASK-152: the co-op line's part of the in-game menu (moved out of ui/menu.cpp, which calls these at its hook points,
// line_hooks.h; runtime/coop_off.c answers for them in a build without co-op): the character row of the Game
// modifications tab, the name tags over the other players, what characters say to them, the video one of them watches and
// the black of a respawn.
#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_vulkan.h"
#include "ui/option_rows.h"

extern "C" {
#include "cfg.h"
#include "coop_pip.h"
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

static ImU32 tone(ImU32 c, float a) {   // a colour, a times as opaque
    float k = (float)(c >> IM_COL32_A_SHIFT & 255) * (a < 0 ? 0 : a > 1 ? 1 : a) + 0.5f;
    return (c & ~IM_COL32_A_MASK) | (ImU32)k << IM_COL32_A_SHIFT;
}
// A soft shadow under a rounded card: a few larger and larger faint ones.
static void soft_shadow(ImDrawList *dl, ImVec2 tl, ImVec2 br, float round, float size, float a) {
    for (int i = 4; i >= 1; i--) {
        float g = size * (float)i / 4;
        dl->AddRectFilled(ImVec2(tl.x - g, tl.y - g * 0.5f), ImVec2(br.x + g, br.y + g * 1.3f), IM_COL32(0, 0, 0, (int)(26 * a)), round + g);
    }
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
    opt_toggle("TOTK_COOP_CUTSCENE_PIP", UI_MENU_COOP_PIP, UI_MENU_COOP_PIP_DESC);
    opt_toggle("TOTK_COOP_DIALOGUE_SYNC", UI_MENU_COOP_DIALOGUE, UI_MENU_COOP_DIALOGUE_DESC);
    opt_slider("TOTK_COOP_MENU_TIMEOUT", UI_MENU_COOP_MENU_TIMEOUT, 0, 60, UI_MENU_COOP_MENU_TIMEOUT_DESC, 1, "%g");
    {
        static const char *const bvals[] = {"player", "shared"};
        const char *bnames[] = {menu_text(UI_MENU_COOP_BATTERY_PLAYER), menu_text(UI_MENU_COOP_BATTERY_SHARED)};
        opt_choice_list("TOTK_COOP_BATTERY_MODE", UI_MENU_COOP_BATTERY_MODE, bvals, bnames, 2, UI_MENU_COOP_BATTERY_MODE_DESC);
    }
    opt_toggle("TOTK_COOP_ULTRAHAND_BEAM", UI_MENU_COOP_ULTRAHAND_BEAM, UI_MENU_COOP_ULTRAHAND_BEAM_DESC);
}

// Name tags over the other co-op players (coop_player.c): the name and how far, over the head; faint behind the scene.
// vis: the depth test of each tag's point (gfx_occlusion: 0 hidden).
static void coop_tags_draw(uint32_t width, uint32_t height, float scale, const CoopTag *tags, int n, const float *vis) {
    ImDrawList *dl = ImGui::GetBackgroundDrawList();   // under the menu's own windows
    ImFont *font = ImGui::GetFont();
    float W = (float)width, H = (float)height, fs = ImGui::GetFontSize() * 0.8f;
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

// ---- what a character says to another player (coop_dialogue.c), over the character's head
#define TALK_HEAD_M 2.25f
#define TALK_FADE_FROM_M 22.0f
static const ImU32 kCard = IM_COL32(15, 20, 18, 215), kEdge = IM_COL32(225, 210, 165, 190), kGold = IM_COL32(234, 217, 164, 255),
                   kCream = IM_COL32(246, 242, 232, 255);

// The text without the characters the overlay's font has no picture of (a game in another script, a music note); 0 when
// they are more than a few, and what is left would not be what was said.
static int drawable(ImFont *font, const char *in, char *out, size_t cap) {
    size_t n = 0;
    int kept = 0, lost = 0;
    for (const char *p = in, *end = in + strlen(in); p < end;) {
        unsigned int c = 0;
        int k = ImTextCharFromUtf8(&c, p, end);
        if (k <= 0) break;
        if (c == '\n' || c == ' ' || (c <= IM_UNICODE_CODEPOINT_MAX && font->FindGlyphNoFallback((ImWchar)c))) {
            if (n + (size_t)k >= cap) break;
            memcpy(out + n, p, (size_t)k);
            n += (size_t)k;
            if (c > ' ') kept++;
        } else lost++;
        p += k;
    }
    out[n] = 0;
    return kept && lost * 8 <= kept;
}

static void coop_talk_draw(uint32_t width, uint32_t height, float scale, const CoopTalkBox *b, float vis) {
    static struct { int on; unsigned seq; float font, at[3], vis; char said[768], who[64], text[768]; } keep[COOP_PLAYERS];   // the words as they can be drawn
    __typeof__(*keep) &k = keep[b->id];
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    ImFont *font = ImGui::GetFont();
    float W = (float)width, H = (float)height, dt = ImGui::GetIO().DeltaTime;
    if (!k.on || k.seq != b->seq || k.font != font->FontSize || strcmp(k.said, b->text)) {
        if (!k.on || k.seq != b->seq) k.vis = 1;
        if (!k.on) memcpy(k.at, b->at, sizeof k.at);
        k.on = 1, k.seq = b->seq, k.font = font->FontSize;
        memcpy(k.said, b->text, sizeof k.said);
        if (!drawable(font, b->who, k.who, sizeof k.who)) k.who[0] = 0;
        if (!drawable(font, b->text, k.text, sizeof k.text)) snprintf(k.text, sizeof k.text, "%s", menu_text(UI_COOP_TALKING));
    }
    float gap = 0, step = ImMin(1.0f, dt * 10);
    for (int i = 0; i < 3; i++) gap += (b->at[i] - k.at[i]) * (b->at[i] - k.at[i]);
    for (int i = 0; i < 3; i++) k.at[i] = gap > 9 ? b->at[i] : k.at[i] + (b->at[i] - k.at[i]) * step;   // the lines come every 0.3 m
    k.vis += ((vis == 0 ? 0.55f : 1.0f) - k.vis) * step;
    float head[3] = {k.at[0], k.at[1] + TALK_HEAD_M, k.at[2]}, h[2];
    if (!gfx_world_to_screen(head, h, NULL) || h[0] < 0 || h[0] > 1 || h[1] < 0 || h[1] > 1) return;
    float far = (COOP_TALK_FAR_M - b->dist) / (COOP_TALK_FAR_M - TALK_FADE_FROM_M), a = ImClamp(b->alpha, 0.0f, 1.0f) * ImClamp(far, 0.0f, 1.0f) * k.vis;
    if (a <= 0.01f) return;
    float near = ImClamp(1 - (b->dist - 4) / (COOP_TALK_FAR_M - 4), 0.0f, 1.0f), z = 0.75f + 0.30f * near;
    float fs = ImGui::GetFontSize() * 0.74f * z, u = scale * z, pad_x = 16 * u, pad_y = 11 * u, tip = 13 * u, round = 9 * u;
    float wrap = ImMin(470 * u, W * 0.44f);
    ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, wrap, k.text), ns(0, 0);
    if (ts.y > H * 0.4f) ts.y = H * 0.4f;
    if (k.who[0]) ns = font->CalcTextSizeA(fs * 0.92f, FLT_MAX, 0, k.who);
    ns.x = ImMin(ns.x, wrap);
    ImVec2 size(ImMax(ImMax(ts.x, ns.x + 14 * u) + 2 * pad_x, 64 * u), ts.y + 2 * pad_y);
    float plate = k.who[0] ? ns.y + 6 * u : 0, m = 12 * scale;
    // over the head, and wholly on the screen: at an edge the box stays and only its pointer follows the character
    ImVec2 at(h[0] * W, h[1] * H), tl(at.x - size.x * 0.5f, at.y - tip - size.y);
    tl.x = ImClamp(tl.x, m, ImMax(m, W - m - size.x));
    tl.y = ImClamp(tl.y, m + plate * 0.6f, ImMax(m + plate * 0.6f, H - m - size.y));
    ImVec2 br(tl.x + size.x, tl.y + size.y);
    a *= ImMin(1.0f, b->alpha + 0.2f);
    tl.y += (1 - ImClamp(b->alpha, 0.0f, 1.0f)) * 6 * u, br.y += (1 - ImClamp(b->alpha, 0.0f, 1.0f)) * 6 * u;   // rises a little as it appears
    soft_shadow(dl, tl, br, round, 12 * u, a);
    dl->AddRectFilled(tl, br, tone(kCard, a), round);
    dl->AddRect(tl, br, tone(kEdge, a), round, 0, ImMax(1.0f, 1.1f * scale));
    if (at.y > br.y + 4 * u) {   // the pointer: its base covers the border, its two sides carry it on
        float x = ImClamp(at.x, tl.x + round + 9 * u, br.x - round - 9 * u), y = ImMin(at.y, br.y + tip);
        ImVec2 p0(x - 9 * u, br.y - 0.5f), p1(x + 9 * u, br.y - 0.5f), p2(ImClamp(at.x, x - 14 * u, x + 14 * u), y);
        dl->AddLine(ImVec2(p0.x + 1, br.y - 0.5f), ImVec2(p1.x - 1, br.y - 0.5f), tone(IM_COL32(15, 20, 18, 255), a), 2 * scale);
        dl->AddTriangleFilled(p0, p1, p2, tone(kCard, a));
        dl->AddLine(p0, p2, tone(kEdge, a), ImMax(1.0f, 1.1f * scale));
        dl->AddLine(p2, p1, tone(kEdge, a), ImMax(1.0f, 1.1f * scale));
    }
    ImVec4 clip(tl.x, tl.y, br.x, br.y);
    dl->AddText(font, fs, ImVec2(tl.x + pad_x, tl.y + pad_y + (k.who[0] ? 3 * u : 0)), tone(kCream, a), k.text, NULL, wrap, &clip);
    if (k.who[0]) {
        ImVec2 nt(tl.x + 12 * u, tl.y - plate * 0.62f), nb(nt.x + ns.x + 18 * u, nt.y + plate);
        dl->AddRectFilled(nt, nb, tone(IM_COL32(24, 33, 28, 245), a), 5 * u);
        dl->AddRect(nt, nb, tone(kEdge, a * 0.8f), 5 * u, 0, ImMax(1.0f, scale));
        ImVec4 nc(nt.x, nt.y, nb.x, nb.y);
        dl->AddText(font, fs * 0.92f, ImVec2(nt.x + 9 * u, nt.y + 3 * u), tone(kGold, a), k.who, NULL, 0, &nc);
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

// ---- the pre-rendered video another player watches (coop_pip.c), small at the top right
static VkDescriptorSet pip_tex;   // coop_pip_vk.c's image as the overlay's back end draws it
static int pip_idle;              // presented frames without the window

extern "C" void coop_menu_overlay_down(void) {
    if (pip_tex) ImGui_ImplVulkan_RemoveTexture(pip_tex);
    pip_tex = VK_NULL_HANDLE;
    coop_pip_vk_down();
}

// A corner of the window's frame: two short strokes. x, y: 1 or -1, the way into the window.
static void pip_corner(ImDrawList *dl, ImVec2 c, float x, float y, float len, float thick, ImU32 col) {
    dl->AddLine(c, ImVec2(c.x + x * len, c.y), col, thick);
    dl->AddLine(c, ImVec2(c.x, c.y + y * len), col, thick);
}

static void coop_pip_draw(uint32_t width, uint32_t height, float scale, const PipView *v) {
    if (!pip_tex) {
        VkSampler smp;
        VkImageView view = coop_pip_vk_up(&smp);
        if (!view) return;
        pip_tex = ImGui_ImplVulkan_AddTexture(smp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (!pip_tex) return;
    }
    float r[4] = {0, 0, 1, 1};
    gfx_shown_rect(r);   // the game's picture, without the bars beside it
    const float W = (float)width, H = (float)height, gx = r[0] * W, gy = r[1] * H, gw = r[2] * W, gh = r[3] * H;
    float w = gw * 0.24f, most = gw * 0.45f, m = 32 * scale, bar = 38 * scale, card = v->look.card;
    w = w < 320 * scale ? 320 * scale : w > 480 * scale ? 480 * scale : w;   // 320..480 at 1080 lines
    if (w > most) w = most;   // a narrow window
    float h = w * 9 / 16, top = m + (strcmp(cfg_value("TOTK_PERF_OVERLAY"), "off") ? 40 * scale : 0);   // under the frame rate
    // Growing, the picture goes from its corner to the whole of the game's; the frame and the bar stay behind and fade
    float k = v->look.grow, x0 = gx + gw - m - w, y0 = gy + top;
    float fw = gw * 9 > gh * 16 ? gh * 16 / 9 : gw, fh = fw * 9 / 16;   // a wider or taller picture has the video in its middle
    ImVec2 a(x0 + (gx + (gw - fw) / 2 - x0) * k, y0 + (gy + (gh - fh) / 2 - y0) * k);
    ImVec2 b(a.x + w + (fw - w) * k, a.y + h + (fh - h) * k);
    float round = 9 * scale * (1 - k);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 end(b.x, b.y + bar);
    if (card > 0) {
        soft_shadow(dl, a, end, round, 13 * scale, card);
        dl->AddRectFilled(a, end, tone(IM_COL32(13, 21, 18, 235), card), round);
    }
    dl->AddImageRounded((ImTextureID)pip_tex, a, b, ImVec2(0, 0), ImVec2(1, 1), tone(IM_COL32_WHITE, v->look.picture), round,
                        ImDrawFlags_RoundCornersTop);
    if (card <= 0) return;
    // how far the video is: a gold line between the picture and the name
    float line = 2 * scale;
    dl->AddRectFilled(ImVec2(a.x, b.y), ImVec2(b.x, b.y + line), tone(IM_COL32(234, 217, 164, 45), card));
    if (v->progress > 0) dl->AddRectFilled(ImVec2(a.x, b.y), ImVec2(a.x + (b.x - a.x) * v->progress, b.y + line), tone(IM_COL32(216, 184, 106, 255), card));
    // the name, and what they do
    ImFont *font = ImGui::GetFont();
    float fs = ImGui::GetFontSize() * 0.76f, small = ImGui::GetFontSize() * 0.62f, pad = 13 * scale;
    const char *what = menu_text(UI_COOP_WATCHING);
    char who[64];
    if (!drawable(font, v->who, who, sizeof who)) who[0] = 0;
    float mid = b.y + line + (bar - line) * 0.5f, right = b.x - pad, tw = font->CalcTextSizeA(small, FLT_MAX, 0, what).x;
    float at = *who ? right - tw : a.x + pad + 12 * scale;
    dl->AddCircleFilled(ImVec2(a.x + pad + 2 * scale, mid), 3.2f * scale, tone(IM_COL32(98, 214, 190, 255), card), 12);
    if (*who) {
        ImVec4 clip(a.x, b.y, at - 10 * scale, end.y);
        dl->AddText(font, fs, ImVec2(a.x + pad + 12 * scale, mid - fs * 0.5f), tone(IM_COL32(246, 242, 232, 255), card), who, NULL, 0, &clip);
    }
    dl->AddText(font, small, ImVec2(at, mid - small * 0.5f), tone(IM_COL32(222, 208, 170, 215), card), what);
    // the frame, and the corners in the Purah Pad's teal and cream
    dl->AddRect(a, end, tone(IM_COL32(216, 184, 106, 215), card), round, 0, 1.5f * scale);
    float o = 5 * scale, len = 15 * scale, th = 1.6f * scale;
    ImU32 teal = tone(IM_COL32(98, 214, 190, 190), card), cream = tone(IM_COL32(246, 238, 214, 170), card);
    pip_corner(dl, ImVec2(a.x - o, a.y - o), 1, 1, len, th, teal);
    pip_corner(dl, ImVec2(end.x + o, a.y - o), -1, 1, len, th, cream);
    pip_corner(dl, ImVec2(a.x - o, end.y + o), 1, -1, len, th, cream);
    pip_corner(dl, ImVec2(end.x + o, end.y + o), -1, -1, len, th, teal);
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
static CoopTalkBox talks[COOP_PLAYERS];
static int ntalks;
static PipView pip;
static int has_pip;

extern "C" int coop_menu_overlay_begin(void) {
    ntags = coop_player_tags(tags, COOP_PLAYERS);
    fade = coop_fade();
    has_cs_hud = coop_cutscene_hud_state(&cs_hud);
    close_left = coop_menu_countdown(&close_total);
    ntalks = coop_dialogue_boxes(talks, COOP_PLAYERS);
    has_pip = coop_pip_frame(&pip);
    if (has_pip && !cs_hud.active && cs_hud.remote_pid == pip.id) has_cs_hud = 0;   // the window says it better
    // Freed some seconds after the last use: more presents than can still be under way
    pip_idle = has_pip ? 0 : pip_idle + 1;
    if (pip_idle == 240 && pip_tex) coop_menu_overlay_down();
    return ntags || ntalks || has_pip || has_cs_hud || close_left >= 0 || !(fade <= 0);
}

extern "C" void coop_menu_overlay_draw(uint32_t width, uint32_t height, float scale, const char **shot) {
    float vis[2 * COOP_PLAYERS];
    if (ntags || ntalks) {   // the depth test keeps one list of points a frame: the tags', then the talkers'
        float pts[2 * COOP_PLAYERS][3];
        for (int i = 0; i < ntags; i++) pts[i][0] = tags[i].feet[0], pts[i][1] = tags[i].feet[1] + 1.6f, pts[i][2] = tags[i].feet[2];
        for (int i = 0; i < ntalks; i++) pts[ntags + i][0] = talks[i].at[0], pts[ntags + i][1] = talks[i].at[1] + 1.4f, pts[ntags + i][2] = talks[i].at[2];
        gfx_occlusion(pts, ntags + ntalks, vis);
    }
    for (int near = 0, done = 0; near < ntalks; near++) {   // the farthest first
        int best = -1;
        for (int i = 0; i < ntalks; i++)
            if (!(done >> i & 1) && (best < 0 || talks[i].dist > talks[best].dist)) best = i;
        done |= 1 << best;
        coop_talk_draw(width, height, scale, &talks[best], vis[ntags + best]);
    }
    if (ntags) {
        coop_ultrahand_draw(width, height, scale, tags, ntags);
        coop_tags_draw(width, height, scale, tags, ntags, vis);
        // test switch TOTK_COOP_SHOT=<dir>: the window's picture with the tags, every 600 frames they show
        static int shown;
        const char *dir = cfg_get("TOTK_COOP_SHOT");
        static char path[512];
        if (dir && *dir && ++shown % 600 == 0) {
            snprintf(path, sizeof path, "%s/tags-%d.png", dir, shown);
            *shot = path;
        }
    }
    if (has_pip) coop_pip_draw(width, height, scale, &pip);   // under the vote pill: that belongs to this game's own video
    if (has_cs_hud) coop_cutscene_hud_draw(width, height, scale, &cs_hud);
    if (close_left >= 0) coop_countdown_draw(width, height, scale, close_left, close_total);
    if (fade > 0)   // a fallen Link being put back (coop.c respawn_tick): black over everything
        ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)width, (float)height),
                                                      IM_COL32(0, 0, 0, (int)(fade * 255 + 0.5f)));
}
