/* Ultimate Spider-Man on Android: the platform layer.
   Replaces the Switch port's main.c (libnx services, romfs/save mounts, hid) with the NDK equivalents:
   JNI entry points, the guest arena, game/save directories, the window handed over by the Activity, and the gamepad
   state it forwards. The translated game then runs exactly as on the Switch (see load_exe / game_thread). */
#define RC_GUEST_WRITER
#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>

#include "android_heap.h"
#include "android_platform.h"
#include "usm_android.h"
#include "options_menu.h"

#define IMAGE_SIZE 0x5ea060u
#define LOG_TAG "USM"
#define ARENA_BYTES ((size_t)1280 << 20)  /* the guest heap: lazily committed address space, see android_heap.c */

char g_game_dir[512];
char g_save_dir[512];
int g_screen_w = 1280, g_screen_h = 720;

PadState pad;
static _Atomic uint64_t s_buttons;
static _Atomic int32_t s_axes[4];

static JavaVM* g_vm;
static jclass g_bridge;       /* global ref: com.usm.android.NativeBridge */
static jmethodID g_on_exit;   /* static void onNativeExit() */

/* ---------------------------------------------------------------------------------------------- logging */
extern int options_get_log(void);  /* options_menu.c: "Write session log.txt" */
/* log.txt: the lines logged before the options are loaded (GPU, EGL and depth buffer, ...) are kept in memory and written when
   the option turns out to be on (options_menu_init calls usm_log_options_ready) */
static char s_early[16384];
static size_t s_early_n;
static int s_opts_ready, s_lf_tried;
static FILE* s_lf;
static pthread_mutex_t s_log_mu = PTHREAD_MUTEX_INITIALIZER;
static void log_file_open(void) {  /* never under the lock: opening the file can log */
    if (s_lf_tried) return;
    s_lf_tried = 1;
    s_lf = fopen(USM_DIR "log.txt", "w");
}
void vlog(const char* fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "%s", line);
    if (s_opts_ready && options_get_log()) log_file_open();
    pthread_mutex_lock(&s_log_mu);
    if (!s_opts_ready) {
        size_t n = strlen(line);
        if (s_early_n + n < sizeof s_early) memcpy(s_early + s_early_n, line, n), s_early_n += n;
    } else if (s_lf) {
        fputs(line, s_lf);
        fflush(s_lf);  /* per line, so a crash keeps it */
    }
    pthread_mutex_unlock(&s_log_mu);
}
void usm_log_options_ready(void) {
    int on = options_get_log();
    if (on) log_file_open();
    pthread_mutex_lock(&s_log_mu);
    s_opts_ready = 1;
    if (on && s_lf && s_early_n) fwrite(s_early, 1, s_early_n, s_lf), fflush(s_lf);
    s_early_n = 0;
    pthread_mutex_unlock(&s_log_mu);
}
void vcrash(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    __android_log_vprint(ANDROID_LOG_ERROR, LOG_TAG, fmt, ap);
    va_end(ap);
}
void rc_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    __android_log_vprint(ANDROID_LOG_DEBUG, LOG_TAG, fmt, ap);
    va_end(ap);
}
int log_on(void) { return options_get_log(); }

/* ---------------------------------------------------------------------------------------------- paths */
/* "save:/x" -> <save dir>/x, "romfs:/x" -> <game dir>/x, "sdmc:/switch/usm/x" -> <save dir>/x; anything else as is */
static const char* map_dev(const char* p, char* buf, size_t n) {
    if (!p) return p;
    const char* dir = NULL;
    size_t skip = 0;
    if (!strncmp(p, "save:/", 6)) dir = g_save_dir, skip = 6;
    else if (!strncmp(p, "romfs:/", 7)) dir = g_game_dir, skip = 7;
    else if (!strncmp(p, "sdmc:/switch/usm/", 17)) dir = g_save_dir, skip = 17;
    else if (!strncmp(p, "sdmc:/switch/usm", 16) && !p[16]) dir = g_save_dir, skip = 16;
    if (!dir) return p;
    while (p[skip] == '/') skip++;
    if (p[skip]) snprintf(buf, n, "%s/%s", dir, p + skip);
    else snprintf(buf, n, "%s", dir);
    return buf;
}
#undef fopen
#undef stat
#undef mkdir
#undef opendir
#undef remove
#undef rename
#undef access
#undef open
#undef unlink
FILE* usm_fopen(const char* p, const char* m) { char b[1024]; return fopen(map_dev(p, b, sizeof b), m); }
int usm_stat(const char* p, struct stat* s) { char b[1024]; return stat(map_dev(p, b, sizeof b), s); }
int usm_mkdir(const char* p, mode_t m) { char b[1024]; return mkdir(map_dev(p, b, sizeof b), m); }
DIR* usm_opendir(const char* p) { char b[1024]; return opendir(map_dev(p, b, sizeof b)); }
int usm_remove(const char* p) { char b[1024]; return remove(map_dev(p, b, sizeof b)); }
int usm_unlink(const char* p) { char b[1024]; return unlink(map_dev(p, b, sizeof b)); }
int usm_access(const char* p, int m) { char b[1024]; return access(map_dev(p, b, sizeof b), m); }
int usm_rename(const char* a, const char* c) {
    char b1[1024], b2[1024];
    return rename(map_dev(a, b1, sizeof b1), map_dev(c, b2, sizeof b2));
}
int usm_open(const char* p, int flags, ...) {
    char b[1024];
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    return open(map_dev(p, b, sizeof b), flags, mode);
}

static void mkdirs(const char* path) {
    char b[1024];
    snprintf(b, sizeof b, "%s", path);
    for (char* q = b + 1; *q; q++)
        if (*q == '/') { *q = 0; mkdir(b, 0777); *q = '/'; }
    mkdir(b, 0777);
}

/* ---------------------------------------------------------------------------------------------- input */
void padUpdate(PadState* p) {
    p->prev = p->cur;
    p->cur = atomic_load_explicit(&s_buttons, memory_order_relaxed);
    p->l.x = atomic_load_explicit(&s_axes[0], memory_order_relaxed);
    p->l.y = atomic_load_explicit(&s_axes[1], memory_order_relaxed);
    p->r.x = atomic_load_explicit(&s_axes[2], memory_order_relaxed);
    p->r.y = atomic_load_explicit(&s_axes[3], memory_order_relaxed);
    /* libnx also reports a stick pushed past about half as direction buttons (HidNpadButton_StickL*): the options menu
       navigates with them, and nothing on the Java side sets those bits, so make them here (touch stick, gamepad stick) */
    const int T = 16000;
    if (p->l.x < -T) p->cur |= HidNpadButton_StickLLeft;
    if (p->l.x > T) p->cur |= HidNpadButton_StickLRight;
    if (p->l.y > T) p->cur |= HidNpadButton_StickLUp;
    if (p->l.y < -T) p->cur |= HidNpadButton_StickLDown;
    if (p->r.x < -T) p->cur |= HidNpadButton_StickRLeft;
    if (p->r.x > T) p->cur |= HidNpadButton_StickRRight;
    if (p->r.y > T) p->cur |= HidNpadButton_StickRUp;
    if (p->r.y < -T) p->cur |= HidNpadButton_StickRDown;
}

/* true while the in-game options menu is open: the touch overlay then shows a D-pad and menu buttons */
JNIEXPORT jboolean JNICALL Java_com_usm_android_NativeBridge_menuOpen(JNIEnv* env, jclass cls) {
    (void)env, (void)cls;
    return options_menu_is_open() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_usm_android_NativeBridge_setPad(JNIEnv* env, jclass cls, jlong buttons, jint lx, jint ly,
                                                                 jint rx, jint ry) {
    (void)env, (void)cls;
    atomic_store_explicit(&s_buttons, (uint64_t)buttons, memory_order_relaxed);
    atomic_store_explicit(&s_axes[0], lx, memory_order_relaxed);
    atomic_store_explicit(&s_axes[1], ly, memory_order_relaxed);
    atomic_store_explicit(&s_axes[2], rx, memory_order_relaxed);
    atomic_store_explicit(&s_axes[3], ry, memory_order_relaxed);
}

/* ---------------------------------------------------------------------------------------------- window */
static pthread_mutex_t g_win_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_win_cond = PTHREAD_COND_INITIALIZER;
static ANativeWindow* g_window;
static uint32_t g_win_gen;      /* changes whenever the window does */
static volatile int g_paused;   /* the Activity is not in the foreground */

JNIEXPORT void JNICALL Java_com_usm_android_NativeBridge_setSurface(JNIEnv* env, jclass cls, jobject surface) {
    (void)cls;
    ANativeWindow* w = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    pthread_mutex_lock(&g_win_lock);
    if (g_window) ANativeWindow_release(g_window);
    g_window = w;
    g_win_gen++;
    pthread_cond_broadcast(&g_win_cond);
    pthread_mutex_unlock(&g_win_lock);
}

JNIEXPORT void JNICALL Java_com_usm_android_NativeBridge_setPaused(JNIEnv* env, jclass cls, jboolean paused) {
    (void)env, (void)cls;
    g_paused = paused ? 1 : 0;
    pthread_mutex_lock(&g_win_lock);
    pthread_cond_broadcast(&g_win_cond);
    pthread_mutex_unlock(&g_win_lock);
}

int usm_android_paused(void) { return g_paused; }

/* the display's current refresh rate (GameActivity sends it at start and whenever it changes): gl.c locks the swap interval
   to it, so 30 FPS on a 60 Hz panel is every second vsync, exactly 33.3 ms, instead of a timer racing the vsync */
volatile float g_refresh_hz = 60.0f;
JNIEXPORT void JNICALL Java_com_usm_android_NativeBridge_setRefreshRate(JNIEnv* env, jclass cls, jfloat hz) {
    (void)env, (void)cls;
    if (hz >= 20.0f && hz <= 500.0f && hz != g_refresh_hz) {
        g_refresh_hz = hz;
        vlog("display: refresh rate %.2f Hz\n", hz);
    }
}

/* The current window and its generation. Blocks while there is none (the app is in the background: the game stands
   still until the Activity comes back, as the render thread is the one that waits). */
ANativeWindow* usm_android_wait_window(uint32_t* gen) {
    pthread_mutex_lock(&g_win_lock);
    while (!g_window) pthread_cond_wait(&g_win_cond, &g_win_lock);
    ANativeWindow* w = g_window;
    *gen = g_win_gen;
    pthread_mutex_unlock(&g_win_lock);
    return w;
}
/* non-blocking: 1 if the window has changed since *gen (then *gen and *out are updated; *out may be NULL) */
int usm_android_window_changed(uint32_t* gen, ANativeWindow** out) {
    pthread_mutex_lock(&g_win_lock);
    int changed = *gen != g_win_gen;
    if (changed) *gen = g_win_gen, *out = g_window;
    pthread_mutex_unlock(&g_win_lock);
    return changed;
}
/* blocks while the app is paused (no window, or the Activity asked to hold) */
void usm_android_wait_foreground(void) {
    pthread_mutex_lock(&g_win_lock);
    while (g_paused || !g_window) pthread_cond_wait(&g_win_cond, &g_win_lock);
    pthread_mutex_unlock(&g_win_lock);
}

/* ---------------------------------------------------------------------------------------------- exit */
void usm_exit_process(void) {
    JNIEnv* env = NULL;
    int attached = 0;
    if (g_vm && (*g_vm)->GetEnv(g_vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_vm)->AttachCurrentThread(g_vm, &env, NULL) == JNI_OK) attached = 1;
        else env = NULL;
    }
    if (env && g_bridge && g_on_exit) (*env)->CallStaticVoidMethod(env, g_bridge, g_on_exit);
    if (attached) (*g_vm)->DetachCurrentThread(g_vm);
    usleep(400 * 1000);  /* let the Activity finish; the process holds global state (restart = new process) */
    _exit(0);
}

/* Render scale: the SurfaceView's buffer follows the size the render thread draws at (SurfaceHolder.setFixedSize on the UI
   thread), so the compositor scales it to the view like the launcher's own resolution. Called from the render thread. */
void usm_android_set_buffer_size(int w, int h) {
    JNIEnv* env = NULL;
    int attached = 0;
    if (g_vm && (*g_vm)->GetEnv(g_vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_vm)->AttachCurrentThread(g_vm, &env, NULL) == JNI_OK) attached = 1;
        else env = NULL;
    }
    if (env && g_bridge) {
        jmethodID m = (*env)->GetStaticMethodID(env, g_bridge, "onBufferSize", "(II)V");
        if (m) (*env)->CallStaticVoidMethod(env, g_bridge, m, (jint)w, (jint)h);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    if (attached) (*g_vm)->DetachCurrentThread(g_vm);
}

void fatal(const char* msg) {
    vcrash("FATAL: %s\n", msg);
    JNIEnv* env = NULL;
    int attached = 0;
    if (g_vm && (*g_vm)->GetEnv(g_vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_vm)->AttachCurrentThread(g_vm, &env, NULL) == JNI_OK) attached = 1;
        else env = NULL;
    }
    if (env && g_bridge) {
        jmethodID m = (*env)->GetStaticMethodID(env, g_bridge, "onNativeFatal", "(Ljava/lang/String;)V");
        if (m) {
            jstring s = (*env)->NewStringUTF(env, msg);
            (*env)->CallStaticVoidMethod(env, g_bridge, m, s);
        }
    }
    if (attached) (*g_vm)->DetachCurrentThread(g_vm);
    for (;;) sleep(1);  /* the Activity shows the message and finishes; the process is then killed */
}

/* ---------------------------------------------------------------------------------------------- game loading */
static uint8_t* g_image;

static int pops_of(const char* dll, const char* name) {
    for (unsigned i = 0; i < g_nimports; i++)
        if (!strcasecmp(g_imports[i].dll, dll) && !strcmp(g_imports[i].name, name)) return g_imports[i].pops;
    return 0;
}

/* finds USM.exe whatever its case */
static FILE* open_exe(void) {
    char p[1024];
    static const char* names[] = {"USM.exe", "usm.exe", "USM.EXE", "Usm.exe"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        snprintf(p, sizeof p, "%s/%s", g_game_dir, names[i]);
        FILE* f = fopen(p, "rb");
        if (f) return f;
    }
    return NULL;
}

static uint32_t load_exe(void) {
    vlog("loading USM.exe from %s\n", g_game_dir);
    FILE* f = open_exe();
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* file = malloc(sz);
    if (!file || fread(file, 1, sz, f) != (size_t)sz) {
        if (file) free(file);
        fclose(f);
        return 0;
    }
    fclose(f);

    uint32_t pe = *(uint32_t*)(file + 0x3c);
    uint32_t base = *(uint32_t*)(file + pe + 24 + 28);
    rc_guest = g_image - base;
    uint8_t* image = g_image;
    memset(image, 0, IMAGE_SIZE);

    uint16_t nsec = *(uint16_t*)(file + pe + 6);
    uint16_t optsz = *(uint16_t*)(file + pe + 20);
    uint8_t* sec = file + pe + 24 + optsz;
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t vsz = *(uint32_t*)(sec + 8);
        uint32_t va = *(uint32_t*)(sec + 12);
        uint32_t raw = *(uint32_t*)(sec + 16);
        uint32_t off = *(uint32_t*)(sec + 20);
        memcpy(image + va, file + off, raw < vsz ? raw : vsz);
    }
    vlog("PE sections loaded, binding imports\n");

    unsigned bound = 0;
    uint32_t imp = *(uint32_t*)(file + pe + 24 + 104);
    for (uint8_t* d = image + imp; *(uint32_t*)(d + 12); d += 20) {
        const char* dll = (const char*)image + *(uint32_t*)(d + 12);
        uint32_t* names = (uint32_t*)(image + (*(uint32_t*)d ? *(uint32_t*)d : *(uint32_t*)(d + 16)));
        uint32_t* slots = (uint32_t*)(image + *(uint32_t*)(d + 16));
        for (; *names; names++, slots++, bound++) {
            char ord[16];
            const char* name = (const char*)image + *names + 2;
            if (*names & 0x80000000u) {
                snprintf(ord, sizeof ord, "#%u", *names & 0xffff);
                name = ord;
            }
            uint32_t var = crt_data_import(name);
            *slots = var ? var : shim_addr(dll, name, pops_of(dll, name));
        }
    }

    uint32_t entry = base + *(uint32_t*)(file + pe + 40);
    free(file);

    /* Gamepad default button table fix (same as the Switch port) */
    static const struct { uint32_t row, code; } padfix[] = {
        {0x88d888, 0x1a}, {0x88d8d0, 0x19}, {0x88d918, 0x0c}, {0x88d960, 0x0b},
        {0x88d9a8, 0x06}, {0x88d9f0, 0x05}, {0x88da38, 0x1d}
    };
    for (unsigned i = 0; i < sizeof padfix / sizeof *padfix; i++)
        *(uint32_t*)(image + padfix[i].row - base + 0x40) = (3u << 16) | padfix[i].code;

    /* Far object distance (FusionFix GRAPHICS.DrawDistance). The game draws the city no farther than
       min(setting, 167 m) and at "Max" the setting is 10000, so geometry past 167 m (tunnel sections, far buildings) is
       not built unless this is raised: that is the pop-in FusionFix removes, and it costs speed. <save>/drawdist.txt
       (the launcher's "Far object distance") picks how far, read once at start:
           1 = the game's own 167 m (default, nothing below is touched)
           2 = FusionFix, x2 (334 m)
           3 = balanced, x1.5 (250.5 m)
       Every distance the clamp uses is scaled by the same factor S: the compare constant (0x88a430), the region build radius
       squared (0x88a46c), the 140 m test (0x883474) and the two fade tables. The clamp's own 167.0f stores used to be
       immediates; tools/recomp/exe_patches.txt now makes both stores copy 0x88a430 instead, so this value alone sets the
       limit and the generated code must be rebuilt with that exe_patches.txt (see CHANGES-v13.md).
       Each patch checks the value it replaces, so another exe revision is left alone. */
    {
        int mode = 1;
        FILE* ddf = fopen(USM_DIR "drawdist.txt", "r");
        if (ddf) {
            if (fscanf(ddf, "%d", &mode) != 1) mode = 1;
            fclose(ddf);
        }
        const float S = mode == 2 ? 2.f : mode == 3 ? 1.5f : 1.f;
        if (S == 1.f) {
            vlog("far object distance: original (167 m, drawdist.txt = 1)\n");
        } else {
            static const struct { uint32_t addr; float from; } dd[] = {
                {0x88a430, 167.f},       /* the clamp's compare constant and, now, the value it clamps to (53cefc, 53d377) */
                {0x88a46c, 27889.f},   /* region build radius squared (167^2), 5470b8 */
                {0x883474, 140.f},       /* 4cb467: tests table[i] > 140; the linear table below is scaled, so is this */
            };
            const float* lin = (const float*)(image + 0x921e48 - base);
            const float* sq = (const float*)(image + 0x921e88 - base);
            int ok = lin[0] == 10.f && lin[10] == 100.f && sq[0] == 100.f && sq[10] == 10000.f;
            for (unsigned i = 0; i < sizeof dd / sizeof *dd && ok; i++)
                ok = *(const float*)(image + dd[i].addr - base) == dd[i].from;
            if (ok) {
                for (unsigned i = 0; i < sizeof dd / sizeof *dd; i++)
                    *(float*)(image + dd[i].addr - base) = dd[i].from * (dd[i].addr == 0x88a46c ? S * S : S);
                for (int i = 0; i < 15; i++) {  /* the last entry (unlimited) stays */
                    ((float*)(image + 0x921e48 - base))[i] *= S;
                    ((float*)(image + 0x921e88 - base))[i] *= S * S;
                }
                vlog("far object distance x%.2f (167 -> %.1f m, drawdist.txt = %d, fade tables scaled)\n", S, 167.f * S, mode);
            } else vlog("far object distance: the exe differs from the one this was written for, left as shipped\n");
        }
    }

    vlog("USM.exe loaded at %p (guest %06x), %u imports bound\n", (void*)image, base, bound);
    return entry;
}

typedef struct { uint32_t entry; int result; } GameThreadArgs;

extern void usm_prefer_big_cores(const char* who);  /* cpu_affinity.c */
static void* game_thread(void* raw) {
    GameThreadArgs* args = (GameThreadArgs*)raw;
    usm_prefer_big_cores("game");
    { extern volatile int g_game_tid; g_game_tid = gettid(); }  /* gl.c: performance hint session */
    vlog("game thread started; allocating a 4 MB guest stack\n");
    Ctx* c = ctx_new(4 * 1024 * 1024);
    (void)c;
    vlog("starting translated entry point at %06x\n", args->entry);
    guest_call(args->entry, 0, NULL);
    vlog("game loop exited cleanly\n");
    args->result = 0;
    void reg_flush(void);
    reg_flush();
    options_menu_cleanup();
    usm_exit_process();
    return NULL;
}

static void* boot_thread(void* unused) {
    (void)unused;
    mkdirs(g_save_dir);
    char p[1024];
    static const char* sub[] = {"Activision", "Activision/Ultimate Spider-Man", "Activision/Ultimate Spider-Man/Save",
                                "Activision/Ultimate Spider-Man/Screenshot", "shadercache"};
    for (unsigned i = 0; i < sizeof sub / sizeof *sub; i++) {
        snprintf(p, sizeof p, "%s/%s", g_save_dir, sub[i]);
        mkdir(p, 0777);
    }

    void* base = NULL;
    if (!usm_heap_init(ARENA_BYTES, &base)) fatal("Out of memory: cannot reserve the game heap.");
    vlog("guest heap: %zu MB at %p\n", usm_heap_size() >> 20, base);

    /* the image is the first block, so every later block sits above rc_guest (see android_compat.h) */
    g_image = memalign(0x10000, IMAGE_SIZE);
    if (!g_image) fatal("Out of memory for the guest image.");

    uint32_t entry = load_exe();
    if (!entry) fatal("Cannot load USM.exe: it must be the original Ultimate Spider-Man (PC) executable.");

    static GameThreadArgs args;
    args.entry = entry;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16 * 1024 * 1024);
    pthread_t t;
    if (pthread_create(&t, &attr, game_thread, &args) != 0) fatal("Cannot start the game thread.");
    pthread_attr_destroy(&attr);
    return NULL;
}

/* NativeBridge.start(gameDir, saveDir, width, height): once per process (a second call is ignored) */
JNIEXPORT void JNICALL Java_com_usm_android_NativeBridge_start(JNIEnv* env, jclass cls, jstring gameDir, jstring saveDir,
                                                                jint w, jint h) {
    static int started;
    if (started) return;
    started = 1;
    (void)cls;
    const char* g = (*env)->GetStringUTFChars(env, gameDir, NULL);
    const char* s = (*env)->GetStringUTFChars(env, saveDir, NULL);
    snprintf(g_game_dir, sizeof g_game_dir, "%s", g);
    snprintf(g_save_dir, sizeof g_save_dir, "%s", s);
    (*env)->ReleaseStringUTFChars(env, gameDir, g);
    (*env)->ReleaseStringUTFChars(env, saveDir, s);
    if (w > 0 && h > 0) g_screen_w = w, g_screen_h = h;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1 * 1024 * 1024);
    pthread_t t;
    pthread_create(&t, &attr, boot_thread, NULL);
    pthread_attr_destroy(&attr);
}

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)reserved;
    g_vm = vm;
    JNIEnv* env;
    if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass c = (*env)->FindClass(env, "com/usm/android/NativeBridge");
    if (c) {
        g_bridge = (*env)->NewGlobalRef(env, c);
        g_on_exit = (*env)->GetStaticMethodID(env, g_bridge, "onNativeExit", "()V");
    }
    return JNI_VERSION_1_6;
}
