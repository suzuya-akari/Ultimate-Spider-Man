/* Hor+ widescreen for the 3D view: the part of the PC widescreen fix / FusionFix (Camera.ixx RebuildViewFrame) that
   the launcher's "Aspect ratio" setting was missing.

   Setting only the aspect (0x921e20) keeps the horizontal FOV of 4:3, so a 20:9 or 21:9 picture is a 4:3 view with
   the top and bottom cropped: nothing extra is seen at the sides. FusionFix wraps the game's view-frame rebuild
   (0x53a930: projection + frustum culling planes) and, for the back-buffer scene only, for the duration of the call:
       aspect *= diff                              (diff = (width/height) / (4/3))
       fov     = 2 * atan(tan(fov * zoom / 2) * diff), zoom = 1   (zoom is baked in: culling reads the FOV alone)
   then puts all three back, so repeated rebuilds never compound. Doing the same here widens the view sideways and
   keeps the vertical field of view, and the culling planes follow, so nothing at the edges is dropped.

   0x53a930 is listed in tools/recomp/native.txt: this strong definition replaces the generated pass-through. */
#include <math.h>
#include <stdio.h>
#include "usm_android.h"

void fo_53a930(Ctx* c);
extern float g_aspect_diff;   /* d3d9_null.c: (backbuffer w / h) / (4/3), 1 until the device exists */

#define PROJ_ASPECT   0x921e20u
#define PROJ_ZOOM     0x921e24u
#define PROJ_FOV      0x95fc5cu
#define IGNORE_ZOOM   0x95c1e8u
#define NGL_CUR_SCENE 0x971f00u

static int on_backbuffer(uint32_t scene) {  /* the scene's render target has flag 4 (the back buffer) */
    uint32_t target = LD32(scene + 0x334);
    return target && (LD32(target + 0x34) & 4);
}

void f_53a930(Ctx* c) {
    float d = g_aspect_diff;
    uint32_t scene = LD32(NGL_CUR_SCENE);
    if (d <= 1.0005f || (scene && !on_backbuffer(scene))) { fo_53a930(c); return; }  /* 4:3 or narrower, or a texture target */

    float aspect = LDF32(PROJ_ASPECT), fov = LDF32(PROJ_FOV), zoom = LDF32(PROJ_ZOOM);
    float eff = LD8(IGNORE_ZOOM) ? fov : fov * zoom;
    STF32(PROJ_ASPECT, aspect * d);
    STF32(PROJ_FOV, 2.0f * atanf(tanf(eff * 0.5f) * d));
    STF32(PROJ_ZOOM, 1.0f);
    fo_53a930(c);
    STF32(PROJ_ASPECT, aspect), STF32(PROJ_FOV, fov), STF32(PROJ_ZOOM, zoom);
}

/* The HUD distortion fix (FusionFix's Frontend.ixx: BuildUIMatrix and everything around it) lives in hud_fix.c. */

/* Visibility polygon fix (FusionFix Camera.ixx CoverVisibilityArcs): the pop-in where a building vanishes in front of you
   and comes back when you turn the camera.

   Besides the frustum planes (53a930, above), the game picks which city regions to build from a broad-phase polygon in
   the ground plane (529e60): the camera's corner and centre rays are clipped to the draw-distance circle and joined by
   straight chords. A chord cuts across the arc it replaces, and the wider the field of view the more of the circle's edge
   it leaves out, so on a wide screen regions near the sides at long range never make it into the list. The polygon is
   14 points of (x, z) floats with the count at +0x70; the one caller (52a115) hands it to the hull builder 521aa0 as its
   only argument, with the draw radius as the second argument of 529e60 (esp + 0x54 inside 521aa0).
   Before the hull is built, add the tangent intersection of each neighbouring pair of the rays that lie on the circle, so
   the polygon covers the arcs. Later per-mesh tests still use the real radius, so nothing extra is drawn.
   <save>/vis_fix.txt holds 0 to turn this off (missing = on). 521aa0 is listed in tools/recomp/native.txt. */
void fo_521aa0(Ctx* c);

#define VIS_ORIGIN_X 0x95ffc0u   /* the camera position the polygon is built around: x at +0, z at +8 */
#define VIS_ORIGIN_Z 0x95ffc8u

static int vis_fix_on(void) {
    static int on = -1;
    if (on < 0) {
        on = 1;
        FILE* f = fopen(USM_DIR "vis_fix.txt", "r");
        int v;
        if (f) { if (fscanf(f, "%d", &v) == 1 && v == 0) on = 0; fclose(f); }
        vlog("visibility fix %s (vis_fix.txt)\n", on ? "on" : "off");
    }
    return on;
}

typedef struct { float angle, dx, dz; } VisRay;

static void cover_visibility_arcs(uint32_t poly, float ox, float oz, float radius) {
    enum { MAX_INITIAL = 7 };  /* the hull builder appends a translated copy of every point: half of the 14 are ours */
    uint32_t cnt = LD32(poly + 0x70);
    if (!isfinite(radius) || radius <= 0.0f || cnt >= MAX_INITIAL) return;

    VisRay r[14];
    int n = 0;
    for (uint32_t i = 0; i < cnt; i++) {
        float x = LDF32(poly + 8 * i) - ox, z = LDF32(poly + 8 * i + 4) - oz, len = hypotf(x, z);
        if (isfinite(len) && fabsf(len - radius) <= radius * 0.0001f)  /* a ray clipped to the circle */
            r[n].angle = atan2f(z, x), r[n].dx = x / len, r[n].dz = z / len, n++;
    }
    if (n < 2) return;
    for (int i = 1; i < n; i++) {  /* insertion sort by angle */
        VisRay k = r[i];
        int j = i - 1;
        for (; j >= 0 && r[j].angle > k.angle; j--) r[j + 1] = r[j];
        r[j + 1] = k;
    }
    for (int i = 0; i < n && cnt < MAX_INITIAL; i++) {
        const VisRay *a = &r[i], *b = &r[(i + 1) % n];
        float ang = b->angle - a->angle;
        if (ang < 0.0f) ang += 6.28318530718f;
        if (ang <= 0.0001f || ang >= 2.09439510239f) continue;  /* not across the back of the frustum or nearly opposite rays */
        float den = 1.0f + a->dx * b->dx + a->dz * b->dz;
        STF32(poly + 8 * cnt, ox + radius * (a->dx + b->dx) / den);
        STF32(poly + 8 * cnt + 4, oz + radius * (a->dz + b->dz) / den);
        cnt++;
    }
    ST32(poly + 0x70, cnt);
}

void f_521aa0(Ctx* c) {
    uint32_t poly = ARG(1);
    float radius = LDF32(c->esp + 0x54);
    float d = g_aspect_diff;
    uint32_t scene = LD32(NGL_CUR_SCENE);
    if (poly && d > 1.0005f && scene && on_backbuffer(scene) && vis_fix_on())
        cover_visibility_arcs(poly, LDF32(VIS_ORIGIN_X), LDF32(VIS_ORIGIN_Z), radius);
    fo_521aa0(c);
}
