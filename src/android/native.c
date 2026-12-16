/* USMDroid: native versions of the game's hot helpers, ported from the Vita build (src/vita/native.c).
   tools/recomp/native.txt already lists these addresses, so recomp.py emits the original as fo_XXXX and a weak f_XXXX
   pass-through; the strong definitions here take its place (no re-run of recomp.py needed). Left out: the render
   pipeline worker (EXEC on another core, its fences and the matrix copy-on-write), which needs the Vita's tls.txt and
   per-thread globals; without it the worker-side reads below are plain loads.
   Switches (<save>/...): native_off.txt = 1 runs every original instead (a quick A/B if something looks wrong),
   anim_half.txt (metres, default 8, 0 = off), smoke.txt (default 3, 1 = all), fast_blit.txt (default 1). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include "usm_android.h"
#include "d3d9.h"

/* the originals, emitted by recomp.py for every native.txt entry */
#define FO(a) void fo_##a(Ctx* c);
FO(411a50) FO(411ac0) FO(504270) FO(413530) FO(4126e0) FO(413e90) FO(4139a0) FO(414360) FO(48e900) FO(507130)
FO(822160) FO(75b9e0) FO(75b950) FO(75bf10) FO(75b870) FO(5044f0) FO(7d36f3) FO(75af90) FO(6bc150) FO(55d780)
FO(59dca0) FO(6c2e10) FO(81e430) FO(81e320) FO(772250) FO(772270) FO(76dc30) FO(401110) FO(4a6110)
#undef FO

static inline float F(double x) { return (float)x; }
static inline uint32_t B(float x) { uint32_t u; memcpy(&u, &x, 4); return u; }
static inline uint32_t arg(Ctx* c, int i) { return LD32(c->esp + 4 * i); }
static inline void ret(Ctx* c, uint32_t pop) { c->target = LD32(c->esp); c->esp += 4 + pop; }
static inline void ldv(float* d, uint32_t a) { for (int i = 0; i < 4; i++) d[i] = LDF32(a + 4 * i); }
static inline void stv(uint32_t a, const float* s) { for (int i = 0; i < 4; i++) STF32(a + 4 * i, s[i]); }
static inline uint64_t now_us(void) { return usm_now_ns() / 1000u; }
#define sceKernelGetProcessTimeWide() now_us()

/* no pipeline worker on Android: frame-N copies never exist, every read is live */
static inline void read_mat(Ctx* c, uint32_t mp, float* m, int n) { (void)c; for (int i = 0; i < n; i++) m[i] = LDF32(mp + 4 * i); }
static inline void ldw(Ctx* c, float* d, uint32_t p, int n) { (void)c; for (int i = 0; i < n; i++) d[i] = LDF32(p + 4 * i); }
static inline float ldf(Ctx* c, uint32_t p) { (void)c; return LDF32(p); }
static const int g_wbusy = 0;
static Ctx* const g_wc = NULL;

/* native_off.txt holding 1: every native here calls the original instead */
static int native_off(void) {
    static int v = -1;
    if (v < 0) {
        v = 0;
        FILE* f = fopen(USM_DIR "native_off.txt", "r");
        if (f) {
            if (fscanf(f, "%d", &v) != 1) v = 0;
            fclose(f);
        }
        vlog("native: hand-written helpers %s (native_off.txt)\n", v ? "OFF" : "on");
    }
    return v;
}
#define OFF_GUARD(a) do { if (__builtin_expect(native_off(), 0)) { fo_##a(c); return; } } while (0)


/* The vector core, in float: the game never set its FPU to 53 bits, so the x87 ran these at 24 and doubles here only cost
   time (a VFP double multiply is the slowest thing on the Cortex-A9). NEON does the 4 lanes in one go on the Vita. */
static inline void madd_late(float* C, const float* v, const float* s) {  /* C += v * s, by lane */
#ifdef __ARM_NEON
    vst1q_f32(C, vmlaq_f32(vld1q_f32(C), vld1q_f32(v), vld1q_f32(s)));
#else
    for (int i = 0; i < 4; i++) C[i] += v[i] * s[i];
#endif
}
static inline void madd_x(float* C, const float* v, float x) {  /* C += v * x */
#ifdef __ARM_NEON
    vst1q_f32(C, vmlaq_n_f32(vld1q_f32(C), vld1q_f32(v), x));
#else
    for (int i = 0; i < 4; i++) C[i] += v[i] * x;
#endif
}
static inline void tail(float* out, const float* L, const float* r, float z) {  /* out = L + r * z */
#ifdef __ARM_NEON
    vst1q_f32(out, vmlaq_n_f32(vld1q_f32(L), vld1q_f32(r), z));
#else
    for (int i = 0; i < 4; i++) out[i] = L[i] + r[i] * z;
#endif
}
static inline void mul_x(float* L, const float* r, float x) {  /* L = r * x */
#ifdef __ARM_NEON
    vst1q_f32(L, vmulq_n_f32(vld1q_f32(r), x));
#else
    for (int i = 0; i < 4; i++) L[i] = r[i] * x;
#endif
}

/* 4126e0 core: out = v.x * r0 + v.y * r1 + v.z * r2 (a direction through the 3x4 rows) */
static inline void dir3(float* out, const float* r0, const float* r1, const float* r2, const float* v) {
    float L[4];
    mul_x(L, r0, v[0]);
    madd_x(L, r1, v[1]);
    tail(out, L, r2, v[2]);
}
/* 413e90 core: out = r3 + v.x * r0 + v.y * r1 + v.z * r2 (a point) */
static inline void pt3(float* out, const float* r0, const float* r1, const float* r2, const float* r3, const float* v) {
    float L[4];
    memcpy(L, r3, 16);
    madd_x(L, r0, v[0]);
    madd_x(L, r1, v[1]);
    tail(out, L, r2, v[2]);
}

static void n_411a50(Ctx* c) {  /* thiscall (C, v, p): C += v * p.y; ret 8 */
    float C[4], v[4], p[4];
    uint32_t cp = c->ecx;
    ldv(C, cp), ldw(c, v, arg(c, 1), 4), ldw(c, p, arg(c, 2), 4);
    madd_x(C, v, p[1]), stv(cp, C);
    c->eax = B(C[2]), c->edx = B(C[3]);
    ret(c, 8);
}
static void n_411ac0(Ctx* c) {  /* thiscall (C, v, p): C += v * p.z; ret 8 */
    float C[4], v[4], p[4];
    uint32_t cp = c->ecx;
    ldv(C, cp), ldw(c, v, arg(c, 1), 4), ldw(c, p, arg(c, 2), 4);
    madd_x(C, v, p[2]), stv(cp, C);
    c->eax = B(C[2]), c->edx = B(C[3]);
    ret(c, 8);
}
static void n_504270(Ctx* c) {  /* thiscall (C, v, p): C += v * p elementwise; ret 8 */
    float C[4], v[4], p[4];
    uint32_t cp = c->ecx;
    ldv(C, cp), ldw(c, v, arg(c, 1), 4), ldw(c, p, arg(c, 2), 4);
    madd_late(C, v, p), stv(cp, C);
    c->eax = B(C[2]), c->edx = B(C[3]);
    ret(c, 8);
}
static void n_413530(Ctx* c) {  /* thiscall (C, v, p): C += v * p.x; ret 8 */
    float C[4], v[4];
    uint32_t cp = c->ecx;
    ldv(C, cp), ldw(c, v, arg(c, 1), 4);
    madd_x(C, v, ldf(c, arg(c, 2))), stv(cp, C);
    c->edx = B(C[2]), c->eax = B(C[3]);
    ret(c, 8);
}
static void n_4126e0(Ctx* c) {  /* cdecl (out, r0, v, r1, v, r2, v): v read through args 3, 5 and 7 */
    float r0[4], r1[4], r2[4], L[4], o[4];
    uint32_t out = arg(c, 1);
    ldw(c, r0, arg(c, 2), 4), ldw(c, r1, arg(c, 4), 4), ldw(c, r2, arg(c, 6), 4);
    float x = ldf(c, arg(c, 3)), y = ldf(c, arg(c, 5) + 4), z = ldf(c, arg(c, 7) + 8);
    mul_x(L, r0, x);
    madd_x(L, r1, y);
    tail(o, L, r2, z), stv(out, o);
    c->eax = out, c->ecx = arg(c, 6), c->edx = B(L[3]);
    ret(c, 0);
}
static void n_413e90(Ctx* c) {  /* cdecl (out, r0, v, r1, v, r2, v, r3) */
    float r0[4], r1[4], r2[4], L[4], o[4];
    uint32_t out = arg(c, 1);
    ldw(c, L, arg(c, 8), 4), ldw(c, r0, arg(c, 2), 4), ldw(c, r1, arg(c, 4), 4), ldw(c, r2, arg(c, 6), 4);
    madd_x(L, r0, ldf(c, arg(c, 3)));
    madd_x(L, r1, ldf(c, arg(c, 5) + 4));
    tail(o, L, r2, ldf(c, arg(c, 7) + 8)), stv(out, o);
    c->eax = out, c->ecx = arg(c, 6), c->edx = B(L[3]);
    ret(c, 0);
}
static void n_4139a0(Ctx* c) {  /* cdecl (out, v, M): out = direction v through M; returns out */
    float m[12], v[4], o[4];
    uint32_t out = arg(c, 1), mp = arg(c, 3);
    ldw(c, m, mp, 12);
    ldw(c, v, arg(c, 2), 4);
    dir3(o, m, m + 4, m + 8, v), stv(out, o);
    c->eax = c->ecx = c->edx = out;
    ret(c, 0);
}
static void n_414360(Ctx* c) {  /* cdecl (out, v, M): out = point v through M; returns out */
    float m[16], v[4], o[4];
    uint32_t out = arg(c, 1), mp = arg(c, 3);
    read_mat(c, mp, m, 16);
    ldw(c, v, arg(c, 2), 4);
    pt3(o, m, m + 4, m + 8, m + 12, v), stv(out, o);
    c->eax = c->ecx = c->edx = out;
    ret(c, 0);
}
static void n_48e900(Ctx* c) {  /* thiscall ({A*, B*}, o0, o1, o2, o3): rows of A*B; B is reread per row (an
                                    output may alias it); ret 0x10 */
    float a[16], b[16], o[4];
    uint32_t th = c->ecx, ap = LD32(th), bp;
    ldw(c, a, ap, 16);
    for (int r = 0; r < 4; r++) {
        bp = LD32(th + 4);
        ldw(c, b, bp, 16);
        if (r < 3) dir3(o, b, b + 4, b + 8, a + 4 * r);
        else pt3(o, b, b + 4, b + 8, b + 12, a + 12);
        stv(arg(c, 1 + r), o);
    }
    c->ecx = arg(c, 4), c->edx = B(o[2]), c->eax = B(o[3]);
    ret(c, 0x10);
}
/* 507130: cdecl (out, {A*, B*}) -> out = the transpose of 48e900's rows (render-list build, via 770360). The original
   is 48e900 into locals, a transpose (4013c0), a row shuffle and a copy (4118f0): only moves after the product, so
   this is exact. Leaves eax = out, ecx = out's last word, edx = out + 0x30, as 4118f0 does */
static void n_507130(Ctx* c) {
    float a[16], b[16], r[16], t[4];
    uint32_t out = arg(c, 1), th = arg(c, 2);
    ldw(c, a, LD32(th), 16);
    for (int i = 0; i < 4; i++) {
        ldw(c, b, LD32(th + 4), 16);
        if (i < 3) dir3(r + 4 * i, b, b + 4, b + 8, a + 4 * i);
        else pt3(r + 4 * i, b, b + 4, b + 8, b + 12, a + 12);
    }
    for (int i = 0; i < 4; i++) t[0] = r[i], t[1] = r[4 + i], t[2] = r[8 + i], t[3] = r[12 + i], stv(out + 16 * i, t);
    c->eax = out, c->ecx = B(r[15]), c->edx = out + 0x30;
    ret(c, 0);
}

/* 822160: the CRT's _ftol2, st0 truncated to a 64-bit integer in edx:eax, popped (whatever the rounding mode: it
   rounds with fistp, then corrects by the sign of the difference). Out of range and NaN give the x87's "integer
   indefinite". ecx is left as scratch (callers treat _ftol as clobbering it). */
static void n_822160(Ctx* c) {
    f80 v = ST(0);
    FPOP();
    int64_t r = v != v || v >= 9223372036854775808.0 || v <= -9223372036854775809.0 ? INT64_MIN : (int64_t)v;
    c->eax = (uint32_t)r, c->edx = (uint32_t)((uint64_t)r >> 32);
    ret(c, 0);
}


#define NATIVE_(addr, ecx_free, n, ...) \
    __attribute__((hot)) void f_##addr(Ctx* c) { OFF_GUARD(addr); n_##addr(c); }
#define NATIVE(addr, n, ...) NATIVE_(addr, 0, n, __VA_ARGS__)
#define A(i) arg(c, i)
NATIVE(411a50, 1, c->ecx)
NATIVE(411ac0, 1, c->ecx)
NATIVE(504270, 1, c->ecx)
NATIVE(413530, 1, c->ecx)
NATIVE(4126e0, 1, A(1))
NATIVE(413e90, 1, A(1))
NATIVE(4139a0, 1, A(1))
NATIVE(414360, 1, A(1))
NATIVE(48e900, 4, A(1), A(2), A(3), A(4))
NATIVE(507130, 4, A(1), A(1) + 16, A(1) + 32, A(1) + 48)
NATIVE_(822160, 1, 0, 0)

/* ---- Particle helpers: the per-sprite calls of the 8 particle renderers 75c1e0..7627c0 (see f_75af90), and the vector sine, which
   also went through the ceil import 4 times a call: 2,860 calls a frame in a burning street, the game's most called import ---- */
static inline int64_t tl(float v) {  /* _ftol */
    return v != v || v >= 9223372036854775808.0f || v <= -9223372036854775808.0f ? INT64_MIN : (int64_t)v;
}
static void n_75b9e0(Ctx* c) {  /* thiscall (position, u, v): a packed vertex: 3 truncated shorts, then v << 4 | u & 15; ret 12 */
    uint32_t o = c->ecx, p = arg(c, 1), u = arg(c, 2) & 255, v = arg(c, 3);
    int64_t x = tl(LDF32(p)), y = tl(LDF32(p + 4)), z = tl(LDF32(p + 8));
    ST16(o, (uint16_t)x), ST16(o + 2, (uint16_t)y), ST16(o + 4, (uint16_t)z);
    c->eax = v << 4 | (u & 15);
    ST16(o + 6, (uint16_t)c->eax);
    c->ecx = u & 15, c->edx = (uint32_t)((uint64_t)z >> 32);
    ret(c, 12);
}
static void n_75b950(Ctx* c) {  /* thiscall (colour): 4 floats to bytes, x255 and truncated, r and b swapped; ret 4 */
    uint32_t o = c->ecx, p = arg(c, 1);
    float k = LDF32(0x871978);
    int64_t a = tl(LDF32(p + 8) * k), b = tl(LDF32(p + 4) * k), d = tl(LDF32(p) * k), e = tl(LDF32(p + 12) * k);
    ST8(o, (uint8_t)a), ST8(o + 1, (uint8_t)b), ST8(o + 2, (uint8_t)d), ST8(o + 3, (uint8_t)e);
    c->eax = o, c->edx = (uint32_t)((uint64_t)e >> 32);
    ret(c, 4);
}
static void n_75bf10(Ctx* c) {  /* cdecl (out, range): a random vector in +-range; the w term reads a word left on the stack, as the original */
    if ((LD32(0x971638) & 3) != 3) {  /* the first call sets its constants up */
        fo_75bf10(c);
        return;
    }
    uint32_t out = arg(c, 1), p = arg(c, 2), r = LD32(0x93ad40), v[3];
    for (int i = 0; i < 3; i++) r = r * 0x41c64e6du + 0x3039, v[i] = r >> 16;
    ST32(0x93ad40, r);
    float k = LDF32(0x8b5544), x = (float)(int32_t)v[0] * k, y = (float)(int32_t)v[1] * k, z = (float)(int32_t)v[2] * k;
    float s0 = LDF32(0x971618) * x - LDF32(0x971628), s1 = LDF32(0x97161c) * y - LDF32(0x97162c);
    float s2 = LDF32(0x971620) * z - LDF32(0x971630), s3 = LDF32(c->esp - 4) * LDF32(0x971624) - LDF32(0x971634);
    float w = s3 * LDF32(p + 12), t = s2 * LDF32(p + 8), u = s1 * LDF32(p + 4), q = s0 * LDF32(p);
    STF32(out, q), STF32(out + 4, u), STF32(out + 8, t), STF32(out + 12, w);
    c->eax = out, c->ecx = r, c->edx = 0;
    ret(c, 0);
}
static void n_75b870(Ctx* c) {  /* cdecl (out, table, t): interpolate a 16-row table of vectors, t clamped to 0..0.99 */
    uint32_t out = arg(c, 1), tb = arg(c, 2);
    float t = LDF32(c->esp + 12), hi = LDF32(0x87eb44), lo = LDF32(0x871780), x;
    if (hi < t) x = hi;
    else x = lo > t ? lo : t;
    x *= LDF32(0x8a5a68);
    int64_t i = tl(x);
    uint32_t a = tb + (uint32_t)i * 16;
    float f = x - (float)(int32_t)i;
    STF32(c->esp + 12, f);  /* the original keeps it in its argument slot */
    float r[4];
    for (int k = 0; k < 4; k++) r[k] = (LDF32(a + 16 + 4 * k) - LDF32(a + 4 * k)) * f + LDF32(a + 4 * k);
    for (int k = 0; k < 4; k++) STF32(out + 4 * k, r[k]);
    c->eax = out, c->ecx = tb, c->edx = (uint32_t)((uint64_t)i >> 32);
    ret(c, 0);
}
static void n_5044f0(Ctx* c) {  /* cdecl (out, angle, 1 / 2pi): sine of each component, a polynomial on the phase */
    uint32_t out = arg(c, 1), in = arg(c, 2), p = arg(c, 3);
    float half = LDF32(0x870d44), quarter = LDF32(0x87e6f0), k1 = LDF32(0x883528), k9 = LDF32(0x88352c), r[4];
    for (int i = 0; i < 4; i++) {
        float a = -fabsf(LDF32(in + 4 * i)), m = a * LDF32(p + 4 * i), f = ceilf(m) - m;
        float y = fabsf(f - half) - quarter, y2 = y * y, y3 = y2 * y, y4 = y2 * y2, y5 = y4 * y, y7 = y3 * y4, y9 = y5 * y4;
        float q = y9 * k9;
        q += y7 * LDF32(0x882578 + 4 * i), q += y5 * LDF32(0x882568 + 4 * i), q += y3 * LDF32(0x882558 + 4 * i);
        r[i] = y * k1 + q;
    }
    for (int i = 0; i < 4; i++) STF32(out + 4 * i, r[i]);
    c->eax = out;
    ret(c, 0);
}
NATIVE_(75b9e0, 0, 1, c->ecx)
NATIVE_(75b950, 0, 1, c->ecx)
NATIVE_(75bf10, 1, 2, A(1), 0x93ad40)
NATIVE_(75b870, 0, 2, A(1), c->esp + 12)
NATIVE_(5044f0, 1, 1, A(1))

/* D3DX's pixel blit: every image the game loads from a file (the Options menu has 41: 11.8 s frozen on the Vita, 75% of it
   here), through a float per channel per pixel. 32-bit to 32-bit, same size or stretched up, is all the menus need:
   bilinear in fixed point, ~100x faster. dst/src: {bits, format, pitch, slice pitch, box left top right bottom front back,
   rect, ...}. Anything else (DXT sources, shrinking) stays with the game's code */
static uint32_t blit_mix(uint32_t a, uint32_t b, uint32_t f) {  /* f: 0..256 */
    uint32_t g = 256 - f;
    return (((a & 0xff00ffu) * g + (b & 0xff00ffu) * f) >> 8 & 0xff00ffu) | (((a >> 8 & 0xff00ffu) * g + (b >> 8 & 0xff00ffu) * f) & 0xff00ff00u);
}
static int blit_fast(uint32_t dst, uint32_t src, uint32_t flags, uint32_t* out, uint32_t pitch) {
    enum { PITCH = 2, L = 4, T = 5, R = 6, B = 7 };
    #define W_(d, i) LD32((d) + 4 * (i))
    static uint16_t xi[4096];
    static uint16_t xf[4096];
    uint32_t dw = W_(dst, R), dh = W_(dst, B), sw = W_(src, R), sh = W_(src, B), sp = W_(src, PITCH), sb = W_(src, 0);
    if (W_(dst, 1) != 21 || W_(src, 1) != 21 || (flags & 0xffff) != 3 || flags >> 16 || W_(dst, L) | W_(dst, T) | W_(src, L) | W_(src, T)) return 0;
    if (!dw || !dh || !sw || !sh || dw > 4096 || sw > dw || sh > dh || W_(dst, 3) | W_(src, 3)) return 0;
    for (uint32_t x = 0; x < dw; x++) {  /* source position of the pixel's centre */
        int32_t u = (int32_t)(((uint64_t)(2 * x + 1) * sw << 8) / (2 * dw)) - 128;
        if (u < 0) u = 0;
        xi[x] = (uint16_t)(u >> 8), xf[x] = (uint16_t)(u & 255);
        if (xi[x] >= sw - 1) xi[x] = (uint16_t)(sw - 1), xf[x] = 0;
    }
    for (uint32_t y = 0; y < dh; y++) {
        int32_t v = (int32_t)(((uint64_t)(2 * y + 1) * sh << 8) / (2 * dh)) - 128;
        if (v < 0) v = 0;
        uint32_t r0 = (uint32_t)v >> 8, fy = (uint32_t)v & 255;
        if (r0 >= sh - 1) r0 = sh - 1, fy = 0;
        const uint32_t* a = (const uint32_t*)RC_P(sb + r0 * sp), *b = (const uint32_t*)RC_P(sb + (fy ? r0 + 1 : r0) * sp);
        uint32_t* o = (uint32_t*)((uint8_t*)out + y * pitch);
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t i = xi[x], j = xf[x] ? i + 1 : i, f = xf[x];
            o[x] = blit_mix(blit_mix(a[i], a[j], f), blit_mix(b[i], b[j], f), fy);
        }
    }
    #undef W_
    return 1;
}
void f_7d36f3(Ctx* c) {
    OFF_GUARD(7d36f3);
    uint32_t dst = LD32(c->esp + 4), src = LD32(c->esp + 8), flags = LD32(c->esp + 12), self = c->ecx;
    static int off = -1;
    if (off < 0) {
        FILE* f = fopen(USM_DIR "fast_blit.txt", "r");
        int v = 1;
        if (f) {
            if (fscanf(f, "%d", &v) != 1) v = 1;
            fclose(f);
        }
        off = !v;
    }
#ifdef USM_DEBUG
    if (getenv("VPC_BLIT_CHECK")) {  /* the game's result against ours: pixels off by more than 16 in a channel */
        static uint32_t tmp[4096 * 1024];
        int did = blit_fast(dst, src, flags, tmp, 4096 * 4);
        fo_7d36f3(c);
        if (did) {
            uint32_t w = LD32(dst + 24), h = LD32(dst + 28), bad = 0, worst = 0;
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++) {
                    uint32_t p = LD32(LD32(dst) + y * LD32(dst + 8) + 4 * x), q = tmp[y * 4096 + x], m = 0;
                    for (int k = 0; k < 32; k += 8) {
                        int e = abs((int)(p >> k & 255) - (int)(q >> k & 255));
                        m = (uint32_t)e > m ? (uint32_t)e : m;
                    }
                    bad += m > 16, worst = m > worst ? m : worst;
                }
            vlog("blit check %ux%u: %u pixels off by more than 16, worst %u\n", w, h, bad, worst);
        }
        return;
    }
#endif
    if (!off && LD32(dst + 8) >= 4 * LD32(dst + 24) && blit_fast(dst, src, flags, (uint32_t*)RC_P(LD32(dst)), LD32(dst + 8))) {
        ST32(self, 0), ST32(self + 4, 0), ST32(self + 8, flags);
        c->eax = 0;
        ret(c, 12);
        return;
    }
    fo_7d36f3(c);
}
/* The two thinning settings live in the Options menu (Performance) and in their files, which stay the one source: the menu
   writes smoke.txt / anim_half.txt and the natives read the live values, so a change applies on the next frame. */
static volatile int g_smoke_step = -1;
int smoke_get(void) {
    int v = g_smoke_step;
    if (v < 0) {
        v = 3;
        FILE* f = fopen(USM_DIR "smoke.txt", "r");
        if (f) {
            if (fscanf(f, "%d", &v) != 1 || v < 1) v = 3;
            fclose(f);
        }
        vlog("smoke: every %d of large emitters' particles (smoke.txt)\n", v);
        g_smoke_step = v;
    }
    return v;
}
void smoke_set(int v) {
    if (v < 1) v = 1;
    g_smoke_step = v;
    FILE* f = fopen(USM_DIR "smoke.txt", "w");
    if (f) fprintf(f, "%d\n", v), fclose(f);
}
static volatile float g_anim_far = -1;
float anim_half_get(void) {
    float d = g_anim_far;
    if (d < 0) {
        d = 8;
        FILE* f = fopen(USM_DIR "anim_half.txt", "r");
        if (f) {
            if (fscanf(f, "%f", &d) != 1 || d < 0) d = 8;
            fclose(f);
        }
        if (getenv("VPC_ANIM_HALF")) d = (float)atof(getenv("VPC_ANIM_HALF"));  /* vpc tests */
        vlog("animation: characters past %.0f m step every other tick (anim_half.txt; 0 = off)\n", d);
        g_anim_far = d;
    }
    return d;
}
void anim_half_set(float d) {
    if (d < 0) d = 0;
    g_anim_far = d;
    FILE* f = fopen(USM_DIR "anim_half.txt", "w");
    if (f) fprintf(f, "%g\n", d), fclose(f);
}

/* Smoke and fire: 75af90 builds every particle of an emitter into quads each frame, on the pipeline worker: 30-50% of its samples
   in a burning street (760aa0 and its 7 variants, vector math per particle), and main then waits for it at 52b250. An emitter with
   4 or more particles gets a private copy here that walks every smoke.txt-th one (default 3, 1 = all; the Options menu sets it): count / step at +0x74, stride
   x step in a copy of its layout (+0x78, stride at +4). The particles the game simulates are not touched. The copy stands in
   for the emitter, so the axes the renderer computes into it (+0x20..+0x70) go back afterwards */
void f_75af90(Ctx* c) {
    OFF_GUARD(75af90);
    int step = smoke_get();  /* the Options menu's "Smoke & fire detail" (smoke.txt), live */
    static uint32_t em_copy, lay_copy;
    uint32_t em = LD32(c->esp + 4), n = LD32(em + 0x74);
    static uint32_t calls, total, big, most;  /* the log: how particles are spread over emitters */
    static uint64_t told;
    calls++, total += n, big += n >= 4, most = n > most ? n : most;
    if (log_on() && calls >= 2000) {
        uint64_t now = sceKernelGetProcessTimeWide();
        if (now >= told) vlog("smoke: %u emitters, %u particles, largest %u, %u emitters with 4 or more\n", calls, total, most, big), told = now + 2000000;
        calls = total = big = most = 0;
    }
    if (step < 2 || n < 4) {
        fo_75af90(c);
        return;
    }
    if (!em_copy) em_copy = G(guest_alloc(0x100)), lay_copy = G(guest_alloc(0x40));
    uint32_t lay = LD32(em + 0x78);
    memcpy((void*)RC_P(em_copy), (const void*)RC_P(em), 0x100);
    memcpy((void*)RC_P(lay_copy), (const void*)RC_P(lay), 0x40);
    ST32(em_copy + 0x74, n / (uint32_t)step);
    ST32(em_copy + 0x78, lay_copy);
    ST32(lay_copy + 4, LD32(lay + 4) * (uint32_t)step);
    ST32(c->esp + 4, em_copy);
    fo_75af90(c);
    memcpy((void*)RC_P(em + 0x20), (const void*)RC_P(em_copy + 0x20), 0x50);
}

/* 59dca0: the game's small-block pool free. Counted, so the 6bc150 cache below forgets its answer when anything is freed
   (on the Vita it is also held back while the pipeline worker draws; no worker here) */
static volatile uint32_t g_free_gen;
void f_59dca0(Ctx* c) { g_free_gen++; fo_59dca0(c); }

/* 55d780: the game's logic tick. Counted (the 6bc150 cache is per tick) and timed: g_slow rises while ticks run long,
   which makes f_4a6110 thin out far characters' animation harder in a crowd */
static int g_slow;  /* logic ticks running long, 0..16: see f_4a6110 */
static uint32_t g_tick;  /* logic ticks */
/* 6bc150: the entity nearest the HERO, a search of the collision grid around him (522c40 -> 5229b0, 3.3% self, the hottest
   real game code on main). 6d9740 calls it once per car, every tick, with no car in it: every car but the first repeated
   the same search (5.3% of the mission profile, and in the 250 ms hitch stacks). The answer is a pointer, so a free
   since the search redoes it: a car may have deleted that entity. */
void f_6bc150(Ctx* c) {
    OFF_GUARD(6bc150);
    static uint32_t tick = ~0u, gen, r[3];
    if (tick == g_tick && gen == g_free_gen) {
        c->eax = r[0], c->ecx = r[1], c->edx = r[2];
        ret(c, 0);
        return;
    }
    fo_6bc150(c);
    tick = g_tick, gen = g_free_gen, r[0] = c->eax, r[1] = c->ecx, r[2] = c->edx;
}
void f_55d780(Ctx* c) {
    g_tick++;
    static uint64_t last;
    uint64_t t0 = now_us();
    if (t0 - last > 50000) { if (g_slow < 16) g_slow++; } else if (g_slow) g_slow--;
    last = t0;
    fo_55d780(c);
}

/* 6c2e10: sets the pedestrian density (0x937ff0). The traffic manager 6d8610 recomputes the traffic density
   (0x937ff8, 0.2..1, cars allowed = 30 x it) every logic tick and passes the same value here, so a cap applied once
   per frame (d3d9_null.c cap_density) was undone before the spawners read it. Both are capped here, at the source. */
float density_cap(void);  /* d3d9_null.c: the Options menu's "Pedestrian & Traffic" or density.txt */
void f_6c2e10(Ctx* c) {  /* cdecl (float) */
    OFF_GUARD(6c2e10);
    float cap = density_cap(), d;
    uint32_t a = c->esp + 4;
    memcpy(&d, (void*)RC_P(a), 4);
    if (d > cap) STF32(a, cap);
    if (LDF32(0x937ff8) > cap) STF32(0x937ff8, cap);
    fo_6c2e10(c);
}

/* 81e430: stereo IMA ADPCM, a nibble per channel, called on the game thread for streamed sound (~2.4% of it): (out,
   in, samples, predictors[2], step indices[2]). The registers it leaves are nothing a cdecl caller may use */
static void n_81e430(Ctx* c) {
    uint32_t n = arg(c, 3);
    if ((int32_t)n > 0) {
        const uint8_t* in = (const uint8_t*)RC_P(arg(c, 2));
        uint8_t* out = (uint8_t*)RC_P(arg(c, 1));
        rc_u32* pred = (rc_u32*)RC_P(arg(c, 4)), *idx = (rc_u32*)RC_P(arg(c, 5));
        const rc_u32* steps = (const rc_u32*)RC_P(0x9551f0), *adj = (const rc_u32*)RC_P(0x9551d0);
        int32_t ch[2][2] = {{(int32_t)pred[0], (int32_t)idx[0]}, {(int32_t)pred[1], (int32_t)idx[1]}};
        for (uint32_t i = 0; i < n; i++, in++, out += 4)
            for (int k = 0; k < 2; k++) {
                int32_t nib = k ? *in >> 4 : *in & 15, m = nib & 7, step = (int32_t)steps[ch[k][1]];
                int32_t x = ch[k][1] + (int32_t)adj[m];
                ch[k][1] = x < 0 ? 0 : x > 0x58 ? 0x58 : x;
                int32_t d = step >> 3;
                if (m & 4) d += step;
                if (m & 2) d += step >> 1;
                if (m & 1) d += step >> 2;
                int32_t v = nib & 8 ? ch[k][0] - d : ch[k][0] + d;
                ch[k][0] = v > 0x7fff ? 0x7fff : v < -0x8000 ? -0x8000 : v;
                out[2 * k] = (uint8_t)ch[k][0], out[2 * k + 1] = (uint8_t)(ch[k][0] >> 8);
            }
        pred[0] = (uint32_t)ch[0][0], idx[0] = (uint32_t)ch[0][1], pred[1] = (uint32_t)ch[1][0], idx[1] = (uint32_t)ch[1][1];
    }
    ret(c, 0);
}
void f_81e430(Ctx* c) { OFF_GUARD(81e430); n_81e430(c); }
/* 81e320: the same decode for one channel (out, in, n, pred, index) */
static void n_81e320(Ctx* c) {
    int32_t n = (int32_t)arg(c, 3);
    if (n > 0) {
        const uint8_t* in = (const uint8_t*)RC_P(arg(c, 2));
        uint8_t* out = (uint8_t*)RC_P(arg(c, 1));
        rc_u32* pp = (rc_u32*)RC_P(arg(c, 4)), *ip = (rc_u32*)RC_P(arg(c, 5));
        const rc_u32* steps = (const rc_u32*)RC_P(0x9551f0), *adj = (const rc_u32*)RC_P(0x9551d0);
        int32_t pred = (int32_t)*pp, idx = (int32_t)*ip;
        for (int32_t i = 0; i < n; i++, out += 2) {
            int32_t nib = i & 1 ? *in++ >> 4 : *in & 15, m = nib & 7, step = (int32_t)steps[idx];
            int32_t x = idx + (int32_t)adj[m];
            idx = x < 0 ? 0 : x > 0x58 ? 0x58 : x;
            int32_t d = step >> 3;
            if (m & 4) d += step;
            if (m & 2) d += step >> 1;
            if (m & 1) d += step >> 2;
            int32_t v = nib & 8 ? pred - d : pred + d;
            pred = v > 0x7fff ? 0x7fff : v < -0x8000 ? -0x8000 : v;
            out[0] = (uint8_t)pred, out[1] = (uint8_t)(pred >> 8);
        }
        *pp = (uint32_t)pred, *ip = (uint32_t)idx;
    }
    ret(c, 0);
}
void f_81e320(Ctx* c) { OFF_GUARD(81e320); n_81e320(c); }


/* The game's state wrappers, ~2,700 calls a frame on the worker, 85% of them setting what is already set. Then nothing
   changes, so skip the wrapper's guest calls and the shim dispatch: same result, same registers left. A real change takes
   the original. Only with no second D3D user: main may have to wait for the worker first, which the shim does. */
void f_772250(Ctx* c) {  /* SetPixelShader(*arg) */
    OFF_GUARD(772250);
    uint32_t ps = LD32(arg(c, 1));
    if (st.ps != ps || (g_wbusy && c != g_wc)) { fo_772250(c); return; }
    c->eax = 0, c->ecx = LD32(LD32(0x971f94)), c->edx = ps;
    ret(c, 0);
}
void f_772270(Ctx* c) {  /* SetVertexDeclaration(arg[1]), SetVertexShader(arg[0]) */
    OFF_GUARD(772270);
    uint32_t a = arg(c, 1), vs = LD32(a), decl = LD32(a + 4);
    if (st.vs != vs || st.decl != decl || st.fvf || (g_wbusy && c != g_wc)) { fo_772270(c); return; }
    c->eax = 0, c->ecx = LD32(LD32(0x971f94)), c->edx = vs;
    ret(c, 0);
}
void f_76dc30(Ctx* c) {  /* SetSamplerState(stage, type, value) through the game's own cache at 0x971ff0 */
    OFF_GUARD(76dc30);
    uint32_t s = arg(c, 1), t = arg(c, 2), k = s * 14 + t;
    if (LD32(0x971ff0 + 4 * k) != arg(c, 3)) { fo_76dc30(c); return; }
    c->eax = k, c->ecx = s, c->edx = t;
    ret(c, 0);
}
/* 401110: cdecl (out, a, b): out = a + b, the 4 lanes */
void f_401110(Ctx* c) {
    OFF_GUARD(401110);
    uint32_t out = arg(c, 1), a = arg(c, 2), b = arg(c, 3);
    float x[4], y[4];
    ldv(x, a), ldv(y, b);
    for (int i = 0; i < 4; i++) x[i] += y[i];
    stv(out, x);
    c->eax = out, c->ecx = b;
    ret(c, 0);
}

/* 4a6110: one character's animation step (thiscall: animator, dt, flag; ret 8): advance its clips by dt (4b06a0),
   build the pose (4b0860), apply it. 537170 calls it for every animated character every logic tick: ~21% of the
   Vita's main thread in a fight-heavy interior (prof6). Characters farther than <save>/anim_half.txt metres
   (default 8; 0 = off; the Options menu sets it) from Spider-Man (the hero, 0x95c770 + 0x230) step every other tick, half of them each tick,
   with the time they skipped added, so their animations keep their speed. */
static float anim_half_dist(void) { return anim_half_get(); }
void f_4a6110(Ctx* c) {
    OFF_GUARD(4a6110);
    float far = anim_half_dist();
    uint32_t self = c->ecx, ent = LD32(self + 4), world = LD32(0x95c770), hero = world ? LD32(world + 0x230) : 0;
    if (far > 0 && ent && hero && ent != hero) {
        uint32_t m = LD32(ent + 0x14), hm = LD32(hero + 0x14);  /* world matrices: position at +0x30 */
        if (m && hm) {
            float dx = LDF32(m + 0x30) - LDF32(hm + 0x30), dy = LDF32(m + 0x34) - LDF32(hm + 0x34),
                  dz = LDF32(m + 0x38) - LDF32(hm + 0x38);
            float d2 = dx * dx + dy * dy + dz * dz;
            /* a crowd (gang fights, ~1.5 min after a mission: 6 fps with 21% of the frame here, prof6): while ticks run
               long, half rate from a third of the distance and quarter rate past it. Set off by g_slow, so a calm
               street stays as it was; the hero never steps late */
            int busy = g_slow >= 8;
            uint32_t mask = busy && d2 > far * far ? 3 : 1;
            if (busy ? d2 > far * far / 9 : d2 > far * far) {
                static struct { uint32_t key; float acc; } slot[1024];
                extern uint32_t d3d_frame_count(void);
                uint32_t i = ((self >> 4) * 2654435761u) >> 22;
                float dt = LDF32(c->esp + 4);
                if (slot[i].key != self) {  /* first time seen (a new character has no pose yet): always step it */
                    slot[i].key = self, slot[i].acc = 0;
                    fo_4a6110(c);
                    return;
                }
                static int said;
                if (!said) said = 1, vlog("animation: first half-rate character %x, %.0f m from the hero %x\n", ent,
                                          sqrtf(d2), hero);
                if (((self >> 4) + d3d_frame_count()) & mask) {  /* this tick: skipped, its time kept */
                    /* through the function's own early exit (byte +0x50 set = "don't step"), not a bare return: it
                       is called through a vtable, and the caller relies on the translation's register write-back */
                    slot[i].acc += dt;
                    uint8_t was = LD8(self + 0x50);
                    ST8(self + 0x50, 1);
                    fo_4a6110(c);
                    ST8(self + 0x50, was);
                    return;
                }
                STF32(c->esp + 4, dt + slot[i].acc), slot[i].acc = 0;
            }
        }
    }
    fo_4a6110(c);
}
