/* HUD distortion fix: a port of FusionFix's Frontend.ixx (UltimateSpiderMan.FusionFix).

   The game lays its 2D out on a 640x480 canvas that its UI matrix (0x76a760) stretches over the whole back buffer, so on a
   wide screen every HUD element, comic panel and menu is stretched sideways. FusionFix keeps the canvas at 4:3 proportions
   and fixes everything that goes around the matrix:

     fHudScaleX = min(1, 1 / diff)      fHudScaleY = min(1, diff)           diff = (width / height) / (4/3)
     fHudOffset = 240 * (constraint - 4/3)      constraint = the HUD width as an aspect ratio, 4:3 .. the screen's

   - the UI matrix is scaled (BuildUIMatrix 76a760, SetHUDWorldToView 76b8c0, comic panels 743440);
   - things that bypass the matrix are converted: projected points (ProjectHUDPoint 76c6b0, ProjectHUDMatrixPoint 501b20),
     the radar viewport (76b6d0), full-screen quads, fades and videos (ListAddQuad 77afe0), menu widget rectangles, hit boxes
     and text (582e40, 584fa0, 5b24f0);
   - widgets that sit at the left or right edge of the screen keep to the edge of the HUD width (fWidgetOffset: health,
     radar, race, timer, pursuit, challenge gauge, edge panels), through ListAddQuad / ListAddString / ListAddMesh.

   FusionFix hooks call sites (MakeCALL) and function entries; here every hook is a function in native.txt and the call
   sites are told apart by their return address, which is the first thing on the guest stack. The mid-function hooks (the
   menu pillarbox masks, the panel mesh offset) are the same: they sit right before a call, so the callee gets the check.
   Every address was matched against the byte patterns of FusionFix's source in the USM.exe of this project.

   Not ported: the device->Clear behind a full-screen menu texture (this renderer clears the frame to black anyway), and the
   gameplay FOV factor of the camera flash (the Hor+ code in widescreen.c uses 1, too).

   <save>/hud_ar.txt (the launcher's "HUD width") is the HUD width as an aspect ratio, 0 / missing = the HUD is left alone.
   <save>/hud_fix.txt holding 0 turns this port off and brings back gl.c's older per-draw squeeze for that width. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "usm_android.h"

extern float g_aspect_diff;  /* d3d9_null.c: (back buffer w / h) / (4/3), 1 until the device exists */
void usm_movie_size(uint32_t* w, uint32_t* h);  /* bink.c */

#define NGL_CUR_SCENE  0x971f00u
#define WHITE_TEXTURE  0x973840u   /* the game's global holding its 1x1 white texture */
#define SLIDER_VTABLE  0x88e6f8u
#define COMIC_TEX_VT   0x8a9e58u
#define COMIC_CAMERA   0x7419c0u   /* the comic-camera component's Render (vtable slot 5) */
#define SENTINEL       0xfffffff0u

void fo_770360(Ctx* c); void fo_77afe0(Ctx* c); void fo_779c40(Ctx* c); void fo_76a760(Ctx* c); void fo_76b8c0(Ctx* c);
void fo_76b6d0(Ctx* c); void fo_76c6b0(Ctx* c); void fo_501b20(Ctx* c); void fo_61a3a0(Ctx* c); void fo_641990(Ctx* c);
void fo_60cf40(Ctx* c); void fo_615b90(Ctx* c); void fo_628350(Ctx* c); void fo_60e260(Ctx* c); void fo_616a60(Ctx* c);
void fo_743440(Ctx* c); void fo_582e40(Ctx* c); void fo_5b24f0(Ctx* c); void fo_594df0(Ctx* c); void fo_584fa0(Ctx* c);
void rc_call(Ctx* c, uint32_t target, uint32_t ret);

/* ---- configuration and the screen's numbers ---- */
static float g_ar_cfg;  /* the HUD width: 0 = off */
static int g_enabled = -1;

static void load_cfg(void) {
    if (g_enabled >= 0) return;
    float v = 0;
    int fix = 1;
    FILE* f = fopen(USM_DIR "hud_ar.txt", "r");
    if (f) {
        if (fscanf(f, "%f", &v) != 1 || v < 1.f || v > 4.f) v = 0;
        fclose(f);
    }
    f = fopen(USM_DIR "hud_fix.txt", "r");
    if (f) {
        int x;
        if (fscanf(f, "%d", &x) == 1 && x == 0) fix = 0;
        fclose(f);
    }
    g_ar_cfg = v;
    g_enabled = v > 0 && fix;
    vlog("hud fix (FusionFix port) %s: HUD width %.3f (hud_ar.txt), hud_fix.txt %s\n", g_enabled ? "on" : "off", v, fix ? "on" : "0");
}

typedef struct { float sx, sy, off, d; } Hud;

/* 1 and fills *h when the fix is on and the screen is not 4:3 */
static int hud_get(Hud* h) {
    load_cfg();
    if (!g_enabled) return 0;
    float d = g_aspect_diff;
    if (!(fabsf(d - 1.0f) > 0.0005f) || !isfinite(d) || d <= 0) return 0;
    h->d = d;
    h->sx = fminf(1.0f, 1.0f / d);
    h->sy = fminf(1.0f, d);
    float aspect = d * (4.0f / 3.0f), con = g_ar_cfg > 0 ? g_ar_cfg : aspect;
    con = fmaxf(4.0f / 3.0f, fminf(con, aspect));
    h->off = 240.0f * (con - 4.0f / 3.0f);
    return 1;
}
/* gl.c: with this port on, its per-draw squeeze stays out of the way */
int hud_port_active(void) {
    Hud h;
    return hud_get(&h);
}

static inline float HudX(const Hud* h, float x) { return 320.0f + (x - 320.0f) * h->sx; }
static inline float HudY(const Hud* h, float y) { return 240.0f + (y - 240.0f) * h->sy; }
static inline float UnX(const Hud* h, float x) { return 320.0f + (x - 320.0f) / h->sx; }
static inline float UnY(const Hud* h, float y) { return 240.0f + (y - 240.0f) / h->sy; }

static int on_backbuffer(void) {  /* FusionFix's IsBackBufferScene: the current scene's target has flag 4 */
    uint32_t scene = LD32(NGL_CUR_SCENE);
    if (!scene) return 0;
    uint32_t target = LD32(scene + 0x334);
    return target && (LD32(target + 0x34) & 4);
}

#define HUD_BB(h) (hud_get(&(h)) && on_backbuffer())

static float g_woff;  /* fWidgetOffset: the shift of the widget being drawn, in canvas units */

/* finish a function that was replaced outright: pop the return address and `nargs` arguments (ret N) */
static void ret_pop(Ctx* c, uint32_t eax, int nargs) {
    uint32_t ra = LD32(c->esp);
    c->eax = eax;
    c->esp += 4 + 4 * (uint32_t)nargs;
    c->target = ra;
}

/* ---- the UI matrix ---- */
static void scale_ui_matrix(const Hud* h, uint32_t m) {
    for (uint32_t i = 0; i < 16; i += 4) {
        STF32(m + 4 * i, LDF32(m + 4 * i) * h->sx);
        STF32(m + 4 * (i + 1), LDF32(m + 4 * (i + 1)) * h->sy);
    }
}

void f_76a760(Ctx* c) {  /* BuildUIMatrix(float* matrix), cdecl; FusionFix hooks the call at 76b438 only */
    uint32_t m = ARG(1);
    int ours = LD32(c->esp) == 0x76b43du;
    fo_76a760(c);
    Hud h;
    if (ours && m && HUD_BB(h)) scale_ui_matrix(&h, m);
}

void f_76b8c0(Ctx* c) {  /* SetHUDWorldToView(const float* matrix), cdecl; the call at 640edb */
    uint32_t m = ARG(1), ra = LD32(c->esp);
    Hud h;
    if (ra != 0x640ee0u || !m || !HUD_BB(h)) { fo_76b8c0(c); return; }
    float save[16];
    for (int i = 0; i < 16; i++) save[i] = LDF32(m + 4 * i);
    scale_ui_matrix(&h, m);
    fo_76b8c0(c);
    for (int i = 0; i < 16; i++) STF32(m + 4 * i, save[i]);
}

/* ---- projected points: NGL returns screen coordinates after the viewport; back to canvas units before the game places its quad ---- */
void f_76c6b0(Ctx* c) {  /* ProjectPoint(Vector4* result, Vector4 point), cdecl; five call sites */
    uint32_t sp = c->esp, ra = LD32(sp), res = LD32(sp + 4);
    fo_76c6b0(c);
    if (ra != 0x57c409u && ra != 0x628925u && ra != 0x6295bbu && ra != 0x62a1e4u && ra != 0x62a53cu) return;
    Hud h;
    if (!res || !HUD_BB(h)) return;
    STF32(res, UnX(&h, LDF32(res)) - g_woff);
    STF32(res + 4, UnY(&h, LDF32(res + 4)));
}

void f_501b20(Ctx* c) {  /* ProjectHUDMatrixPoint(float* result, const float* matrix, const float* point), cdecl; seven call sites */
    uint32_t sp = c->esp, ra = LD32(sp), res = LD32(sp + 4);
    fo_501b20(c);
    switch (ra) {
    case 0x63253bu: case 0x6326b7u: case 0x60e54au: case 0x6124cdu: case 0x612b0bu: case 0x619e36u: case 0x61a056u: break;
    default: return;
    }
    Hud h;
    if (!res || !HUD_BB(h)) return;
    STF32(res, UnX(&h, LDF32(res)));
    STF32(res + 4, UnY(&h, LDF32(res + 4)));
}

void f_76b6d0(Ctx* c) {  /* SetViewport(left, top, right, bottom), cdecl; the radar's, call at 641aa1 */
    uint32_t sp = c->esp;
    Hud h;
    if (LD32(sp) == 0x641aa6u && HUD_BB(h)) {
        float l = LDF32(sp + 4), t = LDF32(sp + 8), r = LDF32(sp + 12), b = LDF32(sp + 16);
        STF32(sp + 4, HudX(&h, l + g_woff));
        STF32(sp + 8, HudY(&h, t));
        STF32(sp + 12, HudX(&h, r + 1.0f + g_woff) - 1.0f);  /* nglSetViewport takes inclusive right and bottom */
        STF32(sp + 16, HudY(&h, b + 1.0f) - 1.0f);
    }
    fo_76b6d0(c);
}

/* ---- the render list: quads, strings, meshes ---- */
static uint32_t scratch_quad(void) {
    static uint32_t q;
    if (!q) q = GA(guest_alloc(0x100));
    return q;
}

/* the original ListAddQuad on a quad of our own (FusionFix's shListAddQuad.ccall: not through its own hook) */
static void add_quad_orig(Ctx* c, uint32_t quad) {
    c->esp -= 4;
    ST32(c->esp, quad);
    c->esp -= 4;
    ST32(c->esp, SENTINEL);
    fo_77afe0(c);
    c->esp += 4;
}

static void add_pillarbox(Ctx* c, float left, float top, float right, float bottom, float z) {
    uint32_t q = scratch_quad();
    for (uint32_t i = 0; i < 0x64; i += 4) ST32(q + i, 0);
    const float v[4][4] = {{left, top, 0, 0}, {right, top, 1, 0}, {left, bottom, 0, 1}, {right, bottom, 1, 1}};
    for (int i = 0; i < 4; i++) {
        STF32(q + 20 * i, v[i][0]);
        STF32(q + 20 * i + 4, v[i][1]);
        STF32(q + 20 * i + 8, v[i][2]);
        STF32(q + 20 * i + 12, v[i][3]);
        ST32(q + 20 * i + 16, 0xFF000000u);
    }
    STF32(q + 0x50, z);
    ST32(q + 0x54, 194);
    ST32(q + 0x58, 2);
    add_quad_orig(c, q);
}

static void side_bars(Ctx* c, const Hud* h, float z) {
    if (h->sx < 1.0f) {
        add_pillarbox(c, UnX(h, 0.0f), 0.0f, 0.0f, 480.0f, z);
        add_pillarbox(c, 640.0f, 0.0f, UnX(h, 640.0f), 480.0f, z);
    }
    if (h->sy < 1.0f) {
        add_pillarbox(c, 0.0f, UnY(h, 0.0f), 640.0f, 0.0f, z);
        add_pillarbox(c, 0.0f, 480.0f, 640.0f, UnY(h, 480.0f), z);
    }
}

void f_594df0(Ctx* c) {  /* the menu system's draw; FusionFix's pillarbox masks run just before the calls at 6191ee and 60c102 */
    uint32_t ra = LD32(c->esp);
    Hud h;
    if ((ra == 0x6191f3u || ra == 0x60c107u) && HUD_BB(h)) {
        /* animated menu panels extend outside the canvas: mask that above the menu, below the cursor (depth 0) */
        uint32_t sp = c->esp;
        side_bars(c, &h, 0.5f);
        c->esp = sp;
    }
    fo_594df0(c);
}

#define QUAD_N 25  /* 0x64 bytes */

void f_77afe0(Ctx* c) {  /* ListAddQuad(const NGLQuad*), cdecl */
    uint32_t sp = c->esp, ra = LD32(sp), q = LD32(sp + 4);
    Hud h;
    if (!q || !HUD_BB(h)) { fo_77afe0(c); return; }

    uint32_t save[QUAD_N];
    for (int i = 0; i < QUAD_N; i++) save[i] = LD32(q + 4 * i);
    int restore = 1;

    if (ra == 0x521810u) {  /* ListAddScreenQuad: motion blur samples the whole picture */
        for (int i = 0; i < 4; i++) {
            STF32(q + 20 * i, UnX(&h, LDF32(q + 20 * i)));
            STF32(q + 20 * i + 4, UnY(&h, LDF32(q + 20 * i + 4)));
        }
    } else if (ra == 0x629daeu) {  /* ListAddMovieQuad: the whole movie at its own aspect, filling the screen */
        uint32_t mw = 0, mh = 0;
        usm_movie_size(&mw, &mh);
        double src = mw && mh ? (double)mw / mh : 4.0 / 3.0, screen = h.d * (4.0 / 3.0), area = screen;
        double sx = fmin(1.0, area / screen) * fmin(1.0, src / area);
        double sy = fmin(1.0, screen / area) * fmin(1.0, area / src);
        sx /= h.sx;  /* the movie matrix already holds the canvas fit: replace it rather than fit twice */
        sy /= h.sy;
        for (int i = 0; i < 4; i++) {
            STF32(q + 20 * i, (float)(320.0 + (LDF32(q + 20 * i) - 320.0) * sx));
            STF32(q + 20 * i + 4, (float)(240.0 + (LDF32(q + 20 * i + 4) - 240.0) * sy));
        }
    } else {
        if (ra == 0x594e58u) STF32(q + 0x50, 0.0f);  /* the cursor: NGL sorts by depth, keep it in front of the masks */
        float left = LDF32(q), right = left, top = LDF32(q + 4), bottom = top;
        for (int i = 0; i < 4; i++) {
            float x = LDF32(q + 20 * i), y = LDF32(q + 20 * i + 4);
            left = fminf(left, x), right = fmaxf(right, x), top = fminf(top, y), bottom = fmaxf(bottom, y);
        }
        int rectangle = 1;
        for (int i = 0; i < 4; i++) {
            float x = LDF32(q + 20 * i), y = LDF32(q + 20 * i + 4);
            if (!((x == left || x == right) && (y == top || y == bottom))) rectangle = 0;
        }
        /* PanelQuad can inset its top-left corner by one canvas pixel: still a screen-sized overlay */
        int fullscreen = rectangle && left <= 1.0f && right >= 639.0f && top <= 1.0f && bottom >= 479.0f;
        uint32_t tex = LD32(q + 0x60), blend = LD32(q + 0x58);
        int solid = !tex || tex == LD32(WHITE_TEXTURE);
        int effect = blend == 3 || blend == 4 || blend == 6 || blend == 7 || blend == 8;  /* additive/subtractive: a flash must not get bars */
        if (fullscreen && (solid || effect)) {
            for (int i = 0; i < 4; i++) {  /* fades, flashes, loading screens cover the whole back buffer */
                float x = LDF32(q + 20 * i), y = LDF32(q + 20 * i + 4);
                STF32(q + 20 * i, UnX(&h, x == left ? fminf(left, 0.0f) : fmaxf(right, 640.0f)));
                STF32(q + 20 * i + 4, UnY(&h, y == top ? fminf(top, 0.0f) : fmaxf(bottom, 480.0f)));
            }
        } else if (fullscreen && tex) {
            /* artwork keeps its aspect; the unused screen area is covered. add_quad_orig leaves our esp as it found it */
            float z = LDF32(q + 0x50);
            side_bars(c, &h, z);
            c->esp = sp;
            restore = 0;  /* the quad itself is untouched */
        } else if (g_woff != 0.0f) {
            for (int i = 0; i < 4; i++) STF32(q + 20 * i, LDF32(q + 20 * i) + g_woff);
        }
    }
    fo_77afe0(c);
    if (restore) for (int i = 0; i < QUAD_N; i++) ST32(q + 4 * i, save[i]);
}

void f_779c40(Ctx* c) {  /* ListAddString(font, text, x, y, z, color, scaleX, scaleY), cdecl */
    uint32_t sp = c->esp;
    Hud h;
    if (g_woff != 0.0f && HUD_BB(h)) STF32(sp + 12, LDF32(sp + 12) + g_woff);
    fo_779c40(c);
}

void f_770360(Ctx* c) {  /* ListAddMesh(mesh, matrix, params, shaderParams), cdecl */
    uint32_t sp = c->esp, ra = LD32(sp), mesh = LD32(sp + 4), m = LD32(sp + 8);
    Hud h;
    if (!m || !HUD_BB(h)) { fo_770360(c); return; }
    if (ra == 0x615f9eu && g_woff != 0.0f) STF32(m + 48, LDF32(m + 48) + g_woff);  /* a panel's mesh: its matrix is a temporary */
    uint32_t name = mesh ? LD32(mesh) : 0;
    if (!name || LD32(name) != 0x382C7DCBu) { fo_770360(c); return; }  /* fx_cam_flash000 */
    /* the scripted camera flash is a world-space plane: widen its camera-right axis by the Hor+ factor (the up axis x 1) */
    float save[3];
    for (int i = 0; i < 3; i++) save[i] = LDF32(m + 4 * i), STF32(m + 4 * i, save[i] * h.d);
    fo_770360(c);
    for (int i = 0; i < 3; i++) STF32(m + 4 * i, save[i]);
}

/* ---- comic panels ---- */
static int has_comic_artwork(uint32_t panel) {
    int art = 0;
    for (uint32_t comp = LD32(panel + 0x60); comp; comp = LD32(comp + 4)) {
        uint32_t vt = LD32(comp);
        if (LD32(vt + 20) == COMIC_CAMERA) return 0;  /* mixed panels keep their native composition */
        if (vt == COMIC_TEX_VT) {
            uint32_t tex = LD32(comp + 0x28);
            if (tex && tex != LD32(WHITE_TEXTURE)) art = 1;
        }
    }
    return art;
}

void f_743440(Ctx* c) {  /* DrawComicPanel(this = panel, float** renderInfo), thiscall */
    uint32_t panel = c->ecx, info = ARG(1);
    Hud h;
    if (!panel || !info || !HUD_BB(h) || !has_comic_artwork(panel)) { fo_743440(c); return; }
    uint32_t m = LD32(info);
    float save[16];
    for (int i = 0; i < 16; i++) save[i] = LDF32(m + 4 * i);
    scale_ui_matrix(&h, m);
    STF32(m + 48, HudX(&h, save[12]));  /* comic transforms are in canvas pixels, not clip space */
    STF32(m + 52, HudY(&h, save[13]));
    fo_743440(c);
    for (int i = 0; i < 16; i++) STF32(m + 4 * i, save[i]);
}

/* ---- widgets anchored to the left or right edge of the HUD width ---- */
static float edge_offset(const Hud* h, float left, float right) {
    /* only layouts confined to one side of the original HUD move; anything reaching the middle stays centred */
    if (!isfinite(left) || !isfinite(right) || left > right) return 0.0f;
    if (right < 304.0f) return -h->off;
    if (left > 336.0f) return h->off;
    return 0.0f;
}

static float panel_edge_offset(const Hud* h, uint32_t panel) {
    if (!panel) return 0.0f;
    float left = INFINITY, right = -INFINITY;
    /* PanelFile: mVector<PanelQuad> at +0 (x at +0x14 of each) and mVector<FEText> at +0x14 (x at +0x34): logical anchors */
    static const uint32_t vec[2][2] = {{0x00, 0x14}, {0x14, 0x34}};
    for (int k = 0; k < 2; k++) {
        uint32_t count = LD32(panel + vec[k][0] + 4), objs = LD32(panel + vec[k][0] + 8);
        for (uint32_t i = 0; objs && i < count; i++) {
            uint32_t o = LD32(objs + 4 * i);
            if (!o) continue;
            float x = LDF32(o + vec[k][1]);
            if (!isfinite(x)) return 0.0f;
            left = fminf(left, x), right = fmaxf(right, x);
        }
    }
    return edge_offset(h, left, right);
}

/* the widget's draw runs with g_woff set */
#define WITH_OFFSET(fn, off_expr)             \
    do {                                      \
        float saved_ = g_woff;                \
        g_woff = (off_expr);                  \
        fn(c);                                \
        g_woff = saved_;                      \
    } while (0)

void f_61a3a0(Ctx* c) {  /* DrawHealth(this = widget), thiscall */
    uint32_t w = c->ecx;
    Hud h;
    if (!w || !HUD_BB(h)) { fo_61a3a0(c); return; }
    int32_t index = (int32_t)LD32(w + 0x38);
    if (index < 0 || index >= (int32_t)LD32(w + 0x34)) { fo_61a3a0(c); return; }
    uint32_t panel = LD32(w + 4 * (uint32_t)index);
    if (!panel) { fo_61a3a0(c); return; }
    WITH_OFFSET(fo_61a3a0, panel_edge_offset(&h, panel));
}

void f_641990(Ctx* c) {  /* DrawRadar(this = widget), thiscall */
    uint32_t w = c->ecx;
    Hud h;
    if (!w || !HUD_BB(h)) { fo_641990(c); return; }
    uint32_t anim = LD32(w + 0x3A0);
    if (!LD8(w + 0x3A8) && !(anim && LD8(anim + 0x2D))) { fo_641990(c); return; }
    uint32_t panel = LD32(w + 0x39C);
    float off = !panel ? 0.0f : (LDF32(panel + 0x14) < 320.0f ? -h.off : h.off);  /* PanelQuad::GetCenterX */
    WITH_OFFSET(fo_641990, off);
}

void f_60cf40(Ctx* c) {  /* fe_distance_race::Draw: the whole animated widget at the right-hand boundary */
    Hud h;
    if (!HUD_BB(h)) { fo_60cf40(c); return; }
    WITH_OFFSET(fo_60cf40, h.off);
}

void f_615b90(Ctx* c) {  /* DrawTimer(this = widget), thiscall */
    uint32_t w = c->ecx;
    Hud h;
    if (!w || !HUD_BB(h) || !LD32(w + 0x04)) { fo_615b90(c); return; }
    uint32_t anim = LD32(w + 0x20);
    if (!LD8(w + 0x2A) && !(anim && LD8(anim + 0x2D))) { fo_615b90(c); return; }
    float x = LDF32(w + 0x2C);  /* the timer's configured horizontal anchor */
    WITH_OFFSET(fo_615b90, edge_offset(&h, x, x));
}

void f_628350(Ctx* c) {  /* DrawPursuit(this = widget), thiscall */
    uint32_t w = c->ecx;
    Hud h;
    /* inactive indicators keep stale quad pointers: the native guards first */
    if (!w || !HUD_BB(h) || !LD8(w)) { fo_628350(c); return; }
    uint32_t panel = LD32(w + 0x08);
    if (!panel) { fo_628350(c); return; }
    WITH_OFFSET(fo_628350, panel_edge_offset(&h, panel));
}

void f_60e260(Ctx* c) {  /* DrawChallenge(this = widget), thiscall */
    uint32_t w = c->ecx;
    Hud h;
    if (!w || !HUD_BB(h) || !LD32(w + 0x04) || !LD8(w + 0x4C) || !(LDF32(w + 0x48) <= 0.0f)) { fo_60e260(c); return; }
    float left = INFINITY, right = -INFINITY;
    for (uint32_t i = 2; i < 18; i++) {  /* the track-and-field gauge builds its quads one by one */
        uint32_t quad = LD32(w + 4 * i);
        if (!quad) continue;
        float x = LDF32(quad + 0x14);
        left = fminf(left, x), right = fmaxf(right, x);
    }
    WITH_OFFSET(fo_60e260, edge_offset(&h, left, right));
}

void f_616a60(Ctx* c) {  /* DrawEdgePanel(this = panel), thiscall: the score, chase distance, tutorial gauge and combo words */
    uint32_t ra = LD32(c->esp), panel = c->ecx;
    Hud h;
    if ((ra != 0x6359c1u && ra != 0x635a3cu && ra != 0x63594bu && ra != 0x635a5cu) || !HUD_BB(h)) { fo_616a60(c); return; }
    WITH_OFFSET(fo_616a60, panel_edge_offset(&h, panel));
}

/* ---- menus: widgets keep pixel bounds for drawing and mouse hit tests; PC menus draw pretransformed vertices ---- */
static void set_rect(const Hud* h, uint32_t w, uint32_t first, int x, int y, int width, int height) {
    uint32_t mgr = LD32(w + 28);  /* widget[7] */
    float sx = LDF32(mgr + 44), sy = LDF32(mgr + 48);  /* manager[11], manager[12]: canvas to pixels */
    ST32(w + 4 * first, (uint32_t)(int32_t)(HudX(h, (float)x) * sx));
    ST32(w + 4 * (first + 1), (uint32_t)(int32_t)(HudY(h, (float)y) * sy));
    ST32(w + 4 * (first + 2), (uint32_t)(int32_t)(HudX(h, (float)(x + width - 1)) * sx));
    ST32(w + 4 * (first + 3), (uint32_t)(int32_t)(HudY(h, (float)(y + height - 1)) * sy));
}

void f_582e40(Ctx* c) {  /* SetRect(this = widget, x, y, width, height), thiscall; sliders reach it through the same vtable slot */
    uint32_t w = c->ecx, sp = c->esp;
    Hud h;
    if (!w || !hud_get(&h)) { fo_582e40(c); return; }
    int x = (int)LD32(sp + 4), y = (int)LD32(sp + 8), width = (int)LD32(sp + 12), height = (int)LD32(sp + 16);
    if (LD32(w) == SLIDER_VTABLE) {
        /* sliders draw pretransformed vertices, bypassing the UI matrix: store fitted bounds, then the slider's own update */
        set_rect(&h, w, 1, x, y, width, height);
        c->ecx = w;
        rc_call(c, 0x583d20u, 0x582e45u);
        ret_pop(c, c->eax, 4);
        return;
    }
    /* a borrowed texture (the back-buffer snapshot behind a modal dialog) already holds the fitted UI */
    if (!LD8(w + 0x50)) { fo_582e40(c); return; }
    set_rect(&h, w, 1, x, y, width, height);
    c->ecx = w;
    rc_call(c, LD32(LD32(w) + 4), 0x582e45u);  /* the widget's own update (vtable slot 1) */
    ret_pop(c, c->eax, 4);
}

void f_584fa0(Ctx* c) {  /* SetHighlightRect(this = widget, x, y, width, height, style), thiscall: the selection artwork's own box */
    uint32_t w = c->ecx, sp = c->esp;
    Hud h;
    if (!w || !hud_get(&h)) { fo_584fa0(c); return; }
    uint32_t style = LD32(sp + 20);
    set_rect(&h, w, 34, (int)LD32(sp + 4), (int)LD32(sp + 8), (int)LD32(sp + 12), (int)LD32(sp + 16));
    ST32(w + 4 * 38, style);
    ret_pop(c, style, 5);
}

void f_5b24f0(Ctx* c) {  /* DrawMenuText(this = manager, text, left, top, right, bottom, color, alignment, scaleX, scaleY, offset), thiscall */
    uint32_t mgr = c->ecx, sp = c->esp;
    Hud h;
    if (!mgr || !hud_get(&h)) { fo_5b24f0(c); return; }
    float sx = LDF32(mgr + 44), sy = LDF32(mgr + 48);
    if (!(sx > 0.0f) || !(sy > 0.0f)) { fo_5b24f0(c); return; }
    /* the text layout converts pixel bounds to canvas units and the UI matrix fits them again: undo the fit before alignment */
    static const uint32_t slot[4] = {8, 12, 16, 20};  /* left, top, right, bottom (arg 2..5) */
    for (int i = 0; i < 4; i++) {
        float v = (float)(int32_t)LD32(sp + slot[i]);
        float r = (i & 1) ? UnY(&h, v / sy) * sy : UnX(&h, v / sx) * sx;
        ST32(sp + slot[i], (uint32_t)(int32_t)lroundf(r));
    }
    fo_5b24f0(c);
}
