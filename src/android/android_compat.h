/* Android compatibility layer for the shared Switch-port sources.
 *
 * The files in src/android are the Switch port's files, adapted. Rather than rewrite every call site, this header is
 * force-included (-include) into each of them and supplies:
 *   - the few libnx names they use (types, pad input, timers, sleep, exit), backed by Android;
 *   - the guest heap: every host block the translated code can see must lie within 2 GB above rc_guest, because a
 *     guest pointer is a 32-bit offset from it (G()/H() in usm_switch.h). Bionic's malloc returns arbitrary 64-bit
 *     addresses, so malloc & co. are redirected to an arena allocator (android_heap.c) inside one reserved range;
 *   - the Switch's "save:/" and "romfs:/" pseudo-devices: file calls are redirected to usm_* wrappers that map them
 *     onto the app's real directories (android_platform.c).
 */
#pragma once
#ifdef __ANDROID__

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>

/* ---- libnx basics ---- */
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef uint32_t Result;
#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc) ((rc) != 0)
#ifndef BIT
#define BIT(n) (1ULL << (n))
#endif

/* ---- time and sleep ---- */
static inline uint64_t usm_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#define armGetSystemTick() usm_now_ns()
#define armTicksToNs(t) (t)
static inline void svcSleepThread(int64_t ns) {
    if (ns <= 0) { sched_yield(); return; }
    struct timespec ts = {(time_t)(ns / 1000000000ll), (long)(ns % 1000000000ll)};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

/* the Switch's "exit the process"; flushes nothing itself (callers did), tells the Activity to finish */
void usm_exit_process(void) __attribute__((noreturn));
#define svcExitProcess() usm_exit_process()
#define fsdevCommitDevice(dev) ((void)0)

/* ---- gamepad: the Switch's Npad bit layout, fed by the Java side (NativeBridge.setPad) ---- */
enum {
    HidNpadButton_A = 1 << 0, HidNpadButton_B = 1 << 1, HidNpadButton_X = 1 << 2, HidNpadButton_Y = 1 << 3,
    HidNpadButton_StickL = 1 << 4, HidNpadButton_StickR = 1 << 5,
    HidNpadButton_L = 1 << 6, HidNpadButton_R = 1 << 7, HidNpadButton_ZL = 1 << 8, HidNpadButton_ZR = 1 << 9,
    HidNpadButton_Plus = 1 << 10, HidNpadButton_Minus = 1 << 11,
    HidNpadButton_Left = 1 << 12, HidNpadButton_Up = 1 << 13, HidNpadButton_Right = 1 << 14, HidNpadButton_Down = 1 << 15,
    HidNpadButton_StickLLeft = 1 << 16, HidNpadButton_StickLUp = 1 << 17,
    HidNpadButton_StickLRight = 1 << 18, HidNpadButton_StickLDown = 1 << 19,
    HidNpadButton_StickRLeft = 1 << 20, HidNpadButton_StickRUp = 1 << 21,
    HidNpadButton_StickRRight = 1 << 22, HidNpadButton_StickRDown = 1 << 23
};
typedef struct { int32_t x, y; } HidAnalogStickState;  /* -32767..32767, y up (as libnx) */
typedef struct { uint64_t cur, prev; HidAnalogStickState l, r; } PadState;
void padUpdate(PadState* p);
static inline uint64_t padGetButtons(const PadState* p) { return p->cur; }
static inline uint64_t padGetButtonsDown(const PadState* p) { return p->cur & ~p->prev; }
static inline HidAnalogStickState padGetStickPos(const PadState* p, int i) { return i ? p->r : p->l; }

/* ---- directories (android_platform.c) ---- */
extern char g_game_dir[512];  /* where USM.exe and Data/ are: what the Switch port called romfs:/ */
extern char g_save_dir[512];  /* writable: saves, settings.ini, ...: save:/ */
extern int g_screen_w, g_screen_h;  /* size of the window's buffer (the Switch's fixed 1280x720) */

/* ---- guest heap (android_heap.c) ---- */
void* usm_malloc(size_t n);
void* usm_calloc(size_t n, size_t m);
void* usm_realloc(void* p, size_t n);
void usm_free(void* p);
void* usm_memalign(size_t align, size_t n);
size_t usm_usable_size(void* p);
char* usm_strdup(const char* s);
#undef malloc
#undef calloc
#undef realloc
#undef free
#undef memalign
#undef malloc_usable_size
#undef strdup
#define malloc usm_malloc
#define calloc usm_calloc
#define realloc usm_realloc
#define free usm_free
#define memalign usm_memalign
#define malloc_usable_size usm_usable_size
#define strdup usm_strdup

/* ---- "save:/", "romfs:/" and "sdmc:/switch/usm/" paths (android_platform.c) ---- */
FILE* usm_fopen(const char* path, const char* mode);
int usm_stat(const char* path, struct stat* st);
int usm_mkdir(const char* path, mode_t mode);
DIR* usm_opendir(const char* path);
int usm_remove(const char* path);
int usm_rename(const char* from, const char* to);
int usm_access(const char* path, int mode);
int usm_open(const char* path, int flags, ...);
int usm_unlink(const char* path);
#define fopen usm_fopen
#define stat(p, s) usm_stat((p), (s))
#define mkdir(p, m) usm_mkdir((p), (m))
#define opendir usm_opendir
#define remove usm_remove
#define rename usm_rename
#define access usm_access
#define open usm_open
#define unlink usm_unlink

#endif /* __ANDROID__ */
