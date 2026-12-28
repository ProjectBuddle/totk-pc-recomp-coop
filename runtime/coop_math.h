// Rotations of the co-op line: the same conventions everywhere, and no reads of the game, so tests/coop_units.c can check
// them. A 3x3 is row-major with the turned axes as its columns (an actor's ROT_AT: the third column is where it faces), a
// quaternion x, y, z, w.
#pragma once
#include <math.h>
#include <string.h>

// n numbers of another player's line that make sense: finite and no larger than `most`. (sscanf also takes "nan" and "inf".)
static inline int sane3(const float *v, int n, float most) {
    for (int i = 0; i < n; i++) if (!(fabsf(v[i]) <= most)) return 0;
    return 1;
}
// A plain word, 1 to `most` letters, digits and underlines: nothing else from another player reaches the game as a name.
static inline int plain_name(const char *s, int most) {
    int n = 0;
    for (; s[n]; n++)
        if (n >= most || !((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_')) return 0;
    return n > 0;
}
#define WORLD_M 50000.0f   // farther out there is no world
static inline float dist3(const float a[3], const float b[3]) {
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}

// quaternion (x, y, z, w) from a row-major 3x3 rotation; transposed if t
static inline void mat_quat(const float r[9], int t, float q[4]) {
    float m[9];
    for (int i = 0; i < 9; i++) m[i] = t ? r[(i % 3) * 3 + i / 3] : r[i];
    float tr = m[0] + m[4] + m[8];
    if (tr > 0) {
        float s = sqrtf(tr + 1) * 2;
        q[3] = s / 4, q[0] = (m[7] - m[5]) / s, q[1] = (m[2] - m[6]) / s, q[2] = (m[3] - m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        float s = sqrtf(1 + m[0] - m[4] - m[8]) * 2;
        q[3] = (m[7] - m[5]) / s, q[0] = s / 4, q[1] = (m[1] + m[3]) / s, q[2] = (m[2] + m[6]) / s;
    } else if (m[4] > m[8]) {
        float s = sqrtf(1 + m[4] - m[0] - m[8]) * 2;
        q[3] = (m[2] - m[6]) / s, q[0] = (m[1] + m[3]) / s, q[1] = s / 4, q[2] = (m[5] + m[7]) / s;
    } else {
        float s = sqrtf(1 + m[8] - m[0] - m[4]) * 2;
        q[3] = (m[3] - m[1]) / s, q[0] = (m[2] + m[6]) / s, q[1] = (m[5] + m[7]) / s, q[2] = s / 4;
    }
}
static inline float quat_diff(const float a[4], const float b[4]) {   // 0 when the same rotation (q and -q are)
    float d = 0, s = 0;
    for (int i = 0; i < 4; i++) d += fabsf(a[i] - b[i]), s += fabsf(a[i] + b[i]);
    return d < s ? d : s;
}

static inline void quat_mul(const float a[4], const float b[4], float o[4]) {   // a * b, (x, y, z, w)
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x, o[1] = y, o[2] = z, o[3] = w;
}

static inline void mat_apply(const float r[9], int t, const double v[3], double o[3], int inverse) {   // M v or M^T v
    for (int i = 0; i < 3; i++) {
        double acc = 0;
        for (int j = 0; j < 3; j++) {
            int row = inverse ? j : i, col = inverse ? i : j;
            acc += (t ? r[col * 3 + row] : r[row * 3 + col]) * v[j];
        }
        o[i] = acc;
    }
}

static inline void quat_to_rot9(const float q[4], float r[9]) {   // x, y, z, w -> row-major 3x3 (columns: the turned axes, as ROT_AT)
    float x = q[0], y = q[1], z = q[2], w = q[3];
    r[0] = 1 - 2 * (y * y + z * z), r[1] = 2 * (x * y - z * w), r[2] = 2 * (x * z + y * w);
    r[3] = 2 * (x * y + z * w), r[4] = 1 - 2 * (x * x + z * z), r[5] = 2 * (y * z - x * w);
    r[6] = 2 * (x * z - y * w), r[7] = 2 * (y * z + x * w), r[8] = 1 - 2 * (x * x + y * y);
}

static inline void p2_qnorm(float q[4]) {
    float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 1e-6f) for (int i = 0; i < 4; i++) q[i] /= n;
}
static inline void p2_slerp(const float a[4], const float b0[4], float u, float out[4]) {
    float b[4] = {b0[0], b0[1], b0[2], b0[3]};
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) d = -d, b[0] = -b[0], b[1] = -b[1], b[2] = -b[2], b[3] = -b[3];
    if (d > 0.9995f) { for (int i = 0; i < 4; i++) out[i] = a[i] + (b[i] - a[i]) * u; p2_qnorm(out); return; }
    float th = acosf(d), s = sinf(th), wa = sinf((1 - u) * th) / s, wb = sinf(u * th) / s;
    for (int i = 0; i < 4; i++) out[i] = a[i] * wa + b[i] * wb;
}

// Between two rotations, the short way round at a steady rate. Blending the nine numbers instead gives nothing half way
// through a half turn (an enemy dropping off a ceiling).
static inline void rot_between(const float a[9], const float b[9], float f, float out[9]) {
    float qa[4], qb[4], q[4];
    mat_quat(a, 0, qa), mat_quat(b, 0, qb);
    p2_qnorm(qa), p2_qnorm(qb);
    p2_slerp(qa, qb, f, q);
    quat_to_rot9(q, out);
    for (int i = 0; i < 9; i++)
        if (!isfinite(out[i])) { memcpy(out, b, 36); return; }   // a matrix that is no rotation
}

// ---- where a body sits on its actor (coop.c body_find). The place is taken in the actor's own frame: one hanging from a
// ceiling has its capsule below it in the world and above its feet all the same.
#define BODY_SIDE_M 0.1    // a capsule's centre: this near the actor's own up axis
#define BODY_LOW_M 0.1     // from this far under its feet
#define BODY_HIGH_M 2.0    // to this far over them
typedef struct {
    double loc[3];         // the body's centre in the actor's frame
    int t;                 // the actor's matrix is read transposed for the body's quaternion (the convention that fits it)
    float rel[4];          // the body's rotation on the actor: conj(q(actor)) * q(body)
} BodyFit;
// d: the body's centre less the actor's place, q: its rotation. 1 when it can be the actor's.
static inline int body_fit(const float actor[9], const double d[3], const float q[4], BodyFit *f) {
    mat_apply(actor, 0, d, f->loc, 1);
    if (!(fabs(f->loc[0]) < BODY_SIDE_M && fabs(f->loc[2]) < BODY_SIDE_M && f->loc[1] > -BODY_LOW_M && f->loc[1] < BODY_HIGH_M)) return 0;
    float qa[2][4];
    mat_quat(actor, 0, qa[0]), mat_quat(actor, 1, qa[1]);
    f->t = quat_diff(qa[1], q) < 0.05f && quat_diff(qa[0], q) >= 0.05f;
    float inv[4] = {-qa[f->t][0], -qa[f->t][1], -qa[f->t][2], qa[f->t][3]};
    quat_mul(inv, q, f->rel);
    return 1;
}
// The body's centre and rotation with the actor at `to`, turned to rot
static inline void body_pose(const BodyFit *f, const float to[3], const float rot[9], double pos[3], float q[4]) {
    float qa[4];
    mat_apply(rot, 0, f->loc, pos, 0);
    for (int i = 0; i < 3; i++) pos[i] += to[i];
    mat_quat(rot, f->t, qa);
    quat_mul(qa, f->rel, q);
}
// Tipped past 60 degrees (a ceiling or a wall): its up axis, the second column, hardly points up
static inline int rot_tipped(const float r[9]) { return r[4] < 0.5f; }
