// Matroska/WebM reader (webm.h). It walks the elements in file order, entering the master elements on the way to the
// frames and passing over the rest, so a cluster or a segment of unknown size needs no special care. The index (Cues)
// usually lies at the end of the file: the SeekHead at the start says where.
#include "webm.h"

#include <stdlib.h>
#include <string.h>

enum {
    ID_SEGMENT = 0x18538067, ID_INFO = 0x1549A966, ID_TRACKS = 0x1654AE6B, ID_TRACK = 0xAE, ID_VIDEO = 0xE0,
    ID_CLUSTER = 0x1F43B675, ID_GROUP = 0xA0, ID_BLOCK = 0xA1, ID_SIMPLE = 0xA3, ID_TIME = 0xE7,
    ID_SCALE = 0x2AD7B1, ID_DURATION = 0x4489, ID_NUMBER = 0xD7, ID_CODEC = 0x86, ID_WIDTH = 0xB0, ID_HEIGHT = 0xBA,
    ID_SEEKHEAD = 0x114D9B74, ID_SEEK = 0x4DBB, ID_SEEKID = 0x53AB, ID_SEEKPOS = 0x53AC,
    ID_CUES = 0x1C53BB6B, ID_POINT = 0xBB, ID_CUETIME = 0xB3, ID_POSITIONS = 0xB7, ID_CUETRACK = 0xF7, ID_CUECLUSTER = 0xF1,
    HEAD_ELEMENTS = 4096,          // more than any real header has before its first cluster
    CUES_BYTES = 1 << 20,          // the largest index read
    FRAME_BYTES = 64 << 20,        // no frame is larger
    SIDE_MAX = 16384,              // the largest picture side
};

typedef struct { uint64_t id, size, body; int unknown; } Element;

// EBML variable-length integer: an element ID keeps its length marker, a size drops it (all ones = unknown size). Its
// length, 0 when it does not fit in n bytes.
static int vint(const uint8_t *p, uint64_t n, int id, uint64_t *v, int *unknown) {
    int len = 1;
    uint8_t mask = 0x80;
    if (!n) return 0;
    while (len <= 8 && !(p[0] & mask)) mask >>= 1, len++;
    if (len > 8 || (uint64_t)len > n) return 0;
    uint64_t x = id ? p[0] : (uint64_t)(p[0] & (mask - 1));
    for (int i = 1; i < len; i++) x = x << 8 | p[i];
    *v = x;
    if (unknown) *unknown = !id && x == (1ull << (7 * len)) - 1;
    return len;
}
static uint64_t be_uint(const uint8_t *p, uint64_t n) {
    uint64_t x = 0;
    for (uint64_t i = 0; i < n && i < 8; i++) x = x << 8 | p[i];
    return x;
}

static int fail(Webm *w, const char *why) {
    if (!w->err) w->err = why;
    return 0;
}

// Up to n (at most 64) bytes at off, *got of them there: only the file's end cuts them short. NULL on a read error.
static const uint8_t *peek(Webm *w, uint64_t off, uint32_t n, uint32_t *got) {
    if (off < w->buf_off || off + n > w->buf_off + w->buf_n) {
        uint64_t left = off < w->size ? w->size - off : 0;
        uint32_t want = left < sizeof w->buf ? (uint32_t)left : (uint32_t)sizeof w->buf;
        w->buf_n = 0;
        if (want && w->read(w->ctx, w->buf, want, off) != (int64_t)want) return fail(w, "cannot be read"), NULL;
        w->buf_off = off;
        w->buf_n = want;
    }
    uint64_t there = w->buf_off + w->buf_n - off;
    *got = there < n ? (uint32_t)there : n;
    return w->buf + (off - w->buf_off);
}

static int element(Webm *w, uint64_t at, Element *e) {
    uint32_t n;
    const uint8_t *p = peek(w, at, 16, &n);
    if (!p) return 0;
    int il = vint(p, n, 1, &e->id, NULL), sl = il ? vint(p + il, n - (uint32_t)il, 0, &e->size, &e->unknown) : 0;
    if (!sl) return fail(w, "bad element header");
    e->body = at + (uint64_t)il + (uint64_t)sl;
    return 1;
}
static int fits(Webm *w, const Element *e) {
    if (e->unknown || e->size > w->size - e->body) return fail(w, "element past the end of the file");
    return 1;
}
static int number(Webm *w, const Element *e, uint64_t *v) {
    uint32_t n;
    if (e->size > 8) return fail(w, "bad number");
    const uint8_t *p = peek(w, e->body, 8, &n);
    if (!p || n < e->size) return fail(w, "bad number");
    *v = be_uint(p, e->size);
    return 1;
}
static int in_us(const Webm *w, uint64_t ticks, int64_t *us) {
    if (ticks > (uint64_t)INT64_MAX / w->scale) return 0;
    *us = (int64_t)(ticks * w->scale / 1000);
    return 1;
}

// ---- the index
// The next element of the bytes [*p, end) in memory: 0 at the end or when it is bad.
static int sub(const uint8_t **p, const uint8_t *end, uint64_t *id, const uint8_t **body, uint64_t *n) {
    int unknown = 0, il = vint(*p, (uint64_t)(end - *p), 1, id, NULL);
    int sl = il ? vint(*p + il, (uint64_t)(end - *p - il), 0, n, &unknown) : 0;
    if (!sl || unknown || *n > (uint64_t)(end - *p - il - sl)) return 0;
    *body = *p + il + sl;
    *p = *body + *n;
    return 1;
}

// A file whose index is missing or bad still plays: it is only slower to seek in.
static void read_cues(Webm *w, uint64_t at) {
    Element e;
    if (!element(w, at, &e) || e.id != ID_CUES || !fits(w, &e) || !e.size || e.size > CUES_BYTES) { w->err = NULL; return; }
    uint8_t *d = malloc(e.size);
    if (!d || w->read(w->ctx, d, (uint32_t)e.size, e.body) != (int64_t)e.size) { free(d); return; }
    const uint8_t *p = d, *end = d + e.size, *b, *q, *r;
    uint64_t id, n, m, k;
    int cap = 0;
    while (sub(&p, end, &id, &b, &n)) {
        if (id != ID_POINT) continue;
        uint64_t time = UINT64_MAX, off = UINT64_MAX;
        for (const uint8_t *e1 = b + n; sub(&b, e1, &id, &q, &m);) {
            if (id == ID_CUETIME) time = be_uint(q, m);
            if (id != ID_POSITIONS) continue;
            uint64_t track = w->track, c = UINT64_MAX;
            for (const uint8_t *e2 = q + m; sub(&q, e2, &id, &r, &k);) {
                if (id == ID_CUETRACK) track = be_uint(r, k);
                if (id == ID_CUECLUSTER) c = be_uint(r, k);
            }
            if (track == w->track) off = c;
        }
        int64_t us;
        if (off >= w->size - w->segment || time == UINT64_MAX || !in_us(w, time, &us)) continue;
        if (w->ncue == cap) {
            WebmCue *more = realloc(w->cue, (size_t)(cap = cap ? 2 * cap : 64) * sizeof *more);
            if (!more) break;
            w->cue = more;
        }
        w->cue[w->ncue++] = (WebmCue){us, w->segment + off};
    }
    free(d);
}

// ---- the file
int webm_open(Webm *w, WebmRead read, void *ctx, uint64_t size) {
    memset(w, 0, sizeof *w);
    w->read = read;
    w->ctx = ctx;
    w->size = size;
    w->scale = 1000000;
    w->from = INT64_MIN;
    uint64_t number_now = 0, seek_id = 0, cues = UINT64_MAX, dur_bits = 0, v;
    int have_track = 0, dur_size = 0;
    for (int i = 0; w->pos < size; i++) {
        Element e;
        if (i == HEAD_ELEMENTS) return fail(w, "no video in it");
        if (!element(w, w->pos, &e)) return 0;
        if (e.id == ID_CLUSTER) break;
        switch (e.id) {
        case ID_SEGMENT: w->segment = e.body; __attribute__((fallthrough));
        case ID_INFO: case ID_TRACKS: case ID_TRACK: case ID_VIDEO: case ID_SEEKHEAD: case ID_SEEK: w->pos = e.body; continue;
        }
        if (!fits(w, &e)) return 0;
        w->pos = e.body + e.size;
        switch (e.id) {
        case ID_SCALE: case ID_NUMBER: case ID_WIDTH: case ID_HEIGHT: case ID_SEEKID: case ID_SEEKPOS: case ID_DURATION:
            if (!number(w, &e, &v)) return 0;
        }
        switch (e.id) {
        case ID_SCALE:                                   // nanoseconds a tick
            if (!v || v > 1000000000) return fail(w, "bad time scale");
            w->scale = v;
            break;
        case ID_DURATION: dur_bits = v, dur_size = (int)e.size; break;
        case ID_NUMBER: number_now = v; break;
        case ID_WIDTH: if (!w->w) w->w = v <= SIDE_MAX ? (int)v : 0; break;
        case ID_HEIGHT: if (!w->h) w->h = v <= SIDE_MAX ? (int)v : 0; break;
        case ID_SEEKID: seek_id = v; break;
        case ID_SEEKPOS: if (seek_id == ID_CUES && w->segment && v < size - w->segment) cues = w->segment + v; break;
        case ID_CODEC: {
            uint32_t n;
            const uint8_t *p = peek(w, e.body, sizeof w->codec, &n);
            if (!p) return 0;
            if (have_track || e.size < 2 || e.size >= sizeof w->codec || n < e.size || memcmp(p, "V_", 2)) break;
            memcpy(w->codec, p, e.size);
            w->codec[e.size] = 0;
            w->track = number_now;
            have_track = 1;
            break;
        }
        }
    }
    if (!have_track || !w->w || !w->h || w->pos >= size) return fail(w, "no video in it");
    w->first = w->pos;
    double ticks = 0;
    if (dur_size == 4) { uint32_t b = (uint32_t)dur_bits; float f; memcpy(&f, &b, 4); ticks = f; }
    if (dur_size == 8) memcpy(&ticks, &dur_bits, 8);
    if (ticks > 0 && ticks * (double)w->scale < 9e18) w->duration = (int64_t)(ticks * (double)w->scale / 1000);
    if (cues != UINT64_MAX) read_cues(w, cues);
    return 1;
}

int webm_next(Webm *w, WebmFrame *f) {
    while (!w->err && w->pos < w->size) {
        Element e;
        uint64_t v;
        if (!element(w, w->pos, &e)) return -1;
        if (e.id == ID_CLUSTER || e.id == ID_GROUP || e.id == ID_SEGMENT) {
            w->in_cluster |= e.id == ID_CLUSTER;
            w->pos = e.body;
            continue;
        }
        if (!fits(w, &e)) return -1;
        w->pos = e.body + e.size;
        if (e.id == ID_TIME) {
            if (!number(w, &e, &v)) return -1;
            w->cluster = v;
        }
        if (e.id != ID_SIMPLE && e.id != ID_BLOCK) continue;
        uint32_t n;
        const uint8_t *p = peek(w, e.body, 16, &n);
        if (!p) return -1;
        if (n > e.size) n = (uint32_t)e.size;
        uint64_t track;
        int tl = vint(p, n, 0, &track, NULL);
        if (!w->in_cluster || !tl || n < (uint32_t)tl + 3) return fail(w, "bad block"), -1;
        if (track != w->track) continue;
        if (p[tl + 2] & 0x06) return fail(w, "laced video block"), -1;
        if (e.size > FRAME_BYTES) return fail(w, "frame too large"), -1;
        // The block's time counts from its cluster's, before it or after
        int64_t rel = (int16_t)(p[tl] << 8 | p[tl + 1]), us;
        uint64_t tc = rel < 0 && w->cluster < (uint64_t)-rel ? 0 : w->cluster + (uint64_t)rel;
        if (w->cluster > INT64_MAX || !in_us(w, tc, &us)) return fail(w, "bad time"), -1;
        if (us < w->from) continue;
        w->from = INT64_MIN;
        *f = (WebmFrame){e.body + (uint64_t)tl + 3, (uint32_t)(e.size - (uint64_t)tl - 3),
                         e.id == ID_SIMPLE && (p[tl + 2] & 0x80), us};
        return 1;
    }
    return w->err ? -1 : 0;
}

static const WebmCue *cue_before(const Webm *w, int64_t pts) {
    const WebmCue *best = NULL;
    for (int i = 0; i < w->ncue; i++)
        if (w->cue[i].pts <= pts && (!best || w->cue[i].pts > best->pts)) best = &w->cue[i];
    return best;
}
int64_t webm_seek_point(const Webm *w, int64_t pts) {
    const WebmCue *c = cue_before(w, pts);
    return c ? c->pts : -1;
}

int webm_seek(Webm *w, int64_t pts) {
    const WebmCue *c = cue_before(w, pts);
    uint64_t at = w->first;
    Element e;
    if (w->err) return 0;
    if (c && element(w, c->cluster, &e) && e.id == ID_CLUSTER) at = c->cluster;
    else {   // cluster by cluster: a few bytes of each
        w->err = NULL;
        c = NULL;
        for (uint64_t p = w->first; p < w->size;) {
            Element t;
            uint64_t v;
            int64_t us;
            if (!element(w, p, &e) || e.unknown || !fits(w, &e)) break;
            if (e.id == ID_CLUSTER) {
                if (!e.size || !element(w, e.body, &t) || t.id != ID_TIME || !number(w, &t, &v) || !in_us(w, v, &us) || us > pts)
                    break;
                at = p;
            }
            p = e.body + e.size;
        }
        w->err = NULL;   // the frames up to the bad place still play
    }
    w->pos = at;
    w->in_cluster = 0;
    w->from = c ? c->pts : INT64_MIN;
    return 1;
}

void webm_close(Webm *w) {
    free(w->cue);
    w->cue = NULL;
    w->ncue = 0;
}
