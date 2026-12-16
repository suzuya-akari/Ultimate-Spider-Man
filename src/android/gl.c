/* Hardware-accelerated OpenGL ES 3.0 / EGL renderer for Ultimate Spider-Man on Android (from the Switch port's
   OpenGL 4.3 renderer). Translates D3D9 state, shaders, textures, and vertex/index buffers to GLES via EGL. */
#include <glad/glad.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include "android_compat.h"
#include <semaphore.h>
#include <pthread.h>
#include <stddef.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "texmod.h"
#include <dirent.h>
#include <sys/stat.h>

#include "d3d9.h"
#include "d3d_cg.h"
#include "glyphs.h"
#include "options_menu.h"
#include "usm_android.h"
#include "android_platform.h"
#include <android/native_window.h>
#include <unistd.h>
#include <dlfcn.h>

/* the window buffer (the Switch had a fixed 1280x720); the game is letterboxed into it */
#define SWITCH_SCREEN_W g_screen_w
/* the options overlay is laid out at the window size before Render scale (s_base_w, set on the first present) */
#define MENU_W (s_base_w ? s_base_w : g_screen_w)
#define MENU_H (s_base_h ? s_base_h : g_screen_h)
#define SWITCH_SCREEN_H g_screen_h

GLuint g_main_vao = 0;
void gl_bind_main_vao(void) {
    if (g_main_vao) glBindVertexArray(g_main_vao);
}

#ifndef GL_ALPHA
#define GL_ALPHA 0x1906
#endif
#ifndef GL_LUMINANCE
#define GL_LUMINANCE 0x1909
#endif
#ifndef GL_LUMINANCE_ALPHA
#define GL_LUMINANCE_ALPHA 0x190A
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

static inline uint64_t now_us(void) {
    return armTicksToNs(armGetSystemTick()) / 1000ull;
}

static EGLDisplay s_display = EGL_NO_DISPLAY;
static EGLContext s_context = EGL_NO_CONTEXT;
static EGLSurface s_surface = EGL_NO_SURFACE;

static D3DState* const g_main = &st;  /* the game's state (d3d9_null.c): the recording side only */
static D3DState g_rst;                /* the render thread's copy */
#define st g_rst

static uint32_t g_bw, g_bh;  /* the current target: size, placement in its framebuffer, -1 for a texture */
static float g_scale, g_ox, g_oy, g_flip = 1;
static uint32_t bb_w, bb_h;  /* the backbuffer's, letterboxed on the screen */
static float bb_scale, bb_ox, bb_oy;
static GLuint g_fb;
static GLuint g_white, g_black, g_glyphs;  /* g_glyphs: the button icons (glyphs.h) */
static uint32_t g_arrays;  /* attribute arrays enabled */
static int g_gc_off;  /* the state cache (below) */
static void gc_reset(void);
static double g_dump_every;  /* seconds between frame dumps (dump_frame), 0: off */
static FILE* g_report;       /* open while the frame being dumped draws */
static Res* g_last_rt;       /* the texture target last drawn into in that frame */

uint64_t g_present_us;  /* render thread: in the cap and the swap, so not work (the report) */
static GLuint solid(uint32_t rgba) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &rgba);
    return t;
}

static EGLConfig s_config;
static uint32_t s_win_gen;   /* the window generation the surface was made for (android_platform.c) */
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
static float g_aniso_max;    /* GL_EXT_texture_filter_anisotropic: the GPU's limit, 0 = not offered */
static int g_has_s3tc;       /* GL_EXT_texture_compression_s3tc: DXT1/3/5 native */
static int g_has_dxt1;       /* GL_EXT_texture_compression_dxt1 (some Mali): DXT1 native, DXT3/5 decoded */
static int g_depth_bits = 24;  /* the window surface's depth buffer: polygon offset units are 2^-bits */
static int g_gpu_tier;       /* 0 fast, 1 mid-range, 2 entry level (detect_gpu); picks the first-run defaults */
static int g_gpu_mali;       /* Arm Mali / Immortalis (logged) */
int gl_gpu_tier(void) { return g_gpu_tier; }
/* classify the GPU from GL_RENDERER. Mali-G: G31/G51/G52 entry, up to G76 and G610/G615 mid-range, the rest (G77, G78, G710,
   G715, G720, Immortalis) fast; the older Mali-T/4xx are entry. Adreno: 5xx and 60x/610/612 entry, 613 to 630 mid-range, 640+
   fast. PowerVR entry. Anything unknown counts as fast: it only decides defaults, and every one can be changed in the menu */
static void detect_gpu(void) {
    const char* r = (const char*)glGetString(GL_RENDERER);
    const char* p;
    g_gpu_tier = 0, g_gpu_mali = 0;
    if (!r) return;
    g_gpu_mali = strstr(r, "Mali") || strstr(r, "Immortalis");
    if (strstr(r, "Immortalis")) g_gpu_tier = 0;
    else if ((p = strstr(r, "Mali-G"))) {
        int n = atoi(p + 6);
        /* Bifrost 2 digits (G31..G76 up to mid-range, G77/G78 fast), Valhall 3 digits: G310 entry, G510/G610/G615/G620
           mid-range, G710 and up fast (the old rule called G310 and G510 "fast": a 60 FPS default on a phone that cannot) */
        if (n >= 300) g_gpu_tier = n < 400 ? 2 : n < 700 ? 1 : 0;
        else g_gpu_tier = n <= 52 ? 2 : n <= 76 ? 1 : 0;
    } else if (strstr(r, "Mali")) g_gpu_tier = 2;
    else if ((p = strstr(r, "Adreno"))) {
        while (*p && (*p < '0' || *p > '9')) p++;
        int n = atoi(p);
        /* 6xx: 610/612 entry, 613..639 mid-range, 640+ fast. 7xx is numbered the other way round: 702 is entry, 710/720/722
           mid-range, 725 and up fast (702 and 710 were "fast" because 7xx > 640). 8xx fast */
        if (n >= 700 && n < 800) g_gpu_tier = n < 705 ? 2 : n < 725 ? 1 : 0;
        else g_gpu_tier = n < 613 ? 2 : n < 640 ? 1 : 0;
    } else if (strstr(r, "PowerVR")) g_gpu_tier = 2;
    vlog("gl: GPU class '%s': tier %d (%s)\n", r, g_gpu_tier, g_gpu_tier == 0 ? "fast" : g_gpu_tier == 1 ? "mid-range" : "entry level");
}

/* Tells the system how often this window will present (API 30+, found at run time: minSdk is 26). On a 90/120 Hz panel the
   display then runs at a rate the game's frame rate divides into (or at the game's own), instead of at its top rate with
   frames landing unevenly: steadier pacing and less power. The window is the one just handed over by the Activity. */
static void window_frame_rate(ANativeWindow* win) {
    typedef int32_t (*set_rate_fn)(ANativeWindow*, float, int8_t);
    static set_rate_fn fn;
    static int looked;
    if (!looked) looked = 1, fn = (set_rate_fn)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
    int cap = options_get_fps_cap();
    if (!fn || !win || cap <= 0) return;
    int r = fn(win, (float)cap, 1 /* ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE */);
    vlog("gl: window frame rate hint %d fps (%s)\n", cap, r == 0 ? "ok" : "refused");
}
static int s_base_w, s_base_h;  /* the window buffer at 100% render scale (the launcher's Internal resolution) */
static ANativeWindow* s_win_cur;  /* the window the surface was made for (valid right after egl_make_surface) */
static int s_cur_interval = -1;  /* the swap interval set on the current surface (-1: none yet; a new surface resets it) */

/* (re)creates the window surface from the Activity's window and makes the context current on it. Blocks while the
   app has no window. */
static int egl_make_surface(void) {
    uint32_t gen;
    ANativeWindow* win = usm_android_wait_window(&gen);
    EGLint fmt = 0;
    eglGetConfigAttrib(s_display, s_config, EGL_NATIVE_VISUAL_ID, &fmt);
    ANativeWindow_setBuffersGeometry(win, g_screen_w, g_screen_h, fmt);
    s_surface = eglCreateWindowSurface(s_display, s_config, (EGLNativeWindowType)win, NULL);
    if (s_surface == EGL_NO_SURFACE) {
        vlog("gl: eglCreateWindowSurface failed: 0x%x\n", eglGetError());
        return 0;
    }
    s_win_gen = gen;
    s_win_cur = win;
    s_cur_interval = -1;  /* eglSwapInterval belongs to the surface: set again on the next present */
    if (!eglMakeCurrent(s_display, s_surface, s_surface, s_context)) {
        vlog("gl: eglMakeCurrent failed: 0x%x\n", eglGetError());
        return 0;
    }
    window_frame_rate(win);
    return 1;
}

/* the window goes away when the app is sent to the background (and may come back as another one): the render thread
   drops its surface, waits for the Activity to return, and builds a new one. Called once per presented frame. */
static void egl_sync_window(int swap_failed) {
    uint32_t gen = s_win_gen;
    ANativeWindow* w = NULL;
    int changed = usm_android_window_changed(&gen, &w);
    if (!changed && !swap_failed && !usm_android_paused() && s_surface != EGL_NO_SURFACE) return;
    if (s_surface != EGL_NO_SURFACE) {
        eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, s_context);
        eglDestroySurface(s_display, s_surface);
        s_surface = EGL_NO_SURFACE;
    }
    usm_android_wait_foreground();
    egl_make_surface();
    if (g_main_vao) glBindVertexArray(g_main_vao);
    glClearColor(0, 0, 0, 1);
}

static void init_(uint32_t bw, uint32_t bh) {
    static int done;
    g_bw = bw ? bw : W, g_bh = bh ? bh : HGT;
    float sx = (float)SWITCH_SCREEN_W / g_bw, sy = (float)SWITCH_SCREEN_H / g_bh;
    g_scale = sx < sy ? sx : sy;
    g_ox = (SWITCH_SCREEN_W - g_bw * g_scale) / 2, g_oy = (SWITCH_SCREEN_H - g_bh * g_scale) / 2;
    bb_w = g_bw, bb_h = g_bh, bb_scale = g_scale, bb_ox = g_ox, bb_oy = g_oy;
    vlog("gl: backbuffer %ux%u at %.3fx, offset %.0f,%.0f\n", g_bw, g_bh, g_scale, g_ox, g_oy);
    if (done) return;
    done = 1;

    s_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (s_display == EGL_NO_DISPLAY) { vlog("gl: eglGetDisplay failed\n"); return; }
    if (!eglInitialize(s_display, NULL, NULL)) { vlog("gl: eglInitialize failed\n"); return; }
    eglBindAPI(EGL_OPENGL_ES_API);

    /* RGBA8888 with the deepest depth/stencil the device offers: the game uses a 24-bit depth and stencil */
    static const EGLint depths[][2] = {{24, 8}, {24, 0}, {16, 0}};
    for (unsigned i = 0; i < sizeof depths / sizeof *depths; i++) {
        const EGLint attribs[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, depths[i][0], EGL_STENCIL_SIZE, depths[i][1],
            EGL_NONE
        };
        EGLint n = 0;
        if (eglChooseConfig(s_display, attribs, &s_config, 1, &n) && n > 0) {
            vlog("gl: EGL config depth %d stencil %d\n", depths[i][0], depths[i][1]);
            break;
        }
        s_config = NULL;
    }
    if (!s_config) { vlog("gl: no suitable EGL config\n"); return; }

    static const EGLint ctx_attribs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    s_context = eglCreateContext(s_display, s_config, EGL_NO_CONTEXT, ctx_attribs);
    if (s_context == EGL_NO_CONTEXT) {
        vlog("gl: eglCreateContext (GLES 3) failed: 0x%x\n", eglGetError());
        return;
    }
    if (!egl_make_surface()) return;
    if (!g_main_vao) {
        glGenVertexArrays(1, &g_main_vao);
    }
    glBindVertexArray(g_main_vao);
    eglSwapInterval(s_display, 1);
    detect_gpu();
    {
        GLint db = 0;
        glGetIntegerv(GL_DEPTH_BITS, &db);
        if (db >= 16 && db <= 32) g_depth_bits = db;
        vlog("gl: window depth buffer %d bits%s\n", g_depth_bits, g_depth_bits < 24 ? " (24 is what the game was made for: expect z-fighting)" : "");
    }
    options_menu_init();
    window_frame_rate(s_win_cur);  /* again: the first call ran before the menu's saved frame rate was read */
    vlog("gl: Android OpenGL ES initialized: GL %s, SL %s, Renderer %s\n",
         glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION), glGetString(GL_RENDERER));

    {
        const char* ext = (const char*)glGetString(GL_EXTENSIONS);
        g_has_s3tc = ext && (strstr(ext, "GL_EXT_texture_compression_s3tc") || strstr(ext, "GL_NV_texture_compression_s3tc"));
        g_has_dxt1 = g_has_s3tc || (ext && strstr(ext, "GL_EXT_texture_compression_dxt1"));
        if (ext && strstr(ext, "GL_EXT_texture_filter_anisotropic")) glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &g_aniso_max);
        vlog("gl: anisotropic filtering %s (up to %.0fx)\n", g_aniso_max > 1.f ? "available" : "not offered", g_aniso_max);
        vlog("gl: DXT1 %s, DXT3/5 %s\n", g_has_dxt1 ? "native" : "decoded", g_has_s3tc ? "native" : "decoded");
        const char* vendor = (const char*)glGetString(GL_VENDOR);
        const char* rend = (const char*)glGetString(GL_RENDERER);
        GLint vu = 0, tex = 0;
        glGetIntegerv(GL_MAX_VERTEX_UNIFORM_VECTORS, &vu);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &tex);
        vlog("gl: GPU vendor '%s' renderer '%s' (%s), %d vertex uniform vectors, max texture %d\n", vendor ? vendor : "?",
             rend ? rend : "?", rend && (strstr(rend, "Mali") || strstr(rend, "Immortalis")) ? "Arm Mali family" : "other", vu, tex);
    }
    cg_log = vlog;
    {
        FILE* pf = fopen(USM_DIR "shader_precision.txt", "r");
        int mp = 1;
        if (pf) { if (fscanf(pf, "%d", &mp) != 1) mp = 1; fclose(pf); }
        cg_mediump = mp != 0;
        vlog("gl: pixel shader precision %s (shader_precision.txt)\n", cg_mediump ? "mediump (colours), highp (coordinates, fog)" : "highp");
    }
    FILE* d = fopen(USM_DIR "gl_cache.txt", "r");
    if (d) {
        int on = 1;
        if (fscanf(d, "%d", &on) == 1) g_gc_off = !on;
        fclose(d);
    }
    vlog("gl: state cache %s (gl_cache.txt)\n", g_gc_off ? "off" : "on");
    d = fopen(USM_DIR "dump.txt", "r");
    if (d) {
        if (fscanf(d, "%lf", &g_dump_every) == 1) mkdir(USM_DIR "frames", 0777), vlog("gl: dumping a frame every %.1f s\n", g_dump_every);
        fclose(d);
    }
    g_white = solid(0xffffffffu), g_black = solid(0);
    glGenTextures(1, &g_glyphs);
    glBindTexture(GL_TEXTURE_2D, g_glyphs);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, GLYPHS_W, GLYPHS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_glyphs_rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

static int to_backbuffer(void) { return !st.rt[0] || st.rt[0] == g_backbuffer; }
/* drawing the world view: the whole backbuffer, or a target its size (the scene goes to one, then is copied); not
   the minimap (a small viewport) or small targets, which get no fog and no draw distance. Nor does the pause map: a
   full-screen view from far above, drawn with the game's own fog off. Judged per frame from D3DRS_FOGENABLE as the
   last frame ended (gl_present: on in free roam, off on the map): per draw it is also off for the far skyline and
   the clear, which must stay fogged. Also off after a frame that drew no 3D world in the full view (comic-panel
   cutscenes: their 3D is in small viewports, the full-view clear and backdrop must keep the game's colour) */
static volatile int g_world_fog = 1;
static uint32_t g_world_draws;  /* this frame's fogged, depth-writing full-view draws (recording side) */
static uint32_t g_world_back;   /* times the world view came back (after a mission, the map, a cutscene) */
extern volatile int g_cutscene;  /* d3d9_null.c cut_no_fog: the far city draws then too, up to 3x the usual draws */
static uint32_t g_map_seen, g_map_load;  /* static draws offered this frame / the last frame, on the map */
static int main_view(const D3DState* s) {
    uint32_t w = bb_w, h = bb_h;
    if (s->rt[0] && s->rt[0] != g_backbuffer) {
        Res* r = res(s->rt[0]);
        uint32_t parent = r->parent;
        Res* t = parent ? res(parent) : r;
        if (t->w != bb_w || t->h != bb_h) return 0;
    }
    return s->viewport[0] == 0 && s->viewport[1] == 0 && s->viewport[2] == w && s->viewport[3] == h;
}
static int main_scene(const D3DState* s) { return g_world_fog && main_view(s); }

/* Leaving a texture target: its depth/stencil are not read again before the game clears them (a pass starts with a clear),
   so on a tile-based GPU (Mali, Adreno, PowerVR) they need not be written out to memory when the pass ends. The window's
   own are left alone: the 3D world comes back to them after a mid-frame target pass. <save>/rt_keep_depth.txt holding 1
   turns this off (if a target ever shows depth artifacts). */
static int g_rt_keep_depth = -1;
static void leave_target(void) {
    if (!g_fb) return;
    if (g_rt_keep_depth < 0) {
        FILE* f = fopen(USM_DIR "rt_keep_depth.txt", "r");
        int v = 1;  /* default: kept, as on the Vita. 0 = invalidated (saves bandwidth, but a pass the game comes back to
                       without a clear lost its depth: flickering shadows and far geometry) */
        if (f) { if (fscanf(f, "%d", &v) != 1) v = 1; fclose(f); }
        g_rt_keep_depth = v != 0;
        vlog("gl: render-target depth %s on leaving (rt_keep_depth.txt)\n", g_rt_keep_depth ? "kept" : "invalidated");
    }
    if (g_rt_keep_depth) return;
    static const GLenum att[2] = {GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT};
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, att);
}

/* binds st.rt[0]'s framebuffer and sets the g_ target values; a texture target gets an FBO with its own depth */
static int bind_target(void) {
    GLuint fb = 0;
    if (to_backbuffer())
        g_bw = bb_w, g_bh = bb_h, g_scale = bb_scale, g_ox = bb_ox, g_oy = bb_oy, g_flip = 1;
    else {
        Res* s = res(st.rt[0]);
        uint32_t parent = s->parent;  /* read once: the game thread may clear it */
        Res* t = parent ? res(parent) : s;
        if (s->plevel || t->cube) return 0;  /* shortcut: only level 0 of 2D targets, add mips/cubes if the game needs them */
        /* a screen-sized target holds the 3D world: it follows Render scale like the window does, or the GPU still fills
           every pixel of it. Smaller targets (shadows, effects) keep the game's size */
        float want = t->w == bb_w && t->h == bb_h && bb_scale < 1.f ? bb_scale : 1.f;
        int tw = (int)(t->w * want + 0.5f), th = (int)(t->h * want + 0.5f);
        if (t->fbo && t->fbs != want) {  /* Render scale changed: make it again at the new size */
            if (t->fbo == g_fb) glBindFramebuffer(GL_FRAMEBUFFER, g_fb = 0);
            glDeleteFramebuffers(1, &t->fbo);
            glDeleteRenderbuffers(1, &t->rb);
            t->fbo = t->rb = 0;
        }
        if (!t->fbo) {
            t->fbs = want;
            if (!t->gl) glGenTextures(1, &t->gl);
            glBindTexture(GL_TEXTURE_2D, t->gl);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            GLuint rb;
            glGenRenderbuffers(1, &rb);
            t->rb = rb;
            glBindRenderbuffer(GL_RENDERBUFFER, rb);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, tw, th);
            glGenFramebuffers(1, &t->fbo);
            leave_target();
            glBindFramebuffer(GL_FRAMEBUFFER, g_fb = t->fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->gl, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb);
            GLenum ok = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            vlog("gl: render target %ux%u (drawn at %dx%d) format %u%s\n", t->w, t->h, tw, th, t->fmt, ok == GL_FRAMEBUFFER_COMPLETE ? "" : " INCOMPLETE");
            t->uploaded = 1;
            gc_reset();
        }
        fb = t->fbo;
        if (g_report) g_last_rt = t;
        g_bw = t->w, g_bh = t->h, g_scale = want, g_ox = g_oy = 0, g_flip = -1;
    }
    if (fb != g_fb) leave_target(), glBindFramebuffer(GL_FRAMEBUFFER, g_fb = fb), gc_reset();
    return 1;
}

/* D3D rect (top-left origin, target pixels) to GL pixels; a flipped target keeps D3D's rows */
static void rect_gl(float x, float y, float w, float h, GLint* o) {
    o[0] = (GLint)(g_ox + x * g_scale), o[1] = (GLint)(g_oy + (g_flip < 0 ? y : g_bh - y - h) * g_scale);
    o[2] = (GLint)(w * g_scale + 0.5f), o[3] = (GLint)(h * g_scale + 0.5f);
}
static float vpf(int i) { float f; memcpy(&f, &st.viewport[i], 4); return f; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* The render thread's shadow of the GL state set per draw: a call goes to vitaGL only when its arguments changed (a draw
   sent ~30 state calls, 2/3 of the render thread's time was outside glDraw). run() clears it after every command that
   is not a draw and bind_target after a target change, so the raw GL calls elsewhere need no care.
   Off: <save>/gl_cache.txt containing 0 */
enum { GC_VIEW, GC_DEPTHR, GC_SCIS_EN, GC_SCIS, GC_DEPTH_EN, GC_DFUNC, GC_DMASK, GC_POLY_EN, GC_POLY, GC_CULL_EN, GC_FRONT,
       GC_BLEND_EN, GC_BFUNC, GC_BEQ, GC_CMASK, GC_ST_EN, GC_SFUNC, GC_SOP, GC_SMASK, GC_PROG, GC_VB, GC_IB, GC_TEX,
       GC_ATTR = GC_TEX + 4, GC_CONST = GC_ATTR + 16, GC_N = GC_CONST + 16 };
static uint32_t g_gc[GC_N][5];  /* the last arguments, [4]: valid */
static int g_gc_state;  /* apply_state is up to date for this rhw + 1 (0: no); a state patch clears it */
static void gc_reset(void) { memset(g_gc, 0, sizeof g_gc), g_gc_state = 0; }
#define GC(slot, a, b, c, d, call)                                                                        \
    do {                                                                                                  \
        uint32_t* g_ = g_gc[slot];                                                                        \
        uint32_t a_ = (uint32_t)(a), b_ = (uint32_t)(b), c_ = (uint32_t)(c), d_ = (uint32_t)(d);          \
        if (!g_[4] || g_[0] != a_ || g_[1] != b_ || g_[2] != c_ || g_[3] != d_) {                         \
            g_[0] = a_, g_[1] = b_, g_[2] = c_, g_[3] = d_, g_[4] = 1;                                    \
            call;                                                                                         \
        }                                                                                                 \
    } while (0)
#define GC_EN(slot, on, cap) GC(slot, !!(on), 0, 0, 0, (on) ? glEnable(cap) : glDisable(cap))

/* Frame dumps, for comparing against the PC: USM_DIR "dump.txt" holding N makes every frame N seconds apart go to
   USM_DIR "frames/fNNNNN.bmp", with a report of each of its draws in fNNNNN.txt. */
static uint32_t g_frame;
static void report(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_report, fmt, ap);
    va_end(ap);
}
static void write_bmp(const char* path, uint32_t w, uint32_t hh) {
    static uint8_t px[1024 * 1024 * 4];
    if (w * hh > 1024 * 1024) return;
    glReadPixels(0, 0, w, hh, GL_RGBA, GL_UNSIGNED_BYTE, px);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    uint32_t row = (w * 3 + 3) & ~3u, size = 54 + row * hh;
    uint8_t h[54] = {'B', 'M'};
    memcpy(h + 2, &size, 4), h[10] = 54, h[14] = 40;
    memcpy(h + 18, &w, 4), memcpy(h + 22, &hh, 4), h[26] = 1, h[28] = 24;
    fwrite(h, 1, 54, f);
    for (uint32_t i = 0; i < w * hh; i++) {  /* GL's rows are bottom first, like a BMP's */
        uint8_t bgr[3] = {px[4 * i + 2], px[4 * i + 1], px[4 * i]};
        fwrite(bgr, 1, 3, f);
        static const uint8_t pad[4];
        if ((i + 1) % w == 0) fwrite(pad, 1, row - w * 3, f);
    }
    fclose(f);
}
static void dump_frame(void) {
    static uint64_t next;
    char path[256];
    g_frame++;
    if (g_report) {
        fclose(g_report), g_report = NULL;
        snprintf(path, sizeof path, USM_DIR "frames/f%05u.bmp", g_frame - 1);
        write_bmp(path, 960, 544);
        if (g_last_rt && g_last_rt->fbo) {  /* and the last texture target drawn into, as GL holds it (bottom up) */
            glBindFramebuffer(GL_FRAMEBUFFER, g_last_rt->fbo);
            snprintf(path, sizeof path, USM_DIR "frames/f%05u_rt.bmp", g_frame - 1);
            write_bmp(path, (uint32_t)(g_last_rt->w * g_last_rt->fbs + 0.5f), (uint32_t)(g_last_rt->h * g_last_rt->fbs + 0.5f));
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        g_last_rt = NULL;
        vlog("gl: frame %u dumped\n", g_frame - 1);
    }
    uint64_t now = g_dump_every > 0 ? (armTicksToNs(armGetSystemTick()) / 1000ull) : 0;
    if (g_dump_every > 0 && now >= next) {
        next = now + (uint64_t)(g_dump_every * 1e6);
        snprintf(path, sizeof path, USM_DIR "frames/f%05u.txt", g_frame);
        g_report = fopen(path, "w");
    }
}

static GLuint s_frame_textures[2] = {0, 0};
static int s_cur_frame_idx = 0;
static int s_frame_textures_ready = 0;

/* ---- frame pacing ----
   30 FPS used to be a CPU timer (sleep until 33.3 ms after the last frame) followed by a swap at interval 1. The timer and the
   display's vsync are not in step, so on a 60 Hz panel a frame that wakes just after a vsync waits for the next one: frames
   came out as 33 / 33 / 50 / 16 / 33 ms, the judder at 30. Now, whenever the frame rate divides the refresh rate (30 on 60, 90,
   120 Hz; 20 on 60; 60 on 120), every frame is shown for N vsyncs: by swap interval 1 when N = 1, otherwise by
   presentation times (pace_present). A fence keeps at most one frame queued on the GPU (steadier, and input a frame sooner).
   Other cases (VSync off, 40 FPS, interpolated 60, frame generation) keep a timer, now on absolute deadlines.
   <save>/frame_pacing.txt containing 0 = the old timer pacing everywhere. */
extern volatile float g_refresh_hz;  /* android_platform.c, from GameActivity */
volatile int g_game_tid;             /* android_platform.c game_thread */
static volatile int g_render_tid;
static int g_pace_on = -1;
volatile int g_pace_locked;          /* 1 while frames are paced at the game's rate (fps60.c then ties the game's timer to them) */
static GLsync s_prev_fence;
static uint64_t s_blocked_ns;        /* this frame's time asleep or blocked in a swap (performance hint, below) */

static int flag_file(const char* name, int def) {
    char p[512];
    snprintf(p, sizeof p, USM_DIR "%s", name);
    FILE* f = fopen(p, "r");
    int v = def;
    if (f) { if (fscanf(f, "%d", &v) != 1) v = def; fclose(f); }
    return v;
}

/* the swap interval that paces this frame rate by itself, 0 when it does not divide the refresh rate */
static int pacing_interval(int cap, int interp60, int fg) {
    if (g_pace_on < 0) {
        g_pace_on = flag_file("frame_pacing.txt", 1) != 0;
        vlog("gl: frame pacing %s (frame_pacing.txt)\n", g_pace_on ? "locked to vsync where it divides" : "timer only (old)");
    }
    if (!g_pace_on || cap <= 0 || interp60 || (fg > 0 && cap != 60)) return 0;
    float r = g_refresh_hz / (float)cap;
    int n = (int)(r + 0.5f);
    if (n < 1 || n > 8 || fabsf(r - (float)n) > 0.06f * (float)n) return 0;
    return n;
}

static void sleep_until_ns(uint64_t t) {
    struct timespec ts = {(time_t)(t / 1000000000ull), (long)(t % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

/* the timer: absolute deadlines (no drift from sleep overshoot), a late frame does not make the next ones rush */
static void pace(void) {
    int cap = options_get_fps_cap();
    if (!cap) return;
    int fg = options_get_frame_gen();
    /* When 40 FPS target is selected with Frame Generation enabled,
       real frames pace at 30 Hz so that 30 real + 10 generated = 40 FPS total presentation */
    if (cap == 40 && fg > 0) {
        cap = 30;
    }
    /* 60 FPS (experimental): the game still runs at 30; every real frame is preceded by an interpolated one */
    if (cap == 60 && !options_fps_native()) cap = 30;  /* native 60 keeps 60: the game steps by measured frame time */
    static uint64_t next;
    uint64_t period = 1000000000ull / (uint64_t)cap;
    uint64_t now = usm_now_ns();
    if (now < next) {
        sleep_until_ns(next);
        s_blocked_ns += usm_now_ns() - now;
        now = next;
    }
    /* on time or a little late: keep the grid. More than a frame late: start a new one from now */
    next = now - next < period ? next + period : now + period;
}

/* Android clamps eglSwapInterval to 1, so an interval of 2+ cannot pace by itself. Instead each frame is stamped with the
   time it should reach the screen, on an exact grid N refreshes apart (EGL_ANDROID_presentation_time), and the render
   thread sleeps so that it queues at most about one frame ahead. 0 = extension missing (the caller uses the timer). */
static int pace_present(int n) {
    typedef EGLBoolean (*PresentTimeFn)(EGLDisplay, EGLSurface, long long);
    static PresentTimeFn present_time;
    static int tried;
    if (!tried) tried = 1, present_time = (PresentTimeFn)eglGetProcAddress("eglPresentationTimeANDROID");
    if (!present_time || !(g_refresh_hz > 1.0f)) return 0;
    uint64_t vs = (uint64_t)(1e9 / g_refresh_hz), period = vs * (uint64_t)n;
    static uint64_t target;
    uint64_t now = usm_now_ns();
    target += period;
    /* first frame, a late frame or a changed rate: start a new grid from now */
    if (target < now + vs / 2 || target > now + 2 * period) target = now + vs;
    if (target > now + period) {
        sleep_until_ns(target - period);
        s_blocked_ns += usm_now_ns() - now;
    }
    present_time(s_display, s_surface, (long long)target);
    return 1;
}

/* Android performance hint (API 33+, ADPF): tells the CPU governor how long a frame may take, so the clocks go up before a
   heavy part of the city makes a frame late instead of after (the stutter when swinging into a busy area). Both threads that
   decide the frame rate are in the session. <save>/perf_hint.txt containing 0 switches it off. */
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
static APerformanceHintSession* s_hint;
static int (*p_hint_report)(APerformanceHintSession*, int64_t);
static int (*p_hint_target)(APerformanceHintSession*, int64_t);
static void hint_frame(int64_t target_ns, int64_t work_ns) {
    static int tried;
    static int64_t cur_target;
    if (!s_hint) {
        if (tried || !g_game_tid || !g_render_tid) return;
        tried = 1;
        if (!flag_file("perf_hint.txt", 1)) { vlog("gl: performance hint off (perf_hint.txt)\n"); return; }
        APerformanceHintManager* (*get)(void) = (APerformanceHintManager * (*)(void)) dlsym(RTLD_DEFAULT, "APerformanceHint_getManager");
        APerformanceHintSession* (*create)(APerformanceHintManager*, const int32_t*, size_t, int64_t) =
            (APerformanceHintSession * (*)(APerformanceHintManager*, const int32_t*, size_t, int64_t)) dlsym(RTLD_DEFAULT, "APerformanceHint_createSession");
        p_hint_report = (int (*)(APerformanceHintSession*, int64_t))dlsym(RTLD_DEFAULT, "APerformanceHint_reportActualWorkDuration");
        p_hint_target = (int (*)(APerformanceHintSession*, int64_t))dlsym(RTLD_DEFAULT, "APerformanceHint_updateTargetWorkDuration");
        APerformanceHintManager* m = get ? get() : NULL;
        if (!m || !create || !p_hint_report || !p_hint_target) { vlog("gl: performance hint not available (Android 13+)\n"); return; }
        int32_t tids[2] = {g_game_tid, g_render_tid};
        s_hint = create(m, tids, 2, target_ns);
        cur_target = target_ns;
        vlog("gl: performance hint session %s (target %.1f ms)\n", s_hint ? "on" : "refused", target_ns / 1e6);
        if (!s_hint) return;
    }
    if (target_ns != cur_target) p_hint_target(s_hint, target_ns), cur_target = target_ns;
    if (work_ns > 0) p_hint_report(s_hint, work_ns);
}

/* ---- render scale ----
   The launcher's Internal resolution sets the window buffer once, at start. The Options menu's "Render scale" shrinks that
   buffer live (the game's own picture keeps its size and is drawn scaled into it, like at any window size), so the GPU
   really fills fewer pixels; the display's compositor scales the buffer up to the screen for free. */
static void apply_render_scale(void) {
    if (!s_base_w) s_base_w = g_screen_w, s_base_h = g_screen_h;
    int pct = options_get_render_scale();
    int w = (s_base_w * pct / 100) & ~1, h = (s_base_h * pct / 100) & ~1;
    if (w < 160) w = 160;
    if (h < 90) h = 90;
    if (w == g_screen_w && h == g_screen_h) return;
    vlog("gl: render scale %d%%: window buffer %dx%d -> %dx%d\n", pct, g_screen_w, g_screen_h, w, h);
    g_screen_w = w, g_screen_h = h;
    extern void usm_android_set_buffer_size(int, int);  /* android_platform.c */
    usm_android_set_buffer_size(w, h);
    if (s_prev_fence) glDeleteSync(s_prev_fence), s_prev_fence = 0;
    if (s_surface != EGL_NO_SURFACE) {
        eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, s_context);
        eglDestroySurface(s_display, s_surface);
        s_surface = EGL_NO_SURFACE;
    }
    egl_make_surface();
    if (g_main_vao) glBindVertexArray(g_main_vao);
    /* the backbuffer's placement in the new window (init_ does the same on a device reset) */
    float sx = (float)g_screen_w / bb_w, sy = (float)g_screen_h / bb_h;
    bb_scale = sx < sy ? sx : sy;
    bb_ox = (g_screen_w - bb_w * bb_scale) / 2, bb_oy = (g_screen_h - bb_h * bb_scale) / 2;
    g_bw = bb_w, g_bh = bb_h, g_scale = bb_scale, g_ox = bb_ox, g_oy = bb_oy, g_flip = 1;
    /* the post-processing copies are window-sized */
    if (s_frame_textures[0]) glDeleteTextures(2, s_frame_textures), s_frame_textures[0] = s_frame_textures[1] = 0;
    s_frame_textures_ready = 0;
}

static GLuint s_post_prog = 0;
static GLuint s_framegen_prog = 0;
/* the quad programs' uniform locations, looked up once (a string lookup per uniform per frame, up to 12 a frame) */
static GLint s_pl[4], s_fl[6];  /* post: tex, inv_res, fxaa, sharpen; framegen: cur, prev, inv_res, blend, fxaa, sharpen */

static GLuint compile_quad_shader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[512];
        glGetShaderInfoLog(s, sizeof buf, NULL, buf);
        vlog("gl quad shader error: %s\n", buf);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static void init_post_shaders(void) {
    if (s_post_prog) return;

    static const char* vs =
        "#version 300 es\n"
        "out vec2 v_uv;\n"
        "void main() {\n"
        "    float x = -1.0 + float((gl_VertexID & 1) << 2);\n"
        "    float y = -1.0 + float((gl_VertexID & 2) << 1);\n"
        "    v_uv = vec2(x * 0.5 + 0.5, y * 0.5 + 0.5);\n"
        "    gl_Position = vec4(x, y, 0.0, 1.0);\n"
        "}\n";

    static const char* fs_post =
        "#version 300 es\n"
        "precision mediump float;\nprecision mediump int;\n"
        "uniform sampler2D u_tex;\n"
        "uniform highp vec2 u_inv_res;\n"
        "uniform int u_fxaa_level;\n"
        "uniform int u_sharpen_mode;\n"
        "in highp vec2 v_uv;\n"
        "out vec4 fragColor;\n"
        "\n"
        "float rgb2luma(vec3 rgb) {\n"
        "    return dot(rgb, vec3(0.299, 0.587, 0.114));\n"
        "}\n"
        "\n"
        "vec3 apply_fxaa(highp vec2 uv) {\n"
        "    vec3 rgbM = texture(u_tex, uv).rgb;\n"
        "    if (u_fxaa_level == 0) return rgbM;\n"
        "    float lumaM = rgb2luma(rgbM);\n"
        "    float lumaNW = rgb2luma(texture(u_tex, uv + vec2(-u_inv_res.x, -u_inv_res.y)).rgb);\n"
        "    float lumaNE = rgb2luma(texture(u_tex, uv + vec2( u_inv_res.x, -u_inv_res.y)).rgb);\n"
        "    float lumaSW = rgb2luma(texture(u_tex, uv + vec2(-u_inv_res.x,  u_inv_res.y)).rgb);\n"
        "    float lumaSE = rgb2luma(texture(u_tex, uv + vec2( u_inv_res.x,  u_inv_res.y)).rgb);\n"
        "    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));\n"
        "    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));\n"
        "    float lumaRange = lumaMax - lumaMin;\n"
        "    float edgeThreshold = (u_fxaa_level == 1) ? 0.25 : (u_fxaa_level == 2 ? 0.166 : 0.0833);\n"
        "    if (lumaRange < max(0.04, lumaMax * edgeThreshold)) return rgbM;\n"
        "    highp vec2 dir;\n"
        "    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));\n"
        "    dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));\n"
        "    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * 0.125), 0.0078125);\n"
        "    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);\n"
        "    float maxSpan = (u_fxaa_level == 3) ? 12.0 : 8.0;\n"
        "    dir = min(vec2(maxSpan), max(vec2(-maxSpan), dir * rcpDirMin)) * u_inv_res;\n"
        "    vec3 rgbA = 0.5 * (\n"
        "        texture(u_tex, uv + dir * (1.0 / 3.0 - 0.5)).rgb +\n"
        "        texture(u_tex, uv + dir * (2.0 / 3.0 - 0.5)).rgb);\n"
        "    vec3 rgbB = rgbA * 0.5 + 0.25 * (\n"
        "        texture(u_tex, uv + dir * -0.5).rgb +\n"
        "        texture(u_tex, uv + dir *  0.5).rgb);\n"
        "    float lumaB = rgb2luma(rgbB);\n"
        "    return ((lumaB < lumaMin) || (lumaB > lumaMax)) ? rgbA : rgbB;\n"
        "}\n"
        "\n"
        "vec3 apply_sharpen(vec3 color, highp vec2 uv) {\n"
        "    if (u_sharpen_mode == 0) return color;\n"
        "    vec3 n = texture(u_tex, uv + vec2(0.0, -u_inv_res.y)).rgb;\n"
        "    vec3 s = texture(u_tex, uv + vec2(0.0,  u_inv_res.y)).rgb;\n"
        "    vec3 w = texture(u_tex, uv + vec2(-u_inv_res.x, 0.0)).rgb;\n"
        "    vec3 e = texture(u_tex, uv + vec2( u_inv_res.x, 0.0)).rgb;\n"
        "    float lM = rgb2luma(color);\n"
        "    float lN = rgb2luma(n);\n"
        "    float lS = rgb2luma(s);\n"
        "    float lW = rgb2luma(w);\n"
        "    float lE = rgb2luma(e);\n"
        "    float lMin = min(lM, min(min(lN, lS), min(lW, lE)));\n"
        "    float lMax = max(lM, max(max(lN, lS), max(lW, lE)));\n"
        "    float contrast = clamp(min(lMin, 2.0 - lMax) / max(lMax, 0.01), 0.0, 1.0);\n"
        "    float strength = (u_sharpen_mode == 2) ? 0.35 : 0.20;\n"
        "    float weight = -sqrt(contrast) * strength;\n"
        "    vec3 sharp = (color + weight * (n + s + w + e)) / (1.0 + 4.0 * weight);\n"
        "    return clamp(sharp, 0.0, 1.0);\n"
        "}\n"
        "\n"
        "void main() {\n"
        "    vec3 col = apply_fxaa(v_uv);\n"
        "    if (u_sharpen_mode > 0) col = apply_sharpen(col, v_uv);\n"
        "    fragColor = vec4(col, 1.0);\n"
        "}\n";

    static const char* fs_framegen =
        "#version 300 es\n"
        "precision mediump float;\nprecision mediump int;\n"
        "uniform sampler2D u_tex_cur;\n"
        "uniform sampler2D u_tex_prev;\n"
        "uniform highp vec2 u_inv_res;\n"
        "uniform float u_blend;\n"
        "uniform int u_fxaa_level;\n"
        "uniform int u_sharpen_mode;\n"
        "in highp vec2 v_uv;\n"
        "out vec4 fragColor;\n"
        "\n"
        "float rgb2luma(vec3 rgb) {\n"
        "    return dot(rgb, vec3(0.299, 0.587, 0.114));\n"
        "}\n"
        "\n"
        "void main() {\n"
        "    vec3 curM = texture(u_tex_cur, v_uv).rgb;\n"
        "    vec3 prevM = texture(u_tex_prev, v_uv).rgb;\n"
        "    float lCur = rgb2luma(curM);\n"
        "    float lPrev = rgb2luma(prevM);\n"
        "    float gx = (rgb2luma(texture(u_tex_cur, v_uv + vec2(u_inv_res.x, 0.0)).rgb) -\n"
        "                rgb2luma(texture(u_tex_cur, v_uv - vec2(u_inv_res.x, 0.0)).rgb)) * 0.5;\n"
        "    float gy = (rgb2luma(texture(u_tex_cur, v_uv + vec2(0.0, u_inv_res.y)).rgb) -\n"
        "                rgb2luma(texture(u_tex_cur, v_uv - vec2(0.0, u_inv_res.y)).rgb)) * 0.5;\n"
        "    float gradSq = gx * gx + gy * gy;\n"
        "    highp vec2 mv = vec2(0.0);\n"
        "    if (gradSq > 0.0001) {\n"
        "        float dt = lCur - lPrev;\n"
        "        mv = clamp(-(dt / (gradSq + 0.02)) * vec2(gx, gy), -8.0 * u_inv_res, 8.0 * u_inv_res);\n"
        "    }\n"
        "    vec3 sampleCur = texture(u_tex_cur, v_uv - mv * 0.5).rgb;\n"
        "    vec3 samplePrev = texture(u_tex_prev, v_uv + mv * 0.5).rgb;\n"
        "    float weight = clamp(0.5 + (rgb2luma(sampleCur) - rgb2luma(samplePrev)) * 0.25, 0.35, 0.65);\n"
        "    vec3 gen = mix(samplePrev, sampleCur, weight);\n"
        "    if (u_sharpen_mode > 0) {\n"
        "        vec3 n = texture(u_tex_cur, v_uv + vec2(0.0, -u_inv_res.y)).rgb;\n"
        "        vec3 s = texture(u_tex_cur, v_uv + vec2(0.0,  u_inv_res.y)).rgb;\n"
        "        vec3 w = texture(u_tex_cur, v_uv + vec2(-u_inv_res.x, 0.0)).rgb;\n"
        "        vec3 e = texture(u_tex_cur, v_uv + vec2( u_inv_res.x, 0.0)).rgb;\n"
        "        vec3 sharp = clamp((gen * 1.2) - 0.05 * (n + s + w + e), 0.0, 1.0);\n"
        "        gen = mix(gen, sharp, 0.5);\n"
        "    }\n"
        "    fragColor = vec4(gen, 1.0);\n"
        "}\n";

    GLuint v1 = compile_quad_shader(GL_VERTEX_SHADER, vs);
    GLuint f1 = compile_quad_shader(GL_FRAGMENT_SHADER, fs_post);
    s_post_prog = glCreateProgram();
    glAttachShader(s_post_prog, v1);
    glAttachShader(s_post_prog, f1);
    glLinkProgram(s_post_prog);
    glDeleteShader(v1);
    glDeleteShader(f1);

    GLuint v2 = compile_quad_shader(GL_VERTEX_SHADER, vs);
    GLuint f2 = compile_quad_shader(GL_FRAGMENT_SHADER, fs_framegen);
    s_framegen_prog = glCreateProgram();
    glAttachShader(s_framegen_prog, v2);
    glAttachShader(s_framegen_prog, f2);
    glLinkProgram(s_framegen_prog);
    glDeleteShader(v2);
    glDeleteShader(f2);
    if (s_post_prog) {
        s_pl[0] = glGetUniformLocation(s_post_prog, "u_tex"), s_pl[1] = glGetUniformLocation(s_post_prog, "u_inv_res");
        s_pl[2] = glGetUniformLocation(s_post_prog, "u_fxaa_level"), s_pl[3] = glGetUniformLocation(s_post_prog, "u_sharpen_mode");
    }
    if (s_framegen_prog) {
        s_fl[0] = glGetUniformLocation(s_framegen_prog, "u_tex_cur"), s_fl[1] = glGetUniformLocation(s_framegen_prog, "u_tex_prev");
        s_fl[2] = glGetUniformLocation(s_framegen_prog, "u_inv_res"), s_fl[3] = glGetUniformLocation(s_framegen_prog, "u_blend");
        s_fl[4] = glGetUniformLocation(s_framegen_prog, "u_fxaa_level"), s_fl[5] = glGetUniformLocation(s_framegen_prog, "u_sharpen_mode");
    }
}

static void ensure_frame_textures(uint32_t w, uint32_t h) {
    if (s_frame_textures[0]) return;
    for (int i = 0; i < 2; i++) {
        glGenTextures(1, &s_frame_textures[i]);
        glBindTexture(GL_TEXTURE_2D, s_frame_textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    init_post_shaders();
}

/* the generated in-between frame: s_frame_textures[cur] and [cur ^ 1] blended with a little motion compensation */
static void invalidate_color_depth_stencil(void);
static void framegen_pass(int fxaa, int sharp) {
    invalidate_color_depth_stencil();  /* this pass covers every pixel: no need to load what the window held */
    glViewport(0, 0, SWITCH_SCREEN_W, SWITCH_SCREEN_H);
    glColorMask(1, 1, 1, 1);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(s_framegen_prog);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s_frame_textures[s_cur_frame_idx]);
    glUniform1i(s_fl[0], 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, s_frame_textures[s_cur_frame_idx ^ 1]);
    glUniform1i(s_fl[1], 1);

    glUniform2f(s_fl[2], 1.0f / (float)SWITCH_SCREEN_W, 1.0f / (float)SWITCH_SCREEN_H);
    glUniform1f(s_fl[3], 0.5f);
    glUniform1i(s_fl[4], fxaa);
    glUniform1i(s_fl[5], sharp);

    glBindVertexArray(g_main_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glActiveTexture(GL_TEXTURE0);
}

/* tile-based GPUs (Mali, Adreno, PowerVR): tell the driver the depth/stencil of the frame are not needed after the swap,
   so it does not write them back to memory */
static void invalidate_depth_stencil(void) {
    static const GLenum att[2] = {GL_DEPTH, GL_STENCIL};
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, att);
}
/* before a pass that draws a full-screen triangle over the window (post-processing, frame generation): the colour it held is
   about to be overwritten too, so the tile load of the old picture (a full-screen read) is skipped as well */
static void invalidate_color_depth_stencil(void) {
    static const GLenum att[3] = {GL_COLOR, GL_DEPTH, GL_STENCIL};
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 3, att);
}

static void present_(void) {
    egl_sync_window(0);
    if (g_fb) glBindFramebuffer(GL_FRAMEBUFFER, g_fb = 0);
    dump_frame();

    /* Clean quit check: if in-game quit flag is set, cleanly exit immediately */
    if (rc_guest && LD8(0x95c178) != 0) {
        vlog("present_: in-game quit flag set (0x95c178=1) -> exiting cleanly\n");
        options_menu_cleanup();
        svcExitProcess();
    }

    uint64_t t = armTicksToNs(armGetSystemTick()) / 1000ull;
    static uint64_t s_last_real_us = 0;
    uint64_t real_delta_us = s_last_real_us ? (t - s_last_real_us) : 33333ull;
    s_last_real_us = t;
    (void)real_delta_us;

    int cap = options_get_fps_cap();
    int fg = options_get_frame_gen();
    int fxaa = options_get_fxaa();
    int sharp = options_get_sharpen();
    int vsync = options_get_vsync();
    int interp60 = (cap == 60 && !options_fps_native());
    int need_post_or_fg = (fg > 0 || fxaa > 0 || sharp > 0 || interp60);
    int gen60 = 0;

    /* pacing: vsync / presentation times when the frame rate divides the refresh rate, otherwise the timer */
    int lock = pacing_interval(cap, interp60, fg);
    if (!vsync) lock = 0;
    /* frames shown at the game's own rate (by vsync or by the timer): fps60.c ties the game's timer to them */
    g_pace_locked = g_pace_on > 0 && (cap == 30 || cap == 60 || (cap == 40 && fg > 0));
    if (!lock) pace();
    int want_interval = vsync ? 1 : 0;
    if (want_interval != s_cur_interval) {
        s_cur_interval = want_interval;
        eglSwapInterval(s_display, want_interval);
        vlog("gl: swap interval %d (%d FPS on a %.1f Hz display, %s)\n", want_interval, cap, g_refresh_hz,
             lock ? "vsync-locked" : vsync ? "timer + vsync" : "timer, no vsync");
    }
    /* the window's frame rate hint follows the menu (it was only sent when the surface was made) */
    static int s_hint_cap = -1;
    if (cap != s_hint_cap) s_hint_cap = cap, window_frame_rate(s_win_cur);

    if (need_post_or_fg) {
        ensure_frame_textures(SWITCH_SCREEN_W, SWITCH_SCREEN_H);

        /* Copy rendered framebuffer into ping-pong frame texture */
        s_cur_frame_idx ^= 1;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, s_frame_textures[s_cur_frame_idx]);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SWITCH_SCREEN_W, SWITCH_SCREEN_H);
        invalidate_depth_stencil();  /* the copy ended the pass: its depth/stencil were not to be written out to memory */
        s_frame_textures_ready++;

        /* 60 FPS (experimental): show the frame halfway between the previous and this one first, wait half a 60 Hz
           period, then show this one (the pass below redraws it from its texture, as a swap leaves the back buffer
           undefined). The picture is one 30 FPS frame behind: input feels a little later. */
        if (interp60 && s_frame_textures_ready >= 2 && s_framegen_prog && s_post_prog) {
            uint64_t g0 = armTicksToNs(armGetSystemTick()) / 1000ull;
            framegen_pass(fxaa, sharp);
            options_menu_render(MENU_W, MENU_H);
            if (g_main_vao) glBindVertexArray(g_main_vao);
            gc_reset();
            invalidate_depth_stencil();
            eglSwapBuffers(s_display, s_surface);
            uint64_t g1 = armTicksToNs(armGetSystemTick()) / 1000ull;
            if (g1 < g0 + 16667ull) svcSleepThread((u64)(g0 + 16667ull - g1) * 1000ull);
            gen60 = 1;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, s_frame_textures[s_cur_frame_idx]);
        }

        /* If Post-Processing (FXAA or Sharpening) is active, pass through s_post_prog */
        if ((fxaa > 0 || sharp > 0 || gen60) && s_post_prog) {
            invalidate_color_depth_stencil();
            glViewport(0, 0, SWITCH_SCREEN_W, SWITCH_SCREEN_H);
            glColorMask(1, 1, 1, 1);  /* the last game draw may have left a colour mask or the stencil test on */
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_STENCIL_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_BLEND);
            glDisable(GL_SCISSOR_TEST);
            glUseProgram(s_post_prog);
            glUniform1i(s_pl[0], 0);
            glUniform2f(s_pl[1], 1.0f / (float)SWITCH_SCREEN_W, 1.0f / (float)SWITCH_SCREEN_H);
            glUniform1i(s_pl[2], fxaa);
            glUniform1i(s_pl[3], sharp);
            glBindVertexArray(g_main_vao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    } else {
        if (s_frame_textures[0]) {
            glDeleteTextures(2, s_frame_textures);
            s_frame_textures[0] = s_frame_textures[1] = 0;
        }
        s_frame_textures_ready = 0;
    }

    /* Poll input for menu & controller right before rendering overlay */
    input_poll();

    /* Render Options Menu overlay on real frame */
    options_menu_render(MENU_W, MENU_H);
    if (g_main_vao) glBindVertexArray(g_main_vao);
    gc_reset();

    invalidate_depth_stencil();
    /* vsync-locked: wait for the GPU to finish the previous frame before queuing this one, so frames do not pile up in the
       queue (each one would be shown late by a whole frame) and a heavy frame cannot steal the next one's slot */
    if (s_prev_fence) {
        uint64_t w0 = usm_now_ns();
        if (lock) glClientWaitSync(s_prev_fence, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull);
        glDeleteSync(s_prev_fence), s_prev_fence = 0;
        s_blocked_ns += usm_now_ns() - w0;
    }
    if (lock > 1 && !pace_present(lock)) pace();
    {
        uint64_t s0 = usm_now_ns();
        if (!eglSwapBuffers(s_display, s_surface)) egl_sync_window(1);
        s_blocked_ns += usm_now_ns() - s0;
    }
    if (lock) s_prev_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    g_present_us += (armTicksToNs(armGetSystemTick()) / 1000ull) - t;

    /* performance hint: the frame's own work is the time since the last present, less what was spent asleep or blocked */
    {
        static uint64_t s_prev_end;
        uint64_t end = usm_now_ns();
        int eff = cap > 0 ? (cap == 60 && !options_fps_native() ? 30 : cap == 40 && fg > 0 ? 30 : cap) : 60;
        if (s_prev_end && end > s_prev_end + s_blocked_ns)
            hint_frame((int64_t)(1000000000ull / (uint64_t)eff), (int64_t)(end - s_prev_end - s_blocked_ns));
        else hint_frame((int64_t)(1000000000ull / (uint64_t)eff), 0);
        s_prev_end = end, s_blocked_ns = 0;
    }

    /* FRAME GENERATION: Generate at most 10 intermediate frames per second to boost 30 FPS to 40 FPS presentation */
    int should_gen = 0;
    if (fg > 0 && cap != 60 && s_frame_textures_ready >= 2 && s_framegen_prog) {  /* (never with either 60 mode) */
        static int s_fg_counter = 0;
        s_fg_counter = (s_fg_counter + 1) % 3;
        /* 1 intermediate frame every 3 real frames -> 10 generated + 30 real = 40 FPS presentation */
        if (s_fg_counter == 0) {
            should_gen = 1;
        }
    }

    if (should_gen) {
        framegen_pass(fxaa, sharp);

        /* Overlay on generated frame */
        options_menu_render(MENU_W, MENU_H);
        if (g_main_vao) glBindVertexArray(g_main_vao);
        gc_reset();

        eglSwapBuffers(s_display, s_surface);
    }

    apply_render_scale();  /* between frames: a new window buffer size takes effect from the next one */
    glViewport(0, 0, SWITCH_SCREEN_W, SWITCH_SCREEN_H);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1), glDepthMask(1), glStencilMask(0xff);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    gc_reset();
}

static float far_dist(void);
/* ---- v9: fog and shadow-edge settings (one-line text files in the save folder, read once) ----
   fog_start.txt   where the fog begins, as a fraction of the View distance (default 0.6; it was a fixed 0.75), 0.3..0.95
   fog_curve.txt   1 = eased (smoothstep) fall-off, the default; 0 = the old straight ramp
   fog_smooth.txt  1 = the fog colour (and the clear colour that matches it) follows the game's colour over a few frames
                   instead of jumping, the default; 0 = as the game sets it
   fog_skip.txt    1 = fully fogged pixels of opaque draws skip the texture work, the default; 0 = off
   shadow_soft.txt 1 = small render-target textures (shadow maps) sampled by 3D draws are filtered bilinear, the default */
static float g_fog_start = 0.6f, g_fog_curve = 1.f;
static int g_fog_smooth = 1, g_fog_skip = 1, g_shadow_soft = 1, g_draw_3d;
static void fog_cfg_load(void) {
    static int done;
    if (done) return;
    done = 1;
    float v;
    FILE* f;
    if ((f = fopen(USM_DIR "fog_start.txt", "r"))) {
        if (fscanf(f, "%f", &v) == 1 && v >= 0.3f && v <= 0.95f) g_fog_start = v;
        fclose(f);
    }
    if ((f = fopen(USM_DIR "fog_curve.txt", "r"))) {
        if (fscanf(f, "%f", &v) == 1) g_fog_curve = v > 0.5f ? 1.f : 0.f;
        fclose(f);
    }
    if ((f = fopen(USM_DIR "fog_smooth.txt", "r"))) {
        if (fscanf(f, "%f", &v) == 1) g_fog_smooth = v > 0.5f;
        fclose(f);
    }
    if ((f = fopen(USM_DIR "fog_skip.txt", "r"))) {
        if (fscanf(f, "%f", &v) == 1) g_fog_skip = v > 0.5f;
        fclose(f);
    }
    if ((f = fopen(USM_DIR "shadow_soft.txt", "r"))) {
        if (fscanf(f, "%f", &v) == 1) g_shadow_soft = v > 0.5f;
        fclose(f);
    }
    vlog("gl: fog start %.2f, curve %s, colour smoothing %d, skip fogged pixels %d, soft shadow maps %d\n", g_fog_start,
         g_fog_curve > 0.5f ? "eased" : "linear", g_fog_smooth, g_fog_skip, g_shadow_soft);
}
/* The fog colour as the game sets it (D3DRS_FOGCOLOR) changes in one frame when the time of day, a tunnel or a mission
   moves it, and the sky followed it with a pop. The render thread steps a smoothed copy once per world clear; the clear
   colour and every fogged draw read that copy, so the horizon and the fog always agree. It snaps when the world view
   comes back (g_world_back) so a mission or the map never fades from the old colour. */
static float g_fc[3];
static int g_fc_init;
static uint32_t g_fc_back;
static void fog_color_step(uint32_t target) {
    float t[3] = {(target >> 16 & 255) / 255.f, (target >> 8 & 255) / 255.f, (target & 255) / 255.f};
    fog_cfg_load();
    if (!g_fog_smooth || !g_fc_init || g_fc_back != g_world_back) {
        memcpy(g_fc, t, sizeof t), g_fc_init = 1, g_fc_back = g_world_back;
        return;
    }
    for (int i = 0; i < 3; i++) g_fc[i] += (t[i] - g_fc[i]) * 0.15f;
}
static uint32_t fog_color_packed(uint32_t target) {
    if (!g_fog_smooth || !g_fc_init) return target | 0xff000000u;
    uint32_t c[3];
    for (int i = 0; i < 3; i++) c[i] = (uint32_t)(g_fc[i] * 255.f + 0.5f) & 255;
    return 0xff000000u | c[0] << 16 | c[1] << 8 | c[2];
}
/* Where the sky ends on the screen. The clear colour used to be the fog blue over the whole screen (the sky dome does not
   reach the horizon), so any hole in the ground (a seam between road tiles) showed sky blue. Now only the band around the
   horizon and above is cleared to the fog colour; lower down it fades back to the game's own dark clear colour, so a hole
   close to the camera is dark again like with the fog off. <save>/clear_split.txt holding 0 brings the old full-screen
   fog clear back. */
static int clear_split_on(void) {
    static int on = -1;
    if (on < 0) {
        int v;
        FILE* f = fopen(USM_DIR "clear_split.txt", "r");
        on = 1;
        if (f) {
            if (fscanf(f, "%d", &v) == 1) on = v != 0;
            fclose(f);
        }
    }
    return on;
}
/* The horizon's row in D3D pixels from the top of the back buffer, from the game's view and projection (D3D row vectors:
   a world axis in view space is a row of the view matrix, the camera's up in world space is column 1). The world's up axis
   is the one the camera's up points along (the camera has no big roll), so it needs no per-game assumption.
   Returns 0 when the matrices do not look like a world camera (identity, not set yet): the caller keeps the old clear. */
static int horizon_row(float* out) {
    const float *V = st.transform[2], *P = st.transform[3];
    if (!(fabsf(P[11] - 1.f) < 0.01f && P[5] > 0.2f && P[5] < 20.f)) return 0;
    if (V[0] == 1.f && V[5] == 1.f && V[10] == 1.f && V[12] == 0.f && V[13] == 0.f && V[14] == 0.f && V[1] == 0.f && V[4] == 0.f) return 0;
    float cu[3] = {V[1], V[5], V[9]};
    int a = 0;
    for (int i = 1; i < 3; i++)
        if (fabsf(cu[i]) > fabsf(cu[a])) a = i;
    if (!(fabsf(cu[a]) > 0.5f)) return 0;  /* a camera tilted that far is not a street camera: keep the old clear */
    float sg = cu[a] > 0 ? 1.f : -1.f, uy = sg * V[4 * a + 1], uz = sg * V[4 * a + 2];
    float ndc = fabsf(uy) > 1e-3f ? -uz * P[5] / uy : (uz < 0 ? 1e4f : -1e4f);
    if (ndc > 1e4f) ndc = 1e4f;
    if (ndc < -1e4f) ndc = -1e4f;
    *out = (float)st.viewport[1] + (1.f - ndc) * 0.5f * (float)st.viewport[3];
    return 1;
}
static void clear_(uint32_t count, const int32_t* rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) {
    if (!bind_target()) return;
    GLbitfield m = (flags & 1 ? GL_COLOR_BUFFER_BIT : 0) | (flags & 2 ? GL_DEPTH_BUFFER_BIT : 0) |
                   (flags & 4 ? GL_STENCIL_BUFFER_BIT : 0);
    if (!m) return;
    if (g_report) report("clear %x color %08x z %g stencil %u rects %u to %s %x %ux%u ds %x vp %u,%u %ux%u\n", flags, color, z, stencil, count,
                         to_backbuffer() ? "bb" : "rt", st.rt[0], g_bw, g_bh, st.ds, st.viewport[0], st.viewport[1], st.viewport[2], st.viewport[3]);
    /* the world view's opaque clear goes to the game's fog color: the sky dome does not reach the horizon, and past the
       draw distance the dark clear color showed through as grey slabs */
    uint32_t fogc = 0;
    float hy = 0;
    int split = 0;
    if (flags & 1 && color >> 24 == 0xff && st.rs[34] && far_dist() > 0 && main_scene(&st)) {
        fog_color_step(st.rs[34]);
        fogc = fog_color_packed(st.rs[34]);
        if (clear_split_on() && horizon_row(&hy)) split = 1;  /* the screen keeps the game's dark clear; the sky band is added below */
        else color = fogc;
    }
    glClearColor((color >> 16 & 255) / 255.f, (color >> 8 & 255) / 255.f, (color & 255) / 255.f, (color >> 24) / 255.f);
    glClearDepthf(z);
    glClearStencil((GLint)stencil);
    glColorMask(1, 1, 1, 1), glDepthMask(1), glStencilMask(0xff);
    glEnable(GL_SCISSOR_TEST);
    GLint r[4];
    /* D3D9 clears the viewport, cut to the scissor rect when the scissor test is on (the minimap clears this way) */
    int32_t c0[4] = {(int32_t)st.viewport[0], (int32_t)st.viewport[1], (int32_t)(st.viewport[0] + st.viewport[2]),
                     (int32_t)(st.viewport[1] + st.viewport[3])};
    if (st.rs[174]) {
        const int32_t* s = (const int32_t*)st.scissor;
        for (int j = 0; j < 2; j++) c0[j] = c0[j] > s[j] ? c0[j] : s[j], c0[j + 2] = c0[j + 2] < s[j + 2] ? c0[j + 2] : s[j + 2];
    }
    uint32_t n = count && rects ? (count < 64 ? count : 64) : 1;
    for (uint32_t i = 0; i < n; i++) {  /* D3DRECT {x1, y1, x2, y2} */
        int32_t x1 = c0[0], y1 = c0[1], x2 = c0[2], y2 = c0[3];
        if (count && rects) {
            const int32_t* q = rects + 4 * i;
            x1 = x1 > q[0] ? x1 : q[0], y1 = y1 > q[1] ? y1 : q[1], x2 = x2 < q[2] ? x2 : q[2], y2 = y2 < q[3] ? y2 : q[3];
        }
        if (x2 <= x1 || y2 <= y1) continue;
        rect_gl((float)x1, (float)y1, (float)(x2 - x1), (float)(y2 - y1), r);
        glScissor(r[0], r[1], r[2], r[3]);
        glClear(m);
        if (split) {
            /* sky band: solid fog colour down to a little below the horizon (far ground is fogged to it anyway), then 6 steps
               back to the dark clear colour */
            float H = (float)st.viewport[3];
            for (int k = 0; k < 7; k++) {
                float ya = k ? hy + (0.05f + 0.025f * (float)(k - 1)) * H : (float)y1;
                float yb = k < 6 ? hy + (0.05f + 0.025f * (float)k) * H : hy + 0.20f * H;
                if (k == 0) yb = hy + 0.05f * H;
                if (k == 0 && ya < (float)y1) ya = (float)y1;
                if (ya < (float)y1) ya = (float)y1;
                if (yb > (float)y2) yb = (float)y2;
                if (yb <= ya) continue;
                float t = (float)k / 7.f, c[3];
                for (int j = 0; j < 3; j++) {
                    float fc = (fogc >> (16 - 8 * j) & 255) / 255.f, dc = (color >> (16 - 8 * j) & 255) / 255.f;
                    c[j] = fc + (dc - fc) * t;
                }
                rect_gl((float)x1, ya, (float)(x2 - x1), yb - ya, r);
                glScissor(r[0], r[1], r[2], r[3]);
                glClearColor(c[0], c[1], c[2], 1.f);
                glClear(GL_COLOR_BUFFER_BIT);
            }
            { static uint32_t n; if (!(n++ % 600)) vlog("gl: sky clear split, horizon row %.0f of %u\n", hy, (unsigned)st.viewport[3]); }
        }
    }
    glDisable(GL_SCISSOR_TEST);
}

/* ---- textures: level 0 goes up on unlock, smaller levels come from glGenerateMipmap ---- */
static uint8_t* scratch(uint32_t n) {
    static uint8_t* b;
    static uint32_t cap;
    if (n > cap) free(b), b = malloc(cap = n);
    return b;
}
/* 1 if every DXT1 block is 4-colour (c0 > c1): no transparent texels, so RGB565 loses nothing but precision */
static int dxt1_opaque(const uint8_t* p, uint32_t w, uint32_t h) {
    uint32_t n = (w / 4) * (h / 4);
    for (uint32_t i = 0; i < n; i++, p += 8)
        if ((uint16_t)(p[0] | p[1] << 8) <= (uint16_t)(p[2] | p[3] << 8)) return 0;
    return 1;
}
/* opaque DXT1 (w, h multiples of 4) straight to RGB565: half the memory and upload bandwidth of RGBA8, and no
   per-pixel work beyond a palette lookup (palette entries are 16-bit, written a row of 4 at a time) */
static void dxt1_to_565(const uint8_t* p, uint32_t w, uint32_t h, uint16_t* out) {
    for (uint32_t by = 0; by < h / 4; by++) {
        uint16_t* row = out + by * 4 * w;
        for (uint32_t bx = 0; bx < w / 4; bx++, p += 8, row += 4) {
            uint16_t c0 = p[0] | p[1] << 8, c1 = p[2] | p[3] << 8;
            int r0 = c0 >> 11, g0 = c0 >> 5 & 63, b0 = c0 & 31, r1 = c1 >> 11, g1 = c1 >> 5 & 63, b1 = c1 & 31;
            uint16_t pal[4] = {c0, c1,
                (uint16_t)(((2 * r0 + r1) / 3) << 11 | ((2 * g0 + g1) / 3) << 5 | (2 * b0 + b1) / 3),
                (uint16_t)(((r0 + 2 * r1) / 3) << 11 | ((g0 + 2 * g1) / 3) << 5 | (b0 + 2 * b1) / 3)};
            uint32_t idx = p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24;
            for (int y = 0; y < 4; y++, idx >>= 8) {
                uint16_t* o = row + y * w;
                o[0] = pal[idx & 3], o[1] = pal[idx >> 2 & 3], o[2] = pal[idx >> 4 & 3], o[3] = pal[idx >> 6 & 3];
            }
        }
    }
}
/* any DXT1/3/5 level to RGBA8 (a size that is not a multiple of 4 is cropped from its blocks): for GPUs without S3TC */
static void dxt_decode_any(uint32_t f, const uint8_t* p, uint32_t w, uint32_t h, uint8_t* out) {
    int dxt1 = f == FMT_DXT1, dxt5 = !dxt1 && f > 0x33545844u;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bytes = dxt1 ? 8 : 16;
    for (uint32_t by = 0; by < bh; by++)
        for (uint32_t bx = 0; bx < bw; bx++, p += bytes) {
            const uint8_t* cb = p + (dxt1 ? 0 : 8);
            uint16_t c0 = cb[0] | cb[1] << 8, c1 = cb[2] | cb[3] << 8;
            uint8_t pal[4][4];
            for (int i = 0; i < 2; i++) {
                uint16_t c = i ? c1 : c0;
                pal[i][0] = (c >> 11) * 255 / 31, pal[i][1] = (c >> 5 & 63) * 255 / 63, pal[i][2] = (c & 31) * 255 / 31, pal[i][3] = 255;
            }
            int four = !dxt1 || c0 > c1;  /* DXT3/5 colour blocks always use four colours */
            for (int k = 0; k < 4; k++) {
                pal[2][k] = four ? (2 * pal[0][k] + pal[1][k]) / 3 : (pal[0][k] + pal[1][k]) / 2;
                pal[3][k] = four ? (pal[0][k] + 2 * pal[1][k]) / 3 : 0;
            }
            uint32_t idx = cb[4] | cb[5] << 8 | cb[6] << 16 | (uint32_t)cb[7] << 24;
            uint8_t alpha[16];
            if (dxt1) {
                for (int i = 0; i < 16; i++) alpha[i] = pal[idx >> 2 * i & 3][3];
            } else if (!dxt5) {  /* DXT3: 4 bits each */
                for (int i = 0; i < 16; i++) alpha[i] = (uint8_t)((p[i / 2] >> 4 * (i & 1) & 15) * 17);
            } else {  /* DXT5: two end points and 3-bit indices */
                uint8_t a0 = p[0], a1 = p[1], ap[8];
                ap[0] = a0, ap[1] = a1;
                if (a0 > a1) for (int i = 1; i < 7; i++) ap[i + 1] = (uint8_t)(((7 - i) * a0 + i * a1) / 7);
                else {
                    for (int i = 1; i < 5; i++) ap[i + 1] = (uint8_t)(((5 - i) * a0 + i * a1) / 5);
                    ap[6] = 0, ap[7] = 255;
                }
                uint64_t bits = 0;
                for (int i = 0; i < 6; i++) bits |= (uint64_t)p[2 + i] << 8 * i;
                for (int i = 0; i < 16; i++) alpha[i] = ap[bits >> 3 * i & 7];
            }
            uint32_t pal32[4];
            for (int k = 0; k < 4; k++) memcpy(&pal32[k], pal[k], 4);
            for (int i = 0; i < 16; i++) {
                uint32_t x = bx * 4 + (i & 3), y = by * 4 + i / 4;
                if (x >= w || y >= h) continue;
                uint32_t px = pal32[idx >> 2 * i & 3];
                if (!dxt1) px = (px & 0x00ffffffu) | (uint32_t)alpha[i] << 24;
                memcpy(out + 4 * (y * w + x), &px, 4);
            }
        }
}
/* DXT1 to RGBA8, w x h (a multiple of 4) */
static void dxt1_decode(const uint8_t* p, uint32_t w, uint32_t h, uint8_t* out) {
    for (uint32_t by = 0; by < h / 4; by++)
        for (uint32_t bx = 0; bx < w / 4; bx++, p += 8) {
            uint16_t c0 = p[0] | p[1] << 8, c1 = p[2] | p[3] << 8;
            uint8_t pal[4][4];
            for (int i = 0; i < 2; i++) {
                uint16_t c = i ? c1 : c0;
                pal[i][0] = (c >> 11) * 255 / 31, pal[i][1] = (c >> 5 & 63) * 255 / 63, pal[i][2] = (c & 31) * 255 / 31, pal[i][3] = 255;
            }
            for (int k = 0; k < 4; k++) {  /* c0 <= c1: the 4th colour is transparent black */
                pal[2][k] = c0 > c1 ? (2 * pal[0][k] + pal[1][k]) / 3 : (pal[0][k] + pal[1][k]) / 2;
                pal[3][k] = c0 > c1 ? (pal[0][k] + 2 * pal[1][k]) / 3 : 0;
            }
            uint32_t idx = p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24;
            for (int i = 0; i < 16; i++)
                memcpy(out + 4 * ((by * 4 + i / 4) * w + bx * 4 + (i & 3)), pal[idx >> 2 * i & 3], 4);
        }
}
static int g_texmax = -1;
static void texmax_load(void);
uint64_t g_tex_live;  /* bytes of texture levels held by GL (the report) */
/* World textures (DXT1 with levels) go up as they are, one level the size cap picks: the GPU reads DXT1, no decoding on this
   thread. shortcut: no mip chain, because vitaGL's compressed level > 0 path crashes on the Vita in sceClibMspaceRealloc (v1.2
   dumps, gpu_alloc_compressed_texture); a chain needs our own allocation and swizzle, if far textures shimmer too much.
   <save>/dxt_native.txt: 1 = the cap's level, 2 = one smaller (default), 3 = two smaller, 0 = the old decoded 16-bit ones */
static int dxt_skip(void) {
    static int v = -1;
    if (v < 0) {
        v = 2;
        FILE* f = fopen(USM_DIR "dxt_native.txt", "r");
        if (f) {
            if (fscanf(f, "%d", &v) != 1 || v < 0) v = 2;
            fclose(f);
        }
        if (getenv("VPC_DXT")) v = atoi(getenv("VPC_DXT"));  /* vpc tests */
        vlog("gl: DXT1 textures %s (dxt_native.txt %d)\n", v ? "native" : "decoded", v);
    }
    return v;
}
static int dxt_mips(const Res* r) { return dxt_skip() && r->fmt == FMT_DXT1 && r->levels > 1 && !r->cube && !(r->usage & 0x601); }
/* draw distance (<save>/distance.txt, view-depth units; 0 = everything, no fog): static world meshes wholly
   beyond it are not drawn (gl_draw), and fog fades in over its last 25% so the edge does not show */
static float far_dist(void) {
    return options_get_view_distance();
}
float gl_world_dist(void) { return g_world_fog ? far_dist() : 0; }
/* Master switch for every distance cull: the draw-distance cull (too_far), the pause map's detail cull, the early skip of
   render-list entries (gl_rl_before) and the build-time entity cull (d3d9_null.c cap_build_dist). Off, everything the game
   builds is drawn and the fog alone hides the far edge. On, whatever lies wholly beyond the View distance (so is fully
   fogged anyway) is not drawn: fewer draws, more FPS, and only with a View distance below Max does it have much to cut.
   <save>/culling.txt holds the choice (1 = on): the launcher and the in-game Options menu both write it, and the menu
   switches it while the game runs (cull_set), so nothing needs a restart. */
static volatile int g_cull_on = -1;
int cull_enabled(void) {
    if (g_cull_on < 0) {
        int on = 0;
        FILE* f = fopen(USM_DIR "culling.txt", "r");
        if (f) {
            if (fscanf(f, "%d", &on) != 1) on = 0;
            fclose(f);
        }
        if (getenv("VPC_CULL")) on = atoi(getenv("VPC_CULL"));  /* vpc tests */
        g_cull_on = on != 0;
        vlog("gl: culling %s (culling.txt)\n", g_cull_on ? "on" : "off");
    }
    return g_cull_on;
}
/* the Options menu's switch: takes effect on the next frame and is written to culling.txt */
void cull_set(int on) {
    on = on != 0;
    if (cull_enabled() == on) return;
    g_cull_on = on;
    g_world_back++;  /* the early cull forgets what it skipped (gl_rl_before clears its table when this changes) */
    FILE* f = fopen(USM_DIR "culling.txt", "w");
    if (f) fprintf(f, "%d\n", on), fclose(f);
    vlog("gl: culling %s (menu)\n", on ? "on" : "off");
}
/* a world texture (DXT1 with mip levels: walls, ground; UI art like the minimap has one level, fonts are DXT3) goes up
   decoded at an eighth of its size, at least 8 px a side, as 16 bits: PS2-like and lighter than the DXT. Tiled walls
   still looked sharp at a quarter */
static int upload_dxt_small(uint32_t f, const uint8_t* p, uint32_t w, uint32_t h) {
    texmax_load();
    if (!g_texmax || f != FMT_DXT1 || w < 16 || h < 16 || w % 4 || h % 4) return 0;
    uint32_t s = 3;
    while (s > 1 && ((w >> s) < 8 || (h >> s) < 8)) s--;
    uint8_t* rgba = scratch(w * h * 4 + (w >> s) * (h >> s) * 2);
    uint16_t* o = (uint16_t*)(rgba + w * h * 4);
    dxt1_decode(p, w, h, rgba);
    uint32_t ow = w >> s, oh = h >> s, k = 1u << s;
    for (uint32_t y = 0; y < oh; y++)
        for (uint32_t x = 0; x < ow; x++) {
            uint32_t sum[4] = {0};
            for (uint32_t j = 0; j < k; j++)
                for (uint32_t i = 0; i < k; i++)
                    for (int c = 0; c < 4; c++) sum[c] += rgba[4 * ((y * k + j) * w + x * k + i) + c];
            uint32_t n = k * k, r = sum[0] / n, g = sum[1] / n, b = sum[2] / n, a = sum[3] / n;
            o[y * ow + x] = (uint16_t)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | (a >= 128));
        }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ow, oh, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, o);
    return 1;
}
/* texture_max.txt = 0 (the default): a world texture (several levels, not UI art, a target or a cube) is decoded on upload so
   glGenerateMipmap gives it a full chain; it costs 4x the memory of DXT1, which a phone has */
static int full_size_mips(const Res* r) {
    texmax_load();
    return !g_texmax && r->levels > 1 && !r->cube && !(r->usage & 0x601);
}
/* <save>/depth_bias.txt: a factor on the game's decal depth bias (default 1; 2 to 8 if posters, graffiti or window panes still
   flicker, 0 = no bias) */
static float bias_boost(void) {
    static float k = -1;
    if (k < 0) {
        k = 1.f;
        FILE* f = fopen(USM_DIR "depth_bias.txt", "r");
        if (f) {
            float v;
            if (fscanf(f, "%f", &v) == 1 && v >= 0.f && v <= 64.f) k = v;
            fclose(f);
        }
        vlog("gl: decal depth bias x%g (depth_bias.txt)\n", k);
    }
    return k;
}
static void upload_(Res* r, uint32_t level, const uint8_t* p) {  /* a level, copied when the game unlocked it */
    uint32_t w = r->w >> level, h = r->h >> level, f = r->fmt;
    if (!w) w = 1;
    if (!h) h = 1;
    uint32_t n = w * h;
    if (level > r->base) {
        /* a smaller level of a DXT texture that went up natively (size cap on, GPU reads DXT): it becomes GL level
           level - base, so the far walls and roads get a real mip chain instead of shimmering on one level. The Vita
           could not do this (vitaGL crashed on compressed levels > 0); GLES on Android can. Levels must come in order:
           a gap would leave the texture incomplete (black), so one out of order is skipped. */
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
        uint32_t lv = level - r->base, have = r->uploaded >> 8 & 15;
        if (!(r->uploaded & 4) || !r->gl || !is_dxt(f) || lv != have + 1 || lv > 15) return;
        GLenum gf = f == FMT_DXT1 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                  : f <= 0x33545844u ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        uint32_t bytes = pitch_of(f, w) * rows_of(f, h);
        glBindTexture(GL_TEXTURE_2D, r->gl);
        glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)lv, gf, w, h, 0, bytes, p);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)lv);
        r->uploaded = (r->uploaded & ~0xf00u) | lv << 8 | 2;
        r->gl_bytes += bytes, g_tex_live += bytes;
        memset(r->tp, 0, sizeof r->tp);  /* the sampler gets its mipmap filter on the next bind */
        return;
    }
    int native = 0;
    if (!r->gl) glGenTextures(1, &r->gl);
    glBindTexture(GL_TEXTURE_2D, r->gl);
    memset(r->tp, 0, sizeof r->tp);  /* new storage: its sampler parameters are set again */
    g_tex_live -= r->gl_bytes, r->gl_bytes = pitch_of(f, w) * rows_of(f, h), g_tex_live += r->gl_bytes;
    int mips = r->levels > 1;
    if (is_dxt(f) && !(r->usage & 0x601) && r->levels > 1 && !dxt_mips(r) && upload_dxt_small(f, p, w, h))
        mips = 0;  /* vitaGL's glGenerateMipmap garbles RGBA5551 on the Vita (rainbow noise past the first mip) */
    else if (is_dxt(f) && (!(f == FMT_DXT1 ? g_has_dxt1 : g_has_s3tc) || full_size_mips(r))) {
        /* this GPU cannot read it, or it is a full-size world texture (native DXT goes up as one level, no mip chain, and
           full-size ones shimmer in the distance): decode, then the usual path (with mip levels). Opaque DXT1 (most
           world art) goes up as RGB565, the rest as RGBA8 */
        if (f == FMT_DXT1 && !(w & 3) && !(h & 3) && dxt1_opaque(p, w, h)) {
            uint16_t* o = (uint16_t*)scratch(w * h * 2);
            dxt1_to_565(p, w, h, o);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, o);
        } else {
            uint8_t* o = scratch(w * h * 4);
            dxt_decode_any(f, p, w, h, o);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o);
        }
    } else if (is_dxt(f)) {
        GLenum gf = f == FMT_DXT1 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                  : f <= 0x33545844u ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, gf, w, h, 0, pitch_of(f, w) * rows_of(f, h), p);
        mips = 0;
        native = r->levels > r->base + 1 && !(r->usage & 0x601) && !r->cube;
        if (native) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);  /* complete until the smaller levels come */
    } else
        switch (f) {
        case 21: case 22: {  /* A8R8G8B8, X8R8G8B8: BGRA bytes */
            uint8_t* o = scratch(n * 4);
            for (uint32_t i = 0; i < n; i++)
                o[4 * i] = p[4 * i + 2], o[4 * i + 1] = p[4 * i + 1], o[4 * i + 2] = p[4 * i], o[4 * i + 3] = f == 22 ? 255 : p[4 * i + 3];
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o);
            break;
        }
        case 23: glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, p); break;
        case 24: case 25: case 26: case 30: {  /* X1R5G5B5, A1R5G5B5, A4R4G4B4, X4R4G4B4: alpha moves to the low bits */
            uint16_t* o = (uint16_t*)scratch(n * 2);
            const uint16_t* s = (const uint16_t*)p;
            int is4 = f == 26 || f == 30;
            for (uint32_t i = 0; i < n; i++)
                o[i] = is4 ? (uint16_t)(s[i] << 4 | (f == 30 ? 15 : s[i] >> 12)) : (uint16_t)(s[i] << 1 | (f == 24 ? 1 : s[i] >> 15));
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, is4 ? GL_UNSIGNED_SHORT_4_4_4_4 : GL_UNSIGNED_SHORT_5_5_5_1, o);
            break;
        }
        case 28: {  /* A8: Alpha only -> RGBA */
            uint8_t* o = scratch(n * 4);
            for (uint32_t i = 0; i < n; i++) {
                o[4 * i] = 255, o[4 * i + 1] = 255, o[4 * i + 2] = 255, o[4 * i + 3] = p[i];
            }
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o);
            break;
        }
        case 50: {  /* L8: Luminance -> RGBA */
            uint8_t* o = scratch(n * 4);
            for (uint32_t i = 0; i < n; i++) {
                o[4 * i] = p[i], o[4 * i + 1] = p[i], o[4 * i + 2] = p[i], o[4 * i + 3] = 255;
            }
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o);
            break;
        }
        case 51: {  /* A8L8: Luminance + Alpha -> RGBA */
            uint8_t* o = scratch(n * 4);
            for (uint32_t i = 0; i < n; i++) {
                o[4 * i] = p[2 * i], o[4 * i + 1] = p[2 * i], o[4 * i + 2] = p[2 * i], o[4 * i + 3] = p[2 * i + 1];
            }
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, o);
            break;
        }
        default:
            vlog("gl: texture format %u not uploaded\n", f);
            r->uploaded = 0;
            return;
        }
    if (mips) glGenerateMipmap(GL_TEXTURE_2D);
    r->uploaded = 1 | (mips ? 2 : 0) | (native ? 4 : 0);  /* 4: native DXT base, its smaller levels may follow */
}

#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
/* A Texmod-style replacement (texmod.c): it has its own size, format and mip chain, and replaces the texture's storage whole.
   Native S3TC goes up as the DDS' own chain; a GPU without it decodes level 0 through the stock path (mips generated);
   uncompressed (PNG, DDS BGRA) goes up as RGBA8, with glGenerateMipmap when the file has no chain. */
static void upload_mod_(Res* r, int idx) {
    TmTex* m = texmod_load(idx);
    if (!m) {
        vlog("texmod: replacement %d did not load, the original stays\n", idx);
        return;
    }
    int dxt = m->kind != TM_RGBA8;
    int native = dxt && (m->kind == TM_DXT1 ? g_has_dxt1 : g_has_s3tc);
    if (dxt && !native) {
        Res t = *r;
        t.w = m->w, t.h = m->h, t.levels = 2, t.cube = 0, t.usage = 0x200;  /* "dynamic": the plain decode path, mips generated */
        t.fmt = m->kind == TM_DXT1 ? FMT_DXT1 : m->kind == TM_DXT3 ? 0x33545844u : 0x35545844u;
        upload_(&t, 0, m->data[0]);
        r->gl = t.gl, r->uploaded = t.uploaded, r->gl_bytes = t.gl_bytes;
        memset(r->tp, 0, sizeof r->tp);
        texmod_free(m);
        return;
    }
    if (!r->gl) glGenTextures(1, &r->gl);
    glBindTexture(GL_TEXTURE_2D, r->gl);
    memset(r->tp, 0, sizeof r->tp);
    uint32_t bytes = 0;
    int mips = 0;
    if (dxt) {
        GLenum gf = m->kind == TM_DXT1 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                  : m->kind == TM_DXT3 ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        for (uint32_t l = 0; l < m->levels; l++) {
            glCompressedTexImage2D(GL_TEXTURE_2D, l, gf, lvl(m->w, l), lvl(m->h, l), 0, m->size[l], m->data[l]);
            bytes += m->size[l];
        }
        mips = m->levels > 1;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, m->levels - 1);
    } else {
        for (uint32_t l = 0; l < m->levels; l++) {
            glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, lvl(m->w, l), lvl(m->h, l), 0, GL_RGBA, GL_UNSIGNED_BYTE, m->data[l]);
            bytes += m->size[l];
        }
        mips = 1;
        if (m->levels > 1) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, m->levels - 1);
        else {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
            glGenerateMipmap(GL_TEXTURE_2D);
            bytes += bytes / 3;
        }
    }
    g_tex_live -= r->gl_bytes, r->gl_bytes = bytes, g_tex_live += bytes;
    r->uploaded = 1 | (mips ? 2 : 0);
    texmod_free(m);
}

static GLenum wrap(uint32_t a) { return a == 2 || a == 5 ? GL_MIRRORED_REPEAT : a == 3 || a == 4 ? GL_CLAMP_TO_EDGE : GL_REPEAT; }
__attribute__((hot)) static void bind_textures(void) {
    int unit = -1;  /* glActiveTexture only for a unit that changes; unit 0 is active again at the end */
    for (int i = 0; i < 4; i++) {
        Res* r = st.tex[i] ? res(st.tex[i]) : NULL;
        int plain = !r || r->cube || !r->uploaded;  /* never written (render targets): transparent black adds nothing */
        GLuint name = plain ? (r && r->usage & 1 ? g_black : g_white) : r->gl;
#define UNIT() do { if (unit != i) glActiveTexture(GL_TEXTURE0 + i), unit = i; } while (0)
        GC(GC_TEX + i, name, 0, 0, 0, { UNIT(); glBindTexture(GL_TEXTURE_2D, name); });
        if (plain) continue;
        const uint32_t* s = st.ss[i];
        int lin = s[6] >= 2, mip = r->uploaded & 2 ? s[7] : 0;
        float an = lin && mip && g_aniso_max > 1.f ? (float)options_get_aniso() : 1.f;  /* the menu's level, within the GPU's limit */
        if (an > g_aniso_max) an = g_aniso_max;
        if (an < 1.f) an = 1.f;
        uint32_t tp[5] = {s[5] >= 2 ? GL_LINEAR : GL_NEAREST,
                          mip == 0 ? (lin ? GL_LINEAR : GL_NEAREST)
                          : mip == 1 ? (lin ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST)
                                     : (lin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR),
                          wrap(s[1]), wrap(s[2]), (uint32_t)an};
        /* Shadow maps are small render targets the world samples while it draws a blended pass over the ground. Point
           sampling (or a coarse target) shows them as blocks; bilinear softens the edge for the price of nothing.
           3D draws only: a 2D copy of a target keeps the game's filter, which is texel-exact. */
        if (g_shadow_soft && g_draw_3d && r->usage & 1 && r->w <= 1024 && r->h <= 1024 && !mip) tp[0] = tp[1] = GL_LINEAR;
        if (g_gc_off || memcmp(r->tp, tp, sizeof tp)) {  /* kept per texture: they belong to it, not to the unit */
            UNIT();
            memcpy(r->tp, tp, sizeof tp);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, tp[0]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, tp[1]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, tp[2]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, tp[3]);
            if (g_aniso_max > 1.f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, (float)tp[4]);
        }
#undef UNIT
    }
    if (unit > 0) glActiveTexture(GL_TEXTURE0);
}

/* ---- vertex input ---- */
/* A static vertex or index buffer lives in a GL buffer, sent (C_BUFFER) when first drawn after a write lock, so
   vitaGL draws it without copying. Dynamic ones, and draws that mix them, copy their vertices into the command. */
static void buffer_(Res* b, GLenum target, const void* data) {
    if (!b->gl) glGenBuffers(1, &b->gl);
    glBindBuffer(target, b->gl);
    glBufferData(target, b->size, data, GL_STATIC_DRAW);
}

typedef struct {
    uint8_t stream, type, usage, index;
    uint16_t off;
} Elem;
static int elems_of(const D3DState* s, Elem* e) {
    int n = 0;
    if (s->decl) {
        const uint8_t* d = (const uint8_t*)obj_copy(s->decl, NULL);
        for (; n < 32 && d[0] != 0xff; n++, d += 8)
            e[n] = (Elem){d[0], d[4], d[6], d[7], (uint16_t)(d[2] | d[3] << 8)};
        return n;
    }
    uint32_t f = s->fvf, off = 0, pos = f & 0x400e;
#define ADD(t, u, i, sz) (e[n++] = (Elem){0, t, u, i, (uint16_t)off}, off += sz)
    if (pos == 4) ADD(3, 9, 0, 16);                       /* XYZRHW */
    else if (pos == 0x4002) ADD(3, 0, 0, 16);             /* XYZW */
    else if (pos) { ADD(2, 0, 0, 12); off += 4 * ((pos - 2) / 2); }  /* XYZ, XYZB1-5: blend weights skipped */
    if (f & 0x10) ADD(2, 3, 0, 12);                       /* normal */
    if (f & 0x20) off += 4;                               /* point size */
    if (f & 0x40) ADD(4, 10, 0, 4);                       /* diffuse */
    if (f & 0x80) ADD(4, 10, 1, 4);                       /* specular */
    for (uint32_t i = 0, k = f >> 8 & 15; i < k && i < 8; i++) {
        uint32_t c = f >> (16 + 2 * i) & 3;               /* 0: 2 floats, 1: 3, 2: 4, 3: 1 */
        ADD(c == 3 ? 0 : c + 1, 5, i, c == 3 ? 4 : 4 * (c + 2));
    }
#undef ADD
    return n;
}
static const struct {
    uint8_t n;
    uint16_t gl;
    uint8_t norm;
} TYPES[17] = {{1, GL_FLOAT, 0}, {2, GL_FLOAT, 0}, {3, GL_FLOAT, 0}, {4, GL_FLOAT, 0}, {4, GL_UNSIGNED_BYTE, 1},
               {4, GL_UNSIGNED_BYTE, 0}, {2, GL_SHORT, 0}, {4, GL_SHORT, 0}, {4, GL_UNSIGNED_BYTE, 1}, {2, GL_SHORT, 1},
               {4, GL_SHORT, 1}, {2, GL_UNSIGNED_SHORT, 1}, {4, GL_UNSIGNED_SHORT, 1}, {0, 0, 0}, {0, 0, 0},
               {2, GL_HALF_FLOAT, 0}, {4, GL_HALF_FLOAT, 0}};

/* vertex shader inputs, read once per shader object */
typedef struct {
    uint32_t obj, mask;
    uint8_t usage[16], index[16];
} Inputs;
static const Inputs* inputs_of(uint32_t vs) {
    static Inputs c[256];
    Inputs* e = &c[(vs >> 4) & 255];
    if (e->obj != vs) {
        memset(e, 0, sizeof *e);
        e->obj = vs;
        e->mask = cg_inputs(obj_copy(vs, NULL), e->usage, e->index);
    }
    return e;
}

/* what a vertex layout means for draw_: worked out once, as most draws repeat the last one. g_layout_gen: a new
   declaration or vertex shader can land on a freed one's address */
extern volatile uint32_t g_layout_gen;
typedef struct {
    uint32_t decl, fvf, vs0, gen;  /* as of st and g_layout_gen; vs0: st.vs */
    uint32_t vs, want;             /* the shader really used (0: pretransformed), the locations it reads */
    int ne, post, has_d0;
    Elem e[32];
    int8_t loc[32];                /* the attribute of each element, -1 none */
} Layout;
static void layout_make(Layout* L) {
    L->decl = st.decl, L->fvf = st.fvf, L->vs0 = st.vs, L->gen = g_layout_gen;
    const Elem* e = L->e;
    int ne = L->ne = elems_of(&st, L->e);
    /* pretransformed vertices (POSITIONT, FVF XYZRHW) skip the vertex shader even with one set (as D3D9, and DXVK's
       UseProgrammableVS); the options menu draws its panels that way with the 2D shader still set */
    L->post = L->has_d0 = 0;
    for (int i = 0; i < ne; i++) L->post |= e[i].usage == 9;
    L->vs = L->post ? 0 : st.vs;
    const Inputs* in = L->vs ? inputs_of(L->vs) : NULL;
    L->want = in ? in->mask : 0x7f;
    for (int i = 0; i < ne; i++) {
        int loc = -1;
        if (in) {
            for (int r = 0; r < 16; r++)
                if (in->mask >> r & 1 && in->usage[r] == e[i].usage && in->index[r] == e[i].index) { loc = r; break; }
        } else if (e[i].usage == 0 || e[i].usage == 9)
            loc = FFP_POS;
        else if (e[i].usage == 10 && e[i].index < 2)
            loc = FFP_D0 + e[i].index, L->has_d0 |= e[i].index == 0;
        else if (e[i].usage == 5 && e[i].index < 4)
            loc = FFP_T0 + e[i].index;
        L->loc[i] = e[i].type > 16 || !TYPES[e[i].type].n ? -1 : (int8_t)loc;
    }
}

/* ---- programs ---- */
typedef struct {
    uint32_t vs, ps, swz, sizes, flags, afunc;  /* flags: 1 pre-transformed, 2 material color */
    FfpPixel fp;
} Key;
typedef struct {
    Key k;
    GLuint prog;
    GLint vc, pc, fix, m, mat, tf, aref, flip, fog, fogc;
    int used, id;
    /* vertex constants: the vc[96] array (p->vc, skinning shaders) or, when d3d_cg.c declared only the ones the shader
       reads, one uniform each: location and register */
    uint8_t nvc, vcr[96];
    GLint vcl[96];
    GLint vce[96];   /* the location of each element of vc[96] (not promised to be consecutive numbers) */
    float (*sh)[4];  /* the last values sent to its uniforms (uni), allocated at first use */
} Prog;
static Prog g_progs[1024];
/* a program keeps its uniforms in GL: send them only when they changed. Slots: vertex constants by register, then: */
enum { U_PC = 96, U_FIX = U_PC + 8, U_M, U_FLIP = U_M + 4, U_MAT, U_TF, U_AREF, U_FOG, U_FOGC, U_N };
__attribute__((hot)) static void uni(Prog* p, int slot, GLint loc, int n, const float* v) {
    if (!p->sh && (p->sh = malloc(U_N * 16))) memset(p->sh, 0xff, U_N * 16);
    if (g_gc_off || !p->sh || memcmp(p->sh[slot], v, n * 16)) {
        if (p->sh) memcpy(p->sh[slot], v, n * 16);
        glUniform4fv(loc, n, v);
    }
}
/* the whole vc[96] array (skinning shaders): one changed bone used to resend all 1.5 KB, so send only the span from the
   first changed register to the last */
__attribute__((hot)) static void uni_vc(Prog* p, const float (*v)[4]) {
    if (g_gc_off || !p->sh) { uni(p, 0, p->vc, 96, v[0]); return; }  /* first use, or caching off: everything */
    int a = 0, b = 95;
    while (a < 96 && !memcmp(p->sh[a], v[a], 16)) a++;
    if (a == 96) return;
    while (!memcmp(p->sh[b], v[b], 16)) b--;
    memcpy(p->sh[a], v[a], (b - a + 1) * 16);
    glUniform4fv(p->vce[a], b - a + 1, v[a]);
}

static GLuint compile(GLenum type, const char* src) {
    if (!src) return 0;
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char b[1024] = "";
        glGetShaderInfoLog(s, sizeof b, NULL, b);
        vlog("gl: CG compile failed: %s\n%s\n", b, src);
        glDeleteShader(s);
        return 0;
    }
    return s;
}
/* Linked programs persist on the memory card (as in mk_wiita): <save>/shadercache/<hash of both sources>.bin,
   so a shader compiles once ever instead of stalling 1-3 s every launch. A changed translator changes the source and
   so the name. <save>/no-shader-cache.txt turns it off. */
#define CACHE_DIR USM_DIR "shadercache"
static int cache_on(void) {
    static int on = -1;
    if (on < 0) {
        FILE* f = fopen(USM_DIR "no-shader-cache.txt", "rb");
        on = !f;
        if (f) fclose(f);
    }
    return on;
}
static void cache_path(char* out, const char* vs, const char* ps) {
    uint64_t h = 1469598103934665603ull;
    for (const char* s = vs; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    h = (h ^ 0xff) * 1099511628211ull;
    for (const char* s = ps; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    snprintf(out, 128, CACHE_DIR "/p2_%016llx.bin", (unsigned long long)h);  /* p2_: names from before the v9 fog shader (and p1_, before the half-precision ones) are ignored */
}
/* the whole cache is read into memory once (~130 programs, ~200 KB), as mk_wiita preloads its shaders: a program's
   first use in play then does no memory card I/O on the render thread */
typedef struct { char name[24]; void* d; long n; GLuint pr; } CacheEnt;
static CacheEnt* g_cache;
static int g_ncache = -1;
static void cache_preload(void) {
    g_ncache = 0;
    DIR* dir = opendir(CACHE_DIR);
    if (!dir) return;
    int cap = 0;
    for (struct dirent* e; (e = readdir(dir));) {
        if (strlen(e->d_name) >= sizeof g_cache->name || strncmp(e->d_name, "p2_", 3)) continue;
        char path[128];
        snprintf(path, sizeof path, CACHE_DIR "/%s", e->d_name);
        FILE* f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        void* d = n > 0 ? malloc(n) : NULL;
        if (d && fread(d, 1, n, f) == (size_t)n) {
            if (g_ncache == cap) g_cache = realloc(g_cache, (cap = cap ? 2 * cap : 256) * sizeof *g_cache);
            CacheEnt* c = &g_cache[g_ncache++];
            strcpy(c->name, e->d_name), c->d = d, c->n = n, c->pr = 0, d = NULL;
        }
        free(d);
        fclose(f);
    }
    closedir(dir);
    vlog("gl: %d cached programs preloaded\n", g_ncache);
}
static int link_ok(GLuint pr) {
    GLint ok = 0;
    glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    return ok != 0;
}
/* the file: the driver's binary format (4 bytes), then the binary. A driver update makes an old one fail to link: the
   program is then compiled again and saved anew */
static GLuint binary_program(const CacheEnt* c) {
    if (c->n <= 8) return 0;
    GLuint pr = glCreateProgram();
    uint32_t fmt;
    memcpy(&fmt, c->d, 4);
    glProgramBinary(pr, fmt, (char*)c->d + 4, (GLsizei)(c->n - 4));
    if (link_ok(pr)) return pr;
    glDeleteProgram(pr);
    return 0;
}
/* a cached program for this source, linked already by the warm-up or linked now; 0 = compile it */
static GLuint cache_take(const char* path) {
    if (!*path || !cache_on()) return 0;
    if (g_ncache < 0) cache_preload();
    const char* name = strrchr(path, '/') + 1;
    for (int i = 0; i < g_ncache; i++)
        if (!strcmp(g_cache[i].name, name)) {
            GLuint pr = g_cache[i].pr ? g_cache[i].pr : binary_program(&g_cache[i]);
            free(g_cache[i].d), g_cache[i] = g_cache[--g_ncache];  /* used once: a program is made once per run */
            return pr;
        }
    return 0;
}
/* Anti-stutter warm-up: the render thread links the cached programs a little each frame (a time budget), from the start,
   while the game is still loading. A program's first use in play then only picks the linked one up, instead of a 1-10 ms
   driver link in the middle of a frame (Mali and Adreno both do this lazily). <save>/no-shader-warmup.txt turns it off.
   Programs that were never cached (the first run, or after a driver update) still compile on first use and are saved. */
static int warm_on(void) {
    static int on = -1;
    if (on < 0) {
        FILE* f = fopen(USM_DIR "no-shader-warmup.txt", "rb");
        on = !f && cache_on();
        if (f) fclose(f);
    }
    return on;
}
void gl_warm_step(int budget_us) {
    static int cursor, done, linked, failed;
    static uint64_t spent;
    if (done || !warm_on()) return;
    if (g_ncache < 0) cache_preload();
    uint64_t t0 = now_us();
    while (cursor < g_ncache) {
        CacheEnt* c = &g_cache[cursor++];
        if (c->pr || !c->d) continue;
        c->pr = binary_program(c);
        if (c->pr) linked++; else failed++, free(c->d), c->d = NULL, c->n = 0;
        if ((int)(now_us() - t0) >= budget_us) break;
    }
    spent += now_us() - t0;
    if (cursor >= g_ncache) {
        done = 1;
        vlog("gl: shader warm-up done: %d programs linked, %d stale (will recompile), %.1f ms in total\n", linked, failed, spent / 1000.0);
    }
}
static void cache_save(GLuint pr, const char* path) {
    if (!*path || !cache_on()) return;
    GLint n = 0;
    glGetProgramiv(pr, GL_PROGRAM_BINARY_LENGTH, &n);
    if (n <= 0) return;
    void* d = malloc(n + 64);
    GLsizei w = 0;
    GLenum fmt = 0;
    glGetProgramBinary(pr, n + 64, &w, &fmt, d);
    if (w > 0) {
        mkdir(CACHE_DIR, 0777);
        FILE* f = fopen(path, "wb");
        uint32_t fm = (uint32_t)fmt;
        if (f) fwrite(&fm, 4, 1, f), fwrite(d, 1, w, f), fclose(f);
    }
    free(d);
}
static Prog* program(const Key* k) {
    /* every draw comes here (the map alternates two programs a draw): with a pixel shader the Key is its 6 header words,
       fp is unset. Hashing all 192 bytes one at a time was 10 ms in heavy frames */
    size_t len = k->ps ? offsetof(Key, fp) : sizeof *k;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len / 4; i++) h = (h ^ ((const uint32_t*)k)[i]) * 16777619u;
    h ^= h >> 16;  /* a word multiply leaves the low bits of aligned shader addresses weak, and they pick the slot */
    Prog* p = NULL;
    for (int i = 0; i < 1024; i++) {
        p = &g_progs[(h + i) & 1023];
        if (!p->used || !memcmp(&p->k, k, len)) break;
    }
    if (p->used) return p->prog ? p : NULL;
    p->used = 1, p->k = *k;
    uint64_t t0 = now_us();  /* a program's first use stalls the render thread: logged */
    char* vs = k->vs ? cg_vertex(obj_copy(k->vs, NULL), k->swz, k->sizes) : cg_ffp_vertex(k->flags & 1, k->flags >> 1 & 1, k->swz, k->sizes);
    static const char* DBG_PS[] = {  /* VPC_DBG modes 1-4: magenta, vertex color, texture 0 alone, texcoord 0 as RG */
        "", "oFragColor = vec4(1.0, 0.0, 1.0, 1.0);", "oFragColor = vec4(xD0.rgb, 1.0);",
        "oFragColor = vec4(texture(s0, xT0.xy).rgb, 1.0);", "oFragColor = vec4(fract(xT0.xy), 0.0, 1.0);"};
    char dbg_ps[512];
    if (k->flags >> 3) snprintf(dbg_ps, sizeof dbg_ps, "#version 300 es\nprecision highp float;\nprecision highp int;\nin vec4 xD0;\nin vec4 xT0;\nuniform sampler2D s0;\nout vec4 oFragColor;\n"
                                "void main() { %s }\n", DBG_PS[k->flags >> 3 & 7]);
    char* ps = k->flags >> 3 ? strdup(dbg_ps)
             : k->ps ? cg_pixel(obj_copy(k->ps, NULL), k->afunc) : cg_ffp_pixel(&k->fp, k->afunc);
    static int nsrc;
    if (g_dump_every > 0) {  /* with frame dumps: each program's source, frames/progN.txt (N as in the reports) */
        char path[256];
        snprintf(path, sizeof path, USM_DIR "frames/prog%d.txt", ++nsrc);
        FILE* sf = fopen(path, "w");
        if (sf) fprintf(sf, "%s\n----\n%s\n", vs ? vs : "", ps ? ps : ""), fclose(sf);
    }
    char bin[128] = "";
    if (vs && ps) cache_path(bin, vs, ps);
    GLuint pr = cache_take(bin);
    if (!pr) {
        pr = glCreateProgram();
        GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, ps);
        if (!v || !f) {
            free(vs), free(ps);  /* the empty program leaks: only when a shader fails, which is logged */
            return NULL;
        }
        glAttachShader(pr, v), glAttachShader(pr, f);
        for (int i = 0; i < 16; i++) {
            char n[8];
            snprintf(n, sizeof n, "i%d", i);
            glBindAttribLocation(pr, i, n);
        }
        glLinkProgram(pr);
        GLint ok = 0;
        glGetProgramiv(pr, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = "";
            glGetProgramInfoLog(pr, sizeof log, NULL, log);
            vlog("gl: program link failed: %s\n", log);
        }
        cache_save(pr, bin);
    }
    free(vs), free(ps);
    p->prog = pr;
    glUseProgram(pr);
    for (int i = 0; i < 4; i++) {
        char n[8];
        snprintf(n, sizeof n, "s%d", i);
        GLint l = glGetUniformLocation(pr, n);
        if (l >= 0) glUniform1i(l, i);
    }
    p->vc = glGetUniformLocation(pr, "vc"), p->pc = glGetUniformLocation(pr, "pc");
    for (int i = 0; i < 96; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "vc[%d]", i);
        p->vce[i] = p->vc >= 0 ? glGetUniformLocation(pr, nm) : -1;
    }
    p->nvc = 0;
    if (p->vc < 0)
        for (int r = 0; r < 96; r++) {
            char n[8];
            snprintf(n, sizeof n, "vc_%d", r);
            GLint l = glGetUniformLocation(pr, n);
            if (l >= 0) p->vcl[p->nvc] = l, p->vcr[p->nvc++] = (uint8_t)r;
        }
    p->fix = glGetUniformLocation(pr, "u_fix"), p->m = glGetUniformLocation(pr, "m");
    p->mat = glGetUniformLocation(pr, "u_mat"), p->tf = glGetUniformLocation(pr, "u_tf");
    p->aref = glGetUniformLocation(pr, "u_aref"), p->flip = glGetUniformLocation(pr, "u_flip");
    p->fog = glGetUniformLocation(pr, "u_fog"), p->fogc = glGetUniformLocation(pr, "u_fogc");
    static int n;
    vlog("gl: program %d (vs %08x ps %08x flags %u) in %.1f ms\n", p->id = ++n, k->vs, k->ps, k->flags,
         (now_us() - t0) / 1000.0);
    return p;
}

static void ffp_pixel(FfpPixel* f) {
    for (f->n = 0; f->n < 4 && st.tss[f->n][1] != 1; f->n++) {
        const uint32_t* t = st.tss[f->n];
        f->s[f->n] = (FfpStage){t[1], t[2], t[3], t[26], t[4], t[5], t[6], t[27], t[11] & 3, t[28] == 5 ? 5 : 1};
    }
    f->specular = st.rs[29] != 0;
}

static void mat4(const float* a, const float* b, float* r) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[4 * i + j] = a[4 * i] * b[j] + a[4 * i + 1] * b[4 + j] + a[4 * i + 2] * b[8 + j] + a[4 * i + 3] * b[12 + j];
}
static void rgba(uint32_t c, float* o) { o[0] = (c >> 16 & 255) / 255.f, o[1] = (c >> 8 & 255) / 255.f, o[2] = (c & 255) / 255.f, o[3] = (c >> 24) / 255.f; }

static GLenum cmp(uint32_t f) { return f >= 1 && f <= 8 ? GL_NEVER + f - 1 : GL_ALWAYS; }
static GLenum blend(uint32_t b) {
    static const GLenum t[16] = {GL_ONE, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
                                 GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR,
                                 GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                 GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR};  /* BLENDFACTOR, INVBLENDFACTOR (the Vita had no constant color) */
    return b < 16 ? t[b] : GL_ONE;
}
static void blend_color(uint32_t c) {  /* D3DRS_BLENDFACTOR (rs[193]), ARGB */
    float o[4];
    rgba(c, o);
    glBlendColor(o[0], o[1], o[2], o[3]);
}
static GLenum sop(uint32_t o) {
    static const GLenum t[9] = {GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
    return o < 9 ? t[o] : GL_KEEP;
}
/* HUD distortion fix + constraint (FusionFix: fHudScaleX = 1 / aspectDiff, HudAspectRatioConstraint / fHudOffset): the game
   lays its 2D out on a 640x480 virtual screen stretched over the whole backbuffer, so on a wide screen every HUD element
   is stretched sideways. With <save>/hud_ar.txt (the launcher writes it) set to an aspect ratio, each 2D draw that does
   not span the screen is squeezed horizontally to its 4:3 proportions (g_hud_s = 4/3 * height / width) and placed in a
   centred region of that ratio (the "HUD width"): elements on the left of the screen stay at the region's left edge,
   those on the right at its right edge, the rest in the middle (FusionFix's edge anchoring). With the region as wide as the
   screen the HUD keeps its place at the edges but is no longer stretched; with a 4:3 region it is one centred 4:3 block.
   Fades, backdrops and videos (spanning the full width) still cover everything. apply_state(2) is such a draw. */
static float g_hud_ar;        /* 0 = off (stretched over the screen, as before) */
static float g_hud_s = 1.f;    /* horizontal scale of the HUD element being drawn: its 4:3 proportions over the full-width layout */
static float g_hud_off;        /* where its (scaled) full-width layout starts: the left edge, the right edge or the centre of the region */
static void hud_rx(int rhw, float* x, float* w) {
    if (rhw != 2) return;
    *x = *x * g_hud_s + g_hud_off;
    *w *= g_hud_s;
}
__attribute__((hot)) static void apply_state(int rhw) {
    if (g_gc_state == rhw + 1 && !g_gc_off) return;  /* no state patch since this same call */
    g_gc_state = rhw + 1;
    const uint32_t* rs = st.rs;
    GLint r[4];
    if (rhw) { float hx = 0, hw = (float)g_bw; hud_rx(rhw, &hx, &hw); rect_gl(hx, 0, hw, (float)g_bh, r); }
    else rect_gl((float)st.viewport[0], (float)st.viewport[1], (float)st.viewport[2], (float)st.viewport[3], r);
    GC(GC_VIEW, r[0], r[1], r[2], r[3], glViewport(r[0], r[1], r[2], r[3]));
    GC(GC_DEPTHR, fbits(vpf(4)), fbits(vpf(5)), 0, 0, glDepthRangef(vpf(4), vpf(5)));
    GC_EN(GC_SCIS_EN, rs[174], GL_SCISSOR_TEST);
    if (rs[174]) {  /* scissor: RECT {left, top, right, bottom} */
        int32_t* s = (int32_t*)st.scissor;
        /* the minimap's box (a small one) is its map area: the frame, compass and edge markers drawn over its border
           were cut off, so they get 12 px more, and everything above it (the objective marker's pole pokes out of the
           top, as on PC); the map tiles (depth test on, func ALWAYS) keep the exact box */
        int g = (uint32_t)(s[2] - s[0]) < g_bw / 2 && !(rs[7] && rs[23] == 8) ? 12 : 0;
        int top = g ? 0 : s[1];
        float sx = (float)(s[0] - g), sw = (float)(s[2] - s[0] + 2 * g);
        hud_rx(rhw, &sx, &sw);
        rect_gl(sx, (float)top, sw, (float)(s[3] + g - top), r);
        GC(GC_SCIS, r[0], r[1], r[2], r[3], glScissor(r[0], r[1], r[2], r[3]));
    }
    GC_EN(GC_DEPTH_EN, rs[7], GL_DEPTH_TEST);
    if (rs[7]) GC(GC_DFUNC, rs[23], 0, 0, 0, glDepthFunc(cmp(rs[23])));
    GC(GC_DMASK, !!rs[14], 0, 0, 0, glDepthMask(rs[14] ? GL_TRUE : GL_FALSE));
    /* D3DRS_DEPTHBIAS (195, in depth units) and SLOPESCALEDEPTHBIAS (175): decals such as wall posters sit on their
       wall this way; without it they z-fought and flashed at a distance. One depth step is 2^-bits (24 on a D24 surface) */
    /* Overlay passes with no bias of their own (the baked building shadows on sidewalks and walls, dirt and light
       layers): blended, no depth writes, depth test LESSEQUAL or EQUAL over geometry already drawn. On PC they hit the
       ground's depth exactly; GLES drivers compile each shader on its own and round the two positions differently, so
       they z-fought in patches that moved with the camera. They get a small pull toward the camera
       (<save>/decal_offset.txt, in depth steps; default 4, 0 = off). */
    float ab = 0.f, as = 0.f;
    if (!rs[195] && !rs[175] && rs[7] && !rs[14] && rs[27] && (rs[23] == 4 || rs[23] == 3)) {
        static float k = -1.f, ks = 2.f;
        if (k < 0.f) {
            k = 6.f;
            FILE* f = fopen(USM_DIR "decal_offset.txt", "r");
            if (f) {
                float v, w;
                int n = fscanf(f, "%f %f", &v, &w);
                if (n >= 1 && v >= 0.f && v <= 256.f) k = v;
                if (n >= 2 && w >= 0.f && w <= 16.f) ks = w;
                fclose(f);
            }
            vlog("gl: overlay depth offset %g units, slope %g (decal_offset.txt: units [slope]; 0 = off)\n", k, ks);
        }
        /* The slope term scales with how steeply the surface is seen: sidewalk and wall shadows at a glancing angle
           need more than a flat push, or they crawl while the camera turns. Only LESSEQUAL passes get it: an EQUAL
           pass keeps the old, small slope so it still matches the pass under it. */
        ab = -k, as = k > 0.f ? (rs[23] == 4 ? -ks : -1.f) : 0.f;
    }
    if (rs[195] || rs[175]) {
        float bias, slope;
        memcpy(&bias, &rs[195], 4), memcpy(&slope, &rs[175], 4);
        static int said;
        if (!said) said = 1, vlog("gl: depth bias in use (%g, slope %g)\n", bias, slope);
        int bits = g_fb ? 24 : g_depth_bits;  /* render targets always have a D24; the window surface may not */
        GC_EN(GC_POLY_EN, 1, GL_POLYGON_OFFSET_FILL);
        GC(GC_POLY, rs[175], rs[195], bits, 0, glPolygonOffset(slope * bias_boost(), bias * bias_boost() * (float)(1u << bits)));
    } else if (ab != 0.f) {
        GC_EN(GC_POLY_EN, 1, GL_POLYGON_OFFSET_FILL);
        GC(GC_POLY, fbits(as), fbits(ab), 0xffffffffu, 0, glPolygonOffset(as, ab));
    } else
        GC_EN(GC_POLY_EN, 0, GL_POLYGON_OFFSET_FILL);
    /* D3D measures winding in screen coords (y down), GL in window coords (y up); a D3D-clockwise triangle has the
       same signed area as a GL-counterclockwise one when the rows line up (texture targets, u_flip), the opposite on
       the backbuffer. Checked on vpc: the outline hulls and rooftops only come out right this way. */
    GC_EN(GC_CULL_EN, rs[22] != 1, GL_CULL_FACE);
    if (rs[22] != 1) {
        GLenum ff = (rs[22] == 3) == (g_flip > 0) ? GL_CW : GL_CCW;
        GC(GC_FRONT, ff, 0, 0, 0, (glCullFace(GL_BACK), glFrontFace(ff)));
    }
    GC_EN(GC_BLEND_EN, rs[27], GL_BLEND);
    if (rs[27]) {
        uint32_t s = rs[19], d = rs[20];
        if (s == 12) s = 5, d = 6;
        else if (s == 13) s = 6, d = 5;
        uint32_t bc = (s - 14u < 2u || d - 14u < 2u) ? rs[193] : 0;  /* the constant only when a factor uses it */
        GC(GC_BFUNC, s, d, bc, 0, (blend_color(bc), glBlendFunc(blend(s), blend(d))));
        static const GLenum ops[6] = {GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX};
        GC(GC_BEQ, rs[171], 0, 0, 0, glBlendEquation(rs[171] < 6 ? ops[rs[171]] : GL_FUNC_ADD));
    }
    uint32_t cw = rs[168];
    GC(GC_CMASK, cw & 15, 0, 0, 0, glColorMask(cw & 1, cw >> 1 & 1, cw >> 2 & 1, cw >> 3 & 1));
    GC_EN(GC_ST_EN, rs[52], GL_STENCIL_TEST);
    if (rs[52]) {
        GC(GC_SFUNC, rs[56], rs[57], rs[58], 0, glStencilFunc(cmp(rs[56]), (GLint)rs[57], rs[58]));
        GC(GC_SOP, rs[53], rs[54], rs[55], 0, glStencilOp(sop(rs[53]), sop(rs[54]), sop(rs[55])));
        GC(GC_SMASK, rs[59], 0, 0, 0, glStencilMask(rs[59]));
    }
}

static int count_of(uint32_t prim, uint32_t n, GLenum* mode) {
    switch (prim) {
    case 1: *mode = GL_POINTS; return (int)n;
    case 2: *mode = GL_LINES; return (int)n * 2;
    case 3: *mode = GL_LINE_STRIP; return (int)n + 1;
    case 4: *mode = GL_TRIANGLES; return (int)n * 3;
    case 5: *mode = GL_TRIANGLE_STRIP; return (int)n + 2;
    case 6: *mode = GL_TRIANGLE_FAN; return (int)n + 2;
    }
    return 0;
}

/* a draw as recorded: client mode carries its vertices (from the first one used) and rebased indices; GPU mode
   draws the bound static buffers, base vertex by attribute offset */
typedef struct {
    uint32_t prim, n, base;
    int32_t idx;                    /* -1: none; GPU: byte offset in the index buffer; client: offset in this command */
    uint8_t idx32, client, nofog, icon;  /* nofog: the sky dome (gl_draw); icon: a button icon glyph (icon_quad) */
    uint32_t data[16], stride[16];  /* client: offset in this command of each stream's vertices (0: none) */
    int32_t vbias;                  /* client, set by pack_client: GL offset of a stream's vertices = vbias + data[s] + element offset */
    uint32_t iofs;                  /* client, set by pack_client: byte offset of this draw's indices in g_client_ibo */
} DrawCmd;

uint64_t g_dt[5];  /* draw_'s sections, render thread (the report; every 8th draw, counted 8 times) */
#define DT(i) do { if (t0) { uint64_t n_ = now_us(); g_dt[i] += 8 * (n_ - t0); t0 = n_; } } while (0)
static GLuint g_client_vbo = 0;
static GLuint g_client_ibo = 0;

/* 1: this 2D (pretransformed) draw goes into the constrained region (sets g_hud_s). Only client draws (the game's own
   quads, text, icons) are looked at: their x span decides, a draw reaching 90% of the width stays full screen. */
extern int hud_port_active(void);  /* hud_fix.c */
static int hud_constrain(const DrawCmd* d, const Elem* e, int ne, uint32_t cmd_size, int count) {
    static int loaded;
    if (!loaded) {
        loaded = 1;
        FILE* f = fopen(USM_DIR "hud_ar.txt", "r");
        float v;
        if (f) { if (fscanf(f, "%f", &v) == 1 && v >= 1.f && v <= 4.f) g_hud_ar = v; fclose(f); }
        vlog("hud constraint %.3f (hud_ar.txt, 0 = off)\n", g_hud_ar);
    }
    if (g_hud_ar <= 0 || !d->client || !g_bw || !g_bh || !to_backbuffer()) return 0;
    if (hud_port_active()) return 0;  /* the FusionFix port (hud_fix.c) fits the HUD in the game's own coordinates: no second squeeze */
    float bw = (float)g_bw, bh = (float)g_bh;
    float sel = (4.f / 3.f) * bh / bw;       /* one HUD element's width: the 4:3 layout over the whole width, scaled to its proportions */
    if (sel >= 0.999f) return 0;              /* the screen is not wider than 4:3: nothing is stretched */
    float rw = bh * g_hud_ar;                 /* the region the HUD may use, as FusionFix clamps its constraint: 4:3 .. the screen */
    if (rw < sel * bw) rw = sel * bw;
    if (rw > bw) rw = bw;
    for (int i = 0; i < ne; i++) {
        if (!((e[i].usage == 0 || e[i].usage == 9) && (e[i].type == 2 || e[i].type == 3))) continue;
        uint32_t sn = e[i].stream & 15;
        if (!d->data[sn] || d->stride[sn] < 12) continue;
        uint32_t str = d->stride[sn], off = d->data[sn] + e[i].off;
        uint32_t end = d->idx >= 0 && (uint32_t)d->idx > d->data[sn] ? (uint32_t)d->idx : cmd_size;
        float lo = 1e30f, hi = -1e30f;
        for (int k = 0; k < count && k < 1024; k++) {
            uint32_t o = off + (uint32_t)k * str;
            if (o + 4 > end) break;
            float x;
            memcpy(&x, (const uint8_t*)d + o, 4);
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (hi < lo) continue;
        if (hi - lo >= 0.9f * bw) return 0;  /* fade, backdrop, video */
        /* FusionFix's GetEdgeOffset: confined to the left of the 640 canvas (right < 304) = left edge, to the right
           (left > 336) = right edge, anything reaching the middle stays centred */
        float left = (bw - rw) * 0.5f, hoff;
        if (hi <= 0.475f * bw) hoff = left;
        else if (lo >= 0.525f * bw) hoff = left + rw - sel * bw;
        else hoff = left + (rw - sel * bw) * 0.5f;
        if (sel != g_hud_s || hoff != g_hud_off) g_gc_state = 0;  /* apply_state caches by rhw alone: the viewport moves per draw now */
        g_hud_s = sel, g_hud_off = hoff;
        return 1;
    }
    return 0;
}

__attribute__((hot)) static void draw_(const DrawCmd* d, uint32_t cmd_size) {
    GLenum mode;
    int count = count_of(d->prim, d->n, &mode);
    if (!count || !bind_target()) return;
    if (g_main_vao) glBindVertexArray(g_main_vao);
    /* a client draw's vertices and indices are already in g_client_vbo / g_client_ibo: pack_client put the whole frame's
       there with one upload each (a glBufferData per draw cost the driver more than the draw itself on Mali) */
    static uint32_t dt_n;
    uint64_t t0 = ++dt_n & 7 || !log_on() ? 0 : now_us();
    if (g_gc_off) gc_reset();
    static Layout L;
    if (g_gc_off || L.decl != st.decl || L.fvf != st.fvf || L.vs0 != st.vs || L.gen != g_layout_gen) layout_make(&L);
#ifdef USM_DEBUG
    {   /* self-check: the kept layout is the one this draw would work out */
        static Layout c;
        layout_make(&c);
        static int told;
        if ((c.ne != L.ne || c.vs != L.vs || c.want != L.want || c.post != L.post || c.has_d0 != L.has_d0 ||
             memcmp(c.loc, L.loc, c.ne)) && !told++)
            vlog("gl: stale vertex layout: decl %x fvf %x vs %x\n", st.decl, st.fvf, st.vs);
    }
#endif
    const Elem* e = L.e;
    int ne = L.ne;
    uint32_t vs = L.vs;
    Key k;
    memset(&k, 0, offsetof(Key, fp));  /* fp only counts without a pixel shader, below */
    k.vs = vs, k.ps = st.ps, k.flags = L.post;
    uint32_t arrays = 0;
    for (int i = 0; i < ne; i++) {
        int loc = L.loc[i];
        if (loc < 0 || arrays >> loc & 1) continue;
        const uint8_t* p;
        uint32_t stride, sn = e[i].stream & 15, buf = 0;
        if (d->client) {
            if (!d->data[sn]) continue;
            buf = g_client_vbo;
            stride = d->stride[sn];
            p = (const uint8_t*)(uintptr_t)(uint32_t)(d->vbias + (int32_t)d->data[sn] + (int32_t)e[i].off);
        } else {
            Res* vb = st.vb[sn] ? res(st.vb[sn]) : NULL;
            if (!vb || !vb->gl) continue;
            buf = vb->gl;
            stride = st.vbstride[sn], p = (const uint8_t*)(uintptr_t)(st.vboff[sn] + d->base * stride + e[i].off);
        }
        if (!(g_arrays >> loc & 1)) glEnableVertexAttribArray(loc);
        uint32_t* ga = g_gc[GC_ATTR + loc];
        /* a client array's vertices are new every draw */
        if (d->client || !ga[4] || ga[0] != buf || ga[1] != (uint32_t)(uintptr_t)p || ga[2] != stride || ga[3] != e[i].type) {
            GC(GC_VB, buf, 0, 0, 0, glBindBuffer(GL_ARRAY_BUFFER, buf));
            glVertexAttribPointer(loc, TYPES[e[i].type].n, TYPES[e[i].type].gl, TYPES[e[i].type].norm, stride, (const void*)p);
            ga[0] = buf, ga[1] = (uint32_t)(uintptr_t)p, ga[2] = stride, ga[3] = e[i].type, ga[4] = !d->client;
        }
        arrays |= 1u << loc;
        if (e[i].type == 4) k.swz |= 1u << loc;
        k.sizes |= (4u - TYPES[e[i].type].n) << 2 * loc;
    }
    if (g_arrays & ~arrays)
        for (int l = 0; l < 16; l++)
            if (g_arrays >> l & 1 && !(arrays >> l & 1)) glDisableVertexAttribArray(l);
    g_arrays = arrays;
    uint32_t miss = L.want & ~arrays;
    for (int l = 0; miss >> l; l++)
        if (miss >> l & 1) {
            float v = !vs && l == FFP_D0 ? 1.f : 0.f, a = !vs && l == FFP_D1 ? 0.f : 1.f;
            GC(GC_CONST + l, fbits(v), fbits(a), 0, 0, glVertexAttrib4f(l, v, v, v, a));
        }
    int rhw = k.flags & 1;
    int hud = rhw && hud_constrain(d, e, ne, cmd_size, count);
    if (!vs && !rhw && st.rs[137] && !L.has_d0) k.flags |= 2;
    if (st.rs[15]) k.afunc = st.rs[25] ? st.rs[25] : 8;
    if (k.afunc == 8) k.afunc = 0;
    if (!st.ps) memset(&k.fp, 0, sizeof k.fp), ffp_pixel(&k.fp);
#ifdef USM_DEBUG
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("VPC_DBG") ? atoi(getenv("VPC_DBG")) : 0;
    if (dbg >= 1 && dbg <= 4 && !to_backbuffer() && !rhw && d->n > 4) k.flags |= dbg << 3;  /* debug: 3D draws into targets */
#endif
    DT(0);
    Prog* p = program(&k);
    DT(1);
    /* the purple HUD messages ("NEW CITY GOALS!") never show on the Vita: they seem to go through small texture targets
       (387x143 ones appear and go around them). The first draw that samples each such target, for the log */
    if (log_on() && st.tex[0]) {
        Res* t = res(st.tex[0]);
        static Res* seen[16];
        static unsigned ns;
        int known = 0;
        for (int i = 0; i < 16; i++) known |= seen[i] == t;
        if (t->fbo && !known) {
            seen[ns++ & 15] = t;
            const uint32_t* rs = st.rs;
            vlog("gl: target %ux%u drawn to %s %ux%u: prog %d rhw %d z %u/%u blend %u %u,%u atest %u/%u ref %u fog %u "
                 "stencil %u vp %u,%u %ux%u scissor %u, %u prims\n", t->w, t->h, to_backbuffer() ? "bb" : "rt", g_bw, g_bh,
                 p ? p->id : -1, rhw, rs[7], rs[14], rs[27], rs[19], rs[20], rs[15], rs[25], rs[24] & 255, rs[28], rs[52],
                 st.viewport[0], st.viewport[1], st.viewport[2], st.viewport[3], rs[174], d->n);
        }
    }
    if (g_report) {
        const uint32_t* rs = st.rs;
        report("draw prim %u n %u %s to %s %x %ux%u ds %x prog %d vs %08x ps %08x fvf %x rhw %d z %u/%u/%u cull %u blend %u %u,%u op %u"
               " atest %u/%u ref %u stencil %u cw %x vp %u,%u %ux%u scissor %u %d,%d,%d,%d\n ",
               d->prim, d->n, d->client ? "client" : "gpu", to_backbuffer() ? "bb" : "rt", st.rt[0], g_bw, g_bh, st.ds, p ? p->id : -1, st.vs,
               st.ps, st.fvf, rhw, rs[7], rs[14], rs[23], rs[22], rs[27], rs[19], rs[20], rs[171], rs[15], rs[25], rs[24] & 255,
               rs[52], rs[168], st.viewport[0], st.viewport[1], st.viewport[2], st.viewport[3], rs[174], (int)st.scissor[0],
               (int)st.scissor[1], (int)st.scissor[2], (int)st.scissor[3]);
        for (int i = 0; i < 4; i++) {
            Res* r = st.tex[i] ? res(st.tex[i]) : NULL;
            if (r) report(" t%d %x %s%ux%u fmt %u lv %u up %u usage %x", i, st.tex[i], r->cube ? "cube " : "", r->w, r->h, r->fmt, r->levels, r->uploaded, r->usage);
        }
        if (!st.ps)
            for (int i = 0; i < k.fp.n; i++) {
                const FfpStage* s = &k.fp.s[i];
                report(" | s%d col %u(%u,%u) al %u(%u,%u)", i, s->cop, s->ca1, s->ca2, s->aop, s->aa1, s->aa2);
            }
        report("\n  decl");  /* stream:offset type usage.index */
        for (int i = 0; i < ne; i++) report(" %u:%u t%u u%u.%u", e[i].stream, e[i].off, e[i].type, e[i].usage, e[i].index);
        for (int i = 0; i < ne; i++)  /* the first vertices' positions (float3/float4 position elements) */
            if ((e[i].usage == 0 || e[i].usage == 9) && (e[i].type == 2 || e[i].type == 3)) {
                uint32_t sn = e[i].stream & 15, str;
                const uint8_t* q = NULL;
                if (d->client) q = d->data[sn] ? (const uint8_t*)d + d->data[sn] : NULL, str = d->stride[sn];
                else {
                    Res* vb = st.vb[sn] ? res(st.vb[sn]) : NULL;
                    str = st.vbstride[sn];
                    if (vb && vb->bits[0]) q = (const uint8_t*)vb->bits[0] + st.vboff[sn] + d->base * str;
                }
                if (q)
                    for (int v = 0; v < 4; v++) {
                        const float* f = (const float*)(q + v * str + e[i].off);
                        report(" | %.3f %.3f %.3f", f[0], f[1], f[2]);
                    }
                int row = st.vs ? cg_wrow(obj_copy(st.vs, NULL)) : -1;  /* the view depth fog reads, first vertex */
                if (q && row >= 0 && row < 256) {
                    const float *f = (const float*)(q + e[i].off), *w = (const float*)st.vsc[row];
                    report(" | depth %.1f zwrite %u fog %d", w[0] * f[0] + w[1] * f[1] + w[2] * f[2] + w[3], st.rs[14],
                           !rhw && !d->nofog && !st.rs[52] && main_scene(&st));
                }
                break;
            }
        report("\n");
    }
    if (!p) return;
#ifdef USM_DEBUG
    static int skip = -1;
    if (skip < 0) skip = getenv("VPC_SKIP") ? atoi(getenv("VPC_SKIP")) : 0;
    if (p->id == skip) return;  /* debug: leave one program's draws out */
#endif
    GC(GC_PROG, p->prog, 0, 0, 0, glUseProgram(p->prog));
    float v4[4];
    if (p->vc >= 0) uni_vc(p, (const float (*)[4])st.vsc);
    for (int i = 0; i < p->nvc; i++) uni(p, p->vcr[i], p->vcl[i], 1, (const float*)st.vsc[p->vcr[i]]);
    if (p->pc >= 0) uni(p, U_PC, p->pc, 8, (const float*)st.psc);
    if (p->fix >= 0) {
        float vw = rhw ? (float)g_bw : (float)st.viewport[2], vh = rhw ? (float)g_bh : (float)st.viewport[3];
        v4[0] = 1.f / vw, v4[1] = -1.f / vh, v4[2] = 2.f / g_bw, v4[3] = 2.f / g_bh;
        uni(p, U_FIX, p->fix, 1, v4);
    }
    if (p->m >= 0) {
        float wv[16], wvp[16];
        mat4(st.transform[256], st.transform[2], wv);
        mat4(wv, st.transform[3], wvp);
        uni(p, U_M, p->m, 4, wvp);
    }
    if (p->flip >= 0) v4[0] = g_flip, v4[1] = v4[2] = v4[3] = 0, uni(p, U_FLIP, p->flip, 1, v4);
    if (p->mat >= 0) uni(p, U_MAT, p->mat, 1, (const float*)st.material);
    if (p->tf >= 0) rgba(st.rs[60], v4), uni(p, U_TF, p->tf, 1, v4);
    if (p->aref >= 0) v4[0] = (float)(st.rs[24] & 255), v4[1] = v4[2] = v4[3] = 0, uni(p, U_AREF, p->aref, 1, v4);
    if (p->fog >= 0) {  /* the 3D world view only; to the game's own fog color (D3DRS_FOGCOLOR, the sky's light blue in
                           free roam; a fixed blue-grey looked like grey slabs), black for an additive pass */
        float far = far_dist();
        fog_cfg_load();
        int on = !rhw && far > 0 && !d->nofog && !st.rs[52] && main_scene(&st);
        float fs = far * g_fog_start;
        v4[0] = fs, v4[1] = far > fs ? 1.f / (far - fs) : 0, v4[2] = on;
        /* w: an opaque fogged draw (no blend, no alpha test) may skip its texture work where the fog has fully taken it */
        v4[3] = on && g_fog_skip && !st.rs[27] && !st.rs[15] ? 1.f : 0.f;
        uni(p, U_FOG, p->fog, 1, v4);
        int add = st.rs[27] && st.rs[20] == 2;
        if (st.rs[34] && g_fog_smooth && g_fc_init && on) memcpy(v4, g_fc, sizeof g_fc);
        else if (st.rs[34]) rgba(st.rs[34], v4);
        else v4[0] = 0.42f, v4[1] = 0.47f, v4[2] = 0.54f;
        if (add) v4[0] = v4[1] = v4[2] = 0;
        v4[3] = g_fog_curve;  /* the shader's fall-off: 1 eased, 0 straight */
        uni(p, U_FOGC, p->fogc, 1, v4);
    }
    DT(2);
    g_draw_3d = !rhw;
    bind_textures();
    DT(3);
    if (d->icon) {  /* unit 0 is active after bind_textures */
        glBindTexture(GL_TEXTURE_2D, g_glyphs);
        g_gc[GC_TEX][4] = 0;
    }
    apply_state(rhw ? 1 + hud : 0);
    if (k.flags >> 3) gc_reset();  /* debug modes: raw state below */
    if (k.flags >> 3 == 1) glDisable(GL_DEPTH_TEST), glDisable(GL_BLEND), glDisable(GL_STENCIL_TEST), glColorMask(1, 1, 1, 1);
    else if (k.flags >> 3) glDisable(GL_BLEND), glColorMask(1, 1, 1, 1);
    static uint32_t timed;  /* the report's vitaGL time: every 8th draw is timed (a clock read costs) */
    DT(4);
    uint64_t t = ++timed & 7 ? 0 : now_us();
    if (d->idx >= 0) {
        if (d->client) {
            GC(GC_IB, g_client_ibo, 0, 0, 0, glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_client_ibo));
            glDrawElements(mode, count, d->idx32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, (const void*)(uintptr_t)d->iofs);
        } else {
            const void* ip = (const void*)(uintptr_t)d->idx;
            uint32_t ib = res(st.ib)->gl;
            GC(GC_IB, ib, 0, 0, 0, glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib));
            glDrawElements(mode, count, d->idx32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, ip);
        }
    } else
        glDrawArrays(mode, 0, count);
    if (t) g_glcall_us += 8 * (now_us() - t);
}

static void free_(Res* r) {
    if (r->fbo == g_fb && g_fb) glBindFramebuffer(GL_FRAMEBUFFER, g_fb = 0);  /* GL reuses the name: g_fb must not */
    if (r->fbo) glDeleteFramebuffers(1, &r->fbo);
    if (r->rb) glDeleteRenderbuffers(1, &r->rb);  /* comic cutscenes make a new target nearly every frame */
    if (r->gl) r->size ? glDeleteBuffers(1, &r->gl) : glDeleteTextures(1, &r->gl);
    g_tex_live -= r->gl_bytes, r->gl_bytes = 0;
    r->fbo = r->rb = r->gl = r->uploaded = 0;
    memset(r->tp, 0, sizeof r->tp);
}

/* ---- the game thread: recording ----
   Commands go into one of two buffers; Present hands the full one to the render thread and the game goes on filling
   the other, so the game builds frame N while core 1 draws frame N-1. Anything the game may change right after the
   call (dynamic vertices, indices, rects, texture data) is copied into the command; resources are freed in order
   (C_FREE), so the render thread never sees freed memory. */
enum { C_INIT, C_PATCH, C_CLEAR, C_UPLOAD, C_BUFFER, C_DRAW, C_FREE, C_PRESENT };
typedef struct {
    uint32_t type, size;  /* size: of the payload that follows, 8-aligned */
} CmdHead;

typedef struct {
    Res* r;
    uint32_t level;
    uint32_t pad;
} CmdUpload;

typedef struct {
    Res* b;
    GLenum target;
    uint32_t pad;
} CmdBuffer;

typedef struct {
    uint8_t* p;
    uint32_t n, cap;
    uint32_t idle;  /* hand-overs in a row this buffer did not need more than 8 MB */
} Arena;
static Arena g_ar[2];
static int g_cur;  /* the buffer the game thread fills */
static Arena* g_job;  /* handed to the render thread */
/* the handoff, on POSIX semaphores: done = 1 while the render thread is idle, job wakes it */
static sem_t g_sem_done, g_sem_job;
static pthread_t g_render;
static int g_render_started = 0;
static D3DState g_sent;  /* what the render thread's copy holds, as of the last command recorded */
static uint32_t g_rl_frame;  /* frames presented (early cull, below) */
uint32_t g_cmd_by[8];  /* command bytes recorded per type since the last report (d3d9_null.c) */
static uint32_t g_far_n, g_drawn_n, g_deep_n;  /* draws left out / recorded / left out with 25% to spare, ever */
#define FLUSH_AT (6u << 20)  /* hand a buffer over early past this, so long loads don't pile up uploads */

/* for the stall watchdog: what each thread is doing */
static volatile int g_rcmd = -1;                  /* command the render thread is running, -1 idle */
static volatile uint32_t g_jobs, g_presents, g_in_flush;

/* The client geometry of a buffer of commands (the game's own quads, text, particles, skinned meshes: whatever it passes by
   pointer) goes to the GPU in ONE vertex buffer and ONE index buffer per hand-over, instead of two glBufferData calls per
   draw. Each of those re-allocated storage in the driver (Mali does it by renaming the buffer; hundreds per frame in a busy
   scene) and the vertices were copied twice: the whole command went to the vertex buffer, indices included. Only the
   vertex bytes (no DrawCmd header, no indices) go in the first, only the indices in the second. */
static int client_span(const DrawCmd* d, uint32_t cmd_size, uint32_t* vs, uint32_t* ve, uint32_t* ib) {
    GLenum mode;
    int count = count_of(d->prim, d->n, &mode);
    uint32_t s = ~0u;
    for (int i = 0; i < 16; i++)
        if (d->data[i] && d->data[i] < s) s = d->data[i];
    uint32_t e = d->idx >= 0 && s != ~0u && (uint32_t)d->idx > s ? (uint32_t)d->idx : cmd_size;
    if (s == ~0u || e <= s || e > cmd_size) *vs = *ve = 0;
    else *vs = s, *ve = e;
    *ib = d->idx >= 0 && count > 0 ? (uint32_t)count * (d->idx32 ? 4u : 2u) : 0;
    return count;
}
static void pack_client(Arena* a) {
    uint32_t vt = 0, it = 0;
    for (uint32_t o = 0; o < a->n;) {
        CmdHead* h = (CmdHead*)(a->p + o);
        o += sizeof *h + h->size;
        if (h->type != C_DRAW) continue;
        DrawCmd* d = (DrawCmd*)(h + 1);
        if (!d->client) continue;
        uint32_t vs, ve, ib;
        client_span(d, h->size, &vs, &ve, &ib);
        uint32_t vo = (vt + 15u) & ~15u, io = (it + 15u) & ~15u;
        d->vbias = (int32_t)vo - (int32_t)vs, d->iofs = io;
        vt = vo + (ve - vs), it = io + ib;
    }
    if (!vt && !it) return;
    if (!g_client_vbo) glGenBuffers(1, &g_client_vbo);
    if (!g_client_ibo) glGenBuffers(1, &g_client_ibo);
    for (int pass = 0; pass < 2; pass++) {  /* 0: the vertex buffer, 1: the index buffer */
        GLenum tgt = pass ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
        uint32_t tot = pass ? it : vt;
        if (!tot) continue;
        glBindBuffer(tgt, pass ? g_client_ibo : g_client_vbo);
        glBufferData(tgt, tot, NULL, GL_STREAM_DRAW);  /* orphan: the GPU may still read last frame's */
        uint8_t* dst = (uint8_t*)glMapBufferRange(tgt, 0, tot, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
        uint8_t* tmp = NULL;
        if (!dst && !(dst = tmp = malloc(tot))) continue;
        for (uint32_t o = 0; o < a->n;) {
            CmdHead* h = (CmdHead*)(a->p + o);
            o += sizeof *h + h->size;
            if (h->type != C_DRAW) continue;
            const DrawCmd* d = (const DrawCmd*)(h + 1);
            if (!d->client) continue;
            uint32_t vs, ve, ib;
            client_span(d, h->size, &vs, &ve, &ib);
            if (pass == 0 && ve > vs) memcpy(dst + (uint32_t)(d->vbias + (int32_t)vs), (const uint8_t*)d + vs, ve - vs);
            if (pass == 1 && ib) memcpy(dst + d->iofs, (const uint8_t*)d + d->idx, ib);
        }
        if (tmp) glBufferData(tgt, tot, tmp, GL_STREAM_DRAW), free(tmp);
        else glUnmapBuffer(tgt);
    }
    gc_reset();  /* the buffer bindings above are not in the state cache */
}

__attribute__((hot)) static void run(Arena* a) {
    int packed = 0;  /* the very first buffer is packed after its C_INIT: there is no GL context before it */
    if (s_context != EGL_NO_CONTEXT) pack_client(a), packed = 1;
    for (uint32_t o = 0; o < a->n;) {
        CmdHead* h = (CmdHead*)(a->p + o);
        uint8_t* q = (uint8_t*)(h + 1);
        o += sizeof *h + h->size;
        g_rcmd = (int)h->type;
        switch (h->type) {
        case C_INIT:
            init_(((uint32_t*)q)[0], ((uint32_t*)q)[1]);
            if (!packed && s_context != EGL_NO_CONTEXT) pack_client(a), packed = 1;
            break;
        case C_PATCH: memcpy((uint8_t*)&g_rst + ((uint32_t*)q)[0], q + 8, ((uint32_t*)q)[1]), g_gc_state = 0; break;
        case C_CLEAR: {
            uint32_t* c = (uint32_t*)q;
            float z;
            memcpy(&z, &c[3], 4);
            clear_(c[0], c[5] ? (const int32_t*)(c + 6) : NULL, c[1], c[2], z, c[4]);
            break;
        }
        case C_UPLOAD: {
            const CmdUpload* u = (const CmdUpload*)q;
            if (u->pad) upload_mod_(u->r, (int)u->pad - 1);  /* pad = Texmod replacement index + 1 */
            else upload_(u->r, u->level, (const uint8_t*)(u + 1));
            break;
        }
        case C_BUFFER: {
            const CmdBuffer* cb = (const CmdBuffer*)q;
            buffer_(cb->b, cb->target, (const uint8_t*)(cb + 1));
            break;
        }
        case C_DRAW: draw_((const DrawCmd*)q, h->size); break;
        case C_FREE: free_(*(Res**)q); break;
        case C_PRESENT: present_(); break;
        }
        if (h->type != C_DRAW && h->type != C_PATCH) gc_reset();  /* those used raw GL */
    }
    g_rcmd = -1;
}
/* logs when 4 s pass without a Present: whether the game thread waits on the render thread or the other way round */
static void* watchdog(void* arg) {
    (void)arg;
    uint32_t last = 0, quiet = 0;
    for (;;) {
        svcSleepThread(1000000000ull);
        /* Check if in-game quit flag was set by game menu */
        if (rc_guest && LD8(0x95c178) != 0) {
            vlog("watchdog: detected in-game quit flag set (0x95c178=1) -> exiting cleanly\n");
            options_menu_cleanup();
            svcExitProcess();
        }
        if (g_presents != last) { last = g_presents, quiet = 0; continue; }
        if (++quiet >= 3) {
            if (rc_guest && LD8(0x95c178) != 0) {
                vlog("watchdog: quit detected with stalled render -> exiting cleanly\n");
                options_menu_cleanup();
                svcExitProcess();
            }
            if (quiet == 4 || quiet % 10 == 0)
                vlog("gl: no Present for %u s: %u frames, %u buffers handed over, game thread %s, render thread on command %d\n",
                     quiet, g_presents, g_jobs, g_in_flush ? "waiting for it" : "running", g_rcmd);
        }
    }
    return NULL;
}
extern void usm_prefer_big_cores(const char* who);  /* cpu_affinity.c */
static void* render_main(void* arg) {
    (void)arg;
    usm_prefer_big_cores("render");
    g_render_tid = gettid();
    for (;;) {
        sem_wait(&g_sem_job);
        uint64_t t = now_us();
        run(g_job);
        g_render_us += now_us() - t;
        sem_post(&g_sem_done);
    }
    return NULL;
}
/* hand the filled buffer over once the render thread is done with the other one */
static void flush(void) {
    uint64_t t = now_us();
    g_in_flush = 1;
    sem_wait(&g_sem_done);
    g_in_flush = 0, g_jobs++;
    g_job = &g_ar[g_cur];
    sem_post(&g_sem_job);
    g_cur ^= 1;
    Arena* a = &g_ar[g_cur];
    /* a big buffer was given back after every big upload, then grown again by doubling (copies, fresh pages) on the next
       one: in the city, where textures stream in all the time, that was a hitch every few frames. Kept now until ~10 s
       pass without needing it (or past 64 MB) */
    a->idle = a->n > (8u << 20) ? 0 : a->idle + 1;
    a->n = 0;
    if (a->cap > (8u << 20) && (a->idle > 300 || a->cap > (64u << 20)))
        g_cmd_bytes -= a->cap, free(a->p), a->p = NULL, a->cap = 0, a->idle = 0;
    g_swap_us += now_us() - t;
}
static uint64_t g_recorder;  /* the thread that called gl_init: the buffers have no lock, a second writer corrupts them */
/* the render pipeline (native.c) hands the D3D calls between threads, one at a time */
void gl_set_recorder(void) { g_recorder = (uint64_t)(uintptr_t)pthread_self(); }
static void* push(uint32_t type, uint32_t size) {
    static int warned;
    /* checked on a buffer's first command only: a syscall on every one cost the worker per draw */
    if (!g_ar[g_cur].n && (uint64_t)(uintptr_t)pthread_self() != g_recorder && !warned++)
        vlog("gl: command %u recorded from thread %p, not %p\n", type, (void*)pthread_self(), (void*)(uintptr_t)g_recorder);
    size = (size + 7) & ~7u;
    Arena* a = &g_ar[g_cur];
    if (a->n && a->n + size > FLUSH_AT) flush(), a = &g_ar[g_cur];
    uint32_t need = a->n + (uint32_t)sizeof(CmdHead) + size;
    if (need > a->cap) {
        uint32_t cap = a->cap ? a->cap : 1u << 20;
        while (cap < need) cap *= 2;
        uint8_t* p = realloc(a->p, cap);
        if (!p) { void vcrash(const char*, ...); vcrash("gl: out of memory for commands (%u bytes)\n", cap); abort(); }
        g_cmd_bytes += cap - a->cap, a->p = p, a->cap = cap;
    }
    CmdHead* h = (CmdHead*)(a->p + a->n);
    h->type = type, h->size = size;
    g_cmd_by[type & 7] += size + sizeof *h;
    a->n = need;
    return h + 1;
}

/* send the parts of the game's state the renderer reads that changed. The D3D setters mark 64-byte chunks (g_st_dirty):
   only those are visited, through the bitmap, compared 16 bytes at a time (a matrix straddles two chunks, a render state
   is one word), and a run of changed slices becomes one patch. Walking every chunk of every range was 8 us a draw, the
   worker's biggest single cost. A chunk at a range's edge may carry neighbours along: harmless, g_rst is just a copy */
static void send_patch(uint32_t a, uint32_t b) {
    const uint8_t* m = (const uint8_t*)g_main;
    uint32_t* q = push(C_PATCH, 8 + b - a);
    q[0] = a, q[1] = b - a;
    memcpy(q + 2, m + a, b - a);
    memcpy((uint8_t*)&g_sent + a, m + a, b - a);
}
static void patch_state(void) {
    static const struct { uint32_t off, len; } R[] = {
        {offsetof(D3DState, rs), sizeof g_sent.rs},
        {offsetof(D3DState, tss), 4 * sizeof g_sent.tss[0]},
        {offsetof(D3DState, ss), 4 * sizeof g_sent.ss[0]},
        {offsetof(D3DState, tex), offsetof(D3DState, material) + sizeof g_sent.material - offsetof(D3DState, tex)},
        {offsetof(D3DState, vsc), 96 * sizeof g_sent.vsc[0]},
        {offsetof(D3DState, psc), 8 * sizeof g_sent.psc[0]},
        {offsetof(D3DState, transform[2]), 2 * sizeof g_sent.transform[0]},
        {offsetof(D3DState, transform[256]), sizeof g_sent.transform[0]},
    };
    enum { NW = sizeof g_st_dirty / sizeof *g_st_dirty };
    static uint32_t want[NW];  /* the chunks of R */
    static int ready;
    if (!ready) {
        ready = 1;
        for (unsigned i = 0; i < sizeof R / sizeof *R; i++)
            for (uint32_t c = R[i].off / 64; c * 64 < R[i].off + R[i].len; c++) want[c >> 5] |= 1u << (c & 31);
    }
    const uint32_t* m = (const uint32_t*)g_main;
    const uint32_t* s0 = (const uint32_t*)&g_sent;
    uint32_t ra = 0, rb = 0;  /* the open run [ra, rb), empty when equal */
    for (uint32_t w = 0; w < NW; w++) {
        uint32_t bits = g_st_dirty[w] & want[w];
        g_st_dirty[w] = 0;
        for (; bits; bits &= bits - 1) {
            uint32_t o = (w * 32 + (uint32_t)__builtin_ctz(bits)) * 16;  /* in words */
            for (uint32_t e = o + 16; o < e; o += 4) {
                const uint32_t *x = m + o, *y = s0 + o;
                if (x[0] == y[0] && x[1] == y[1] && x[2] == y[2] && x[3] == y[3]) continue;
                if (ra < rb && o * 4 == rb) rb += 16;
                else {
                    if (ra < rb) send_patch(ra, rb);
                    ra = o * 4, rb = ra + 16;
                }
            }
        }
    }
    if (ra < rb) send_patch(ra, rb);
#ifdef USM_VPC
    const uint8_t *m8 = (const uint8_t*)g_main, *s8 = (const uint8_t*)&g_sent;
    /* self-check: a write the setters did not mark leaves g_sent behind; name it once, and send it anyway */
    for (unsigned i = 0; i < sizeof R / sizeof *R; i++)
        for (uint32_t o = R[i].off, end = o + R[i].len; o < end; o += 4)
            if (memcmp(m8 + o, s8 + o, 4)) {
                static int told;
                if (!told++) vlog("gl: state at offset %u changed without being marked dirty\n", o);
                send_patch(o, o + 4);
            }
#endif
}

void gl_init(uint32_t bw, uint32_t bh) {
    if (!g_render_started) {
        g_render_started = 1;
        g_recorder = (uint64_t)(uintptr_t)pthread_self();
        sem_init(&g_sem_done, 0, 1);
        sem_init(&g_sem_job, 0, 0);
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 8 << 20);
        int rc = pthread_create(&g_render, &attr, render_main, NULL);
        pthread_attr_destroy(&attr);
        if (rc != 0) vlog("gl: render thread not created (%d)\n", rc);
        pthread_t w;
        if (log_on()) pthread_create(&w, NULL, watchdog, NULL), pthread_detach(w);
    }
    uint32_t* q = push(C_INIT, 8);
    q[0] = bw, q[1] = bh;
}
/* The log, for frame spikes (an explosion took 1,000 draws to 3,500): what drew them, by target, view size and shaders */
static struct { uint32_t rt, w, h, vs, ps, draws, tris; } g_sp[64];
static uint32_t g_spn, g_sp_total;
static void spike_note(const D3DState* m, uint32_t n) {
    uint32_t i, rt = m->rt[0];
    g_sp_total++;
    for (i = 0; i < g_spn; i++)
        if (g_sp[i].rt == rt && g_sp[i].vs == m->vs && g_sp[i].ps == m->ps && g_sp[i].w == m->viewport[2] && g_sp[i].h == m->viewport[3]) break;
    if (i == g_spn) {
        if (g_spn == 64) return;
        g_spn++, g_sp[i].rt = rt, g_sp[i].vs = m->vs, g_sp[i].ps = m->ps, g_sp[i].w = m->viewport[2], g_sp[i].h = m->viewport[3];
        g_sp[i].draws = g_sp[i].tris = 0;
    }
    g_sp[i].draws++, g_sp[i].tris += n;
}
static void spike_check(void) {
    static float avg;
    static uint32_t quiet;
    if (quiet) quiet--;
    if (g_sp_total > 1500 && g_sp_total > avg * 1.8f && avg > 0 && !quiet) {
        quiet = 60;
        vlog("spike: %u draws (usual %.0f), by target:\n", g_sp_total, avg);
        for (int k = 0; k < 6; k++) {
            uint32_t b = ~0u, most = 0;
            for (uint32_t i = 0; i < g_spn; i++)
                if (g_sp[i].draws > most) most = g_sp[i].draws, b = i;
            if (b == ~0u) break;
            vlog("  %u draws %u tris: target %x %ux%u vs %x ps %x\n", g_sp[b].draws, g_sp[b].tris, g_sp[b].rt, g_sp[b].w, g_sp[b].h, g_sp[b].vs, g_sp[b].ps);
            g_sp[b].draws = 0;
        }
    }
    avg = avg ? avg * 0.9f + g_sp_total * 0.1f : g_sp_total;
    g_spn = g_sp_total = 0;
}
void gl_present(void) {
    g_rl_frame++;
    gl_warm_step(2500);
    if (log_on()) spike_check();
    int was = g_world_fog;
    g_map_load = g_map_seen, g_map_seen = 0;
    /* the map (game fog off) and cutscenes get none. A frame with few world draws (looking at the sky or a wall) does not switch
       the fog off at once: it flipped the fog, the clear colour and the sky back and forth. No draws at all (the comic-panel
       cutscenes) or the game's fog off switch it off at once */
    static int few;
    int want = g_main->rs[28] && !g_cutscene;
    if (!want || g_world_draws == 0) g_world_fog = few = 0;
    else if (g_world_draws >= 24) g_world_fog = 1, few = 0;
    else if (was && ++few > 12) g_world_fog = few = 0;  /* a dozen frames of few draws in a row: really not the world view */
    else if (!was) g_world_fog = few = 0;
    if (g_world_fog != was) {
        static int said;
        if (said++ < 300) vlog("fog: world fog %d (game fog %u, world draws %u, cutscene %d)\n", g_world_fog, g_main->rs[28], g_world_draws, g_cutscene);
    }
    if (g_world_fog && !was) g_world_back++;  /* the early cull forgets what it skipped before (gl_rl_before) */
    g_world_draws = 0;
    push(C_PRESENT, 0);
    flush();
    g_presents++;
}
void gl_clear(uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) {
    patch_state();
    if (count > 64) count = 64;
    uint32_t nr = rects ? count : 0;
    uint32_t* q = push(C_CLEAR, 24 + 16 * nr);
    q[0] = count, q[1] = flags, q[2] = color, q[4] = stencil, q[5] = nr;
    memcpy(&q[3], &z, 4);
    if (nr) memcpy(q + 6, H(rects), 16 * nr);
}
/* Texture size cap (PS2-like; <save>/texture_max.txt, default 0 = full size, 256 = the Vita's cap): a texture the game gives
   smaller levels for (world textures; not single-level UI art, fonts, render targets or dynamic ones) goes up from
   the first level that fits, and that level becomes GL level 0. 4-16x less texture memory and GPU bandwidth for big
   ones. DXT textures also go through upload_dxt_small. */
static void texmax_load(void) {
    if (g_texmax >= 0) return;
    g_texmax = options_get_tex_cap();  /* the menu's "Texture quality" (full size by default); texture_max.txt overrides it */
    FILE* f = fopen(USM_DIR "texture_max.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &g_texmax) != 1 || g_texmax < 0) g_texmax = options_get_tex_cap();
        fclose(f);
    }
    if (getenv("VPC_TEXMAX")) g_texmax = atoi(getenv("VPC_TEXMAX"));  /* vpc tests */
    vlog("gl: textures %s (texture_max.txt; 0 = full size, 256 = the Vita's cap, DXT ones at half that)\n",
         g_texmax ? "capped" : "full size");
}
static uint32_t base_of(const Res* r) {
    texmax_load();
    if (!g_texmax || r->cube || r->usage & 0x601 || r->levels <= 1) return 0;
    uint32_t b = 0;
    while (b + 1 < r->levels && b < 15 && ((r->w >> b) > (uint32_t)g_texmax || (r->h >> b) > (uint32_t)g_texmax)) b++;
    if (dxt_mips(r))
        for (int i = 1; i < dxt_skip() && b + 1 < r->levels && (r->w >> (b + 1)) >= 8 && (r->h >> (b + 1)) >= 8; i++) b++;
    return b;
}
static void upload_level(Res* r, uint32_t b) {
    uint32_t w = r->w >> b, h = r->h >> b;
    uint64_t t = now_us();
    uint32_t n = pitch_of(r->fmt, w ? w : 1) * rows_of(r->fmt, h ? h : 1);
    r->base = b;
    CmdUpload* u = (CmdUpload*)push(C_UPLOAD, (uint32_t)sizeof(CmdUpload) + n);
    u->r = r;
    u->level = b;
    u->pad = 0;
    memcpy((uint8_t*)(u + 1), r->bits[b], n);
    r->sent = 1;
    g_uploads++, g_upload_us += now_us() - t;
}
/* Texmod replacement: the first time a texture is drawn (Texmod hashes after the game filled it), hash its level 0 and look it
   up in the packs; a hit sends the replacement after the original upload, and the game's later writes to it are ignored. */
static int g_tm_on = -1;
static void texmod_probe(Res* r) {
    if (g_tm_on < 0) {
        texmod_init(USM_DIR "texmod/", USM_DIR "texmod_dump.txt");
        g_tm_on = texmod_active();
    }
    if (!g_tm_on || r->cube || (r->usage & 0x601)) { r->tmstate = 1; return; }
    if (!r->bits[0]) {
        if (r->sent || r->dropped) r->tmstate = 1;  /* never hashable */
        return;
    }
    uint32_t avail = pitch_of(r->fmt, r->w) * rows_of(r->fmt, r->h);
    uint32_t hs = texmod_hash(r->bits[0], r->fmt, r->w, r->h, avail);
    if (texmod_dumping()) texmod_dump(hs, r->fmt, r->w, r->h, r->bits[0], avail);
    int idx = texmod_find(hs);
    if (idx < 0) { r->tmstate = 1; return; }
    r->tmstate = 2, r->tmidx = (uint32_t)idx;
    CmdUpload* u = (CmdUpload*)push(C_UPLOAD, (uint32_t)sizeof(CmdUpload));
    u->r = r, u->level = 0, u->pad = (uint32_t)idx + 1;
    r->sent = 1, r->base = 0;
}
static void upload_mip(Res* r, uint32_t lv) {  /* a level below the base: r->base stays as it is */
    uint32_t w = r->w >> lv, h = r->h >> lv;
    uint32_t n = pitch_of(r->fmt, w ? w : 1) * rows_of(r->fmt, h ? h : 1);
    CmdUpload* u = (CmdUpload*)push(C_UPLOAD, (uint32_t)sizeof(CmdUpload) + n);
    u->r = r, u->level = lv, u->pad = 0;
    memcpy((uint8_t*)(u + 1), r->bits[lv], n);
}
void gl_upload(Res* r, uint32_t level) {
    if (r->cube || level >= 16 || !r->bits[level] || r->tmstate == 2) return;
    uint32_t b = base_of(r);
    if (level == b) upload_level(r, level);
    else if (level > b && r->sent && r->base == b && is_dxt(r->fmt) && !(r->usage & 0x601)) {
        upload_mip(r, level);  /* the render thread keeps it only under a native base, in order */
    }
}
void gl_free(Res* r) { *(Res**)push(C_FREE, sizeof(Res*)) = r; }
uint32_t gl_mem_free_mb(int ram) {
    (void)ram;
    long pages = sysconf(_SC_AVPHYS_PAGES), psz = sysconf(_SC_PAGESIZE);
    if (pages > 0 && psz > 0) return (uint32_t)(((uint64_t)pages * (uint64_t)psz) >> 20);
    return 3100;
}

static void send_buffer(Res* b, GLenum target) {
    if (b->sent) return;
    CmdBuffer* cb = (CmdBuffer*)push(C_BUFFER, (uint32_t)sizeof(CmdBuffer) + b->size);
    cb->b = b;
    cb->target = target;
    cb->pad = 0;
    memcpy((uint8_t*)(cb + 1), b->bits[0], b->size);
    b->sent = 1, g_buf_uploads++, g_buf_bytes += b->size;
}
static int is_static(Res* b) { return b && b->bits[0] && !(b->usage & 0x200); }

/* ---- draw distance: an indexed draw from static buffers (the city, props) whose bounding sphere lies wholly beyond
   far_dist() is not recorded. Depth is the shader's own clip w row (cg_wrow); spheres are cached per mesh range ---- */
extern uint32_t g_culled;  /* d3d9_null.c: the report */
static int vs_wrow(uint32_t vs) {
    static uint32_t key[512];
    static int16_t row[512];
    for (uint32_t i = (vs >> 4) & 511, n = 0; n < 512; i = (i + 1) & 511, n++) {
        if (key[i] == vs) return row[i];
        if (!key[i]) return key[i] = vs, row[i] = (int16_t)cg_wrow(obj_copy(vs, NULL));
    }
    return -1;
}
/* v9: the shader's clip x and y rows too (cg_posrows), for the frustum test below; 0 = this shader is not tested */
static int vs_rows(uint32_t vs, int wrow, int* xr, int* yr) {
    static uint32_t key[512];
    static int16_t X[512], Y[512];
    for (uint32_t i = (vs >> 4) & 511, n = 0; n < 512; i = (i + 1) & 511, n++) {
        if (!key[i]) {
            int r[3];
            key[i] = vs, X[i] = Y[i] = -1;
            if (cg_posrows(obj_copy(vs, NULL), r) && r[2] == wrow && r[0] < 253 && r[1] < 253) X[i] = (int16_t)r[0], Y[i] = (int16_t)r[1];
        }
        if (key[i] == vs) return *xr = X[i], *yr = Y[i], X[i] >= 0;
    }
    return 0;
}
/* frustum_cull.txt (1 default, 0 off): with Enable Culling on, a static depth-writing mesh wholly outside the view frustum
   is not drawn. small_cull.txt (pixels, default 1; 0 off): nor one whose whole bounding sphere covers under that radius. */
static int g_cull_frustum = 1;
static float g_cull_small = 1.f;
static void cull_cfg(void) {
    static int done;
    if (done) return;
    done = 1;
    FILE* f = fopen(USM_DIR "frustum_cull.txt", "r");
    if (f) {
        int v;
        if (fscanf(f, "%d", &v) == 1) g_cull_frustum = v != 0;
        fclose(f);
    }
    if ((f = fopen(USM_DIR "small_cull.txt", "r"))) {
        float v;
        if (fscanf(f, "%f", &v) == 1 && v >= 0.f && v <= 16.f) g_cull_small = v;
        fclose(f);
    }
    vlog("gl: frustum cull %d, speck cull %.1f px (frustum_cull.txt, small_cull.txt; with Enable Culling)\n", g_cull_frustum, g_cull_small);
}
typedef struct { const void* vb; uint32_t at, idx, count, gen; float c[3], r; } Sphere;  /* gen: vb + ib content versions */
static Sphere g_sph[16384];
/* the pause map zoomed out draws the city as unit boxes, one draw each, alternating two programs: up to 9,000 draws a frame,
   which showed huge garbage triangles at 4 fps on the Vita. Meshes outside the view are always left out; past 2,500 draws
   offered (g_map_load) so are those smaller than map_lod.txt pixels on screen. 0 = off. Cutscenes draw the same far
   boxes (fog is off): every spike in a 2 min log, up to 4,000 draws, 2,600 of them for 17k triangles, so sooner and 1.5x */
static float map_px(void) {
    static float px = -1;
    if (px < 0) {
        px = 4;
        FILE* f = fopen(USM_DIR "map_lod.txt", "r");
        if (f) {
            if (fscanf(f, "%f", &px) != 1 || px < 0) px = 4;
            fclose(f);
        }
        if (getenv("VPC_MAP_LOD")) px = (float)atof(getenv("VPC_MAP_LOD"));  /* vpc tests */
        vlog("gl: map detail %.1f px (map_lod.txt; 0 = off)\n", px);
    }
    return px;
}
static int map_view(const D3DState* m) { return !g_world_fog && (!m->rs[28] || g_cutscene) && main_view(m) && map_px() > 0; }
/* 1: wholly beyond the draw distance; 2: the camera is inside it and it reaches past the distance (the sky dome: no fog) */
static int too_far(const D3DState* m, const Elem* e, int ne, Res* ib, const void* idx, int idx32, int count, int32_t base) {
    float far = far_dist();
    int map = map_view(m);
    if (map && !cull_enabled()) { g_map_seen++; return 0; }   /* the map draws everything, too */
    /* Culling off: a depth-writing draw can only come out 0 (drawn) or 2, and 2 only matters without depth writes (nofog is
       set for those alone), so skip the sphere lookup, which was ~1.5 ms of recording per frame for nothing */
    if (!cull_enabled() && m->rs[14]) return 0;
    /* draws without depth writes are never left out: the sky's pieces lie past any distance, and culling them left
       holes showing the dark clear color (the grey slabs over the skyline) */
    if (!m->vs || !idx || !ib || (!map && (far <= 0 || !main_scene(m)))) return 0;
    int row = vs_wrow(m->vs), pe = -1;
    if (row < (map ? 3 : 0) || row > 252) return 0;
    for (int i = 0; i < ne; i++)
        if (e[i].usage == 0 && e[i].index == 0 && e[i].type == 2) pe = i;  /* float3 position */
    if (pe < 0) return 0;
    uint32_t s = e[pe].stream & 15, str = m->vbstride[s];
    Res* vb = m->vb[s] ? res(m->vb[s]) : NULL;
    if (!vb || !vb->bits[0] || !str || !is_static(vb)) return 0;  /* dynamic ones change every frame */
    uint32_t at = m->vboff[s] + (uint32_t)base * str + e[pe].off, io = (uint32_t)((const uint8_t*)idx - (uint8_t*)ib->bits[0]);
    uint32_t gen = vb->gen * 31u + ib->gen;  /* a reloaded city chunk reuses buffers: a stale sphere hid buildings */
    uint32_t h = ((uintptr_t)vb >> 4) * 2654435761u ^ at * 40503u ^ io * 9973u ^ (uint32_t)count;
    /* 4-way sets: direct-mapped, two meshes on one slot pushed each other out every frame and walked all their indices */
    Sphere *set = &g_sph[(h & 4095) * 4], *sp = NULL;
    for (int w = 0; w < 4 && !sp; w++)
        if (set[w].vb == vb && set[w].at == at && set[w].idx == io && set[w].count == (uint32_t)count && set[w].gen == gen) sp = &set[w];
    if (!sp) {
        static uint32_t rr;
        sp = &set[rr++ & 3];
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (int i = 0; i < count; i++) {
            uint32_t v = idx32 ? ((const uint32_t*)idx)[i] : ((const uint16_t*)idx)[i];
            uint64_t o = (uint64_t)at + (uint64_t)v * str;
            if (o + 12 > vb->size) return 0;  /* indices past the buffer: leave it to the GPU */
            const float* q = (const float*)((const uint8_t*)vb->bits[0] + o);
            for (int k = 0; k < 3; k++) lo[k] = q[k] < lo[k] ? q[k] : lo[k], hi[k] = q[k] > hi[k] ? q[k] : hi[k];
        }
        sp->vb = vb, sp->at = at, sp->idx = io, sp->count = (uint32_t)count, sp->gen = gen;
        for (int k = 0; k < 3; k++) sp->c[k] = (lo[k] + hi[k]) * 0.5f;
        sp->r = sqrtf((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2])) * 0.5f;
    }
    float w[4];
    memcpy(w, m->vsc[row], 16);
    float d = w[0] * sp->c[0] + w[1] * sp->c[1] + w[2] * sp->c[2] + w[3], r = sp->r * sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    if (map) {
        g_map_seen++;
        float x[4], y[4], thr = g_cutscene ? 1200 : 2500, load = (float)g_map_load / thr;
        float px = load < 1 ? 0 : map_px() * (g_cutscene ? 1.5f : 1) * (load < 4 ? load : 4);  /* the more boxes, the coarser */
        memcpy(x, m->vsc[row - 3], 16), memcpy(y, m->vsc[row - 2], 16);
        float cx = x[0] * sp->c[0] + x[1] * sp->c[1] + x[2] * sp->c[2] + x[3], rx = sp->r * sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        float cy = y[0] * sp->c[0] + y[1] * sp->c[1] + y[2] * sp->c[2] + y[3], ry = sp->r * sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
        static uint32_t bad;  /* garbage matrices at record time separate a CPU side fault from a GPU side one (the map's coloured shards) */
        if ((!(fabsf(cx) < 1e8f) || !(fabsf(cy) < 1e8f) || !(fabsf(d) < 1e8f)) && !(bad++ & 255))
            vlog("map: bad matrix %u: x %g %g %g %g w %g %g %g %g\n", bad, x[0], x[1], x[2], x[3], w[0], w[1], w[2], w[3]);
        if (d + r <= 0 || fabsf(cx) - rx > d + r || fabsf(cy) - ry > d + r) return 1;
        return d > r && rx / d * m->viewport[2] < 2 * px && ry / d * m->viewport[3] < 2 * px;
    }
    /* v9: culling on, a depth-writing draw that is not stencil-tested (those stay: shadows, masks): outside the frustum, or a
       speck. The sphere is the mesh's bounds grown by 15% + 2 m (vertex shaders move trees, flags, water a little). Not
       counted as "deep": the early skip of whole render-list entries (gl_rl_after) must not take it, the camera can turn. */
    if (m->rs[14] && !m->rs[52] && cull_enabled()) {
        int xr, yr;
        cull_cfg();
        if ((g_cull_frustum || g_cull_small > 0.f) && vs_rows(m->vs, row, &xr, &yr)) {
            float x[4], y[4];
            memcpy(x, m->vsc[xr], 16), memcpy(y, m->vsc[yr], 16);
            float cx = x[0] * sp->c[0] + x[1] * sp->c[1] + x[2] * sp->c[2] + x[3], cy = y[0] * sp->c[0] + y[1] * sp->c[1] + y[2] * sp->c[2] + y[3];
            float nx = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]), ny = sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
            float nw = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            float mr = sp->r * 1.15f + 2.f;
            if (fabsf(cx) < 1e8f && fabsf(cy) < 1e8f && fabsf(d) < 1e8f && nx < 1e4f && ny < 1e4f && nw < 1e4f) {
                float rw = mr * nw;
                if (g_cull_frustum && (d + rw <= 0 || fabsf(cx) - mr * nx > d + rw || fabsf(cy) - mr * ny > d + rw)) return 1;
                if (g_cull_small > 0.f && d > rw) {  /* half the sphere's width and height in pixels */
                    float px = sp->r * nx / d * 0.5f * (float)m->viewport[2], py = sp->r * ny / d * 0.5f * (float)m->viewport[3];
                    if (px < g_cull_small && py < g_cull_small) return 1;
                }
            }
        }
    }
    if (d - r > far * 1.5f) g_deep_n++;  /* early cull: far enough that a turn of the camera within its 2 frames can't show it */
    /* 1 (left out) only with culling on; 2 (the no-fog sky) is not a cull and stays */
    /* no depth writes: never left out (the sky's pieces lie past any distance). A big mesh around the camera drawn so is the sky
       dome: no fog (2). Judged by its size, not by the draw distance: at Max the dome was smaller than the distance, so it was
       fogged and the sky turned fog-blue. <save>/sky_fog.txt holding 1 brings the old behaviour back */
    if (!m->rs[14]) {
        static int old = -1;
        if (old < 0) {
            old = 0;
            FILE* f = fopen(USM_DIR "sky_fog.txt", "r");
            if (f) {
                if (fscanf(f, "%d", &old) != 1) old = 0;
                fclose(f);
            }
        }
        return !old && d - r < 0 && r > 150.f ? 2 : 0;
    }
    /* Left out only when the fog has fully taken it, with a little margin past its end so the third-person camera's orbit
       (it moves view depth by metres when it turns) cannot flip a mesh sitting on the edge, and only if the draw is fogged
       at all: stencil-tested draws get no fog (see the fog uniform in draw_), so they stay. */
    return d - r > far ? (cull_enabled() && !m->rs[52] && d - r > far * 1.05f + 3.f ? 1 : 0) : d - r < 0 && r > far ? 2 : 0;
}

/* ---- early cull: the render lists (77e190 / 77e220) call one draw callback per entry, ecx = the entry. An entry whose
   draws were all beyond the draw distance the last time is skipped whole for the next 3 frames (its game code, D3D
   state calls and draws), then runs again to check: the same decision as too_far, made before the work. Keyed by the
   callback and the entry's words 3..5 (for 4169e0: instance, mesh, material), not by the entry, which lives in the
   per-frame arena. Main scene only. Off: <save>/early_cull.txt containing 0 ---- */
extern uint32_t g_early;  /* d3d9_null.c: the report */
typedef struct { uint32_t fn, w[3], frame; } Skip;
static Skip g_skip[4096];
static int early_on(void) {
    static int on = -1;
    if (on < 0) {
        on = 1;
        FILE* f = fopen(USM_DIR "early_cull.txt", "r");
        if (f) {
            if (fscanf(f, "%d", &on) != 1) on = 1;
            fclose(f);
        }
        if (getenv("VPC_EARLY")) on = atoi(getenv("VPC_EARLY"));  /* vpc tests */
        vlog("gl: early cull %s (early_cull.txt)\n", on ? "on" : "off");
    }
    return on;
}
static Skip* skip_slot(uint32_t entry, uint32_t fn, uint32_t* w) {
    for (int i = 0; i < 3; i++) w[i] = LD32(entry + 12 + 4 * i);
    return &g_skip[((fn >> 4) * 2654435761u ^ w[0] * 40503u ^ w[1] * 9973u ^ w[2] * 31u) >> 20];
}
/* rt_vita.c rc_call, around an entry's callback: 1 = skip it; else *mark is handed to gl_rl_after (0: not watched) */
int gl_rl_before(uint32_t entry, uint32_t fn, uint32_t* mark) {
    *mark = 0;
    if (!cull_enabled() || !early_on() || far_dist() <= 0 || !main_scene(g_main)) return 0;
    /* Not on every static buffer write: streaming writes nearly every frame, which kept this table empty (44 skips in a
       2 min log). A stale entry can't hide anything for long: hits don't renew it, it expires after 3 frames */
    static uint32_t back;
    if (back != g_world_back) back = g_world_back, memset(g_skip, 0, sizeof g_skip);
    uint32_t w[3];
    Skip* k = skip_slot(entry, fn, w);
    int hit = k->fn == fn && !memcmp(k->w, w, 12) && g_rl_frame - k->frame < 3;
    if (hit && early_on() != 2) return g_early++, 1;
    *mark = 1 + hit;  /* 2: check mode (early_cull.txt = 2) runs it anyway, to count skips that would have drawn */
    mark[1] = g_far_n, mark[2] = g_drawn_n, mark[3] = g_deep_n;
    return 0;
}
void gl_rl_after(uint32_t entry, uint32_t fn, const uint32_t* mark) {
    if (!mark[0]) return;
    if (mark[0] == 2) {
        static uint32_t n, bad;
        bad += g_drawn_n != mark[2], n++;
        if (!(n & 1023)) vlog("gl: early cull check: %u of %u skips would have drawn\n", bad, n);
    }
    uint32_t w[3];
    Skip* k = skip_slot(entry, fn, w);
    if (g_far_n != mark[1] && g_drawn_n == mark[2] && g_deep_n - mark[3] == g_far_n - mark[1]) k->fn = fn, memcpy(k->w, w, 12), k->frame = g_rl_frame;
    else if (k->fn == fn && !memcmp(k->w, w, 12)) k->fn = 0;
}

/* Button icons in text: native.c f_7791a0 points 6 font glyphs at texture coordinates u 1000+k..1001+k (k = icon slot,
   outside any real glyph). The text renderer draws each glyph as its own quad, so a client draw whose first texcoord
   is there gets the icon atlas instead: u to the slot's place in the atlas, v back to 0..1, the vertex colour white
   (keeping alpha), so the icon keeps its own colours whatever the text colour. */
static int icon_quad(const Elem* e, int ne, uint8_t* q, const DrawCmd* d, uint32_t nv) {
    const Elem *tc = NULL, *col = NULL;
    for (int i = 0; i < ne; i++) {
        if (e[i].usage == 5 && e[i].index == 0 && e[i].type == 1) tc = &e[i];
        if (e[i].usage == 10 && e[i].index == 0 && e[i].type == 4) col = &e[i];
    }
    if (!tc || !d->data[tc->stream] || nv > 6) return 0;
#define TC(v) ((float*)(q + d->data[tc->stream] + (v) * d->stride[tc->stream] + tc->off))
    float umin = 1e9f;  /* every corner at u 1000+k or 1001+k, v -1000 or -999 (repeating textures, e.g. the minimap's,
                           reach u 16 and more, so the old marker there caught them) */
    for (uint32_t v = 0; v < nv; v++) {
        float u = TC(v)[0], w = TC(v)[1];
        if (!(u > 999.5f && u < 1009.5f && w > -1000.5f && w < -998.5f)) return 0;
        if (u < umin) umin = u;
    }
    int slot = (int)(umin + 0.5f) - 1000;
    if (slot < 0 || slot > 7) return 0;
    for (uint32_t v = 0; v < nv; v++) {
        float* t = TC(v);
        t[0] = (slot + (t[0] - umin > 0.5f)) * (1.f / 8), t[1] = t[1] + 1000 > 0.5f;
        if (col && d->data[col->stream]) {
            uint8_t* c = q + d->data[col->stream] + v * d->stride[col->stream] + col->off;
            c[0] = c[1] = c[2] = 0xff;
        }
    }
#undef TC
    return 1;
}

uint64_t g_rt[4];  /* gl_draw's sections, the report; every 8th draw, counted 8 times */
#define RT(i) do { if (t0) { uint64_t n_ = now_us(); g_rt[i] += 8 * (n_ - t0); t0 = n_; } } while (0)
void gl_draw(uint32_t prim, uint32_t n, const uint8_t* up, uint32_t up_stride, const void* idx, int idx32, int32_t base,
             uint32_t minv, uint32_t numv) {
    GLenum mode;
    int count = count_of(prim, n, &mode);
    if (!count) return;
    /* "record" in the report: every 8th draw is timed and counts 8 times (two clock syscalls per draw cost the worker) */
    static uint32_t timed;
    uint64_t t = ++timed & 7 ? 0 : now_us(), t0 = t;
    patch_state();
    RT(0);
    if (log_on()) spike_note(g_main, n);
    /* 3D comic panels draw their world in the full view too, clipped by stencil masks or a panel scissor: not world */
    const int32_t* sc = (const int32_t*)g_main->scissor;
    if (g_main->rs[28] && g_main->rs[14] && g_main->vs && !g_main->rs[52] && main_view(g_main) &&
        (!g_main->rs[174] || (sc[0] <= 0 && sc[1] <= 0 && sc[2] >= (int32_t)g_main->viewport[2] && sc[3] >= (int32_t)g_main->viewport[3])))
        g_world_draws++;
    static struct { uint32_t decl, fvf, gen, used; int ne; Elem e[32]; } lay;  /* recording: one thread at a time */
    const D3DState* m = g_main;
    if (g_gc_off || lay.decl != m->decl || lay.fvf != m->fvf || lay.gen != g_layout_gen) {
        lay.decl = m->decl, lay.fvf = m->fvf, lay.gen = g_layout_gen, lay.used = 0, lay.ne = elems_of(m, lay.e);
        for (int i = 0; i < lay.ne; i++) lay.used |= 1u << (lay.e[i].stream & 15);
    }
    const Elem* e = lay.e;
    int ne = lay.ne;
    uint32_t used = lay.used;
    Res* ib = idx && !up && m->ib ? res(m->ib) : NULL;
    uint32_t isz = idx32 ? 4 : 2;
    int gpu = !up && (!idx || (is_static(ib) && (const uint8_t*)idx >= (uint8_t*)ib->bits[0] &&
                                (const uint8_t*)idx + count * isz <= (uint8_t*)ib->bits[0] + ib->size));
    for (uint32_t s = 0; s < 16; s++)
        if (used >> s & 1 && !is_static(m->vb[s] ? res(m->vb[s]) : NULL)) gpu = 0;
    int far = gpu ? too_far(m, e, ne, ib, idx, idx32, count, base) : 0;
    RT(1);
    if (far == 1) {
        g_culled++, g_far_n++;
        if (t) g_draw_us += 8 * (now_us() - t);
        return;
    }
    { extern uint32_t g_tris; g_tris += n; }
    if (gpu) {
        for (uint32_t s = 0; s < 16; s++)
            if (used >> s & 1) send_buffer(res(m->vb[s]), GL_ARRAY_BUFFER);
        if (ib) send_buffer(ib, GL_ELEMENT_ARRAY_BUFFER);
        DrawCmd* d = push(C_DRAW, sizeof *d);
        memset(d, 0, sizeof *d);
        d->prim = prim, d->n = n, d->base = (uint32_t)base, d->idx32 = (uint8_t)idx32;
        /* no fog for the sky only: a mesh around the camera reaching past the distance, drawn without depth writes. The
           far city skyline (same shape, depth writes on) and far windows/decals (no depth writes) are fogged: left
           out, they stood out as grey/brown slabs */
        d->nofog = far == 2 && !m->rs[14];
        d->idx = idx ? (int32_t)((const uint8_t*)idx - (uint8_t*)ib->bits[0]) : -1;
    } else {
        /* the vertices used: an indexed draw's from its indices (MinIndex/NumVertices are hints drivers ignore, and
           games get them wrong), others run from the first one */
        uint32_t lo = 0, nv = (uint32_t)count;
        if (idx) {
            uint32_t hi = 0;
            lo = ~0u;
            for (int i = 0; i < count; i++) {
                uint32_t v = idx32 ? ((const uint32_t*)idx)[i] : ((const uint16_t*)idx)[i];
                if (v < lo) lo = v;
                if (v > hi) hi = v;
            }
            nv = hi - lo + 1;
        }
        (void)minv, (void)numv;
        uint32_t first = (uint32_t)base + lo;
        if (nv > 65536 * 4) nv = 65536 * 4;
        uint32_t size = sizeof(DrawCmd), off[16] = {0}, str[16] = {0};
        const uint8_t* src[16] = {0};
        uint32_t avail[16] = {0};
        for (uint32_t s = 0; s < 16; s++) {
            if (!(used >> s & 1)) continue;
            if (up && s == 0) src[s] = up, str[s] = up_stride, avail[s] = ~0u;
            else {
                Res* vb = m->vb[s] ? res(m->vb[s]) : NULL;
                if (!vb || !vb->bits[0]) continue;
                str[s] = m->vbstride[s], src[s] = (const uint8_t*)vb->bits[0] + m->vboff[s];
                avail[s] = vb->size > m->vboff[s] ? vb->size - m->vboff[s] : 0;
            }
            uint64_t from = (uint64_t)first * str[s];  /* avail: what the buffer has from there, the rest reads as 0 */
            uint64_t len = (uint64_t)nv * str[s], ok = from >= avail[s] ? 0 : avail[s] - from < len ? avail[s] - from : len;
            avail[s] = (uint32_t)ok;
            off[s] = size, size += ((uint32_t)len + 7) & ~7u;
        }
        uint32_t ioff = size;
        if (idx) size += count * isz;
        DrawCmd* d = push(C_DRAW, size);
        memset(d, 0, sizeof *d);
        d->prim = prim, d->n = n, d->client = 1, d->idx32 = (uint8_t)idx32, d->idx = idx ? (int32_t)ioff : -1;
        uint8_t* q = (uint8_t*)d;
        for (uint32_t s = 0; s < 16; s++) {
            if (!src[s]) continue;
            memcpy(q + off[s], src[s] + (uint64_t)first * str[s], avail[s]);
            memset(q + off[s] + avail[s], 0, nv * str[s] - avail[s]);
            d->data[s] = off[s], d->stride[s] = str[s];
            g_client_bytes += avail[s];
        }
        if (idx) {  /* rebased to the first vertex copied */
            if (idx32)
                for (int i = 0; i < count; i++) ((uint32_t*)(q + ioff))[i] = ((const uint32_t*)idx)[i] - lo;
            else
                for (int i = 0; i < count; i++) ((uint16_t*)(q + ioff))[i] = (uint16_t)(((const uint16_t*)idx)[i] - lo);
        }
        d->icon = icon_quad(e, ne, q, d, nv);
        g_client_draws++;
    }
    RT(2);
    /* a managed texture drawn with is on the GPU: our copy only doubles its memory */
    for (int i = 0; i < 4; i++) {
        Res* r = m->tex[i] ? res(m->tex[i]) : NULL;
        if (r && !r->tmstate && g_tm_on) texmod_probe(r);
        if (r && !r->sent && !r->cube && r->bits[0] && !(r->usage & 1))  /* its capped level never came: full size */
            upload_level(r, 0);
        if (r && r->sent && !r->dropped && !r->cube && r->pool == 1 && !(r->usage & 0x201)) res_drop_bits(r);
    }
    RT(3);
    g_draws++, g_drawn_n++;
    if (t) g_draw_us += 8 * (now_us() - t);
}
