// Co-op cutscene sync, cutscene protection, and synchronized skip voting.
//
// Reads the active EventFlow from EventMgr ([[main+0x3ada558]+0x58], the same verified structure coop_hooks.c and
// coop_rewards.c use) and movie_playing() (ov_movie.c). Explicitly separates shared story/temple/boss/memory cutscenes
// from local-only/ambient events (Blood Moon, chests, shops, shrines, dialogues, cooking, Skyview launches) so ambient
// scenes never yank or desync other players.
//
// Wire protocol (routed via 'e' in coop_relay.c):
//   e s <pid> <hash_hex> <shared> <flow>  - player pid entered cutscene/event
//   e t <pid> <hash_hex>                  - player pid exited cutscene/event
//   e v <pid> <hash_hex> <0|1>            - player pid toggled skip vote
//   e k <pid> <hash_hex>                  - synchronized skip triggered (quorum / host / anyone)
//
// Skip execution uses host-level input_poll() filtering (coop_cutscene_input_filter, via line_hooks.h) to suppress '+'
// in vote mode and inject TOTK's native X -> + skip confirmation pulse on synchronized skip, cleanly driving TOTK's own
// EventSkipAccept / movie teardown with zero unverified guest hooks.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "coop_game.h"
#include "coop_player.h"
#include "host.h"
#include "input_map.h"
#include "line_hooks.h"
#include "platform/platform.h"

int movie_playing(void);   // ov_movie.c

#define G_EVENTMGR_PTR 0x7003ada558ull
#define PROTECT_GRACE_MS 1500ull
#define SKIP_X_MS 150ull
#define SKIP_GAP_MS 250ull
#define SKIP_PLUS_MS 450ull
#define SKIP_RETRY_START_MS 700ull
#define SKIP_RETRY_END_MS 900ull

enum { SKIP_VOTE = 0, SKIP_HOST = 1, SKIP_ANYONE = 2 };

typedef struct {
    int in_event;
    int shared;
    uint32_t hash;
    int voted;
    uint64_t since_ms;
    char flow[64];
} PeerCs;

static PlatMutex g_cs_lock = PLAT_MUTEX_INIT;
static int g_cs_init;
static int g_cs_probe;
static int g_my_id;
static int g_is_ref;
static int g_local_in_event;
static int g_local_shared;
static uint32_t g_local_hash;
static char g_local_flow[64];
static uint64_t g_local_left_ms;
static uint64_t g_last_ev_ptr;
static uint64_t g_last_flow_read_ms;
static int g_local_voted;
static int g_skip_exec;
static uint64_t g_skip_exec_ms;
static uint32_t g_skip_exec_hash;
static uint64_t g_prev_buttons;

static PeerCs g_peers[COOP_PLAYERS];
static char g_out[2048];
static size_t g_nout;

static int cutscene_sync_enabled(void) {
    const char *e = cfg_get("TOTK_COOP_CUTSCENE_SYNC");
    if (!e || !*e) return 1;
    return atoi(e) != 0;
}

static int cutscene_skip_policy(void) {
    const char *e = cfg_get("TOTK_COOP_CUTSCENE_SKIP");
    if (!e || !*e) return SKIP_VOTE;
    if (!strcmp(e, "host")) return SKIP_HOST;
    if (!strcmp(e, "anyone")) return SKIP_ANYONE;
    return SKIP_VOTE;
}

static void emit_locked(const char *line) {
    size_t len = strlen(line);
    if (g_nout + len + 1 >= sizeof g_out) return;
    memcpy(g_out + g_nout, line, len);
    g_nout += len;
    g_out[g_nout] = 0;
}

// Classify an EventFlow name: 1 = shared story/temple/boss/memory cutscene, 0 = local/ambient event.
static int is_shared_flow(const char *flow) {
    if (!flow || !flow[0]) return 0;
    // Explicitly local-only system/ambient/shrine/shop/minigame flows (never shared or skip-voted)
    if (!strncmp(flow, "DmF_SY_", 7)) return 0;
    if (!strncmp(flow, "Npc_", 4) || !strncmp(flow, "Shop_", 5) || !strncmp(flow, "MiniGame_", 9)) return 0;
    if (!strncmp(flow, "TwnObj_", 7) || !strncmp(flow, "Obj_", 4) || !strncmp(flow, "FldObj_", 7)) return 0;
    if (!strcmp(flow, "GetPouchContent") || !strncmp(flow, "Common_", 7) || !strncmp(flow, "System_", 7)) return 0;
    // Shared story, temple, boss, and memory cutscenes
    if (!strncmp(flow, "Dm_", 3) || !strncmp(flow, "DmT_", 4)) return 1;
    if (!strncmp(flow, "DmF_OP_", 7) || !strncmp(flow, "DmF_GE_", 7) || !strncmp(flow, "DmF_GO_", 7) ||
        !strncmp(flow, "DmF_RT_", 7) || !strncmp(flow, "DmF_ZO_", 7) || !strncmp(flow, "DmF_ZN_", 7) ||
        !strncmp(flow, "DmF_ZE_", 7) || !strncmp(flow, "DmF_BC_", 7) || !strncmp(flow, "DmF_BZ_", 7))
        return 1;
    return 0;
}

// Check whether a flow name contains characters safe for our single-line wire format.
static void sanitize_flow(const char *in, char out[64]) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < 64; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (ch > 32 && ch < 127) out[j++] = (char)ch;
    }
    out[j] = 0;
}

// Read the current EventFlow root name via the verified EventMgr layout (coop_hooks.c:553).
// Runs on the game thread only (calls obj->vt[0x40] via rt_call).
static int read_current_event(Cpu *c, uint64_t *ev_out, char flow_out[64]) {
    uint64_t mgr = 0, ev = 0;
    flow_out[0] = 0;
    *ev_out = 0;
    if (!plat_mem_read(G_EVENTMGR_PTR, &mgr, 8) || !mgr || !plat_mem_read(mgr + 0x58, &ev, 8) || !ev)
        return 0;
    *ev_out = ev;
    uint64_t arr = 0, obj = 0, vt = 0, fn = 0, np = 0;
    int32_t cnt = 0;
    if (!plat_mem_read(ev + 0xeb8, &arr, 8) || !arr || !plat_mem_read(ev + 0xeb0, &cnt, 4) || cnt < 1 || cnt > 64)
        return 1;
    // Prefer the root flow (index 0) because subflows like GetPouchContent run under it; if index 0 is unreadable, scan.
    for (int i = 0; i < cnt; i++) {
        if (!plat_mem_read(arr + 8ull * (uint64_t)i, &obj, 8) || !obj) continue;
        if (!plat_mem_read(obj, &vt, 8) || !vt || !plat_mem_read(vt + 0x40, &fn, 8) || !fn) continue;
        uint64_t r = rt_call(c, fn, 1, obj);
        char nm[64] = "";
        if (!r || !plat_mem_read(r, &np, 8) || !np || !plat_mem_read(np, nm, sizeof nm - 1)) continue;
        nm[sizeof nm - 1] = 0;
        sanitize_flow(nm, flow_out);
        if (flow_out[0]) return 1;
    }
    return 1;
}

// Count participants and votes for hash (under g_cs_lock).
static void tally_locked(uint32_t hash, int *participants, int *votes) {
    int p = 0, v = 0;
    if (g_local_in_event && g_local_shared && g_local_hash == hash) {
        p++;
        if (g_local_voted) v++;
    }
    for (int i = 0; i < COOP_PLAYERS; i++) {
        if (i == g_my_id) continue;
        if (g_peers[i].in_event && g_peers[i].shared && g_peers[i].hash == hash) {
            p++;
            if (g_peers[i].voted) v++;
        }
    }
    *participants = p;
    *votes = v;
}

// Trigger synchronized skip if quorum is reached (under g_cs_lock).
static void check_quorum_locked(uint64_t now, int broadcast) {
    if (!g_local_in_event || !g_local_shared || !g_local_hash || g_skip_exec) return;
    if (cutscene_skip_policy() != SKIP_VOTE) return;
    int p = 0, v = 0;
    tally_locked(g_local_hash, &p, &v);
    if (p >= 1 && v >= p && v > 0) {
        g_skip_exec = 1;
        g_skip_exec_ms = now;
        g_skip_exec_hash = g_local_hash;
        if (broadcast) {
            char line[64];
            snprintf(line, sizeof line, "e k %d %08x\n", g_my_id, g_local_hash);
            emit_locked(line);
        }
        rt_log("coop: cutscene: skip quorum reached (%d/%d) for %s (%08x): executing skip", v, p, g_local_flow, g_local_hash);
    }
}

void coop_cutscene_init(int my_id) {
    plat_mutex_lock(&g_cs_lock);
    g_my_id = my_id;
    const char *pr = getenv("TOTK_COOP_PROBE_SKIP");
    g_cs_probe = pr && atoi(pr) > 0;
    if (!g_cs_init) {
        g_cs_init = 1;
        rt_log("coop: cutscene sync %s (policy=%s%s)", cutscene_sync_enabled() ? "on" : "off",
               cutscene_skip_policy() == SKIP_HOST ? "host" : cutscene_skip_policy() == SKIP_ANYONE ? "anyone" : "vote",
               g_cs_probe ? ", TOTK_COOP_PROBE_SKIP=1" : "");
    }
    plat_mutex_unlock(&g_cs_lock);
}

// A session began or ended: nobody else's cutscene counts any more, and lines not sent yet were for the old one. A cutscene
// running here is entered again at the next tick, so the new session's players hear of it (under this game's new id).
void coop_cutscene_reset(void) {
    uint64_t now = plat_now_ms();
    plat_mutex_lock(&g_cs_lock);
    memset(g_peers, 0, sizeof g_peers);
    if (g_local_in_event) g_local_left_ms = now;   // protected until that tick
    g_local_in_event = 0;
    g_local_shared = 0;
    g_local_hash = 0;
    g_local_flow[0] = 0;
    g_last_ev_ptr = 0;   // the flow's name is read again
    g_local_voted = 0;
    g_skip_exec = 0;
    g_nout = 0;
    g_out[0] = 0;
    plat_mutex_unlock(&g_cs_lock);
}

void coop_cutscene_player_left(int id) {
    if (id < 0 || id >= COOP_PLAYERS) return;
    uint64_t now = plat_now_ms();
    plat_mutex_lock(&g_cs_lock);
    int was_in = g_peers[id].in_event;
    uint32_t old_hash = g_peers[id].hash;
    memset(&g_peers[id], 0, sizeof g_peers[id]);
    if (was_in && g_local_in_event && g_local_shared && g_local_hash == old_hash) {
        rt_log("coop: cutscene: player %d disconnected mid-cutscene (%08x): recomputing skip quorum", id, old_hash);
        check_quorum_locked(now, 1);
    }
    plat_mutex_unlock(&g_cs_lock);
}

void coop_cutscene_tick(Cpu *c, int my_id, int is_ref, int player_count) {
    (void)player_count;
    if (!cutscene_sync_enabled()) {
        plat_mutex_lock(&g_cs_lock);
        g_local_in_event = 0;
        g_local_shared = 0;
        g_local_hash = 0;
        g_skip_exec = 0;
        plat_mutex_unlock(&g_cs_lock);
        return;
    }
    uint64_t now = plat_now_ms();
    uint64_t ev = 0;
    char flow[64] = "";
    int movie = movie_playing();
    int have_ev = 0;
    // Fast-path check: read only the EventMgr pointer unless it changed or 500ms passed.
    uint64_t mgr = 0;
    if (plat_mem_read(G_EVENTMGR_PTR, &mgr, 8) && mgr && plat_mem_read(mgr + 0x58, &ev, 8) && ev) {
        have_ev = 1;
        if (ev != g_last_ev_ptr || now - g_last_flow_read_ms >= 500) {
            read_current_event(c, &ev, flow);
            g_last_ev_ptr = ev;
            g_last_flow_read_ms = now;
        } else {
            plat_mutex_lock(&g_cs_lock);
            memcpy(flow, g_local_flow, sizeof flow);
            plat_mutex_unlock(&g_cs_lock);
        }
    } else {
        g_last_ev_ptr = 0;
        g_last_flow_read_ms = 0;
    }

    int in_cs = have_ev || movie;
    int shared = 0;
    if (flow[0]) {
        shared = is_shared_flow(flow);
    } else if (movie) {
        // Standalone movie without a local-only EventFlow (Blood Moon carries DmF_SY_BloodyMoon)
        snprintf(flow, sizeof flow, "MoviePlayback");
        shared = 1;
    }
    uint32_t hash = flow[0] ? game_flag_hash(flow) : (ev ? (uint32_t)(ev ^ (ev >> 32)) : 0);

    plat_mutex_lock(&g_cs_lock);
    g_my_id = my_id;
    g_is_ref = is_ref;

    // Expire stale peer cutscene entries after 10 minutes as a safety net
    for (int i = 0; i < COOP_PLAYERS; i++)
        if (g_peers[i].in_event && now - g_peers[i].since_ms > 600000ull)
            memset(&g_peers[i], 0, sizeof g_peers[i]);

    if (in_cs && (!g_local_in_event || (flow[0] && strcmp(flow, g_local_flow) != 0))) {
        g_local_in_event = 1;
        g_local_shared = shared;
        g_local_hash = hash;
        g_local_voted = 0;
        g_skip_exec = 0;
        snprintf(g_local_flow, sizeof g_local_flow, "%s", flow[0] ? flow : "Event");
        char line[128];
        snprintf(line, sizeof line, "e s %d %08x %d %s\n", g_my_id, g_local_hash, g_local_shared, g_local_flow);
        emit_locked(line);
        if (g_cs_probe || g_local_shared)
            rt_log("coop: cutscene: entered %s (%08x, %s, movie=%d)", g_local_flow, g_local_hash,
                   g_local_shared ? "shared" : "local", movie);
    } else if (!in_cs && g_local_in_event) {
        char line[64];
        snprintf(line, sizeof line, "e t %d %08x\n", g_my_id, g_local_hash);
        emit_locked(line);
        if (g_cs_probe || g_local_shared)
            rt_log("coop: cutscene: exited %s (%08x)", g_local_flow, g_local_hash);
        g_local_in_event = 0;
        g_local_shared = 0;
        g_local_hash = 0;
        g_local_flow[0] = 0;
        g_local_voted = 0;
        g_skip_exec = 0;
        g_local_left_ms = now;
    }

    // Stop synthetic skip pulse after the full sequence completes (prevents looping on unskippable scenes)
    if (g_skip_exec && now - g_skip_exec_ms > SKIP_RETRY_END_MS + 100) {
        g_skip_exec = 0;
        if (g_cs_probe) rt_log("coop: cutscene: skip pulse finished for %08x", g_skip_exec_hash);
    }
    plat_mutex_unlock(&g_cs_lock);
}

size_t coop_cutscene_lines(char *out, size_t cap) {
    plat_mutex_lock(&g_cs_lock);
    size_t n = g_nout;
    if (n > cap) n = 0;
    if (n) {
        memcpy(out, g_out, n);
        g_nout = 0;
        g_out[0] = 0;
    }
    plat_mutex_unlock(&g_cs_lock);
    return n;
}

void coop_cutscene_line(const char *line) {
    if (!line || line[0] != 'e' || line[1] != ' ') return;
    char op = line[2];
    int pid = -1, flag = 0;
    unsigned hash = 0;
    char flow[64] = "";
    uint64_t now = plat_now_ms();
    plat_mutex_lock(&g_cs_lock);
    if (op == 's' && sscanf(line + 4, "%d %x %d %63s", &pid, &hash, &flag, flow) >= 3 && pid >= 0 && pid < COOP_PLAYERS && pid != g_my_id) {
        g_peers[pid].in_event = 1;
        g_peers[pid].hash = hash;
        g_peers[pid].shared = flag != 0;
        g_peers[pid].voted = 0;
        g_peers[pid].since_ms = now;
        sanitize_flow(flow, g_peers[pid].flow);
        if (g_cs_probe || g_peers[pid].shared)
            rt_log("coop: cutscene: player %d entered %s (%08x, %s)", pid, g_peers[pid].flow[0] ? g_peers[pid].flow : "?",
                   hash, g_peers[pid].shared ? "shared" : "local");
    } else if (op == 't' && sscanf(line + 4, "%d %x", &pid, &hash) >= 1 && pid >= 0 && pid < COOP_PLAYERS && pid != g_my_id) {
        int was_match = g_peers[pid].in_event && g_peers[pid].hash == g_local_hash;
        memset(&g_peers[pid], 0, sizeof g_peers[pid]);
        if (was_match) check_quorum_locked(now, 1);
    } else if (op == 'v' && sscanf(line + 4, "%d %x %d", &pid, &hash, &flag) == 3 && pid >= 0 && pid < COOP_PLAYERS && pid != g_my_id) {
        if (g_peers[pid].in_event && g_peers[pid].hash == hash) {
            g_peers[pid].voted = flag != 0;
            if (g_cs_probe) rt_log("coop: cutscene: player %d vote=%d for %08x", pid, g_peers[pid].voted, hash);
            check_quorum_locked(now, 1);
        }
    } else if (op == 'k' && sscanf(line + 4, "%d %x", &pid, &hash) == 2 && pid >= 0 && pid < COOP_PLAYERS && pid != g_my_id) {
        if (cutscene_sync_enabled() && g_local_in_event && g_local_shared && g_local_hash == hash && !g_skip_exec) {
            g_skip_exec = 1;
            g_skip_exec_ms = now;
            g_skip_exec_hash = hash;
            rt_log("coop: cutscene: player %d triggered synchronized skip for %s (%08x)", pid, g_local_flow, hash);
        }
    }
    plat_mutex_unlock(&g_cs_lock);
}

// Host-level input filter called from input_poll() (via line_hooks.h).
void coop_cutscene_input_filter(uint64_t *buttons) {
    if (!buttons || !cutscene_sync_enabled()) return;
    uint64_t b = *buttons;
    uint64_t now = plat_now_ms();
    plat_mutex_lock(&g_cs_lock);
    uint64_t prev = g_prev_buttons;
    g_prev_buttons = b;

    if (!g_local_in_event || !g_local_shared || !g_local_hash) {
        plat_mutex_unlock(&g_cs_lock);
        return;
    }

    // 1. If a synchronized skip pulse is active, drive X -> + cleanly
    if (g_skip_exec && g_skip_exec_hash == g_local_hash) {
        uint64_t dt = now - g_skip_exec_ms;
        b &= ~((1ull << B_X) | (1ull << B_PLUS));
        if (dt < SKIP_X_MS) b |= (1ull << B_X);
        else if (dt >= SKIP_GAP_MS && dt < SKIP_PLUS_MS) b |= (1ull << B_PLUS);
        else if (dt >= SKIP_RETRY_START_MS && dt < SKIP_RETRY_END_MS) b |= (1ull << B_PLUS);
        *buttons = b;
        plat_mutex_unlock(&g_cs_lock);
        return;
    }

    int p = 0, v = 0;
    tally_locked(g_local_hash, &p, &v);
    if (p < 2) {
        // Only one player in this cutscene: zero friction, pass '+' straight through to TOTK
        plat_mutex_unlock(&g_cs_lock);
        return;
    }

    int policy = cutscene_skip_policy();
    int plus_now = (b & (1ull << B_PLUS)) != 0;
    int plus_edge = plus_now && !(prev & (1ull << B_PLUS));

    if (policy == SKIP_VOTE) {
        // Intercept '+' so a single player doesn't skip ahead of the party; toggle vote instead
        if (plus_now) b &= ~(1ull << B_PLUS);
        if (plus_edge) {
            g_local_voted = !g_local_voted;
            char line[64];
            snprintf(line, sizeof line, "e v %d %08x %d\n", g_my_id, g_local_hash, g_local_voted);
            emit_locked(line);
            if (g_cs_probe) rt_log("coop: cutscene: local skip vote=%d for %s (%08x)", g_local_voted, g_local_flow, g_local_hash);
            check_quorum_locked(now, 1);
        }
    } else if (policy == SKIP_HOST) {
        if (!g_is_ref) {
            // Non-host casts a request vote; host executes skip for everyone
            if (plus_now) b &= ~(1ull << B_PLUS);
            if (plus_edge) {
                g_local_voted = !g_local_voted;
                char line[64];
                snprintf(line, sizeof line, "e v %d %08x %d\n", g_my_id, g_local_hash, g_local_voted);
                emit_locked(line);
            }
        } else if (plus_edge) {
            char line[64];
            snprintf(line, sizeof line, "e k %d %08x\n", g_my_id, g_local_hash);
            emit_locked(line);
            rt_log("coop: cutscene: host skipping %s (%08x) for all players", g_local_flow, g_local_hash);
        }
    } else if (policy == SKIP_ANYONE) {
        if (plus_edge) {
            char line[64];
            snprintf(line, sizeof line, "e k %d %08x\n", g_my_id, g_local_hash);
            emit_locked(line);
            rt_log("coop: cutscene: skipping %s (%08x) for all players (policy=anyone)", g_local_flow, g_local_hash);
        }
    }

    *buttons = b;
    plat_mutex_unlock(&g_cs_lock);
}

int coop_cutscene_protected(void) {
    if (!cutscene_sync_enabled()) return 0;
    uint64_t now = plat_now_ms();
    plat_mutex_lock(&g_cs_lock);
    int prot = g_local_in_event || (g_local_left_ms && now - g_local_left_ms < PROTECT_GRACE_MS);
    plat_mutex_unlock(&g_cs_lock);
    return prot;
}

int coop_cutscene_peer_in_event(int id) {
    if (id < 0 || id >= COOP_PLAYERS || !cutscene_sync_enabled()) return 0;
    plat_mutex_lock(&g_cs_lock);
    int in = g_peers[id].in_event;
    plat_mutex_unlock(&g_cs_lock);
    return in;
}

int coop_cutscene_pending_or_active(void) {
    if (!cutscene_sync_enabled()) return 0;
    plat_mutex_lock(&g_cs_lock);
    int act = g_local_in_event || g_skip_exec;
    plat_mutex_unlock(&g_cs_lock);
    return act;
}

int coop_cutscene_hud_state(CoopCutsceneHud *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!cutscene_sync_enabled()) return 0;
    plat_mutex_lock(&g_cs_lock);
    if (g_local_in_event && g_local_shared && g_local_hash) {
        int p = 0, v = 0;
        tally_locked(g_local_hash, &p, &v);
        if (p >= 2) {
            out->active = 1;
            out->votes = v;
            out->participants = p;
            out->local_voted = g_local_voted;
            out->skip_policy = cutscene_skip_policy();
            out->is_ref = g_is_ref;
            snprintf(out->flow, sizeof out->flow, "%s", g_local_flow);
        }
    } else if (!g_local_in_event) {
        for (int i = 0; i < COOP_PLAYERS; i++) {
            if (i != g_my_id && g_peers[i].in_event && g_peers[i].shared) {
                out->remote_active = 1;
                out->remote_pid = i;
                snprintf(out->flow, sizeof out->flow, "%s", g_peers[i].flow);
                break;
            }
        }
    }
    plat_mutex_unlock(&g_cs_lock);
    return out->active || out->remote_active;
}
