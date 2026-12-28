// The lines waiting for one connection, in order. A line that says where something is now makes the one still waiting about the same
// thing pointless, so it takes its place (at the end of the queue): however slow the connection, what waits is at most one pose for each
// thing, and nothing that must arrive is ever given up for one. The socket is never waited for, so reading goes on while the
// other side is slow to read. Used by the relay for each player (coop_relay.c) and by a joined game (coop.c).
// The caller has a lock around every call.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"

enum { OB_LAST = 1024, OB_CHUNK = 16384 };
typedef struct { char *s; uint32_t n; uint64_t key; } ObLine;   // s NULL: replaced by a later one
typedef struct {
    ObLine *q;
    uint32_t cap, head, tail;      // indices only ever grow; the place is index % cap
    uint32_t sent;                 // bytes of the head line already on their way (it can't be replaced any more)
    size_t bytes;                  // waiting
    unsigned replaced;
    struct { uint64_t key; uint32_t at; } last[OB_LAST];   // where the newest line of a key waits
} Outbox;

// ---- which lines take each other's place. 0: none, it must arrive.
static inline uint64_t ob_hash(uint64_t h, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 0x100000001b3ull;
    return h * 31 + n;
}
static inline size_t ob_field(const char *s, size_t n, int f, size_t *len) {   // the f-th word of a line (0: the letter)
    size_t i = 0;
    for (; f > 0 && i < n; f--) {
        while (i < n && s[i] != ' ' && s[i] != '\t') i++;
        if (i < n) i++;
    }
    size_t j = i;
    while (j < n && s[j] != ' ' && s[j] != '\t' && s[j] != '\n') j++;
    *len = j - i;
    return i;
}
static inline uint64_t ob_words(char kind, const char *s, size_t n, const int *f, int nf) {
    uint64_t h = 0xcbf29ce484222325ull ^ (unsigned char)kind;
    for (int i = 0; i < nf; i++) {
        size_t len, at = ob_field(s, n, f[i], &len);
        if (!len) return 0;
        h = ob_hash(h, s + at, len);
    }
    return h ? h : 1;
}
// *also: a second key whose waiting line it replaces too
static inline uint64_t ob_key(const char *s, size_t n, uint64_t *also) {
    *also = 0;
    if (n < 4 || (s[1] != ' ' && s[1] != '\t')) return 0;
    switch (s[0]) {
    case 'P': {                                                                // a player: P<tab><id> ...
        size_t bones;   // every second one brings the skeleton (word 11): one without doesn't replace that
        ob_field(s, n, 11, &bones);
        if (!bones) return ob_words('P', s, n, (int[]){1}, 1);
        *also = ob_words('P', s, n, (int[]){1}, 1);
        return ob_words('B', s, n, (int[]){1}, 1);
    }
    case 'y': return s[3] == ' ' ? 0 : ob_words('y', s, n, (int[]){1, 11}, 2);   // a thing: y <key> <time> <3> <4> <rest> <id>; not "y e"
    case 'j': return s[2] == 'p' ? ob_words('j', s, n, (int[]){2, 3}, 2) : 0;  // a shot in flight: j p <owner> <shot>
    case 'F': return ob_words('F', s, n, (int[]){1, 2, 3, 4}, 4);              // an enemy's thing: F <owner> <enemy> <number> <name>
    case 'H': return ob_words('H', s, n, (int[]){2, 3, 4}, 3);                 // damage in all: H <to> <from> <enemy> <gen>
    case 'E':                                                                  // an enemy: E p|s <to> <from> <enemy>
        if (s[2] == 'p') return ob_words('p', s, n, (int[]){3, 4}, 2);
        if (s[2] == 's') { *also = ob_words('p', s, n, (int[]){3, 4}, 2); return ob_words('s', s, n, (int[]){2, 3, 4}, 3); }   // (one to fewer players doesn't stand for one to more)
        return 0;
    }
    return 0;
}

static inline void ob_drop_line(Outbox *o, uint64_t key) {
    uint32_t at = o->last[key % OB_LAST].at;
    if (!key || o->last[key % OB_LAST].key != key || (int32_t)(at - o->head) < 0 || (int32_t)(o->tail - at) <= 0) return;
    ObLine *l = &o->q[at % o->cap];
    if (l->key != key || !l->s || (at == o->head && o->sent)) return;
    o->bytes -= l->n, o->replaced++;
    free(l->s), l->s = NULL;
}
static inline void ob_clear(Outbox *o) {
    for (uint32_t i = o->head; i != o->tail; i++) free(o->q[i % o->cap].s), o->q[i % o->cap].s = NULL;
    o->head = o->tail = o->sent = 0, o->bytes = 0, o->replaced = 0;
    memset(o->last, 0, sizeof o->last);
}
static inline int ob_put_line(Outbox *o, const char *s, size_t n, size_t limit) {
    uint64_t also, key = ob_key(s, n, &also);
    ob_drop_line(o, key), ob_drop_line(o, also);
    if (o->bytes + n > limit) return 0;
    while (o->head != o->tail && !o->q[o->head % o->cap].s) o->head++;
    if (o->tail - o->head == o->cap) {   // the replaced ones squeezed out; when that is not enough, twice the room
        uint32_t live = 0, k = 0;
        for (uint32_t i = o->head; i != o->tail; i++) live += o->q[i % o->cap].s != NULL;
        uint32_t cap = live * 2 < o->cap ? o->cap : o->cap ? o->cap * 2 : 256;
        ObLine *q = malloc(cap * sizeof *q);
        if (!q) return 0;
        memset(o->last, 0, sizeof o->last);
        for (uint32_t i = o->head; i != o->tail; i++) {
            ObLine l = o->q[i % o->cap];
            if (!l.s) continue;
            if (l.key) o->last[l.key % OB_LAST].key = l.key, o->last[l.key % OB_LAST].at = k;
            q[k++] = l;
        }
        free(o->q);
        o->q = q, o->cap = cap, o->head = 0, o->tail = k;
    }
    ObLine l = {.s = malloc(n), .n = (uint32_t)n, .key = key};
    if (!l.s) return 0;
    memcpy(l.s, s, n);
    if (key) o->last[key % OB_LAST].key = key, o->last[key % OB_LAST].at = o->tail;
    o->q[o->tail++ % o->cap] = l, o->bytes += n;
    return 1;
}
// Whole lines, each with its newline. 0: more than `limit` bytes wait already; the connection is of no more use.
static inline int ob_put(Outbox *o, const char *s, size_t n, size_t limit) {
    for (const char *end = s + n; s < end;) {
        const char *nl = memchr(s, '\n', (size_t)(end - s));
        size_t len = nl ? (size_t)(nl - s) + 1 : (size_t)(end - s);
        if (!ob_put_line(o, s, len, limit)) return 0;
        s += len;
    }
    return 1;
}
// What the socket takes now. 1: nothing waits any more; 0: it is full; -1: the connection is gone.
static inline int ob_send(Outbox *o, coop_sock fd, size_t *went) {
    char chunk[OB_CHUNK];
    for (;;) {
        while (o->head != o->tail && !o->q[o->head % o->cap].s) o->head++;
        size_t n = 0;
        uint32_t skip = o->sent;
        for (uint32_t i = o->head; i != o->tail && n < sizeof chunk; i++) {
            const ObLine *l = &o->q[i % o->cap];
            if (!l->s) continue;
            size_t k = l->n - skip < sizeof chunk - n ? l->n - skip : sizeof chunk - n;
            memcpy(chunk + n, l->s + skip, k), n += k, skip = 0;
        }
        if (!n) return 1;
        coop_ssize k = coop_send(fd, chunk, n);
        if (k <= 0) return coop_would_block() ? 0 : -1;
        if (went) *went += (size_t)k;
        o->bytes -= (size_t)k;
        for (size_t left = (size_t)k; left;) {
            ObLine *l = &o->q[o->head % o->cap];
            if (!l->s) { o->head++; continue; }
            size_t rest = l->n - o->sent;
            if (left < rest) { o->sent += (uint32_t)left; break; }
            left -= rest, free(l->s), l->s = NULL, o->head++, o->sent = 0;
        }
        if ((size_t)k < n) return 0;
    }
}
