/* render2/src/r2_math.h — small vector and matrix helpers (column-major 4x4, as WGSL's mat4x4f) */
#ifndef R2_MATH_H
#define R2_MATH_H

#include <math.h>
#include <string.h>

static inline float v3_dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static inline void v3_cross(const float a[3], const float b[3], float out[3])
{
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    out[0] = x; out[1] = y; out[2] = z;
}
static inline float v3_length(const float a[3]) { return sqrtf(v3_dot(a, a)); }
static inline void v3_normalize(float a[3])
{
    float l = v3_length(a);
    if (l > 0) { a[0] /= l; a[1] /= l; a[2] /= l; }
}

static inline void m4_identity(float m[16]) { memset(m, 0, 16 * sizeof(float)); m[0] = m[5] = m[10] = m[15] = 1; }

/* out = a * b (column major: out applies b first) */
static inline void m4_mul(const float a[16], const float b[16], float out[16])
{
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            t[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
    memcpy(out, t, sizeof t);
}

static inline void m4_point(const float m[16], const float p[3], float out[3])
{
    float x = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
    float y = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
    float z = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
    out[0] = x; out[1] = y; out[2] = z;
}
static inline void m4_vector(const float m[16], const float v[3], float out[3])
{
    float x = m[0] * v[0] + m[4] * v[1] + m[8] * v[2];
    float y = m[1] * v[0] + m[5] * v[1] + m[9] * v[2];
    float z = m[2] * v[0] + m[6] * v[1] + m[10] * v[2];
    out[0] = x; out[1] = y; out[2] = z;
}
static inline void m4_vec4(const float m[16], const float v[4], float out[4])
{
    float t[4];
    for (int r = 0; r < 4; r++) t[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
    memcpy(out, t, sizeof t);
}

/* a general inverse (0 when singular) */
static inline int m4_inverse(const float m[16], float out[16])
{
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0) return 0;
    for (int i = 0; i < 16; i++) out[i] = inv[i] / det;
    return 1;
}

/* a right-handed view matrix (camera looks down -z) */
static inline void m4_look(const float eye[3], const float forward[3], const float upHint[3], float out[16])
{
    float f[3] = { forward[0], forward[1], forward[2] }, s[3], u[3];
    v3_normalize(f);
    v3_cross(f, upHint, s);
    if (v3_length(s) < 1e-6f) { float alt[3] = { 0, 0, 1 }; v3_cross(f, alt, s); }
    v3_normalize(s);
    v3_cross(s, f, u);
    m4_identity(out);
    out[0] = s[0]; out[4] = s[1]; out[8] = s[2];
    out[1] = u[0]; out[5] = u[1]; out[9] = u[2];
    out[2] = -f[0]; out[6] = -f[1]; out[10] = -f[2];
    out[12] = -v3_dot(s, eye); out[13] = -v3_dot(u, eye); out[14] = v3_dot(f, eye);
}

/* a reversed-z infinite perspective: depth 1 at the near plane, 0 at infinity (WebGPU clip z in [0, 1]) */
static inline void m4_perspective_reversed(float fovY, float aspect, float nearZ, float out[16])
{
    float f = 1.0f / tanf(fovY * 0.5f);
    memset(out, 0, 16 * sizeof(float));
    out[0] = f / aspect;
    out[5] = f;
    out[11] = -1;
    out[14] = nearZ;
}

/* an orthographic projection (WebGPU depth 0 near .. 1 far) of the box l..r, b..t, n..f */
static inline void m4_ortho(float l, float r, float b, float t, float n, float f, float out[16])
{
    memset(out, 0, 16 * sizeof(float));
    out[0] = 2 / (r - l); out[5] = 2 / (t - b); out[10] = -1 / (f - n);
    out[12] = -(r + l) / (r - l); out[13] = -(t + b) / (t - b); out[14] = -n / (f - n); out[15] = 1;
}

static inline float r2_halton(int index, int base)
{
    float f = 1, r = 0;
    while (index > 0) { f /= (float)base; r += f * (float)(index % base); index /= base; }
    return r;
}

#endif
