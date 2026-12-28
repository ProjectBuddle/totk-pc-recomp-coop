// What the co-op sync is doing, in numbers (part of coop.c). Off unless one of these is set:
//   TOTK_COOP_SYNC_LOG=<s>     every <s> real seconds one "sync:" line, and one per player whose enemies are shown here:
//       error    how far each copy stood from the place it was given the frame before (what the physics and the copy's own AI
//                did to it before it was drawn): middle, 95th percentile and largest, in metres
//       snaps    placements that jumped more than SY_SNAP_M in one frame
//       owners   how often an enemy's owner changed here; double: how long an enemy was sent from here while another game sent it too
//       stale    copies removed because their owner said nothing any more
//       hits     sent, confirmed by the owner, sent again
//       refused  enemy lines of theirs that made no sense (cut, a number out of range, another player's name)
//       out / in bytes a second by line letter; out, dropped and waiting: the lines of this game to the others
//   TOTK_COOP_SYNC_TRACK=<ms>  every <ms>, each enemy within SY_TRACK_M of this Link as "track <monotonic ms> <identity> <own|copy of
//       player> x y z life". Two games on one machine share the monotonic clock, so tests/coop_track.py can lay their logs side by
//       side and measure what each player really saw, whatever the sync's own idea of its error is.
// Off, the cost is one integer test a call.

#define SY_SNAP_M 1.5f
#define SY_TRACK_M 80.0f
enum { SY_BINS = 256 };                    // 2 cm each; the last one holds everything farther
#define SY_BIN_M 0.02f
typedef struct {
    uint32_t bin[SY_BINS], n, snaps, owner_changes, stale, hits_sent, hits_ok, hits_again, bad;
    float worst;
    double double_ms;
} SyPlayer;
static SyPlayer g_sy[COOP_PLAYERS];        // by the other player's id; under g_lock
static uint64_t g_sy_in[128], g_sy_out[128];   // bytes by line letter; atomics (the network threads)
static uint32_t g_sy_dropped, g_sy_waiting;    // atomics

static double sy_every(void) {
    static double v = -1;
    if (v < 0) { const char *e = cfg_get("TOTK_COOP_SYNC_LOG"); v = e && atof(e) > 0 ? atof(e) : 0; }
    return v;
}
static SyPlayer *sy_player(int id) { return sy_every() > 0 && id >= 0 && id < COOP_PLAYERS ? &g_sy[id] : NULL; }
static void sy_error(int id, float err) {
    SyPlayer *s = sy_player(id);
    if (!s || !(err >= 0)) return;
    int b = err / SY_BIN_M < SY_BINS - 1 ? (int)(err / SY_BIN_M) : SY_BINS - 1;
    s->bin[b]++, s->n++;
    if (err > s->worst) s->worst = err;
}
static void sy_in(const char *line, size_t len) {
    if (sy_every() > 0 && (unsigned char)*line < 128) __atomic_add_fetch(&g_sy_in[(unsigned char)*line], len + 1, __ATOMIC_RELAXED);
}
static void sy_out(const char *s, size_t n) {   // whole lines
    if (sy_every() <= 0) return;
    for (const char *end = s + n, *nl; s < end; s = nl + 1) {
        nl = memchr(s, '\n', (size_t)(end - s));
        if (!nl) break;
        if ((unsigned char)*s < 128) __atomic_add_fetch(&g_sy_out[(unsigned char)*s], (uint64_t)(nl - s) + 1, __ATOMIC_RELAXED);
    }
}
static float sy_share(const SyPlayer *s, float share) {   // the error that share of the frames stayed under
    uint32_t want = (uint32_t)(share * (float)s->n), sum = 0;
    for (int i = 0; i < SY_BINS - 1; i++)
        if ((sum += s->bin[i]) > want) return (float)(i + 1) * SY_BIN_M;
    return s->worst;
}
static size_t sy_bytes(uint64_t now[128], uint64_t last[128], double secs, char *out, size_t cap) {
    size_t n = 0;
    uint64_t all = 0;
    out[0] = 0;
    for (int i = 33; i < 127; i++) {
        uint64_t v = __atomic_load_n(&now[i], __ATOMIC_RELAXED), d = v - last[i];
        last[i] = v, all += d;
        if (d && n + 24 < cap) n += (size_t)snprintf(out + n, cap - n, " %c%.0f", i, (double)d / secs);
    }
    snprintf(out + n, cap - n, " = %.0f B/s", (double)all / secs);
    return n;
}
static void sy_tick(void) {   // the game thread, once a frame
    static uint64_t at;
    double every = sy_every();
    if (every <= 0 || !g_role) return;
    uint64_t now = plat_now_ms();
    if (!at) at = now;
    if ((double)(now - at) < every * 1000) return;
    double secs = (double)(now - at) / 1000;
    at = now;
    static uint64_t in_last[128], out_last[128];
    char in[400], out[400];
    sy_bytes(g_sy_in, in_last, secs, in, sizeof in), sy_bytes(g_sy_out, out_last, secs, out, sizeof out);
    rt_log("sync: %.1f s: out%s; in%s; %u old poses replaced unsent, %u bytes waiting", secs, out, in, __atomic_exchange_n(&g_sy_dropped, 0, __ATOMIC_RELAXED),
           __atomic_load_n(&g_sy_waiting, __ATOMIC_RELAXED));
    for (int id = 0; id < COOP_PLAYERS; id++) {
        plat_mutex_lock(&g_lock);
        SyPlayer s = g_sy[id];
        memset(&g_sy[id], 0, sizeof g_sy[id]);
        plat_mutex_unlock(&g_lock);
        if (s.n + s.owner_changes + s.stale + s.hits_sent + s.hits_ok + s.hits_again + s.bad + (s.double_ms > 0))
            rt_log("sync: player %d's enemies: error %.2f m middle, %.2f 95%%, %.2f worst over %u placements; %u snaps; %u owner changes, "
                   "%.0f ms double; %u stale copies removed; hits %u sent, %u confirmed, %u sent again; %u lines refused", id, sy_share(&s, 0.5f), sy_share(&s, 0.95f),
                   s.worst, s.n, s.snaps, s.owner_changes, s.double_ms, s.stale, s.hits_sent, s.hits_ok, s.hits_again, s.bad);
    }
}
