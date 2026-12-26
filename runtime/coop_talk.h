// What a character says to one player, as the others get it (coop_dialogue.c): the game's message text made plain, the
// "d" lines, and when to send them. No game and no network here: tests/coop_units.c tests it.
//
//   d s <player> <seq> @<map> <x> <y> <z> <speaker> <text>   the player's dialogue window shows this; again when it changes,
//                                                             when the speaker moves, and every TALK_ALIVE_MS
//   d e <player>                                              it closed (also sent by the relay when the player leaves)
// The speaker and the text are UTF-8 with every byte that ends a field or marks a map written %XX; "-" is an empty one.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TALK_WHO = 64, TALK_TEXT = 768,          // bytes kept, the end included; a page of the game's is under 250 characters
    TALK_LINE = 3 * (TALK_WHO + TALK_TEXT) + 256,   // every byte escaped, and the fields before them
    TALK_ALIVE_MS = 1000, TALK_SILENT_MS = 4000, TALK_CLOSED_MS = 400,   // the window closes and opens between two messages
};
#define TALK_MOVED_M 0.3f

typedef struct {
    int pid;
    uint32_t seq;
    char map[64];
    float at[3];           // the speaker's feet
    char who[TALK_WHO];    // "" when the game shows no name
    char text[TALK_TEXT];  // lines divided by '\n'
} Talk;

static inline int talk_put(char *out, size_t cap, size_t *n, uint32_t c) {   // one character; 0 when it does not fit whole
    char b[4];
    size_t k = 0;
    if (c < 0x80) b[k++] = (char)c;
    else if (c < 0x800) b[k++] = (char)(0xc0 | c >> 6), b[k++] = (char)(0x80 | (c & 63));
    else if (c < 0x10000) b[k++] = (char)(0xe0 | c >> 12), b[k++] = (char)(0x80 | (c >> 6 & 63)), b[k++] = (char)(0x80 | (c & 63));
    else b[k++] = (char)(0xf0 | c >> 18), b[k++] = (char)(0x80 | (c >> 12 & 63)), b[k++] = (char)(0x80 | (c >> 6 & 63)), b[k++] = (char)(0x80 | (c & 63));
    if (*n + k >= cap) return 0;
    memcpy(out + *n, b, k);
    *n += k;
    return 1;
}
// A character that is drawn as text: no control codes, no half of a pair, no icons (the game's own font keeps its buttons
// in the private range).
static inline int talk_shown(uint32_t c) {
    return c == '\n' || (c >= 0x20 && c != 0x7f && !(c >= 0x80 && c < 0xa0) && !(c >= 0xd800 && c < 0xf900) && c != 0xfeff && c != 0xfffd &&
                         c != 0xfffe && c != 0xffff && c <= 0x10ffff);
}
static inline size_t talk_trim(char *out, size_t n) {   // no blank at the end
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\n')) n--;
    out[n] = 0;
    return n;
}

// The game's text (UTF-16, n units) as UTF-8, at most cap - 1 bytes. A tag is 0x0e, group, type, size in bytes, then that
// many bytes (colour, size, pauses, ruby, voice); its closing one is 0x0f, group, type. A tag the text ends in is left out
// with all that follows. Returns the length.
static inline size_t talk_plain(const uint16_t *s, size_t n, char *out, size_t cap) {
    size_t k = 0;
    if (!cap) return 0;
    for (size_t i = 0; i < n && s[i];) {
        uint32_t c = s[i];
        if (c == 0x0e) {
            if (n - i < 4) break;
            size_t skip = 4 + ((size_t)s[i + 3] + 1) / 2;
            if (skip > n - i) break;
            i += skip;
            continue;
        }
        if (c == 0x0f) {
            if (n - i < 3) break;
            i += 3;
            continue;
        }
        i++;
        if (c >= 0xd800 && c < 0xdc00 && i < n && s[i] >= 0xdc00 && s[i] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (s[i++] - 0xdc00u);
        if (c == '\t') c = ' ';
        if (!talk_shown(c) || ((c == ' ' || c == '\n') && !k)) continue;
        if (!talk_put(out, cap, &k, c)) break;
    }
    return talk_trim(out, k);
}

// The next UTF-8 character of s (0 at the end); a broken byte is 0xfffd and one byte long.
static inline uint32_t talk_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = p[0];
    int more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;
    if (!c) return 0;
    if (more < 0) return ++*s, 0xfffd;
    c = more == 0 ? c : c & (0x3fu >> more);
    for (int i = 1; i <= more; i++) {
        if ((p[i] & 0xc0) != 0x80) return ++*s, 0xfffd;
        c = c << 6 | (p[i] & 63);
    }
    if ((more == 2 && c < 0x800) || (more == 3 && c < 0x10000)) return ++*s, 0xfffd;
    *s += 1 + more;
    return c;
}

static inline size_t talk_escape(const char *s, char *out, size_t cap) {   // 0 when it does not fit
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    if (cap < 2) return 0;
    if (!*s) out[n++] = '-';
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        int esc = *p <= ' ' || *p == '@' || *p == '%' || *p == 0x7f || (*p == '-' && !p[1] && p == (const unsigned char *)s);
        if (n + (esc ? 3 : 1) >= cap) return 0;
        if (esc) out[n++] = '%', out[n++] = hex[*p >> 4], out[n++] = hex[*p & 15];
        else out[n++] = (char)*p;
    }
    out[n] = 0;
    return n;
}
// A field as another game wrote it: only whole, drawable characters are kept, as many as fit. Returns where it ended.
static inline const char *talk_unescape(const char *s, char *out, size_t cap) {
    char raw[TALK_TEXT + 4];   // bytes of the character being put together and what fits after it
    size_t n = 0, r = 0;
    int full = 0;
    if (s[0] == '-' && (!s[1] || s[1] == ' ' || s[1] == '\n' || s[1] == '\r')) return *out = 0, s + 1;
    for (; *s && *s != ' ' && *s != '\n' && *s != '\r'; s++) {
        int c = (unsigned char)*s;
        if (c == '%') {
            int v = 0, k = 1;
            for (; k <= 2; k++) {
                char h = s[k];
                int d = h >= '0' && h <= '9' ? h - '0' : h >= 'A' && h <= 'F' ? h - 'A' + 10 : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1;
                if (d < 0) break;
                v = v * 16 + d;
            }
            if (k <= 2) continue;   // not an escape: left out
            c = v, s += 2;
        }
        if (!full && r < sizeof raw - 1) raw[r++] = (char)c;
        else full = 1;
    }
    raw[r] = 0;
    for (const char *p = raw; *p;) {
        uint32_t c = talk_next(&p);
        if (talk_shown(c) && !talk_put(out, cap, &n, c)) break;
    }
    talk_trim(out, n);
    return s;
}

// The "d s" line, 0 when it does not fit cap (TALK_LINE always does).
static inline int talk_line(const Talk *t, char *out, size_t cap) {
    char who[3 * TALK_WHO + 1], text[3 * TALK_TEXT + 1];
    if (!t->map[0] || strpbrk(t->map, " @\n\r") || !talk_escape(t->who, who, sizeof who) || !talk_escape(t->text, text, sizeof text)) return 0;
    int n = snprintf(out, cap, "d s %d %u @%s %.2f %.2f %.2f %s %s\n", t->pid, t->seq, t->map, t->at[0], t->at[1], t->at[2], who, text);
    return n > 0 && (size_t)n < cap ? n : 0;
}
static inline int talk_read(const char *line, Talk *t) {   // 0: not a whole one
    int at = 0;
    memset(t, 0, sizeof *t);
    if (sscanf(line, "d s %d %u @%63s %f %f %f %n", &t->pid, &t->seq, t->map, &t->at[0], &t->at[1], &t->at[2], &at) != 6 || !at) return 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(t->at[i]) || fabsf(t->at[i]) > 20000.0f) return 0;
    const char *s = talk_unescape(line + at, t->who, sizeof t->who);
    for (char *p = t->who; *p; p++) if (*p == '\n') *p = ' ';
    if (*s != ' ') return 0;
    talk_unescape(s + 1, t->text, sizeof t->text);
    return t->text[0] != 0;
}

// When this game's own dialogue goes out. now: what the window shows (its seq is set here), NULL when it is closed.
// 0 nothing, 1 "d s", 2 "d e".
typedef struct { Talk last; int on; uint32_t seq; uint64_t sent_ms, seen_ms; } TalkSend;
static inline int talk_step(TalkSend *s, Talk *now, uint64_t ms) {
    if (!now) {
        if (!s->on || ms - s->seen_ms < TALK_CLOSED_MS) return 0;
        s->on = 0;
        return 2;
    }
    s->seen_ms = ms;
    int change = !s->on || strcmp(now->text, s->last.text) || strcmp(now->who, s->last.who) || strcmp(now->map, s->last.map);
    float d = 0;
    for (int i = 0; i < 3; i++) d += (now->at[i] - s->last.at[i]) * (now->at[i] - s->last.at[i]);
    if (change) s->seq++;
    else if (d <= TALK_MOVED_M * TALK_MOVED_M && ms - s->sent_ms < TALK_ALIVE_MS) return 0;
    now->seq = s->seq;
    s->on = 1, s->last = *now, s->sent_ms = ms;
    return 1;
}
