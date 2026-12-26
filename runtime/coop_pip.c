// Plays the pre-rendered video another player watches, for the small window (coop_pip.h). This game's own copy of the
// file is read a frame at a time (webm.c, romfs_find) and decoded by libvpx on one low-priority thread, never on the
// game's or the renderer's. The thread runs only while there is a video to show, and everything it holds goes with it.
#include "coop_pip.h"

#include <stdio.h>
#include <stdlib.h>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

#include "cfg.h"
#include "coop_game.h"
#include "coop_player.h"
#include "fs.h"
#include "host.h"
#include "line_hooks.h"
#include "platform/platform.h"
#include "webm.h"

enum {
    ASKED_MS = 1000,           // no frame presented for so long (a hidden window): the player stops
    BAD_FRAMES = 60,           // in a row that do not decode: the file is given up
    REFUSED = 32,              // names remembered as not playable
    PICTURE = PIP_W * PIP_H * 4,
};

static PlatMutex g_lock = PLAT_MUTEX_INIT;   // everything below
static int g_running;
static char g_want[64];                      // the video to play, "" none
static int64_t g_want_ms;                    // where the other game was at g_want_at
static uint64_t g_want_at;
static uint8_t *g_pic[2];                    // the player writes the one that is not g_front
static int g_front;
static uint32_t g_seq;                       // counts the pictures, 0 none yet
static char g_pic_of[64];                    // the video g_front is of
static int64_t g_duration_ms;                // its length, 0 not known
static char g_refused[REFUSED][64];
static int g_nrefused;

static int refused(const char *name) {
    int no = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < g_nrefused && i < REFUSED; i++) no |= !strcmp(g_refused[i], name);
    plat_mutex_unlock(&g_lock);
    return no;
}
static void refuse(const char *name, const char *why) {
    plat_mutex_lock(&g_lock);
    int k = g_nrefused++;
    memcpy(g_refused[k % REFUSED], name, sizeof g_refused[0]);
    if (!strcmp(g_want, name)) g_want[0] = 0;
    plat_mutex_unlock(&g_lock);
    if (k < REFUSED) rt_log("coop: the video another player watches is not shown: %s: %s", name, why);
}

// ---- the player's thread
typedef struct { PlatFile *f; uint64_t base, size; } Source;
typedef struct {
    char name[64];
    Source src;
    Webm w;
    vpx_codec_ctx_t vpx;
    int open, vpx_open;
    int64_t at;                // the last frame decoded, less than 0 none since the last seek
    WebmFrame next;            // the frame after it, when have
    int have, ended, key, bad;
    uint8_t *buf;
    size_t cap;
    uint64_t drawn_ms;
} Player;

static int64_t source_read(void *ctx, void *buf, uint32_t n, uint64_t off) {
    const Source *s = ctx;
    if (off > s->size || n > s->size - off) return -1;
    return plat_file_pread(s->f, buf, n, s->base + off);
}

static void player_close(Player *p) {
    webm_close(&p->w);
    if (p->vpx_open) vpx_codec_destroy(&p->vpx);
    if (p->src.f) plat_file_close(p->src.f);
    p->src.f = NULL;
    p->open = p->vpx_open = 0;
}
// NULL, or why the file cannot be played
static const char *player_open(Player *p, const char *name) {
    char rel[96], path[2048];
    player_close(p);
    memcpy(p->name, name, sizeof p->name);
    p->at = -1;
    p->have = p->ended = p->key = p->bad = 0;
    if (!coop_movie_name_ok(name)) return "not a video's name";
    snprintf(rel, sizeof rel, "Event/Movie/%s", name);
    if (!romfs_find(rel, path, sizeof path, &p->src.base, &p->src.size)) return "this game has no such video";
    if (!(p->src.f = plat_file_open(path))) return "it cannot be opened";
    if (!webm_open(&p->w, source_read, &p->src, p->src.size)) return p->w.err;
    if (strcmp(p->w.codec, "V_VP9") || p->w.w > 4096 || p->w.h > 2304) return "not a VP9 video of a usual size";
    vpx_codec_dec_cfg_t cfg = {.threads = 1, .w = (unsigned)p->w.w, .h = (unsigned)p->w.h};
    if (vpx_codec_dec_init(&p->vpx, vpx_codec_vp9_dx(), &cfg, 0) != VPX_CODEC_OK) return "no decoder";
    p->open = p->vpx_open = 1;
    return NULL;
}

static void show(Player *p, const vpx_image_t *img) {
    if (img->fmt != VPX_IMG_FMT_I420 || !img->d_w || !img->d_h || img->d_w > 4096 || img->d_h > 4096) return;
    pip_shrink(g_pic[!g_front], (const uint8_t *const[3]){img->planes[0], img->planes[1], img->planes[2]},   // this thread alone moves g_front
               (const int[3]){img->stride[0], img->stride[1], img->stride[2]}, (int)img->d_w, (int)img->d_h);
    plat_mutex_lock(&g_lock);
    g_front = !g_front;
    if (!++g_seq) g_seq = 1;
    memcpy(g_pic_of, p->name, sizeof g_pic_of);
    g_duration_ms = p->w.duration / 1000;
    plat_mutex_unlock(&g_lock);
    p->drawn_ms = plat_now_ms();
}

// Decodes p->next; want: where the other game is. 0 when the file is given up.
static int decode_next(Player *p, int64_t want) {
    WebmFrame f = p->next;
    p->have = 0;
    if (f.size > p->cap) {
        uint8_t *b = realloc(p->buf, f.size);
        if (!b) return 0;
        p->buf = b;
        p->cap = f.size;
    }
    if (!f.size || source_read(&p->src, p->buf, f.size, f.off) != (int64_t)f.size) return 0;
    if (!p->key) {   // the first frame after a seek has to stand alone
        vpx_codec_stream_info_t si = {.sz = sizeof si};
        if (vpx_codec_peek_stream_info(vpx_codec_vp9_dx(), p->buf, f.size, &si) != VPX_CODEC_OK || !si.is_kf) return 1;
        p->key = 1;
    }
    p->at = f.pts;
    if (vpx_codec_decode(&p->vpx, p->buf, f.size, NULL, 0) != VPX_CODEC_OK) return ++p->bad < BAD_FRAMES;
    p->bad = 0;
    vpx_codec_iter_t it = NULL;
    const vpx_image_t *img, *last = NULL;
    while ((img = vpx_codec_get_frame(&p->vpx, &it))) last = img;
    // Catching up, only a frame that is still due is worth a picture; a machine that cannot keep up shows some of them
    if (last && want - f.pts <= PIP_DRIFT_MS * 1000 &&
        (f.pts + 34000 > want || plat_now_ms() - p->drawn_ms >= 66)) show(p, last);
    return 1;
}

static void player_thread(void *arg) {
    (void)arg;
    plat_thread_priority(PLAT_PRIO_LOWEST);
    static Player p;           // one at a time (g_running)
    memset(&p, 0, sizeof p);
    for (;;) {
        char name[64];
        plat_mutex_lock(&g_lock);
        uint64_t now = plat_now_ms();
        int64_t want = (g_want_ms + (int64_t)(now - g_want_at)) * 1000;
        if (!g_want[0] || now - g_want_at > ASKED_MS) {
            free(g_pic[0]), free(g_pic[1]);
            g_pic[0] = g_pic[1] = NULL;
            g_seq = 0;
            g_pic_of[0] = 0;
            player_close(&p);
            free(p.buf);
            g_running = 0;
            plat_mutex_unlock(&g_lock);
            return;
        }
        memcpy(name, g_want, sizeof name);
        plat_mutex_unlock(&g_lock);
        if (!p.open || strcmp(name, p.name)) {
            const char *why = player_open(&p, name);
            if (why) { refuse(name, why); continue; }
        }
        int64_t point = webm_seek_point(&p.w, want);
        int what = p.ended && want >= p.at && point <= p.at ? PIP_WAIT : pip_sync(p.at, want, point);
        if (what == PIP_SEEK) {
            if (p.at > want) plat_sleep_ms(50);   // a file whose times make no sense must not keep a core busy
            webm_seek(&p.w, want);
            p.have = p.ended = p.key = 0;
            p.at = point < 0 ? 0 : point;
            continue;
        }
        if (what == PIP_PLAY && !p.have) {
            int got = webm_next(&p.w, &p.next);
            if (got < 0) { refuse(name, p.w.err); continue; }
            p.have = got;
            p.ended = !got;
        }
        if (what == PIP_PLAY && p.have && p.next.pts <= want) {
            if (!decode_next(&p, want)) refuse(name, "its frames do not decode");
            continue;
        }
        int64_t left = p.have ? (p.next.pts - want) / 1000 : 30;
        plat_sleep_ms(left < 1 ? 1 : left > 30 ? 30 : (uint32_t)left);
    }
}

// ---- the present thread
static void ask(const char *name, int64_t pts_ms) {   // "" nothing
    plat_mutex_lock(&g_lock);
    memcpy(g_want, name, sizeof g_want);
    g_want_ms = pts_ms;
    g_want_at = plat_now_ms();
    int start = *name && !g_running;
    if (start) {
        for (int i = 0; i < 2; i++) if (!g_pic[i]) g_pic[i] = malloc(PICTURE);
        start = g_pic[0] && g_pic[1] && plat_thread_spawn(player_thread, NULL, "coop video", 0);
        g_running = start;
    }
    plat_mutex_unlock(&g_lock);
}

int coop_pip_frame(PipView *v) {
    static Pip p;
    PipWatch w[COOP_PLAYERS];
    char mine[64] = "", ready[64];
    int64_t at;
    int n = 0;
    uint64_t now = plat_now_ms();
    if (cfg_bool("TOTK_COOP_CUTSCENE_PIP") && !vk_xr_world())   // a window's picture: a headset shows its own
        for (int i = 0; i < COOP_PLAYERS; i++) {
            memset(&w[n], 0, sizeof w[n]);
            if (!coop_cutscene_peer_video(i, w[n].name, &w[n].pts_ms, &w[n].since_ms) || refused(w[n].name)) continue;
            w[n++].id = i;
        }
    if (!n && p.state == PIP_HIDDEN && !*p.name) return 0;   // nearly always
    if (movie_active_info(mine, &at) && !*mine) memcpy(mine, "?", 2);   // one whose name is not known: another
    plat_mutex_lock(&g_lock);
    memcpy(ready, g_pic_of, sizeof ready);
    int64_t length = g_duration_ms;
    plat_mutex_unlock(&g_lock);
    pip_step(&p, w, n, mine, ready, now);
    ask(p.name, p.pts_ms);
    if (p.state == PIP_HIDDEN) return 0;
    v->look = pip_look(&p, now);
    v->id = p.id;
    if (!coop_player_name(p.id, v->who, sizeof v->who)) v->who[0] = 0;
    v->progress = length > 0 ? (float)p.pts_ms / (float)length : -1;
    if (v->progress > 1) v->progress = 1;
    return 1;
}

int coop_pip_picture(uint32_t *seen, void *to) {
    plat_mutex_lock(&g_lock);
    int fresh = g_seq && g_seq != *seen && g_pic[g_front];
    if (fresh) {
        memcpy(to, g_pic[g_front], PICTURE);
        *seen = g_seq;
    }
    plat_mutex_unlock(&g_lock);
    return fresh;
}
