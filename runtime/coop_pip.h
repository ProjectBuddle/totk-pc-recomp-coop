// The small window with the pre-rendered video another player watches (coop_pip.c, coop_pip_vk.c, ui/coop_menu.cpp).
// Only the file's name and a position travel ("e m", coop_cutscene.c): this game plays its own copy, small and silent.
//
// This header holds what needs no game, no file and no graphics card: which video to show and when the window comes and
// goes (pip_step), how the player keeps up with the other game (pip_sync), and the picture made small (pip_shrink).
// tests/coop_units.c tests them.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

enum {
    PIP_W = 640, PIP_H = 360,            // the picture kept: enough for a quarter of a 1440p window
    PIP_FADE_MS = 250, PIP_EXPAND_MS = 350,
    PIP_DRIFT_MS = 750,                  // farther from the other game than this: seek
};

typedef struct { int id; char name[64]; int64_t pts_ms; uint64_t since_ms; } PipWatch;   // player id watches this video

// HIDDEN with a name: that video is being got ready. EXPANDING: this game plays it now, the window grows into it.
enum { PIP_HIDDEN, PIP_FADE_IN, PIP_SHOWN, PIP_EXPANDING, PIP_FADE_OUT };
typedef struct {
    int state, id;
    char name[64];          // "" when there is nothing to play
    int64_t pts_ms;         // where the other game is
    uint64_t at_ms;         // the state began
    float from;             // how visible the window was then
} Pip;

typedef struct {
    float card;             // the frame, the name and the shadow, 0..1
    float picture;          // the video, 0..1
    float grow;             // 0 in its corner .. 1 the whole picture of the game
} PipLook;

#ifndef __cplusplus   // (ui/coop_menu.cpp only draws)
static inline float pip_part(uint64_t from, uint64_t now, float ms) {
    float t = now > from ? (float)(now - from) / ms : 0;
    return t > 1 ? 1 : t;
}
static inline PipLook pip_look(const Pip *p, uint64_t now) {
    float t = pip_part(p->at_ms, now, p->state == PIP_EXPANDING ? PIP_EXPAND_MS : PIP_FADE_MS);
    switch (p->state) {
    case PIP_FADE_IN: return (PipLook){t, t, 0};
    case PIP_SHOWN: return (PipLook){1, 1, 0};
    case PIP_FADE_OUT: return (PipLook){p->from * (1 - t), p->from * (1 - t), 0};
    case PIP_EXPANDING: {
        float card = 1 - t / 0.4f, picture = (1 - t) / 0.25f, left = 1 - t;
        return (PipLook){p->from * (card < 0 ? 0 : card), p->from * (picture > 1 ? 1 : picture), 1 - left * left * left};
    }
    }
    return (PipLook){0, 0, 0};
}

// One frame. w: the n videos others watch now; mine: the video this game plays, "" none; ready: the video the player has
// a picture of, "" none.
static inline void pip_step(Pip *p, const PipWatch *w, int n, const char *mine, const char *ready, uint64_t now) {
    const PipWatch *v = NULL, *newest = NULL;
    for (int i = 0; i < n; i++) {
        if (!newest || w[i].since_ms > newest->since_ms) newest = &w[i];
        // The one it began with; when that player stops, another who watches the same video
        if (*p->name && !strcmp(w[i].name, p->name) && (!v || (v->id != p->id && w[i].since_ms > v->since_ms) || w[i].id == p->id))
            v = &w[i];
    }
    int same = *mine && !strcmp(mine, p->name);
    if (v) p->id = v->id, p->pts_ms = v->pts_ms;
    int next = p->state;
    switch (p->state) {
    case PIP_HIDDEN:
        if (*mine) v = NULL;
        else if (!v) v = newest;
        if (!v) { p->name[0] = 0; return; }
        if (strcmp(p->name, v->name)) memcpy(p->name, v->name, sizeof p->name);
        p->id = v->id, p->pts_ms = v->pts_ms;
        if (!strcmp(ready, p->name)) next = PIP_FADE_IN;
        break;
    case PIP_FADE_IN:
    case PIP_SHOWN:
        if (same) next = PIP_EXPANDING;
        else if (*mine || !v) next = PIP_FADE_OUT;
        else if (p->state == PIP_FADE_IN && now - p->at_ms >= PIP_FADE_MS) next = PIP_SHOWN;
        break;
    case PIP_EXPANDING:
    case PIP_FADE_OUT:
        if (now - p->at_ms < (p->state == PIP_EXPANDING ? PIP_EXPAND_MS : PIP_FADE_MS)) return;
        next = PIP_HIDDEN;
        p->name[0] = 0;
        break;
    }
    if (next == p->state) return;
    p->from = pip_look(p, now).card;
    p->state = next;
    p->at_ms = now;
}

// What the player does next, times in microseconds: at, the last frame played (less than 0 none yet); want, where the
// other game is; point, the last place before want a seek can go to (less than 0 not known).
enum { PIP_WAIT, PIP_PLAY, PIP_SEEK };
static inline int pip_sync(int64_t at, int64_t want, int64_t point) {
    if (at < 0) return PIP_SEEK;
    if (want - at > PIP_DRIFT_MS * 1000) return point > at ? PIP_SEEK : PIP_PLAY;   // no nearer place: catch up
    if (at - want > PIP_DRIFT_MS * 1000) return PIP_SEEK;
    return at <= want ? PIP_PLAY : PIP_WAIT;
}

// A w x h picture (8 bits, 4:2:0, BT.709 in its limited range, as the game's videos are) as a PIP_W x PIP_H RGBA one:
// each pixel the mean of those it stands for.
static inline uint8_t pip_byte(int v) { v >>= 16; return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline void pip_shrink(uint8_t *out, const uint8_t *const plane[3], const int stride[3], int w, int h) {
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    for (int y = 0; y < PIP_H; y++) {
        int y0 = y * h / PIP_H, y1 = (y + 1) * h / PIP_H, v0 = y * ch / PIP_H, v1 = (y + 1) * ch / PIP_H;
        y1 += y1 == y0, v1 += v1 == v0;
        for (int x = 0; x < PIP_W; x++) {
            int x0 = x * w / PIP_W, x1 = (x + 1) * w / PIP_W, u0 = x * cw / PIP_W, u1 = (x + 1) * cw / PIP_W;
            x1 += x1 == x0, u1 += u1 == u0;
            int sum = 0, cb = 0, cr = 0, n = (x1 - x0) * (y1 - y0), m = (u1 - u0) * (v1 - v0);
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++) sum += plane[0][j * stride[0] + i];
            for (int j = v0; j < v1; j++)
                for (int i = u0; i < u1; i++) cb += plane[1][j * stride[1] + i], cr += plane[2][j * stride[2] + i];
            int l = 76309 * (sum - 16 * n) / n + 32768;     // 1.164, in 16.16
            cb -= 128 * m, cr -= 128 * m;
            *out++ = pip_byte(l + 117489 * cr / m);                       // 1.793
            *out++ = pip_byte(l - 13975 * cb / m - 34925 * cr / m);       // 0.213, 0.533
            *out++ = pip_byte(l + 138438 * cb / m);                       // 2.112
            *out++ = 255;
        }
    }
}

#endif

// ---- coop_pip.c: the player, a thread of its own while there is something to play
typedef struct {
    PipLook look;
    int id;                 // the player who watches
    char who[32];           // their name, "" not known
    float progress;         // 0..1 through the video, less than 0 not known
} PipView;
int coop_pip_frame(PipView *v);           // each presented frame (present thread): 1 while the window is to be drawn
int coop_pip_picture(uint32_t *seen, void *to);   // the picture (PIP_W x PIP_H RGBA) when it is another than *seen: 1

// ---- coop_pip_vk.c: its texture (present thread; Vulkan's own types only where vk.h is known)
#ifdef VK_VERSION_1_0
VkImageView coop_pip_vk_up(VkSampler *sampler);   // made at the first call; VK_NULL_HANDLE when it cannot be
#endif
void coop_pip_vk_down(void);              // freed: nothing the device still runs may use it

int gfx_shown_rect(float r[4]);           // coop_view.c: where the game's picture is in the window: x, y, w, h, each 0..1
