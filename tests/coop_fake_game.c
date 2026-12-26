// A game without a game, for tests/coop_hosted_test.py: the co-op sources that keep a session's state (coop_relay.c,
// coop_progress.c, coop_rewards.c, coop_cutscene.c) linked with stand-ins for the platform layer and the game's memory.
//
//   coop_fake_game host <port> <profile dir>     hosts: player 0 and the relay, as TOTK_COOP=host:<port>
//   coop_fake_game join <port> <profile dir>     joins 127.0.0.1:<port>, again and again, as TOTK_COOP=join:...
//
// The order of the calls (what a join, a leave and a lost connection do) follows coop.c's net_thread, host_send_thread,
// host_line and guest_line, which need the whole runtime; a change there belongs here too.
//
// Commands on stdin, each answered with one line "= ..."; the log goes to stdout as well ("log: ..."):
//   set <hash> <value>    the game's own change of a flag      get <hash>    its value in the game
//   scene <0|1> [flow]    an event (an in-engine cutscene, EventFlow name flow) ends / starts
//   movie <file|-> [ms]   the pre-rendered video that plays, from that position (- none); apart from the event
//   plus                  '+' pressed once: 1 when the game sees it, 0 when it was taken for a vote
//   poll                  the buttons the game sees with none pressed (hex: what the skip presses)
//   hud                   "<players watching this video> <votes>" (0 0: alone or none)
//   prot                  1 while this Link cannot be hurt (a cutscene)
//   video <id>            the video player id watches: "<file> <ms>", or "-"
//   save                  the game saves                       paid          rupee rewards paid since the start
//   joined                this game's player id, -1 while not connected
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "coop_game.h"
#include "coop_net.h"
#include "coop_relay.h"
#include "host.h"
#include "input_map.h"
#include "line_hooks.h"
#include "platform/platform.h"

#define G(a) (0x7000000000ull + (a))
#define EVENT_MGR G(0x3ada558)     // the pointer to the event manager; its running event is at +0x58
#define GAME_DATA_PTR G(0x395dff0) // the pointer to the pointer to the GameData manager
#define RUPEE_ADD G(0x21960a0)

static int g_role, g_id = -1, g_scene, g_paid;
static char g_flow[64], g_movie[64];   // the event's flow, the video's file ("" none); this thread's only
static uint64_t g_movie_at;
#define FLOW_NAME_FN 0x10101010ull   // the fake event object's "name" method (rt_call)
static uint32_t g_commits = 1;
static RtConfig g_cfg;

// ---- the platform layer
void rt_log(const char *fmt, ...) {
    char m[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    printf("log: %s\n", m);
}
void plat_mutex_lock(PlatMutex *m) {
    while (__atomic_exchange_n(&m->p, (void *)1, __ATOMIC_ACQUIRE)) usleep(50);
}
void plat_mutex_unlock(PlatMutex *m) { __atomic_store_n(&m->p, NULL, __ATOMIC_RELEASE); }
uint64_t plat_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
int plat_random(void *out, size_t n) {
    FILE *f = fopen("/dev/urandom", "rb");
    int ok = f && fread(out, 1, n, f) == n;
    if (f) fclose(f);
    return ok;
}
int plat_file_replace(const char *from, const char *to) { return !rename(from, to); }
const RtConfig *rt_config(void) { return &g_cfg; }
const char *cfg_get(const char *name) { return !strcmp(name, "TOTK_COOP_PROGRESS") ? "1" : NULL; }

// ---- the game's memory: its flags (every flag exists, 0 at first) and the event manager
enum { SLOTS = 1 << 16 };
static struct { uint32_t hash; int used; } g_key[SLOTS];
static int32_t g_val[SLOTS];
static pthread_mutex_t g_val_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_event[0x200], g_mgr[32];   // zero but for the event's flow and the manager's pointer to the event
static uint64_t g_flow_mem[16];              // its flow objects: [0] the array, [1] the object, [2..] its vtable, [15] the name's pointer
static const char *g_flow_p = g_flow;
static void event_flow(void) {   // what coop_cutscene.c read_current_event walks
    int32_t n = g_flow[0] != 0;
    memcpy((char *)g_event + 0xeb0, &n, 4);
    g_event[0xeb8 / 8] = (uint64_t)(uintptr_t)&g_flow_mem[0];
    g_flow_mem[0] = (uint64_t)(uintptr_t)&g_flow_mem[1];
    g_flow_mem[1] = (uint64_t)(uintptr_t)&g_flow_mem[2];
    g_flow_mem[2 + 0x40 / 8] = FLOW_NAME_FN;
}

static int32_t *flag_at(uint32_t hash) {
    pthread_mutex_lock(&g_val_lock);
    uint32_t k = hash * 2654435761u >> 16;
    while (g_key[k].used && g_key[k].hash != hash) k = (k + 1) % SLOTS;
    g_key[k].used = 1, g_key[k].hash = hash;
    pthread_mutex_unlock(&g_val_lock);
    return &g_val[k];
}
static int inside(uint64_t a, size_t n, const void *p, size_t size) {
    return a >= (uint64_t)(uintptr_t)p && a + n <= (uint64_t)(uintptr_t)p + size;
}
int plat_mem_readable(uint64_t a, uint64_t n) {
    return inside(a, n, g_val, sizeof g_val) || inside(a, n, g_mgr, sizeof g_mgr) || inside(a, n, g_event, sizeof g_event) ||
           inside(a, n, g_flow_mem, sizeof g_flow_mem) || inside(a, n, &g_flow_p, sizeof g_flow_p) || inside(a, n, g_flow, sizeof g_flow);
}
int plat_mem_read(uint64_t a, void *out, size_t n) {
    if (a == EVENT_MGR && n == 8) {
        uint64_t mgr = (uint64_t)(uintptr_t)g_mgr;
        g_mgr[0x58 / 8] = __atomic_load_n(&g_scene, __ATOMIC_ACQUIRE) ? (uint64_t)(uintptr_t)g_event : 0;
        memcpy(out, &mgr, 8);
        return 1;
    }
    if (!plat_mem_readable(a, n)) return 0;
    memcpy(out, (const void *)(uintptr_t)a, n);
    return 1;
}
// coop_progress.c reads the GameData manager's pointer without plat_mem_read: a page there that says there is none yet.
static int game_data_page(void) {
    void *at = (void *)(uintptr_t)(GAME_DATA_PTR & ~0xfffull);
    if (mmap(at, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != at) return 0;
    *(uint64_t *)(uintptr_t)GAME_DATA_PTR = (uint64_t)(uintptr_t)at;   // the page's first word: 0
    return 1;
}
uint32_t game_flag_hash(const char *s) {   // murmur3 (32 bits, seed 0), as the game hashes names
    size_t len = strlen(s), i = 0;
    uint32_t h = 0, k = 0;
    for (; i < len; i++) {
        k |= (uint32_t)(unsigned char)s[i] << 8 * (i % 4);
        if (i % 4 == 3 || i + 1 == len) {
            k *= 0xcc9e2d51u, k = k << 15 | k >> 17, h ^= k * 0x1b873593u;
            if (i % 4 == 3) h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
            k = 0;
        }
    }
    h ^= (uint32_t)len;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u;
    return h ^ h >> 16;
}
uint64_t game_flag_value_at(uint32_t hash, char type) { (void)type; return (uint64_t)(uintptr_t)flag_at(hash); }
uint64_t game_flag_copy_at(uint32_t hash, char type) { (void)hash, (void)type; return 0; }
int game_flag_write_at(uint64_t at, char type, int32_t v) { (void)type; *(int32_t *)(uintptr_t)at = v; return 1; }
int game_flag_tables(uint64_t base[3], uint64_t size[3]) { (void)base, (void)size; return 0; }   // read one by one
int game_flag_get(uint32_t hash) { return *flag_at(hash) != 0; }
int game_flag_set(uint32_t hash, int v) { *flag_at(hash) = v; return 1; }
int game_int_get(uint32_t hash, int32_t *v) { *v = *flag_at(hash); return 1; }
int game_int_set(uint32_t hash, int32_t v) { *flag_at(hash) = v; return 1; }
// no pouch, no map stamps, no named map
int game_float_get(uint32_t hash, float *v) { (void)hash, (void)v; return 0; }
int game_array_elems(uint32_t h, uint64_t *l, uint64_t *s, uint32_t *n, int *z) { (void)h, (void)l, (void)s, (void)n, (void)z; return 0; }
int game_int_array_get(uint32_t hash, int i, int32_t *v) { (void)hash, (void)i, (void)v; return 0; }
int game_int_array_set(uint32_t hash, int i, int32_t v) { (void)hash, (void)i, (void)v; return 0; }
int game_str64_get(uint32_t hash, char out[64]) { (void)hash, (void)out; return 0; }
int game_str_array_get(uint32_t hash, int i, char out[64]) { (void)hash, (void)i, (void)out; return 0; }
uint64_t game_player_actor(void) { return 1; }
uint64_t game_player_life_addr(void) { return 0; }
int game_player_life_set(int quarters) { (void)quarters; return 0; }
uint64_t coop_nearest_placement(const char *prefix, float max_m) { (void)prefix, (void)max_m; return 0; }
int coop_delete_nearest(Cpu *c, const char *name, float max_m) { (void)c, (void)name, (void)max_m; return 0; }
uint32_t fs_save_commit_count(void) { return g_commits; }
uint32_t fs_save_load_count(void) { return 1; }
int menu_ui_open(const char *layout) { return !strcmp(layout, "PlayerStatus_00"); }   // the HUD, nothing over it
int movie_playing(void) { return g_movie[0] != 0; }
int movie_active_info(char name[64], int64_t *pts_ms) {
    memcpy(name, g_movie, sizeof g_movie);
    *pts_ms = g_movie[0] ? (int64_t)((plat_now_ns() - g_movie_at) / 1000000) : 0;
    return g_movie[0] != 0;
}
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    (void)c, (void)n;
    if (fn == FLOW_NAME_FN) return (uint64_t)(uintptr_t)&g_flow_p;
    g_paid += fn == RUPEE_ADD;
    return 0;
}

// ---- the session (see the top: coop.c's order of calls)
static void line_in(char *line) {
    if (strchr("GAMSQNq", line[0])) coop_progress_line(line);
    else if (line[0] == 'e') coop_cutscene_line(line);
}
static void host_joined(int id) { (void)id; coop_progress_connected(); }
static void host_left(int id, int alive) { (void)alive; coop_cutscene_player_left(id); }
static void host_line(int id, char *line, size_t len) { (void)id, (void)len; line_in(line); }
static void *serve(void *arg) {
    if (relay_serve(*(int *)arg) < 0) printf("log: cannot listen\n");
    return NULL;
}

static void guest_line(char *line) {
    unsigned id = 0;
    if (line[0] == 'I') g_id = atoi(line + 1), coop_cutscene_reset();
    else if (!strncmp(line, COOP_WORLD_LINE, sizeof COOP_WORLD_LINE - 1)) {
        if (sscanf(line + sizeof COOP_WORLD_LINE - 1, "%x", &id) == 1) coop_rewards_world(id);
    } else line_in(line);
}
static int send_all(coop_sock fd, const char *s, size_t n) {
    while (n) {
        coop_ssize k = coop_send(fd, s, n);
        if (k <= 0) return 0;
        s += k, n -= (size_t)k;
    }
    return 1;
}
static void guest_step(int port) {   // one round of net_thread's guest loop
    static coop_sock fd;
    static int up;
    static char in[65536], out[16384];
    static size_t have;
    if (!up) {
        int bad;
        fd = coop_connect_tcp("127.0.0.1", port, &bad);
        if (!coop_sock_ok(fd)) return;
        int n = snprintf(out, sizeof out, COOP_PROTO_LINE "%d\n", COOP_PROTO);
        up = 1, have = 0;
        send_all(fd, out, (size_t)n);
        coop_progress_connected();
    }
    size_t n = coop_progress_lines(out, sizeof out - 1);
    if (g_id >= 0) n += coop_cutscene_lines(out + n, sizeof out - n - 1);
    int ok = send_all(fd, out, n);
    while (ok && coop_poll1(fd, 0) > 0) {
        coop_ssize k = coop_recv(fd, in + have, sizeof in - 1 - have);
        if (k <= 0) { ok = 0; break; }
        have += (size_t)k, in[have] = 0;
        char *s = in, *nl;
        for (; (nl = strchr(s, '\n')); s = nl + 1) *nl = 0, guest_line(s);
        have = (size_t)(in + have - s);
        memmove(in, s, have);
    }
    if (ok) return;
    up = 0, g_id = -1;
    coop_cutscene_reset();
    coop_sock_close(fd);
}

static void command(char *line) {
    unsigned h = 0;
    int v = 0;
    CoopCutsceneHud hud;
    if (sscanf(line, "set %x %d", &h, &v) == 2) *flag_at(h) = v, printf("= ok\n");
    else if (sscanf(line, "get %x", &h) == 1) printf("= %d\n", *flag_at(h));
    else if (!strncmp(line, "scene ", 6)) {
        g_flow[0] = 0;
        sscanf(line, "scene %d %63s", &v, g_flow);
        event_flow();
        __atomic_store_n(&g_scene, v, __ATOMIC_RELEASE), printf("= ok\n");
    } else if (!strncmp(line, "movie ", 6)) {
        int ms = 0;
        char f[64] = "";
        sscanf(line, "movie %63s %d", f, &ms);
        g_movie_at = plat_now_ns() - (uint64_t)ms * 1000000;
        snprintf(g_movie, sizeof g_movie, "%s", strcmp(f, "-") ? f : ""), printf("= ok\n");
    } else if (sscanf(line, "video %d", &v) == 1) {
        char f[64];
        int64_t pts;
        uint64_t since;
        if (coop_cutscene_peer_video(v, f, &pts, &since)) printf("= %s %lld\n", f, (long long)pts);
        else printf("= -\n");
    } else if (!strncmp(line, "prot", 4)) printf("= %d\n", coop_cutscene_protected());
    else if (!strncmp(line, "poll", 4)) {
        uint64_t b = 0;
        coop_cutscene_input_filter(&b);
        printf("= %llx\n", (unsigned long long)b);
    }
    else if (!strncmp(line, "plus", 4)) {
        uint64_t b = 1ull << B_PLUS, up = 0;
        coop_cutscene_input_filter(&b);
        coop_cutscene_input_filter(&up);
        printf("= %d\n", (int)(b >> B_PLUS & 1));
    } else if (!strncmp(line, "hud", 3)) coop_cutscene_hud_state(&hud), printf("= %d %d\n", hud.participants, hud.votes);
    else if (!strncmp(line, "save", 4)) g_commits++, printf("= ok\n");
    else if (!strncmp(line, "paid", 4)) printf("= %d\n", g_paid);
    else if (!strncmp(line, "joined", 6)) printf("= %d\n", g_id);
    else printf("= ? %s\n", line);
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_role = !strcmp(argv[1], "host") ? 1 : 2;
    int port = atoi(argv[2]);
    g_cfg.profile = argv[3];
    if (!game_data_page()) return fprintf(stderr, "no page at the game's address\n"), 1;
    coop_progress_start(g_role);
    coop_cutscene_init(g_role == 1 ? 0 : 1);
    if (g_role == 1) {
        RelayHooks h = {.log = rt_log, .joined = host_joined, .left = host_left, .line = host_line};
        pthread_t t;
        if (!relay_init(&h, 1, 3, 1000, 0, RELAY_HOST_REF) || pthread_create(&t, NULL, serve, &port)) return 1;
        g_id = 0;
    }
    static Cpu cpu;
    static char out[65536];
    char cmd[256];
    for (;;) {
        coop_progress_tick(&cpu);
        coop_cutscene_tick(&cpu, g_id < 0 ? 1 : g_id, g_role == 1, 0);
        if (g_role == 1) {   // as host_send_thread: with no guest nothing is built (the join's snapshot reads the flags)
            if (relay_count()) {
                size_t n = coop_progress_lines(out, sizeof out - 1);
                relay_broadcast(out, n, -1);
                relay_broadcast(out, coop_cutscene_lines(out, sizeof out - 1), -1);
            }
        } else guest_step(port);
        struct pollfd p = {.fd = 0, .events = POLLIN};
        if (poll(&p, 1, 10) > 0) {
            size_t n = 0;   // unbuffered: poll sees what is left
            while (n + 1 < sizeof cmd && read(0, cmd + n, 1) == 1 && cmd[n] != '\n') n++;
            if (!n) return 0;   // the test is done
            cmd[n] = 0;
            command(cmd);
        }
    }
}
