// The other co-op players: what this game sends of its own Link, and what it keeps of theirs for their actor copies
// (coop_peer.inc, PROP-010: remote players are real game actors posed from these lines) and the name tags (ui/menu.cpp).
// Line smoothing adapted from the arnaldolima1 fork's net_mp.c (POS lines), MIT. The old Vulkan figure (link_figure.c,
// vk_figure.c: TASK-089's 24-figure cap) was removed with PROP-010 (Saito, 2026-11-29).
//
// Lines (tab-separated, so a field may be empty; coop.c carries them):
//   P id t x y z qx,qy,qz,qw anim:frame - - - skel gear-state   every COOP_SEND_MS: t the sender's clock in ms; three empty
//       fields (the old figure's palette, gear, right arm); skel = Link's skeleton (127 bones x q + mm, int16, base64);
//       gear-state = weapon,bow,shield states, bow charge, arrow, Zonai on (weapon, shield), battery amount, capacity
//       14th field (TASK-139): the horse shown with them ("" none): name,color,foot,nature,mane,reins,saddle,ridden,x,y,z,
//       qx,qy,qz,qw,47,skel,bind,hands (skel as the skeleton field; bind: ridden, the rider's ModelBind local to the saddle bone,
//       12 numbers split by ';'; hands: reins held, bit 0 left, bit 1 right, -1 unknown; an older game ignores the field)
//       15th field (TASK-177): the glider open ("" none): x,y,z,qx,qy,qz,qw,nb,skel (its Parasail actor's transform and nb bones,
//       packed as the skeleton field); an older game ignores it
//   W id name head upper lower character equip   when one changes, and every LOOK_MS (equip: weapon[+fuse]|shield[+fuse]|bow)
// A player whose lines stop (dropped, loading, dead: the sender says nothing then) freezes, and their copy goes after
// HIDE_MS until they come again (decided 2026-11-22, DECISIONS.md).
//
// Settings: TOTK_COOP_NAME (the name over this player's head in the others' games; else $USER).
// Test switch: TOTK_COOP_ECHO=1 sends this game's own Link back to itself as player COOP_PLAYERS-1, 2 m to his side (an actor
// copy of himself; host with no guest). TOTK_COOP_ECHO_DX=<m> moves it.
#define _GNU_SOURCE 1
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "char_model.h"
#include "cfg.h"
#include "coop_player.h"
#include "coop_math.h"
#include "host.h"
#include "coop_game.h"
#include "platform/platform.h"

int coop_death_active(void);   // coop.c (TASK-141): a co-op death is playing out (Game Over screen, Retry, reload)

enum {
    RING = 64,
    DELAY_MIN_MS = 50,
    DELAY_MAX_MS = 140,
    MAX_EXTRAP_MS = 80,
    HIDE_MS = 3000,
    GAP_MS = 1000,
    LOOK_MS = 5000,
    LOOK_POLL_MS = 200,
    SKEL_SEND_MS = 33,
    IDLE_SEND_MS = 80,
    TRAVEL_M = 50,
    ANIM_MAX = 48
};

// TASK-177: the glider (Parasail actor) a player has open, shown in the others' games as a copy (coop_peer.inc). Declared in
// coop_player.c and coop_peer.inc (coop_player.h is the core line's): keep both copies the same.
#ifndef GLIDER_BONES_MAX
#define GLIDER_BONES_MAX 32
// The game thread: this game's open glider (its transform, nb skeleton entries of 0x60 bytes); pos NULL: none open.
// bone / bind: its ModelBind to Link (the bone name and the 3x4 local, rows), "" / NULL: not bound.
void coop_player_set_glider(const float pos[3], const float rot9[9], const uint8_t *skel, int nb, const char *bone, const float bind[12]);
// Player k's open glider at the moment their figure is shown: place, rotation (x, y, z, w), bones (q + metres), bone count; bone
// and bind its ModelBind to their Link (bone "" when not sent). 0: none.
int coop_player_glider(int k, float pos[3], float rot[4], float skel[GLIDER_BONES_MAX][7], int *nb, char bone[32], float bind[12]);
#endif
typedef struct {
    float pos[3], q[4];      // q: the whole rotation (x, y, z, w)
    float vel[3];            // world linear velocity (m/s) for Cubic Hermite interpolation
    int has_vel;
    uint64_t carrier_key;    // moving synced actor/build key Link is standing on or driving (0 none)
    float cpos[3], cq[4];    // carrier-local position and quaternion
    uint64_t uh_key;         // active Ultrahand/Autobuild grabbed key (0 none)
    int64_t t;               // the sender's clock
    char anim[ANIM_MAX];
    float frame;             // NAN when not sent
    int gst[3], nocked;      // weapon, bow, shield state (0 none, 1 drawn, 2 sheathed, 3 thrown), arrow on the string
    float charge;            // bow charge (0 none)
    int has_gst, zon[2];     // the gear-state field came; Zonai device on the weapon / shield switched on
    float batt[2];           // their battery: amount, capacity (energy units; capacity 0 none)
    float batt_extra, batt_inf;
    uint32_t batt_flags;
    int has_skel;            // the sender's skeleton (game_player_skeleton), per bone q x, y, z, w (x 32767) and
    int16_t skel[127][7];    // translation x, y, z (mm), in Link_RaulSkin's bone order
    int has_horse;           // TASK-139: the horse field came with a horse in it
    float hpos[3], hq[4];    // its place and rotation
    int16_t hskel[HORSE_BONES][7];   // its bones (packed as skel)
    CoopHorseLook hlook;
    int has_glider, gnb;     // TASK-177: the glider field came with an open glider; its bone count
    float gpos[3], gq[4];
    int16_t gskel[GLIDER_BONES_MAX][7];
    char gbone[32];          // its ModelBind bone on their Link ("" none) and local
    float gbind[12];
} Sample;

static PlatMutex lock = PLAT_MUTEX_INIT;
static struct {
    int known;
    char name[COOP_NAME], look[3][48];
    uint32_t dye[3];         // ColorVariation enum hash for head/upper/lower
    uint32_t parasail_pat;   // PlayerStatus.ParasailPattern enum hash
    char chr[32];            // the character they are drawn as, "" Link
    char equip[200];         // W line's 8th field
    Sample ring[RING];
    int n, head;
    double offset;           // EMA estimate of (local_ms - sender_ms)
    double jitter;           // EMA jitter estimate (ms) for adaptive playout delay
    uint64_t at_ms;          // when the last sample came
    int shown;               // seen lately (name tag)
    float feet[3];
    uint64_t last_uh_key;
    uint64_t last_carrier_key;
    CoopBatteryState last_batt;
} g[COOP_PLAYERS];
static volatile int32_t g_relook = 1;
static int g_echo;
static float g_echo_dx = 2;   // TOTK_COOP_ECHO_DX: how far east the echo stands

// The story characters a player can be drawn as (char_model.py CHARS; TOTK_COOP_CHARACTER), "" or "link": Link.
static int char_valid(const char *c) {
    static const char *const ids[] = {"zelda", "zelda_dress", "riju", "tulin", "purah", "teba", "yona", "mineru"};
    for (size_t i = 0; c && i < sizeof ids / sizeof *ids; i++)
        if (!strcmp(c, ids[i])) return 1;
    return 0;
}

// ---- what this game sends

static void clean(char *s) {   // a name: no tabs, line ends or other control bytes
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7f) *s = ' ';
}

static const char *my_name(void) {
    static char name[COOP_NAME];
    const char *e = cfg_get("TOTK_COOP_NAME");
    if (!e || !*e) e = getenv("USER");
    if (!e || !*e) e = getenv("USERNAME");   // TASK-150: Windows
    snprintf(name, sizeof name, "%s", e && *e ? e : "Player");
    clean(name);
    return name;
}

// The character this player is drawn as in the others' games (TOTK_COOP_CHARACTER). With character models installed
// (char_model.c) the game draws this session's character, the setting at start: the others see that one too.
static const char *my_char(void) {
    static char ch[32];
    const char *e = cfg_value("TOTK_COOP_CHARACTER");   // the F1 row (Game modifications), totk.ini or the launcher
    if (char_model_on()) e = char_model_drawn();
    snprintf(ch, sizeof ch, "%s", e && char_valid(e) ? e : "");
    return ch;
}

// ---- the skeleton field (the 12th of a P line): 127 bones x 7 int16 (little-endian), base64 (A-Z a-z 0-9 + /)
static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static size_t b64_enc(const uint8_t *in, size_t n, char *out) {
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = kB64[v >> 18 & 63], out[o++] = kB64[v >> 12 & 63];
        out[o++] = i + 1 < n ? kB64[v >> 6 & 63] : '=', out[o++] = i + 2 < n ? kB64[v & 63] : '=';
    }
    out[o] = 0;
    return o;
}
static int b64_val(char c) {
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}
static size_t b64_dec(const char *in, uint8_t *out, size_t cap) {
    size_t o = 0;
    uint32_t v = 0;
    int bits = 0;
    for (; *in && *in != '='; in++) {
        int d = b64_val(*in);
        if (d < 0) return 0;
        v = v << 6 | (uint32_t)d, bits += 6;
        if (bits >= 8) { bits -= 8; if (o < cap) out[o++] = (uint8_t)(v >> bits); }
    }
    return o;
}
// A skeleton entry (0x60 bytes: flags, scale, X/Y/Z axis columns, translation) to q + mm and back.
static void skel_pack(const uint8_t *e, int16_t out[7]) {
    float m[3][3], t[3], q[4];
    for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) memcpy(&m[r][c], e + 0x20 + 0x10 * c + 4 * r, 4);
    memcpy(t, e + 0x50, 12);
    float tr = m[0][0] + m[1][1] + m[2][2];
    if (tr > 0) { float k = sqrtf(tr + 1) * 2; q[3] = k / 4, q[0] = (m[2][1] - m[1][2]) / k, q[1] = (m[0][2] - m[2][0]) / k, q[2] = (m[1][0] - m[0][1]) / k; }
    else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) { float k = sqrtf(1 + m[0][0] - m[1][1] - m[2][2]) * 2; q[3] = (m[2][1] - m[1][2]) / k, q[0] = k / 4, q[1] = (m[0][1] + m[1][0]) / k, q[2] = (m[0][2] + m[2][0]) / k; }
    else if (m[1][1] > m[2][2]) { float k = sqrtf(1 + m[1][1] - m[0][0] - m[2][2]) * 2; q[3] = (m[0][2] - m[2][0]) / k, q[0] = (m[0][1] + m[1][0]) / k, q[1] = k / 4, q[2] = (m[1][2] + m[2][1]) / k; }
    else { float k = sqrtf(1 + m[2][2] - m[0][0] - m[1][1]) * 2; q[3] = (m[1][0] - m[0][1]) / k, q[0] = (m[0][2] + m[2][0]) / k, q[1] = (m[1][2] + m[2][1]) / k, q[2] = k / 4; }
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int c = 0; c < 4; c++) out[c] = (int16_t)lrintf((l > 1e-6f ? q[c] / l : c == 3) * 32767);
    for (int c = 0; c < 3; c++) { float v = t[c] * 1000; out[4 + c] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : lrintf(v)); }
}

// ---- TASK-139: the horse field (the 14th of a P line): the game thread (coop_peer.inc) leaves the raw values here every frame,
// coop_player_lines packs them when it sends (as Link's skeleton), so the packing runs at the send rate, not every frame
static struct { int has; CoopHorseLook look; float pos[3], rot9[9]; uint8_t skel[HORSE_BONES][0x60]; } g_horse;   // under lock
static void rot9_quat(const float r[9], float q[4]) {   // row-major 3x3 (quat_to_rot9's layout) -> x, y, z, w
    float tr = r[0] + r[4] + r[8], k;
    if (tr > 0) k = sqrtf(tr + 1) * 2, q[3] = k / 4, q[0] = (r[7] - r[5]) / k, q[1] = (r[2] - r[6]) / k, q[2] = (r[3] - r[1]) / k;
    else if (r[0] > r[4] && r[0] > r[8]) k = sqrtf(1 + r[0] - r[4] - r[8]) * 2, q[3] = (r[7] - r[5]) / k, q[0] = k / 4, q[1] = (r[1] + r[3]) / k, q[2] = (r[2] + r[6]) / k;
    else if (r[4] > r[8]) k = sqrtf(1 + r[4] - r[0] - r[8]) * 2, q[3] = (r[2] - r[6]) / k, q[0] = (r[1] + r[3]) / k, q[1] = k / 4, q[2] = (r[5] + r[7]) / k;
    else k = sqrtf(1 + r[8] - r[0] - r[4]) * 2, q[3] = (r[3] - r[1]) / k, q[0] = (r[2] + r[6]) / k, q[1] = (r[5] + r[7]) / k, q[2] = k / 4;
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int c = 0; c < 4; c++) q[c] = l > 1e-6f ? q[c] / l : c == 3;
}
void coop_player_set_horse(const CoopHorseLook *look, const float pos[3], const float rot9[9], const uint8_t *skel) {
    plat_mutex_lock(&lock);
    g_horse.has = look && pos && rot9 && skel;
    if (g_horse.has) {
        g_horse.look = *look;
        memcpy(g_horse.pos, pos, sizeof g_horse.pos), memcpy(g_horse.rot9, rot9, sizeof g_horse.rot9), memcpy(g_horse.skel, skel, sizeof g_horse.skel);
    }
    plat_mutex_unlock(&lock);
}
// ---- TASK-177: the glider field (the 15th of a P line), as the horse's
static struct { int has, nb; float pos[3], rot9[9], bind[12]; char bone[32]; uint8_t skel[GLIDER_BONES_MAX][0x60]; } g_glider;   // under lock
void coop_player_set_glider(const float pos[3], const float rot9[9], const uint8_t *skel, int nb, const char *bone, const float bind[12]) {
    plat_mutex_lock(&lock);
    g_glider.has = pos && rot9 && skel && nb > 0 && nb <= GLIDER_BONES_MAX;
    if (g_glider.has) {
        g_glider.nb = nb;
        memcpy(g_glider.pos, pos, sizeof g_glider.pos), memcpy(g_glider.rot9, rot9, sizeof g_glider.rot9);
        memcpy(g_glider.skel, skel, (size_t)nb * 0x60);
        snprintf(g_glider.bone, sizeof g_glider.bone, "%s", bone && bind ? bone : "");
        if (bind) memcpy(g_glider.bind, bind, sizeof g_glider.bind);
    }
    plat_mutex_unlock(&lock);
}
static void glider_field(char *f, size_t cap) {
    static __typeof__(g_glider) g;
    static int16_t packed[GLIDER_BONES_MAX][7];
    static char sk64[GLIDER_BONES_MAX * 14 * 4 / 3 + 8];
    plat_mutex_lock(&lock);
    g = g_glider;
    plat_mutex_unlock(&lock);
    f[0] = 0;
    if (!g.has) return;
    float q[4];
    rot9_quat(g.rot9, q);
    for (int i = 0; i < g.nb; i++) skel_pack(g.skel[i], packed[i]);
    b64_enc((const uint8_t *)packed, (size_t)g.nb * 14, sk64);
    char bind[200] = "";
    for (int i = 0; g.bone[0] && i < 12; i++) snprintf(bind + strlen(bind), sizeof bind - strlen(bind), "%s%.4f", i ? ";" : "", g.bind[i]);
    snprintf(f, cap, "%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%.4f,%d,%s,%s,%s", g.pos[0], g.pos[1], g.pos[2], q[0], q[1], q[2], q[3], g.nb, sk64, g.bone, bind);
}
static void horse_field(char *f, size_t cap) {   // the 14th field from a copy of g_horse taken under the lock
    static __typeof__(g_horse) h;
    static int16_t packed[HORSE_BONES][7];
    static char sk64[HORSE_BONES * 14 * 4 / 3 + 8];
    plat_mutex_lock(&lock);
    h = g_horse;
    plat_mutex_unlock(&lock);
    f[0] = 0;
    if (!h.has) return;
    float q[4];
    rot9_quat(h.rot9, q);
    for (int i = 0; i < HORSE_BONES; i++) skel_pack(h.skel[i], packed[i]);
    b64_enc((const uint8_t *)packed, sizeof packed, sk64);
    char bind[200] = "";
    for (int i = 0; h.look.has_bind && i < 12; i++) snprintf(bind + strlen(bind), sizeof bind - strlen(bind), "%s%.4f", i ? ";" : "", h.look.bind[i]);
    const CoopHorseLook *l = &h.look;
    snprintf(f, cap, "%s,%d,%d,%d,%s,%s,%s,%d,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%.4f,%d,%s,%s,%d", l->name, l->color, l->foot, l->nature, l->tack[0],
             l->tack[1], l->tack[2], l->ridden, h.pos[0], h.pos[1], h.pos[2], q[0], q[1], q[2], q[3], HORSE_BONES, sk64, bind, l->hands);
}

static void q_mul(const float a[4], const float b[4], float out[4]) {
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    float l = sqrtf(x * x + y * y + z * z + w * w);
    if (l > 1e-6f) out[0] = x / l, out[1] = y / l, out[2] = z / l, out[3] = w / l;
    else out[0] = 0, out[1] = 0, out[2] = 0, out[3] = 1;
}
static void q_rot_vec(const float q[4], const float v[3], float out[3]) {
    float tx = 2.0f * (q[1] * v[2] - q[2] * v[1]);
    float ty = 2.0f * (q[2] * v[0] - q[0] * v[2]);
    float tz = 2.0f * (q[0] * v[1] - q[1] * v[0]);
    out[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    out[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    out[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}
static void q_slerp(const float a[4], const float b0[4], float u, float out[4]) {
    float b[4] = {b0[0], b0[1], b0[2], b0[3]};
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) d = -d, b[0] = -b[0], b[1] = -b[1], b[2] = -b[2], b[3] = -b[3];
    if (d > 0.9995f) {
        float l = 0;
        for (int c = 0; c < 4; c++) out[c] = a[c] + (b[c] - a[c]) * u, l += out[c] * out[c];
        l = sqrtf(l);
        for (int c = 0; c < 4; c++) out[c] = l > 1e-6f ? out[c] / l : (c == 3);
        return;
    }
    if (d > 1.0f) d = 1.0f;
    float th = acosf(d), s = sinf(th);
    float wa = sinf((1.0f - u) * th) / s, wb = sinf(u * th) / s;
    float l = 0;
    for (int c = 0; c < 4; c++) out[c] = a[c] * wa + b[c] * wb, l += out[c] * out[c];
    if (!(l > 1e-6f)) out[0] = out[1] = out[2] = 0, out[3] = 1;   // (from a line of zeros)
}
static int64_t adaptive_delay_ms(int k) {
    int64_t d = (int64_t)llround(45.0 + 2.0 * g[k].jitter);
    if (d < DELAY_MIN_MS) d = DELAY_MIN_MS;
    if (d > DELAY_MAX_MS) d = DELAY_MAX_MS;
    return d;
}

size_t coop_player_lines(char *out, size_t cap, int id) {
    float p[3], q[4], frame;
    static char anim[64], last_anim[64];
    static char look_sent[3][48], chr_sent[32], equip_sent[200];
    static uint32_t dye_sent[3], pat_sent;
    static uint64_t look_at, look_check, last_p_ms, last_skel_ms;
    static float last_p[3], last_q[4];
    static int have_last_p;
    static uint64_t last_carrier_probe;
    int life;
    size_t len = 0;
    if (game_player_life(&life, NULL) && life <= 0 && !coop_death_active()) return 0;
    if (!game_player_pos(p) || !game_player_quat(q)) return 0;  // no world: loading, the title
    uint64_t now = plat_now_ms();
    char look[3][48] = {{0}};
    if (g_relook || now - look_check >= LOOK_POLL_MS) {
        look_check = now;
        int ok = game_player_armor(look);
        if (!ok) memcpy(look, look_sent, sizeof look);
        static int why;
        if (!ok && !why++) rt_log("coop: worn armor not read");
        uint32_t dye[3] = {0, 0, 0}, pat = 0;
        if (!game_player_armor_dye(dye)) memcpy(dye, dye_sent, sizeof dye);
        if (!game_player_parasail_pattern(&pat)) pat = pat_sent;
        const char *ch = my_char();
        int chr_new = strcmp(ch, chr_sent) != 0;
        char eq[5][64], equip[200] = "";
        if (game_player_equip(eq))
            snprintf(equip, sizeof equip, "%s%s%s|%s%s%s|%s", eq[0], eq[3][0] ? "+" : "", eq[3], eq[1], eq[4][0] ? "+" : "", eq[4], eq[2]);
        else
            snprintf(equip, sizeof equip, "%s", equip_sent);
        int equip_new = strcmp(equip, equip_sent) != 0;
        int dye_new = memcmp(dye, dye_sent, sizeof dye) != 0 || pat != pat_sent;
        if (g_relook || chr_new || equip_new || dye_new || memcmp(look, look_sent, sizeof look) || now - look_at >= LOOK_MS) {
            len += (size_t)snprintf(out + len, cap - len, "W\t%d\t%s\t%s\t%s\t%s\t%s\t%s\t%x,%x,%x,%x\n",
                                    id, my_name(), look[0], look[1], look[2], ch, equip, dye[0], dye[1], dye[2], pat);
            if (equip_new) rt_log("coop: armed with %s", equip);
            snprintf(equip_sent, sizeof equip_sent, "%s", equip);
            if (g_relook || memcmp(look, look_sent, sizeof look))
                rt_log("coop: wearing head '%s' upper '%s' lower '%s'", look[0], look[1], look[2]);
            if (g_relook || chr_new) rt_log("coop: drawn in the others' games as %s", *ch ? ch : "Link");
            memcpy(look_sent, look, sizeof look), memcpy(dye_sent, dye, sizeof dye), pat_sent = pat, look_at = now, g_relook = 0;
            snprintf(chr_sent, sizeof chr_sent, "%s", ch);
        }
    }
    // Compute world velocity from previous sample
    float vel[3] = {0, 0, 0};
    int moved = !have_last_p;
    if (have_last_p && now > last_p_ms) {
        float dt = (float)(now - last_p_ms) / 1000.0f;
        float dp = fabsf(p[0] - last_p[0]) + fabsf(p[1] - last_p[1]) + fabsf(p[2] - last_p[2]);
        float dq = fabsf(q[0] - last_q[0]) + fabsf(q[1] - last_q[1]) + fabsf(q[2] - last_q[2]) + fabsf(q[3] - last_q[3]);
        if (dp > 0.004f || dq > 0.002f) moved = 1;
        if (dt > 0.002f && dt < 0.5f && dp < 25.0f) {
            for (int c = 0; c < 3; c++) vel[c] = (p[c] - last_p[c]) / dt;
        }
    }
    // Carrier-relative transform when standing on / steering a moving synced craft
    float cp[3] = {0, 0, 0}, cq[4] = {0, 0, 0, 1};
    uint64_t carrier = coop_p2_carrier_near(p, cp, cq);
    char car_fld[160] = "";
    if (carrier) {
        float inv_q[4] = {-cq[0], -cq[1], -cq[2], cq[3]};
        float rel[3] = {p[0] - cp[0], p[1] - cp[1], p[2] - cp[2]}, lp[3], lq[4];
        q_rot_vec(inv_q, rel, lp);
        q_mul(inv_q, q, lq);
        snprintf(car_fld, sizeof car_fld, "%llx,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%.4f",
                 (unsigned long long)carrier, lp[0], lp[1], lp[2], lq[0], lq[1], lq[2], lq[3]);
        moved = 1;
    }
    if (carrier != last_carrier_probe) {
        static int probe_c = -1;
        if (probe_c < 0) { const char *e = getenv("TOTK_COOP_PROBE_CARRIER"); probe_c = e && atoi(e) > 0; }
        if (probe_c) rt_log("coop: carrier probe: %016llx -> %016llx", (unsigned long long)last_carrier_probe, (unsigned long long)carrier);
        last_carrier_probe = carrier;
    }
    uint64_t uh_key = coop_p2_local_uh_key();
    if (uh_key) moved = 1;

    char an[96] = "";
    anim[0] = 0;
    if (game_player_anim(anim, ANIM_MAX, &frame)) {
        if (isfinite(frame)) snprintf(an, sizeof an, "%s:%.2f", anim, frame);
        else snprintf(an, sizeof an, "%s", anim);
    }
    int anim_changed = strcmp(anim, last_anim) != 0;
    if (anim_changed) moved = 1;

    int gst[3] = {0, 0, 0}, nocked = 0;
    float charge = 0;
    char gs[96] = "";
    int zon[2] = {0, 0};
    CoopBatteryState bst;
    memset(&bst, 0, sizeof bst);
    game_player_zonai(zon);
    if (!coop_battery_own_ext(&bst)) {
        float b2[2] = {0, 0};
        if (coop_battery_own(b2)) bst.amount = b2[0], bst.capacity = b2[1];
    }
    if (game_player_gear_state(gst, &charge, &nocked))
        snprintf(gs, sizeof gs, "%d,%d,%d,%.3f,%d,%d,%d,%.0f,%.0f", gst[0], gst[1], gst[2], charge, nocked, zon[0], zon[1], bst.amount, bst.capacity);
    if (nocked || charge > 0.01f || (bst.flags & 4)) moved = 1;

    // Adaptive cadence: throttle idle players to ~12.5 Hz (80 ms); active players send at full 60 Hz!
    if (!moved && have_last_p && now - last_p_ms < IDLE_SEND_MS) return len;

    memcpy(last_p, p, 12), memcpy(last_q, q, 16), last_p_ms = now, have_last_p = 1;
    snprintf(last_anim, sizeof last_anim, "%s", anim);

    // Adaptive skeleton cadence: send full 127-bone skeleton at 30 Hz (or on animation change) to halve bandwidth while keeping 60 Hz root motion
    static uint8_t sk[127][0x60];
    static int16_t packed[127][7];
    static char skel[2600];
    skel[0] = 0;
    static uint32_t n_snap, n_direct;
    static uint64_t said_at;
    int want_skel = !last_skel_ms || anim_changed || (now - last_skel_ms >= SKEL_SEND_MS);
    if (want_skel) {
        int got = game_player_pose_snapshot(sk) == 127 ? (n_snap++, 1) : game_player_skeleton(sk) == 127 ? (n_direct++, 1) : 0;
        if (got) {
            for (int i = 0; i < 127; i++) skel_pack(sk[i], packed[i]);
            b64_enc((const uint8_t *)packed, sizeof packed, skel);
            last_skel_ms = now;
        }
    }
    if (now - (int64_t)said_at >= 60000) {
        if (said_at) rt_log("coop: pose sent: %u from the finished frame, %u read directly (no recent capture; %u captures in all)", n_snap, n_direct,
                            game_player_pose_captures());
        said_at = (uint64_t)now, n_snap = n_direct = 0;
    }

    char vel_fld[48];
    snprintf(vel_fld, sizeof vel_fld, "%.3f,%.3f,%.3f", vel[0], vel[1], vel[2]);
    char ext_fld[80];
    snprintf(ext_fld, sizeof ext_fld, "%llx,%.1f,%.1f,%u", (unsigned long long)uh_key, bst.extra, bst.inf_timer, bst.flags);

    static char horse[2048];   // ~1.2 KB: 880 base64 bones + look, transform, bind
    horse_field(horse, sizeof horse);
    static char glider[1024];  // TASK-177 widened from 768 so 32-bone gliders with bind never truncate
    glider_field(glider, sizeof glider);
    int k = snprintf(out + len, cap - len, "P\t%d\t%lld\t%.3f\t%.3f\t%.3f\t%.4f,%.4f,%.4f,%.4f\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", id, (long long)now,
                     p[0], p[1], p[2], q[0], q[1], q[2], q[3], an, vel_fld, car_fld, ext_fld, skel, gs, horse, glider);
    if (k <= 0 || (size_t)k >= cap - len) return len;
    return len + (size_t)k;
}

void coop_player_connected(void) { g_relook = 1; }

// ---- what the other games send

static void take_sample(int id, const Sample *s) {
    uint64_t now = plat_now_ms();
    int fresh = g[id].n == 0;
    if (!fresh) {   // the sender's clock went back, a long gap, or fast travel: start over cleanly (snap, never streak)
        const Sample *last = &g[id].ring[(g[id].head + RING - 1) % RING];
        float d = hypotf(s->pos[0] - last->pos[0], s->pos[2] - last->pos[2]) + fabsf(s->pos[1] - last->pos[1]);
        if (s->t <= last->t || s->t - last->t > GAP_MS || d > TRAVEL_M) fresh = 1;
    }
    double off = (double)((int64_t)now - s->t);
    if (fresh) {
        g[id].n = 0, g[id].head = 0;
        g[id].offset = off;
        g[id].jitter = 10.0;
    } else {
        double err = off - g[id].offset;
        // Fast pull-down on lower-latency packets, gentle EMA drift upward (eliminates the +62.5 ms/s sawtooth bug)
        if (err < 0) g[id].offset += err * 0.15;
        else g[id].offset += err * 0.01;
        double ae = fabs(err);
        if (ae > 100.0) ae = 100.0;
        g[id].jitter = g[id].jitter * 0.92 + ae * 0.08;
    }
    g[id].ring[g[id].head] = *s;
    g[id].head = (g[id].head + 1) % RING;
    if (g[id].n < RING) g[id].n++;
    g[id].last_uh_key = s->uh_key;
    g[id].last_carrier_key = s->carrier_key;
    if (s->has_gst) {
        g[id].last_batt.amount = s->batt[0];
        g[id].last_batt.capacity = s->batt[1];
        g[id].last_batt.extra = s->batt_extra;
        g[id].last_batt.inf_timer = s->batt_inf;
        g[id].last_batt.flags = s->batt_flags;
    }
    if (!g[id].known || now - g[id].at_ms > HIDE_MS)
        rt_log("coop: player %d (%s) at %.1f %.1f %.1f, pose %s", id, g[id].name, s->pos[0], s->pos[1], s->pos[2],
               s->has_skel ? "yes" : "no");
    g[id].known = 1;
    g[id].at_ms = now;
}

// What a player's figure holds, "<weapon>[+part]|<shield>[+part]|<bow>", each may be empty: names of weapons, or the line says nothing.
static int equip_ok(const char *e) {
    for (int i = 0; i < 3; i++) {
        size_t n = strcspn(e, "|");
        char one[64];
        if (n >= sizeof one) return 0;
        memcpy(one, e, n), one[n] = 0;
        char *part = strchr(one, '+');
        if (part) *part++ = 0;
        if (one[0] ? strncmp(one, "Weapon_", 7) || !plain_name(one, 47) || (part && !plain_name(part, 47)) : part != NULL) return 0;
        e += n;
        if (*e == '|' && i < 2) e++;
        else if (*e) return 0;
    }
    return 1;
}
static float within(float v, float most) { return v >= 0 && v <= most ? v : 0; }   // (0 for a NaN)
static int numbers12(const char *s, float out[12]) {   // "a;b;.." twelve numbers of a place on another's skeleton
    for (int k = 0; k < 12; k++) {
        char *end;
        out[k] = strtof(s, &end);
        if (end == s || !sane3(&out[k], 1, 1000) || (*end && *end != ';')) return 0;
        s = *end ? end + 1 : end;
    }
    return 1;
}
static void horse_parse(char *fld, Sample *s);   // TASK-139, below
static void glider_parse(char *fld, Sample *s);   // TASK-177, below
void coop_player_line(char *line) {
    char *f[16] = {0};
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p && n < 16; p++)
        if (*p == '\t') *p = 0, f[n++] = p + 1;
    if (n < 3) return;
    int id = atoi(f[1]);
    if (id < 0 || id >= COOP_PLAYERS) return;
    if (f[0][0] == 'W' && n >= 6) {
        plat_mutex_lock(&lock);
        snprintf(g[id].name, sizeof g[id].name, "%s", f[2]);
        clean(g[id].name);
        for (int k = 0; k < 3; k++) {   // zeroed first: compared whole
            memset(g[id].look[k], 0, sizeof g[id].look[k]);
            if (!strncmp(f[3 + k], "Armor_", 6) && plain_name(f[3 + k], 47)) snprintf(g[id].look[k], sizeof g[id].look[k], "%s", f[3 + k]);
        }
        memset(g[id].chr, 0, sizeof g[id].chr);
        if (n >= 7 && char_valid(f[6])) snprintf(g[id].chr, sizeof g[id].chr, "%s", f[6]);
        if (n >= 8 && equip_ok(f[7])) snprintf(g[id].equip, sizeof g[id].equip, "%s", f[7]);
        if (n >= 9 && f[8][0]) {
            unsigned d0 = 0, d1 = 0, d2 = 0, pat = 0;
            if (sscanf(f[8], "%x,%x,%x,%x", &d0, &d1, &d2, &pat) >= 3) {
                g[id].dye[0] = d0, g[id].dye[1] = d1, g[id].dye[2] = d2, g[id].parasail_pat = pat;
            }
        }
        plat_mutex_unlock(&lock);
        return;
    }
    if (f[0][0] != 'P' || n < 10) return;
    static _Thread_local Sample s;   // the network thread (and the game's, with the echo)
    memset(&s, 0, sizeof s);
    s.t = strtoll(f[2], NULL, 10);
    if (s.t < 0 || s.t > 1ll << 52) return;
    for (int c = 0; c < 3; c++) {
        s.pos[c] = (float)atof(f[3 + c]);
        if (!isfinite(s.pos[c]) || fabsf(s.pos[c]) > 1e5f) return;
    }
    float l = 0;
    if (sscanf(f[6], "%f,%f,%f,%f", &s.q[0], &s.q[1], &s.q[2], &s.q[3]) != 4) return;
    for (int c = 0; c < 4; c++) l += s.q[c] * s.q[c];
    l = sqrtf(l);
    if (!(l > 0.5f && l < 1.5f)) return;
    for (int c = 0; c < 4; c++) s.q[c] /= l;
    s.frame = NAN;
    char *colon = strchr(f[7], ':');
    if (colon) {
        *colon = 0;
        float fr = (float)atof(colon + 1);
        if (isfinite(fr) && fr >= 0 && fr < 1e5f) s.frame = fr;
    }
    snprintf(s.anim, sizeof s.anim, "%s", f[7]);
    // f[8]: velocity (vx,vy,vz)
    if (f[8][0] && sscanf(f[8], "%f,%f,%f", &s.vel[0], &s.vel[1], &s.vel[2]) == 3 &&
        isfinite(s.vel[0] + s.vel[1] + s.vel[2]) && fabsf(s.vel[0]) < 200.0f && fabsf(s.vel[1]) < 200.0f && fabsf(s.vel[2]) < 200.0f) {
        s.has_vel = 1;
    }
    // f[9]: carrier-relative transform (key,lx,ly,lz,lqx,lqy,lqz,lqw)
    if (f[9][0]) {
        unsigned long long ck = 0;
        float lp[3], lq[4];
        if (sscanf(f[9], "%llx,%f,%f,%f,%f,%f,%f,%f", &ck, &lp[0], &lp[1], &lp[2], &lq[0], &lq[1], &lq[2], &lq[3]) == 8 && ck) {
            float ql = sqrtf(lq[0] * lq[0] + lq[1] * lq[1] + lq[2] * lq[2] + lq[3] * lq[3]);
            if (ql > 0.5f && ql < 1.5f && sane3(lp, 3, 1000)) {
                s.carrier_key = ck;
                memcpy(s.cpos, lp, 12);
                for (int c = 0; c < 4; c++) s.cq[c] = lq[c] / ql;
            }
        }
    }
    // f[10]: Ultrahand grab key + extended battery state (uh_key,extra,inf_timer,flags)
    if (n >= 11 && f[10][0]) {
        unsigned long long uk = 0;
        float be = 0, bi = 0;
        unsigned bf = 0;
        if (sscanf(f[10], "%llx,%f,%f,%u", &uk, &be, &bi, &bf) >= 1) {
            s.uh_key = uk;
            s.batt_extra = within(be, 1e6f), s.batt_inf = within(bi, 1e6f);
            s.batt_flags = bf;
        }
    }
    s.has_gst = n >= 13 && sscanf(f[12], "%d,%d,%d,%f,%d,%d,%d,%f,%f", &s.gst[0], &s.gst[1], &s.gst[2], &s.charge, &s.nocked, &s.zon[0], &s.zon[1],
                                  &s.batt[0], &s.batt[1]) >= 5;   // PROP-010
    s.charge = within(s.charge, 100), s.batt[0] = within(s.batt[0], 1e6f), s.batt[1] = within(s.batt[1], 1e6f);
    s.has_skel = n >= 12 && f[11][0] && b64_dec(f[11], (uint8_t *)s.skel, sizeof s.skel) == sizeof s.skel;   // PROP-010
    if (n >= 14 && f[13][0]) horse_parse(f[13], &s);   // TASK-139
    if (n >= 15 && f[14][0]) glider_parse(f[14], &s);   // TASK-177
    plat_mutex_lock(&lock);
    take_sample(id, &s);
    plat_mutex_unlock(&lock);
}

// TASK-177: the glider field into a sample; a malformed field leaves it without one.
static void glider_parse(char *fld, Sample *s) {
    char *t[11];
    int n = 0;
    t[n++] = fld;
    for (char *p = fld; *p && n < 11; p++)
        if (*p == ',') *p = 0, t[n++] = p + 1;
    if (n < 9) return;
    float l = 0;
    for (int c = 0; c < 3; c++) {
        s->gpos[c] = (float)atof(t[c]);
        if (!isfinite(s->gpos[c]) || fabsf(s->gpos[c]) > 1e5f) return;
    }
    for (int c = 0; c < 4; c++) s->gq[c] = (float)atof(t[3 + c]), l += s->gq[c] * s->gq[c];
    l = sqrtf(l);
    int nb = atoi(t[7]);
    if (!(l > 0.5f && l < 1.5f) || nb <= 0 || nb > GLIDER_BONES_MAX) return;
    for (int c = 0; c < 4; c++) s->gq[c] /= l;
    if (b64_dec(t[8], (uint8_t *)s->gskel, (size_t)nb * 14) != (size_t)nb * 14) return;
    s->gnb = nb, s->has_glider = 1;
    if (n >= 11 && plain_name(t[9], sizeof s->gbone - 1) && numbers12(t[10], s->gbind)) snprintf(s->gbone, sizeof s->gbone, "%s", t[9]);   // its bind
}
// TASK-139: the horse field (see the header) into a sample; a malformed field leaves it without a horse.
static void horse_parse(char *fld, Sample *s) {
    char *t[19];
    int n = 0;
    t[n++] = fld;
    for (char *p = fld; *p && n < 19; p++)
        if (*p == ',') *p = 0, t[n++] = p + 1;
    if (n < 19) return;
    CoopHorseLook *h = &s->hlook;
    memset(h, 0, sizeof *h);
    snprintf(h->name, sizeof h->name, "%s", t[0]);
    h->color = atoi(t[1]), h->foot = atoi(t[2]), h->nature = atoi(t[3]);
    if (h->color < -1 || h->color > 255 || h->foot < -1 || h->foot > 255 || h->nature < -1 || h->nature > 255) return;
    for (int i = 0; i < 3; i++) if (plain_name(t[4 + i], sizeof h->tack[i] - 1)) snprintf(h->tack[i], sizeof h->tack[i], "%s", t[4 + i]);
    h->ridden = atoi(t[7]);
    float l = 0;
    for (int c = 0; c < 3; c++) {
        s->hpos[c] = (float)atof(t[8 + c]);
        if (!isfinite(s->hpos[c]) || fabsf(s->hpos[c]) > 1e5f) return;
    }
    for (int c = 0; c < 4; c++) s->hq[c] = (float)atof(t[11 + c]), l += s->hq[c] * s->hq[c];
    l = sqrtf(l);
    if (!(l > 0.5f && l < 1.5f) || atoi(t[15]) != HORSE_BONES) return;
    for (int c = 0; c < 4; c++) s->hq[c] /= l;
    if (b64_dec(t[16], (uint8_t *)s->hskel, sizeof s->hskel) != sizeof s->hskel) return;
    h->has_bind = numbers12(t[17], h->bind);   // the rider's bind local
    h->hands = t[18][0] ? atoi(t[18]) : -1;
    clean(h->name);
    s->has_horse = h->name[0] != 0;
}

// Reconstruct world pose from interpolation buffer (Cubic Hermite + SLERP + decaying <80ms extrapolation + carrier-relative reconstruction).
// Caller MUST NOT hold g_lock when calling coop_p2_pose_get (place_on returns carrier_key + local pose so caller resolves after releasing lock).
static void place_on_raw(int k, int64_t t, float pos[3], int *held, const char **anim, float rot[4], float frames[3],
                         const Sample **latest, uint64_t *carrier_out, float cpos_out[3], float cq_out[4]) {
    int n = g[k].n, head = g[k].head;
    const Sample *ring = g[k].ring;
#define SAMPLE(i) (&ring[(head + RING - n + (i)) % RING])   // 0 the oldest kept, n - 1 the newest
    const Sample *a = SAMPLE(0), *b = SAMPLE(n > 1 ? 1 : 0);
    for (int i = n - 1; i > 0; i--)
        if (SAMPLE(i - 1)->t <= t || i == 1) {
            a = SAMPLE(i - 1), b = SAMPLE(i);
            break;
        }
#undef SAMPLE
    float span = (float)(b->t - a->t), u = 0;
    if (span > 0) u = (float)(t - a->t) / span;
    float u_clamp = u < 0 ? 0 : u > 1 ? 1 : u;
    const Sample *at = u >= 1 ? b : a;
    if (held) *held = t - b->t > MAX_EXTRAP_MS;
    if (latest) *latest = at;
    if (anim) *anim = at->anim;
    if (frames) {
        frames[0] = at->frame, frames[1] = NAN, frames[2] = 0;
        if (span > 0 && !strcmp(a->anim, b->anim) && isfinite(a->frame) && isfinite(b->frame))
            frames[0] = a->frame, frames[1] = b->frame, frames[2] = u_clamp;
        else if (isfinite(at->frame))
            frames[1] = at->frame + 30.0f, frames[2] = fminf((float)(t - at->t), (float)MAX_EXTRAP_MS) / 1000.0f;
    }
    if (rot) q_slerp(a->q, b->q, u_clamp, rot);
    if (u <= 1.0f) {
        // Cubic Hermite interpolation when velocities are present; fallback to linear if tangent would wildly overshoot
        float dt_s = span / 1000.0f;
        int use_hermite = a->has_vel && b->has_vel && dt_s > 0.002f && dt_s < 0.25f;
        if (use_hermite) {
            float u2 = u_clamp * u_clamp, u3 = u2 * u_clamp;
            float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u_clamp;
            float h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
            for (int c = 0; c < 3; c++)
                pos[c] = h00 * a->pos[c] + h10 * (dt_s * a->vel[c]) + h01 * b->pos[c] + h11 * (dt_s * b->vel[c]);
        } else {
            for (int c = 0; c < 3; c++) pos[c] = a->pos[c] + (b->pos[c] - a->pos[c]) * u_clamp;
        }
    } else {
        // Bounded decaying extrapolation (< 80 ms) with soft convergence back to b->pos if stream stalls (zero 2.8 s overshoot)
        float ex_ms = (float)(t - b->t);
        float vel[3] = {0, 0, 0};
        if (b->has_vel) memcpy(vel, b->vel, 12);
        else if (span > 2.0f) {
            float inv = 1000.0f / span;
            for (int c = 0; c < 3; c++) vel[c] = (b->pos[c] - a->pos[c]) * inv;
        }
        float ex_s = 0;
        if (ex_ms < (float)MAX_EXTRAP_MS) {
            float r = ex_ms / (float)MAX_EXTRAP_MS;
            ex_s = (ex_ms / 1000.0f) * (1.0f - 0.5f * r);   // smooth quadratic ease-out
        } else if (ex_ms < 220.0f) {
            // Softly pull back to b->pos over 140 ms when peer pauses/stops
            float back = 1.0f - (ex_ms - (float)MAX_EXTRAP_MS) / 140.0f;
            ex_s = ((float)MAX_EXTRAP_MS / 2000.0f) * back;
        }
        for (int c = 0; c < 3; c++) pos[c] = b->pos[c] + vel[c] * ex_s;
    }
    if (carrier_out) {
        *carrier_out = 0;
        if (a->carrier_key && a->carrier_key == b->carrier_key) {
            *carrier_out = a->carrier_key;
            for (int c = 0; c < 3; c++) cpos_out[c] = a->cpos[c] + (b->cpos[c] - a->cpos[c]) * u_clamp;
            q_slerp(a->cq, b->cq, u_clamp, cq_out);
        } else if (at->carrier_key) {
            *carrier_out = at->carrier_key;
            memcpy(cpos_out, at->cpos, 12), memcpy(cq_out, at->cq, 16);
        }
    }
}
static void apply_carrier_world(uint64_t carrier_key, const float cpos[3], const float cq[4], float pos[3], float rot[4]) {
    if (!carrier_key) return;
    float wp[3], wq[4];
    if (!coop_p2_pose_get(carrier_key, wp, wq, NULL)) return;
    float rpos[3];
    q_rot_vec(wq, cpos, rpos);
    pos[0] = wp[0] + rpos[0], pos[1] = wp[1] + rpos[1], pos[2] = wp[2] + rpos[2];
    if (rot) q_mul(wq, cq, rot);
}

// Each present (the game's thread): the echo test feeds this game's own lines back as player COOP_PLAYERS-1; who is shown
// (for the name tags) and where.
void coop_player_present(void) {
    uint64_t now = plat_now_ms();
    if (g_echo) {   // this game's own Link through the same path, 2 m to the side
        static uint64_t at;
        static char buf[8192];
        if (now - at >= 16) {
            at = now;
            size_t k = coop_player_lines(buf, sizeof buf - 1, COOP_PLAYERS - 1);
            buf[k] = 0;
            for (char *s = buf, *nl; (nl = strchr(s, '\n')); s = nl + 1) *nl = 0, coop_player_line(s);
        }
    }
    uint64_t ckeys[COOP_PLAYERS] = {0};
    float cpos[COOP_PLAYERS][3], cq[COOP_PLAYERS][4], wpos[COOP_PLAYERS][3];
    int active[COOP_PLAYERS] = {0};
    plat_mutex_lock(&lock);
    now = plat_now_ms();
    for (int k = 0; k < COOP_PLAYERS; k++) {
        int was = g[k].shown;
        g[k].shown = g[k].n > 0 && now - g[k].at_ms <= HIDE_MS;
        if (was && !g[k].shown) rt_log("coop: player %d (%s) hidden: nothing from them for %d s", k, g[k].name, HIDE_MS / 1000);
        if (!g[k].shown) { g[k].n = 0; continue; }
        int64_t t = (int64_t)now - (int64_t)llround(g[k].offset) - adaptive_delay_ms(k);
        place_on_raw(k, t, wpos[k], NULL, NULL, NULL, NULL, NULL, &ckeys[k], cpos[k], cq[k]);
        active[k] = 1;
    }
    plat_mutex_unlock(&lock);
    for (int k = 0; k < COOP_PLAYERS; k++) {
        if (!active[k]) continue;
        apply_carrier_world(ckeys[k], cpos[k], cq[k], wpos[k], NULL);
        if (g_echo && k == COOP_PLAYERS - 1) wpos[k][0] += g_echo_dx;
    }
    plat_mutex_lock(&lock);
    for (int k = 0; k < COOP_PLAYERS; k++) if (active[k]) memcpy(g[k].feet, wpos[k], 12);
    plat_mutex_unlock(&lock);
}

void coop_player_start(void) {
    const char *e = cfg_get("TOTK_COOP_ECHO");
    g_echo = e && *e == '1';
    const char *dx = cfg_get("TOTK_COOP_ECHO_DX");
    if (dx && *dx) g_echo_dx = strtof(dx, NULL);
}

int coop_player_peer(int k, char name[COOP_NAME], float pos[3], float rot[4], char anim[64], float *frame) {
    if (k < 0 || k >= COOP_PLAYERS) return 0;
    uint64_t ckey = 0;
    float cpos[3] = {0, 0, 0}, cq[4] = {0, 0, 0, 1};
    plat_mutex_lock(&lock);
    uint64_t now = plat_now_ms();
    int ok = g[k].n > 0 && now - g[k].at_ms <= 300;
    if (ok) {
        int64_t t = (int64_t)now - (int64_t)llround(g[k].offset) - adaptive_delay_ms(k);
        float frames[3] = {NAN, NAN, NAN};
        int held = 0;
        const char *named = "";
        place_on_raw(k, t, pos, &held, &named, rot, frames, NULL, &ckey, cpos, cq);
        snprintf(anim, 64, "%s", named ? named : "");
        *frame = frames[0];
        snprintf(name, COOP_NAME, "%s", g[k].name);
    }
    plat_mutex_unlock(&lock);
    if (ok && ckey) apply_carrier_world(ckey, cpos, cq, pos, rot);
    return ok;
}

int coop_player_tags(CoopTag *out, int max) {
    float me[3];
    int have = game_player_pos(me), n = 0;
    plat_mutex_lock(&lock);
    for (int k = 0; k < COOP_PLAYERS && n < max; k++) {
        if (!g[k].shown) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", g[k].name);
        memcpy(out[n].feet, g[k].feet, sizeof out[n].feet);
        out[n].id = k;
        float dx = g[k].feet[0] - me[0], dy = g[k].feet[1] - me[1], dz = g[k].feet[2] - me[2];
        out[n].dist = have ? sqrtf(dx * dx + dy * dy + dz * dz) : -1;
        n++;
    }
    plat_mutex_unlock(&lock);
    return n;
}

int coop_player_name(int id, char *name, size_t cap) {
    if (id < 0 || id >= COOP_PLAYERS) return 0;
    plat_mutex_lock(&lock);
    snprintf(name, cap, "%s", g[id].name);
    plat_mutex_unlock(&lock);
    return name[0] != 0;
}

// TASK-116: has player id said anything lately (shown, not hidden)? coop_peer.inc's slot 0 holds player 0 or player 4.
int coop_player_seen(int id) {
    if (id < 0 || id >= COOP_PLAYERS) return 0;
    plat_mutex_lock(&lock);
    int ok = g[id].n > 0 && plat_now_ms() - g[id].at_ms <= HIDE_MS;
    plat_mutex_unlock(&lock);
    return ok;
}

int coop_player_ext(int k, CoopPeerExt *out) {
    if (k < 0 || k >= COOP_PLAYERS || !out) return 0;
    memset(out, 0, sizeof *out);
    plat_mutex_lock(&lock);
    int ok = g[k].n > 0 && plat_now_ms() - g[k].at_ms <= HIDE_MS;
    if (ok) {
        memcpy(out->dye, g[k].dye, sizeof out->dye);
        out->parasail_pattern = g[k].parasail_pat;
        out->uh_key = g[k].last_uh_key;
        out->carrier_key = g[k].last_carrier_key;
        out->batt = g[k].last_batt;
        memcpy(out->feet, g[k].feet, sizeof out->feet);
    }
    plat_mutex_unlock(&lock);
    return ok;
}

int coop_player_actor(int k, float pos[3], float rot[4], float skel[127][7], char look[3][48], char equip[200],
                      int gst[6], float *charge, char chr[32], float batt[2]) {
    if (k < 0 || k >= COOP_PLAYERS) return 0;
    uint64_t ckey = 0;
    float cpos[3] = {0, 0, 0}, cq[4] = {0, 0, 0, 1};
    plat_mutex_lock(&lock);
    uint64_t now = plat_now_ms();
    int ok = g[k].n > 0 && now - g[k].at_ms <= HIDE_MS;
    if (ok) {
        int64_t t = (int64_t)now - (int64_t)llround(g[k].offset) - adaptive_delay_ms(k);
        const Sample *latest = NULL;
        place_on_raw(k, t, pos, NULL, NULL, rot, NULL, &latest, &ckey, cpos, cq);
        int n = g[k].n, head = g[k].head;
        const Sample *ring = g[k].ring, *a = NULL, *b = NULL;
        for (int i = 0; i < n; i++) {   // oldest to newest: a = newest with skeleton <= t, b = next after
            const Sample *s = &ring[(head + RING - n + i) % RING];
            if (!s->has_skel) continue;
            if (s->t <= t) a = s, b = NULL;
            else if (!b) b = s;
        }
        if (!b) b = a;
        if (!b) ok = 0;
        else {
            if (!a) a = b;
            float u = b->t > a->t ? (float)(t - a->t) / (float)(b->t - a->t) : 0;
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            for (int i = 0; i < 127; i++) {
                float qa[4], qb[4];
                for (int c = 0; c < 4; c++) qa[c] = a->skel[i][c] / 32767.0f, qb[c] = b->skel[i][c] / 32767.0f;
                q_slerp(qa, qb, u, skel[i]);
                for (int c = 0; c < 3; c++) skel[i][4 + c] = (a->skel[i][4 + c] + (b->skel[i][4 + c] - a->skel[i][4 + c]) * u) / 1000.0f;
            }
            memcpy(look, g[k].look, sizeof g[k].look);
            memcpy(equip, g[k].equip, sizeof g[k].equip);
            memcpy(chr, g[k].chr, sizeof g[k].chr);
            const Sample *gsrc = latest && latest->has_gst ? latest : b->has_gst ? b : NULL;
            gst[3] = gsrc != NULL;
            for (int i = 0; i < 3; i++) gst[i] = gsrc ? gsrc->gst[i] : 0;
            *charge = gsrc ? gsrc->charge : 0;
            if (gsrc) gst[3] = 1 + gsrc->nocked;
            gst[4] = gsrc ? gsrc->zon[0] : 0, gst[5] = gsrc ? gsrc->zon[1] : 0;
            batt[0] = gsrc ? gsrc->batt[0] : 0, batt[1] = gsrc ? gsrc->batt[1] : 0;
        }
    }
    plat_mutex_unlock(&lock);
    if (ok) {
        if (ckey) apply_carrier_world(ckey, cpos, cq, pos, rot);
        if (g_echo && k == COOP_PLAYERS - 1) pos[0] += g_echo_dx;
    }
    return ok;
}

// TASK-139: packed bones (q x32767, mm) of two samples, blended with true SLERP into floats (q x, y, z, w; metres).
static void bones_blend(const int16_t (*a)[7], const int16_t (*b)[7], int nb, float u, float (*out)[7]) {
    for (int i = 0; i < nb; i++) {
        float qa[4], qb[4];
        for (int c = 0; c < 4; c++) qa[c] = a[i][c] / 32767.0f, qb[c] = b[i][c] / 32767.0f;
        q_slerp(qa, qb, u, out[i]);
        for (int c = 0; c < 3; c++) out[i][4 + c] = (a[i][4 + c] + (b[i][4 + c] - a[i][4 + c]) * u) / 1000.0f;
    }
}

// TASK-139: player k's horse at the moment their figure is shown (the same clock as coop_player_actor, so the rider sits on the
// saddle as in their game): there while the sample shown now has one.
int coop_player_horse(int k, CoopHorseLook *look, float pos[3], float rot[4], float skel[HORSE_BONES][7]) {
    if (k < 0 || k >= COOP_PLAYERS) return 0;
    plat_mutex_lock(&lock);
    uint64_t now = plat_now_ms();
    int ok = g[k].n > 0 && now - g[k].at_ms <= HIDE_MS;
    if (ok) {
        int64_t t = (int64_t)now - (int64_t)llround(g[k].offset) - adaptive_delay_ms(k);
        float fig[3];
        const Sample *latest = NULL;
        place_on_raw(k, t, fig, NULL, NULL, NULL, NULL, &latest, NULL, NULL, NULL);
        int n = g[k].n, head = g[k].head;
        const Sample *ring = g[k].ring, *a = NULL, *b = NULL;
        for (int i = 0; i < n; i++) {   // a = the newest with a horse at or before t, b = the next one after it
            const Sample *s = &ring[(head + RING - n + i) % RING];
            if (!s->has_horse) continue;
            if (s->t <= t) a = s, b = NULL;
            else if (!b) b = s;
        }
        if (!b) b = a;
        if (!a) a = b;
        if (!latest || !latest->has_horse || !a) ok = 0;
        else {
            if (strcmp(a->hlook.name, b->hlook.name)) a = b;
            float u = b->t > a->t ? (float)(t - a->t) / (float)(b->t - a->t) : 0;
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            *look = b->hlook;
            for (int c = 0; c < 3; c++) pos[c] = a->hpos[c] + (b->hpos[c] - a->hpos[c]) * u;
            if (g_echo && k == COOP_PLAYERS - 1) pos[0] += g_echo_dx;
            q_slerp(a->hq, b->hq, u, rot);
            bones_blend(a->hskel, b->hskel, HORSE_BONES, u, skel);
        }
    }
    plat_mutex_unlock(&lock);
    return ok;
}

// TASK-177: player k's open glider at the moment their figure is shown (the same clock as the figure): there while the sample shown
// now has one.
int coop_player_glider(int k, float pos[3], float rot[4], float skel[GLIDER_BONES_MAX][7], int *nb, char bone[32], float bind[12]) {
    if (k < 0 || k >= COOP_PLAYERS) return 0;
    plat_mutex_lock(&lock);
    uint64_t now = plat_now_ms();
    int ok = g[k].n > 0 && now - g[k].at_ms <= HIDE_MS;
    if (ok) {
        int64_t t = (int64_t)now - (int64_t)llround(g[k].offset) - adaptive_delay_ms(k);
        float fig[3];
        const Sample *latest = NULL;
        place_on_raw(k, t, fig, NULL, NULL, NULL, NULL, &latest, NULL, NULL, NULL);
        int n = g[k].n, head = g[k].head;
        const Sample *ring = g[k].ring, *a = NULL, *b = NULL;
        for (int i = 0; i < n; i++) {
            const Sample *s = &ring[(head + RING - n + i) % RING];
            if (!s->has_glider) continue;
            if (s->t <= t) a = s, b = NULL;
            else if (!b) b = s;
        }
        if (!b) b = a;
        if (!a) a = b;
        if (!latest || !latest->has_glider || !a) ok = 0;
        else {
            if (a->gnb != b->gnb) a = b;
            float u = b->t > a->t ? (float)(t - a->t) / (float)(b->t - a->t) : 0;
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            for (int c = 0; c < 3; c++) pos[c] = a->gpos[c] + (b->gpos[c] - a->gpos[c]) * u;
            if (g_echo && k == COOP_PLAYERS - 1) pos[0] += g_echo_dx;
            q_slerp(a->gq, b->gq, u, rot);
            *nb = b->gnb;
            snprintf(bone, 32, "%s", b->gbone), memcpy(bind, b->gbind, sizeof b->gbind);
            bones_blend(a->gskel, b->gskel, b->gnb, u, skel);
        }
    }
    plat_mutex_unlock(&lock);
    return ok;
}
