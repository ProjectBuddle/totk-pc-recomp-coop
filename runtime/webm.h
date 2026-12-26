// Reads the video frames of a Matroska/WebM file by offset, never the whole file: Event/Movie/<name>.webm for
// --probe-movie (movie_probe.c) and for the picture of another player's video (coop_pip.c). Nothing in the file is
// trusted: every size is checked against the file. tests/coop_units.c tests it on files it makes itself.
#pragma once
#include <stdint.h>

// Reads n bytes at off into buf; how many it got, or less than 0
typedef int64_t (*WebmRead)(void *ctx, void *buf, uint32_t n, uint64_t off);

typedef struct {
    uint64_t off;      // of the frame's bytes in the file
    uint32_t size;
    int key;           // marked as a key frame
    int64_t pts;       // microseconds
} WebmFrame;

typedef struct { int64_t pts; uint64_t cluster; } WebmCue;   // microseconds; the cluster's place in the file

typedef struct {
    WebmRead read;
    void *ctx;
    uint64_t size;                // of the file
    int w, h;
    char codec[32];               // "V_VP9"
    int64_t duration;             // microseconds, 0 when the file does not say
    const char *err;              // what was wrong with the file, NULL when nothing
    // where it reads
    uint64_t scale, track, segment, first, pos, cluster;
    int in_cluster;
    int64_t from;                 // frames before this one are passed over (after a seek)
    WebmCue *cue;
    int ncue;
    uint64_t buf_off;
    uint32_t buf_n;
    uint8_t buf[4096];
} Webm;

int webm_open(Webm *w, WebmRead read, void *ctx, uint64_t size);   // 0 when it is not usable (err); close it either way
int webm_next(Webm *w, WebmFrame *f);     // the next video frame: 1, 0 at the end, -1 when the file is bad (err)
int64_t webm_seek_point(const Webm *w, int64_t pts);   // the last place before pts a seek can go to, by the file's index;
                                                       // -1 when the file has none
int webm_seek(Webm *w, int64_t pts);      // webm_next goes on there; without an index, at the last cluster before pts
void webm_close(Webm *w);
