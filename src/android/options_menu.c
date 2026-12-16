/* In-game Options Menu for Ultimate Spider-Man on Android.
   Accessible by pressing Minus (-) in-game. Provides granular controls over graphics,
   controls, performance, QoL, system, and debug settings. */
#include <math.h>
#include "options_menu.h"
#include <glad/glad.h>
#include "android_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu_font.h"
#include "usm_android.h"

static int g_open = 0;
static int g_tab = 0;
static int g_row = 0;

extern int cull_enabled(void);   /* gl.c: culling.txt, switchable while the game runs */
extern void cull_set(int on);
#define CULL_ROW 5               /* s_perf_rows[]: "Enable Culling" */
#define ANIM_ROW 6               /* s_perf_rows[]: "Distant characters" (native.c anim_half.txt) */
#define SMOKE_ROW 7              /* s_perf_rows[]: "Smoke & fire detail" (native.c smoke.txt) */
extern float anim_half_get(void);
extern void anim_half_set(float metres);
extern int smoke_get(void);
extern void smoke_set(int step);
static const float kAnimM[4] = {0.f, 8.f, 12.f, 20.f};  /* the row's choices, metres; 0 = full rate everywhere */
static int s_anim_last = 1, s_smoke_last = 2;            /* the choices the files were last set to (or read as) */

enum { TAB_GRAPHICS, TAB_CONTROLS, TAB_PERF, TAB_QOL, TAB_SYSTEM, TAB_DEBUG, NUM_TABS };
static const char* kTabNames[NUM_TABS] = {
    "Graphics", "Controls", "Performance", "QoL", "System", "Debug"
};

typedef struct {
    const char* name;
    int cur;
    int num_opts;
    const char* opts[8];
    const char* help;
} MenuRow;

static MenuRow s_graphics_rows[] = {
    {"View distance", 5, 6, {"80 m", "100 m", "120 m (Vita)", "150 m", "200 m", "Max (Far City) (Default)"}, "City view distance before fog"},
    {"Far city fog", 1, 2, {"Off", "On"}, "Show distance fog over Manhattan"},
    {"Texture quality", 0, 4, {"Full (Default)", "High (1024)", "Medium (512)", "Low (256)"}, "Restart needed. Smaller textures: less memory and bandwidth on a mid-range GPU"},
    {"Render scale", 0, 6, {"100% (Default)", "90%", "80%", "70%", "60%", "50%"}, "Live: the GPU draws this share of the launcher's Internal resolution per side (50% = a quarter of the pixels). The screen scales it up"},
    {"Anti-Aliasing (FXAA)", 0, 4, {"Off", "Low (Light)", "Medium (Smooth)", "High (Ultra Smooth)"}, "Removes pixelated edges and jaggies from character and city"},
    {"Rescaling / Sharpening", 0, 4, {"Bilinear", "Bicubic Sharp", "FSR 1.0 (EASU+RCAS)", "FSR Ultra Sharp"}, "Adaptive contrast sharpening & image reconstruction"},
    {"Anisotropic filtering", 2, 5, {"Off", "2x", "4x (Default)", "8x", "16x"}, "Sharper roads and walls seen at an angle"},
    {"GPU capabilities", 0, 2, {"Safe (Vita profile)", "High Quality (Untested)"}, "Restart needed. Shader 2.0 paths: effects the port cannot translate yet are skipped"},
    {"Detailed shadows", 0, 2, {"Off", "On"}, "Restart needed. The game's own detailed-shadows option (untested)"},
    {"Chrome reflections", 0, 2, {"Off", "On"}, "Restart needed. The game's shiny reflection pass (untested)"}
};

static MenuRow s_controls_rows[] = {
    {"Camera Invert X", 0, 2, {"Normal", "Inverted"}, "Horizontal camera rotation"},
    {"Camera Invert Y", 0, 2, {"Normal", "Inverted"}, "Vertical camera pitch"},
    {"Stick Sensitivity", 2, 5, {"0.5x", "0.75x", "1.0x (Normal)", "1.25x", "1.5x"}, "Look stick sensitivity"},
    {"Vibration / Rumble", 1, 2, {"Off", "On"}, "HD Rumble feedback on hits & web swing"},
    {"Swap A/B buttons", 0, 2, {"Off (B: Jump, A: Action)", "On (A: Jump, B: Action)"}, "Swap A and B button functions"},
    {"--- Controller Map ---", 0, 1, {"[ Xbox Layout ]"}, "Read-only gamepad button mapping reference"},
    {"Button 1 (A/B)", 0, 1, {"Jump (Xbox A)"}, "Standard jump, release web swing, menu confirm"},
    {"Button 2 (B/A)", 0, 1, {"Wall Crawl / Web (Xbox B)"}, "Stick to walls, wall crawl, sprint, menu cancel"},
    {"Button 3 (Y)", 0, 1, {"Punch / Light (Xbox X)"}, "Punch, light attack combos"},
    {"Button 4 (X)", 0, 1, {"Kick / Heavy (Xbox Y)"}, "Kick, heavy attack combos"},
    {"Button 5 (L / ZL)", 0, 1, {"Web Zip (LB / LT)"}, "Quick web zip forward"},
    {"Button 6 (R / ZR)", 0, 1, {"Web Swing (RB / RT)"}, "Web swing, shoot web"},
    {"Button 8 (Plus)", 0, 1, {"Pause Game (Start)"}, "Pause menu and in-game options"},
    {"Button 9 (LS Click)", 0, 1, {"Open Map (Back)"}, "In-game city map overview (Left Stick click)"},
    {"Button 10 (RS Click)", 0, 1, {"Center Camera (R3)"}, "Reset camera behind Spider-Man (Right Stick click)"},
    {"Minus (-)", 0, 1, {"Options Overlay"}, "Toggle this settings overlay menu (exclusive)"}
};

static MenuRow s_perf_rows[] = {
    {"Frame rate cap", 4, 5, {"20 FPS", "30 FPS (Stock)", "40 FPS (Boost)", "60 FPS (Interpolated)", "60 FPS (Native)"}, "Interpolated = 30 real + 30 blended frames. Native = game logic and rendering at 60 (needs a fast CPU/GPU)"},
    {"Frame Generation", 0, 2, {"Off", "On (+10 FPS Boost to 40)"}, "Synthesize 10 intermediate frames per sec to reach 40 FPS without blur"},
    {"Display sync (VSync)", 1, 2, {"Off", "On (Double-buffered)"}, "Synchronize frame presentation"},
    {"FPS Counter", 0, 2, {"Hidden", "Visible"}, "On-screen frame rate overlay"},
    {"Pedestrian & Traffic", 4, 5, {"None", "Very Low", "Medium (Vita)", "High", "Full (PC) (Default)"}, "City traffic and pedestrians density"},
    {"Enable Culling", 0, 2, {"Off (Default)", "On"}, "Skips draws the fog has hidden, the ones outside the screen and tiny specks: more FPS. Writes culling.txt"},
    {"Distant characters", 1, 4, {"Full rate", "Past 8 m (Default)", "Past 12 m", "Past 20 m"}, "Characters farther than this from Spider-Man animate every other tick: much less CPU in crowds. Writes anim_half.txt"},
    {"Smoke & fire detail", 2, 4, {"Full", "Half", "Third (Default)", "Quarter"}, "Large smoke and fire emitters draw every 2nd, 3rd or 4th particle: less CPU and GPU in a burning street. Writes smoke.txt"}
};

static MenuRow s_qol_rows[] = {
    {"Skip intro movies", 0, 2, {"Off", "On"}, "Skips the four startup logo movies (more names can go in skip_movies.txt)"}
};

static MenuRow s_system_rows[] = {
    {"Save settings to SD", 0, 1, {"[ Press A to Save ]"}, "Save current options to settings.ini"},
    {"Reset to player defaults", 0, 1, {"[ Press A to Reset ]"}, "Restore original factory defaults"},
    {"Quit Game", 0, 1, {"[ Press A to Exit ]"}, "Cleanly save and exit the game"}
};

static MenuRow s_debug_rows[] = {
    {"Write session log.txt", 0, 2, {"Off", "On"}, "Also write the log to log.txt in the save folder (slower)"},
    {"Available RAM", 0, 1, {"(reading...)"}, "Free memory on this device, read when the menu opens"}
};

static MenuRow* s_tab_rows[NUM_TABS] = {
    s_graphics_rows, s_controls_rows, s_perf_rows, s_qol_rows, s_system_rows, s_debug_rows
};

static int s_tab_counts[NUM_TABS] = {
    (int)(sizeof(s_graphics_rows)/sizeof(s_graphics_rows[0])),
    (int)(sizeof(s_controls_rows)/sizeof(s_controls_rows[0])),
    (int)(sizeof(s_perf_rows)/sizeof(s_perf_rows[0])),
    (int)(sizeof(s_qol_rows)/sizeof(s_qol_rows[0])),
    (int)(sizeof(s_system_rows)/sizeof(s_system_rows[0])),
    (int)(sizeof(s_debug_rows)/sizeof(s_debug_rows[0]))
};

static uint32_t s_status_timer = 0;
static const char* s_status_msg = NULL;

static void refresh_ram_row(void);
int options_menu_is_open(void) { return g_open; }
void options_menu_toggle(void) {
    g_open = !g_open;
    if (g_open) refresh_ram_row();
    vlog("options_menu: toggle called, now g_open = %d\n", g_open);
}

float options_get_density(void) {
    static const float d[] = {0.0f, 0.2f, 0.5f, 0.8f, 1.0f};
    int idx = s_perf_rows[4].cur;
    if (idx < 0 || idx >= 5) idx = 2;
    return d[idx];
}

void options_menu_cleanup(void) {}  /* nothing to restore: there are no clocks to drive on Android */

static const float kViewDist[] = {80.0f, 100.0f, 120.0f, 150.0f, 200.0f, 1000.0f};

/* the draw distance in view-depth metres; 0 = "Far city fog" Off: no fog and no draw-distance culling (everything the
   game builds is drawn) */
float options_get_view_distance(void) {
    if (s_graphics_rows[1].cur == 0) return 0.0f;
    int idx = s_graphics_rows[0].cur;
    if (idx < 0 || idx >= 6) idx = 5;
    return kViewDist[idx];
}

/* The same value read straight from settings.ini (view_dist / fog), for code that runs before options_menu_init()
   (the registry's Settings\Distance, shims_misc.c). Max when there is no file. */
float options_startup_view_distance(void) {
    int idx = 5, fog = 1, v;
    FILE* f = fopen(USM_DIR "settings.ini", "r");
    if (!f) f = fopen("romfs:/settings.ini", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "view_dist=%d", &v) == 1) { if (v >= 0 && v < 6) idx = v; }
            else if (sscanf(line, "fog=%d", &v) == 1) fog = v != 0;
        }
        fclose(f);
    }
    return fog ? kViewDist[idx] : 0.0f;
}

/* a 0/1 key of settings.ini read at startup; -1 when the file or the key is missing (the game keeps its own value) */
int options_startup_flag(const char* key) {
    int res = -1;
    FILE* f = fopen(USM_DIR "settings.ini", "r");
    if (!f) f = fopen("romfs:/settings.ini", "r");
    if (f) {
        char line[128], fmt[32];
        int v;
        snprintf(fmt, sizeof fmt, "%s=%%d", key);
        while (fgets(line, sizeof line, f))
            if (sscanf(line, fmt, &v) == 1) res = v == 1;
        fclose(f);
    }
    return res;
}

/* the texture size cap for gl.c (texture_max.txt overrides it): 0 = full size */
int options_get_tex_cap(void) {
    static const int c[] = {0, 1024, 512, 256};
    int idx = s_graphics_rows[2].cur;
    return idx >= 0 && idx < 4 ? c[idx] : 0;
}

int options_get_aniso(void) {
    static const int a[] = {1, 2, 4, 8, 16};
    int idx = s_graphics_rows[6].cur;
    return idx >= 0 && idx < 5 ? a[idx] : 4;
}

/* "GPU capabilities" straight from settings.ini: the D3D device caps are read when the device is created, before the menu exists */
int options_startup_hq_caps(void) {
    static int hq = -1;
    if (hq < 0) {
        hq = 0;
        FILE* f = fopen(USM_DIR "settings.ini", "r");
        if (!f) f = fopen("romfs:/settings.ini", "r");
        if (f) {
            char line[128];
            int v;
            while (fgets(line, sizeof line, f))
                if (sscanf(line, "hq_caps=%d", &v) == 1) hq = v == 1;
            fclose(f);
        }
    }
    return hq;
}

int options_get_fps_cap(void) {
    static const int c[] = {20, 30, 40, 60, 60};
    int idx = s_perf_rows[0].cur;
    if (idx < 0 || idx >= 5) idx = 1;
    return c[idx];
}

/* 1 when "60 FPS (Native)" is selected: the game really runs at 60 (no interpolation, no 30 Hz pacing) */
int options_fps_native(void) {
    return s_perf_rows[0].cur == 4;
}

int options_get_frame_gen(void) {
    if (s_perf_rows[1].cur == 1 || s_perf_rows[0].cur == 2 || s_perf_rows[0].cur == 3) {
        return 1;
    }
    return 0;
}

/* "Render scale": percent of the launcher's Internal resolution per side (gl.c resizes the window buffer live) */
int options_get_render_scale(void) {
    static const int pct[] = {100, 90, 80, 70, 60, 50};
    int idx = s_graphics_rows[3].cur;
    return idx >= 0 && idx < 6 ? pct[idx] : 100;
}

int options_get_vsync(void) {
    int idx = s_perf_rows[2].cur;
    return (idx == 1);
}

int options_show_fps(void) {
    int idx = s_perf_rows[3].cur;
    return (idx == 1);
}

int options_get_fxaa(void) {
    return s_graphics_rows[4].cur;
}

int options_get_sharpen(void) {
    return s_graphics_rows[5].cur;
}

int options_get_skip_intro(void) { return s_qol_rows[0].cur == 1; }
int options_get_log(void) { return s_debug_rows[0].cur == 1; }

/* the "Available RAM" row: MemAvailable from /proc/meminfo, read each time the menu opens */
static char s_ram_text[48];
static void refresh_ram_row(void) {
    FILE* f = fopen("/proc/meminfo", "r");
    unsigned long kb = 0;
    if (f) {
        char line[96];
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "MemAvailable: %lu kB", &kb) == 1) break;
        fclose(f);
    }
    if (kb) snprintf(s_ram_text, sizeof s_ram_text, "%lu MB free", kb / 1024);
    else snprintf(s_ram_text, sizeof s_ram_text, "unknown");
    s_debug_rows[1].opts[0] = s_ram_text;
}

int options_get_cam_invert_x(void) {
    int idx = s_controls_rows[0].cur;
    return (idx == 1);
}

int options_get_cam_invert_y(void) {
    int idx = s_controls_rows[1].cur;
    return (idx == 1);
}

float options_get_sensitivity(void) {
    static const float s[] = {0.5f, 0.75f, 1.0f, 1.25f, 1.5f};
    int idx = s_controls_rows[2].cur;
    if (idx < 0 || idx >= 5) idx = 2;
    return s[idx];
}

int options_get_swap_ab(void) {
    int idx = s_controls_rows[4].cur;
    return (idx == 1);
}

static void reset_defaults(void) {
    s_graphics_rows[0].cur = 5; /* Max (Far City) */
    s_graphics_rows[1].cur = 1; /* On */
    s_graphics_rows[2].cur = 0; /* Full */
    s_graphics_rows[3].cur = 0; /* render scale 100% */
    s_graphics_rows[4].cur = 0; /* FXAA Off */
    s_graphics_rows[5].cur = 0; /* Bilinear */
    s_graphics_rows[6].cur = 2; /* 4x */
    s_graphics_rows[7].cur = 0; /* Safe */
    s_graphics_rows[8].cur = 0; /* shadows: the game's own setting */
    s_graphics_rows[9].cur = 0; /* chrome: the game's own setting */

    s_controls_rows[0].cur = 0; /* Normal */
    s_controls_rows[1].cur = 0; /* Normal */
    s_controls_rows[2].cur = 2; /* 1.0x (Normal) */
    s_controls_rows[3].cur = 1; /* On */
    s_controls_rows[4].cur = 0; /* Off (B: Jump, A: Action) */

    s_perf_rows[0].cur = 4; /* 60 FPS (Native) */
    s_perf_rows[1].cur = 0; /* Frame Gen Off */
    s_perf_rows[2].cur = 1; /* On (Double-buffered) */
    s_perf_rows[3].cur = 0; /* Hidden */
    s_perf_rows[4].cur = 4; /* Full (PC) */
    s_perf_rows[CULL_ROW].cur = 0; /* Culling Off */
    s_perf_rows[ANIM_ROW].cur = 1; /* past 8 m */
    s_perf_rows[SMOKE_ROW].cur = 2; /* a third */

    s_qol_rows[0].cur = 0; /* Off */

    s_system_rows[0].cur = 0;
    s_system_rows[1].cur = 0;
    s_system_rows[2].cur = 0;

    s_debug_rows[0].cur = 0; /* Off */
    s_debug_rows[1].cur = 0;
}

static void save_settings(void) {
    /* resolution.txt belongs to the launcher (its Internal resolution, with the aspect): the menu used to overwrite it with a
       fixed 16:9 / 4:3 size that the launcher then replaced at the next start, so the row never did anything */
    FILE* f = fopen(USM_DIR "settings.ini", "w");
    if (!f) return;
    fprintf(f, "[graphics]\nview_dist=%d\nfog=%d\ntexq=%d\nrscale=%d\nfxaa=%d\nsharpen=%d\naniso=%d\nhq_caps=%d\nshadows=%d\nchrome=%d\n\n",
            s_graphics_rows[0].cur, s_graphics_rows[1].cur, s_graphics_rows[2].cur, s_graphics_rows[3].cur,
            s_graphics_rows[4].cur, s_graphics_rows[5].cur, s_graphics_rows[6].cur, s_graphics_rows[7].cur, s_graphics_rows[8].cur, s_graphics_rows[9].cur);
    fprintf(f, "[controls]\ninvert_x=%d\ninvert_y=%d\nsens=%d\nrumble=%d\nswap_ab=%d\n\n",
            s_controls_rows[0].cur, s_controls_rows[1].cur, s_controls_rows[2].cur, s_controls_rows[3].cur, s_controls_rows[4].cur);
    fprintf(f, "[performance]\nfps_cap=%d\nframe_gen=%d\nvsync=%d\nshow_fps=%d\ndensity=%d\n\n",
            s_perf_rows[0].cur, s_perf_rows[1].cur, s_perf_rows[2].cur, s_perf_rows[3].cur, s_perf_rows[4].cur);
    fprintf(f, "[qol]\nskip_intro=%d\n\n",
            s_qol_rows[0].cur);
    fprintf(f, "[debug]\nlog=%d\n",
            s_debug_rows[0].cur);
    fclose(f);
    fsdevCommitDevice("save");
    vlog("options: settings saved to " USM_DIR "settings.ini\n");
}

static void load_settings(void) {
    FILE* f = fopen(USM_DIR "settings.ini", "r");
    if (!f) f = fopen("romfs:/settings.ini", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "view_dist=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[0].num_opts) s_graphics_rows[0].cur = v;
        } else if (sscanf(line, "fog=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[1].num_opts) s_graphics_rows[1].cur = v;
        } else if (sscanf(line, "texq=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[2].num_opts) s_graphics_rows[2].cur = v;
        } else if (sscanf(line, "rscale=%d", &v) == 1) {  /* (the old "res=" key was the dead resolution row: ignored) */
            if (v >= 0 && v < s_graphics_rows[3].num_opts) s_graphics_rows[3].cur = v;
        } else if (sscanf(line, "fxaa=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[4].num_opts) s_graphics_rows[4].cur = v;
        } else if (sscanf(line, "sharpen=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[5].num_opts) s_graphics_rows[5].cur = v;
        } else if (sscanf(line, "aniso=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[6].num_opts) s_graphics_rows[6].cur = v;
        } else if (sscanf(line, "hq_caps=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[7].num_opts) s_graphics_rows[7].cur = v;
        } else if (sscanf(line, "shadows=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[8].num_opts) s_graphics_rows[8].cur = v;
        } else if (sscanf(line, "chrome=%d", &v) == 1) {
            if (v >= 0 && v < s_graphics_rows[9].num_opts) s_graphics_rows[9].cur = v;
        } else if (sscanf(line, "invert_x=%d", &v) == 1) {
            if (v >= 0 && v < s_controls_rows[0].num_opts) s_controls_rows[0].cur = v;
        } else if (sscanf(line, "invert_y=%d", &v) == 1) {
            if (v >= 0 && v < s_controls_rows[1].num_opts) s_controls_rows[1].cur = v;
        } else if (sscanf(line, "sens=%d", &v) == 1) {
            if (v >= 0 && v < s_controls_rows[2].num_opts) s_controls_rows[2].cur = v;
        } else if (sscanf(line, "rumble=%d", &v) == 1) {
            if (v >= 0 && v < s_controls_rows[3].num_opts) s_controls_rows[3].cur = v;
        } else if (sscanf(line, "swap_ab=%d", &v) == 1) {
            if (v >= 0 && v < s_controls_rows[4].num_opts) s_controls_rows[4].cur = v;
        } else if (sscanf(line, "fps_cap=%d", &v) == 1) {
            if (v >= 0 && v < s_perf_rows[0].num_opts) s_perf_rows[0].cur = v;
        } else if (sscanf(line, "frame_gen=%d", &v) == 1) {
            if (v >= 0 && v < s_perf_rows[1].num_opts) s_perf_rows[1].cur = v;
        } else if (sscanf(line, "vsync=%d", &v) == 1) {
            if (v >= 0 && v < s_perf_rows[2].num_opts) s_perf_rows[2].cur = v;
        } else if (sscanf(line, "show_fps=%d", &v) == 1) {
            if (v >= 0 && v < s_perf_rows[3].num_opts) s_perf_rows[3].cur = v;
        } else if (sscanf(line, "density=%d", &v) == 1) {
            if (v >= 0 && v < s_perf_rows[4].num_opts) s_perf_rows[4].cur = v;
        } else if (sscanf(line, "skip_intro=%d", &v) == 1) {
            if (v >= 0 && v < s_qol_rows[0].num_opts) s_qol_rows[0].cur = v;
        } else if (sscanf(line, "log=%d", &v) == 1) {
            if (v >= 0 && v < s_debug_rows[0].num_opts) s_debug_rows[0].cur = v;
        }
    }
    fclose(f);
}

static void init_gui_gl(void);

/* First run (no settings.ini): defaults that fit the GPU gl.c found (0 fast, 1 mid-range, 2 entry level). Pressing "Reset to
   player defaults" or saving settings makes the choice permanent; the menu can raise everything again. */
extern int gl_gpu_tier(void);
extern void usm_log_options_ready(void);
static void apply_gpu_tier_defaults(void) {
    int tier = gl_gpu_tier();
    if (tier >= 1) s_graphics_rows[6].cur = 1, s_graphics_rows[2].cur = 1;   /* 2x aniso, 1024 textures */
    if (tier >= 1) s_perf_rows[0].cur = 3;                                   /* 60 FPS (Interpolated): the game itself runs at 30 */
    /* entry level: the interpolated mode is a screen copy plus two more full-screen passes per frame, a lot for a small GPU
       that has trouble holding 30 as it is: the stock 30 FPS and no extra passes */
    if (tier >= 2) s_graphics_rows[6].cur = 0, s_graphics_rows[2].cur = 2, s_perf_rows[0].cur = 1;   /* no aniso, 512 textures, 30 FPS */
    /* The draw distance now matches the PC (x2 patch), which costs frame time on a small GPU/CPU: mid-range starts at 200 m and
       entry level at 150 m, with culling on (it skips what the fog has hidden anyway). "Max" is one menu step away; fast GPUs
       keep Max and culling off. Only the first run: saving settings or the launcher's own choices win afterwards. */
    if (tier >= 1) {
        s_graphics_rows[0].cur = tier >= 2 ? 3 : 4;   /* 150 m / 200 m */
        FILE* cf = fopen(USM_DIR "culling.txt", "r");  /* a choice already made (menu or launcher) is not overridden */
        if (cf) fclose(cf);
        else cull_set(1);                              /* writes culling.txt; options_menu_init reads it back into the row */
    }
    vlog("options: GPU tier %d defaults: aniso %dx, texture cap %d, frame rate row %d\n", tier, options_get_aniso(), options_get_tex_cap(), s_perf_rows[0].cur);
}

void options_menu_init(void) {
    reset_defaults();
    FILE* ini = fopen(USM_DIR "settings.ini", "r");
    if (!ini) ini = fopen("romfs:/settings.ini", "r");
    if (ini) fclose(ini);
    else apply_gpu_tier_defaults();
    load_settings();
    s_perf_rows[CULL_ROW].cur = cull_enabled();  /* culling.txt is the one source (launcher and menu both write it) */
    {   /* anim_half.txt and smoke.txt are the source too: the row shows the nearest choice and only a change of the row writes */
        float a = anim_half_get();
        int ai = a <= 0.f ? 0 : 1;
        for (int i = 2; i < 4; i++)
            if (fabsf(kAnimM[i] - a) < fabsf(kAnimM[ai] - a)) ai = i;
        int sv = smoke_get();
        s_perf_rows[ANIM_ROW].cur = s_anim_last = ai;
        s_perf_rows[SMOKE_ROW].cur = s_smoke_last = sv > 4 ? 3 : sv - 1;
    }
    usm_log_options_ready();  /* log.txt gets the lines logged so far (GPU, tier, depth bits) if the option is on */
    init_gui_gl();
}

void options_menu_update(uint64_t kDown, uint64_t kHeld, int32_t lx, int32_t ly) {
    (void)kHeld;
    (void)lx;
    (void)ly;
    if (!g_open) return;

    u64 back_btn = options_get_swap_ab() ? HidNpadButton_A : HidNpadButton_B;
    if (kDown & back_btn) {
        g_open = 0;
        vlog("options_menu: closed by back button\n");
        return;
    }

    if (kDown & (HidNpadButton_L | HidNpadButton_ZL)) {
        g_tab = (g_tab + NUM_TABS - 1) % NUM_TABS;
        g_row = 0;
    }
    if (kDown & (HidNpadButton_R | HidNpadButton_ZR)) {
        g_tab = (g_tab + 1) % NUM_TABS;
        g_row = 0;
    }

    int count = s_tab_counts[g_tab];
    if (kDown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        g_row = (g_row + count - 1) % count;
    }
    if (kDown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        g_row = (g_row + 1) % count;
    }

    MenuRow* r = &s_tab_rows[g_tab][g_row];
    if (kDown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
        if (r->num_opts > 1) {
            r->cur = (r->cur + r->num_opts - 1) % r->num_opts;
        }
    }
    if (kDown & (HidNpadButton_Right | HidNpadButton_StickLRight | HidNpadButton_A)) {
        if (g_tab == TAB_SYSTEM && g_row == 0) {
            save_settings();
            s_status_msg = "Settings saved to SD (settings.ini & resolution.txt)";
            s_status_timer = 120;
        } else if (g_tab == TAB_SYSTEM && g_row == 1) {
            remove(USM_DIR "settings.ini");
            reset_defaults();
            s_status_msg = "Player defaults restored";
            s_status_timer = 120;
        } else if (g_tab == TAB_SYSTEM && g_row == 2) {
            vlog("options_menu: Quit Game confirmed by user -> exiting\n");
            options_menu_cleanup();
            svcExitProcess();
        } else if (r->num_opts > 1) {
            r->cur = (r->cur + 1) % r->num_opts;
        }
    }
    /* the Enable Culling row (also after "Reset to player defaults") goes to culling.txt and the renderer at once */
    if (s_perf_rows[CULL_ROW].cur != cull_enabled()) cull_set(s_perf_rows[CULL_ROW].cur);
    if (s_perf_rows[ANIM_ROW].cur != s_anim_last) s_anim_last = s_perf_rows[ANIM_ROW].cur, anim_half_set(kAnimM[s_anim_last]);
    if (s_perf_rows[SMOKE_ROW].cur != s_smoke_last) s_smoke_last = s_perf_rows[SMOKE_ROW].cur, smoke_set(s_smoke_last + 1);
}

/* Modern Shader-based 2D GUI Renderer */
typedef struct {
    float x, y;
    float u, v;
    float r, g, b, a;
} MenuVert;

static GLuint s_prog = 0;
static GLuint s_vbo = 0;
static GLuint s_vao = 0;
static GLuint s_font_tex = 0;
static GLint s_u_res = -1;
static GLint s_u_tex = -1;
static GLint s_u_mode = -1;

static MenuVert s_verts[4096];
static int s_vert_count = 0;
static float s_char_u0[95], s_char_v0[95], s_char_u1[95], s_char_v1[95];

static GLuint compile_shader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[512];
        glGetShaderInfoLog(s, sizeof buf, NULL, buf);
        vlog("options_menu: shader compile failed: %s\n%s\n", buf, src);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static void init_gui_gl(void) {
    if (s_prog) return;

    /* Create 256x256 RGBA atlas for Aileron font */
    static uint32_t atlas[256 * 256];
    memset(atlas, 0, sizeof atlas);
    int cx = 0, cy = 0;
    for (int i = 0; i < 95; i++) {
        int w = menu_font_w[i];
        if (cx + w >= 256) { cx = 0; cy += MENU_FONT_H; }
        s_char_u0[i] = (float)cx / 256.0f;
        s_char_v0[i] = (float)cy / 256.0f;
        s_char_u1[i] = (float)(cx + w) / 256.0f;
        s_char_v1[i] = (float)(cy + MENU_FONT_H) / 256.0f;

        const unsigned char* p = menu_font_px + menu_font_off[i];
        for (int row = 0; row < MENU_FONT_H; row++) {
            for (int col = 0; col < w; col++) {
                uint8_t a = p[row * w + col];
                atlas[(cy + row) * 256 + (cx + col)] = ((uint32_t)a << 24) | 0x00FFFFFFu;
            }
        }
        cx += w;
    }

    glGenTextures(1, &s_font_tex);
    glBindTexture(GL_TEXTURE_2D, s_font_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    static const char* vs =
        "#version 300 es\n"
        "layout(location = 0) in vec2 a_pos;\n"
        "layout(location = 1) in vec2 a_uv;\n"
        "layout(location = 2) in vec4 a_col;\n"
        "uniform vec2 u_res;\n"
        "out vec2 v_uv;\n"
        "out vec4 v_col;\n"
        "void main() {\n"
        "    v_uv = a_uv;\n"
        "    v_col = a_col;\n"
        "    gl_Position = vec4(a_pos.x / u_res.x * 2.0 - 1.0, 1.0 - a_pos.y / u_res.y * 2.0, 0.0, 1.0);\n"
        "}\n";

    static const char* fs =
        "#version 300 es\n"
        "precision mediump float;\n"
        "uniform sampler2D u_tex;\n"
        "uniform int u_mode;\n"
        "in vec2 v_uv;\n"
        "in vec4 v_col;\n"
        "out vec4 fragColor;\n"
        "void main() {\n"
        "    if (u_mode == 1) {\n"
        "        fragColor = texture(u_tex, v_uv) * v_col;\n"
        "    } else {\n"
        "        fragColor = v_col;\n"
        "    }\n"
        "}\n";

    GLuint v = compile_shader(GL_VERTEX_SHADER, vs);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, fs);
    s_prog = glCreateProgram();
    glAttachShader(s_prog, v);
    glAttachShader(s_prog, f);
    glLinkProgram(s_prog);
    glDeleteShader(v);
    glDeleteShader(f);

    s_u_res = glGetUniformLocation(s_prog, "u_res");
    s_u_tex = glGetUniformLocation(s_prog, "u_tex");
    s_u_mode = glGetUniformLocation(s_prog, "u_mode");

    glGenVertexArrays(1, &s_vao);
    glBindVertexArray(s_vao);
    glGenBuffers(1, &s_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof s_verts, NULL, GL_DYNAMIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(MenuVert), (void*)offsetof(MenuVert, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(MenuVert), (void*)offsetof(MenuVert, u));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(MenuVert), (void*)offsetof(MenuVert, r));

    glBindVertexArray(0);
}

static void flush_verts(int mode) {
    if (s_vert_count == 0) return;
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glUniform1i(s_u_mode, mode);
    glBufferSubData(GL_ARRAY_BUFFER, 0, s_vert_count * sizeof(MenuVert), s_verts);
    glDrawArrays(GL_TRIANGLES, 0, s_vert_count);
    s_vert_count = 0;
}

static void add_quad(float x0, float y0, float x1, float y1,
                     float u0, float v0, float u1, float v1,
                     float r, float g, float b, float a) {
    if (s_vert_count + 6 > 4096) return;
    MenuVert* v = &s_verts[s_vert_count];
    v[0] = (MenuVert){x0, y0, u0, v0, r, g, b, a};
    v[1] = (MenuVert){x1, y0, u1, v0, r, g, b, a};
    v[2] = (MenuVert){x0, y1, u0, v1, r, g, b, a};
    v[3] = (MenuVert){x1, y0, u1, v0, r, g, b, a};
    v[4] = (MenuVert){x1, y1, u1, v1, r, g, b, a};
    v[5] = (MenuVert){x0, y1, u0, v1, r, g, b, a};
    s_vert_count += 6;
}

static void draw_rect(float x, float y, float w, float h, float r, float g, float b, float a) {
    add_quad(x, y, x + w, y + h, 0, 0, 1, 1, r, g, b, a);
}

static void draw_text(float x, float y, float scale, const char* str, float r, float g, float b, float a) {
    if (!str) return;
    float cur_x = x;
    while (*str) {
        unsigned char c = (unsigned char)*str++;
        if (c < 32 || c > 126) c = 32;
        int idx = c - 32;
        int w = menu_font_w[idx];
        float gw = (float)w * scale;
        float gh = (float)MENU_FONT_H * scale;

        add_quad(cur_x, y, cur_x + gw, y + gh,
                 s_char_u0[idx], s_char_v0[idx], s_char_u1[idx], s_char_v1[idx],
                 r, g, b, a);
        cur_x += gw + 1.0f * scale;
    }
}

static void cleanup_gui_gl_state(void) {
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glUseProgram(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    gl_bind_main_vao();
}

void options_menu_render(uint32_t screen_w, uint32_t screen_h) {
    static uint64_t last_time = 0;
    static float fps = 30.0f;
    static int frames = 0;
    uint64_t now = armTicksToNs(armGetSystemTick()) / 1000ull;
    frames++;
    if (!last_time) last_time = now;
    if (now - last_time >= 500000ull) {
        fps = (float)frames * 1000000.0f / (float)(now - last_time);
        frames = 0;
        last_time = now;
    }

    if (!g_open && !options_show_fps()) return;

    init_gui_gl();

    glBindVertexArray(s_vao);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(MenuVert), (void*)offsetof(MenuVert, x));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(MenuVert), (void*)offsetof(MenuVert, u));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(MenuVert), (void*)offsetof(MenuVert, r));

    glViewport(0, 0, g_screen_w, g_screen_h);  /* the real buffer; the layout below stays in screen_w x screen_h (100% size) */
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);  /* the last game draw may have left the stencil test on or a colour mask set: the overlay would vanish */
    glColorMask(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);

    glUseProgram(s_prog);
    glUniform2f(s_u_res, (float)screen_w, (float)screen_h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s_font_tex);
    glUniform1i(s_u_tex, 0);

    /* FPS Counter overlay if enabled */
    if (options_show_fps() && !g_open) {
        char fps_str[32];
        snprintf(fps_str, sizeof fps_str, "%.1f FPS", fps);
        draw_rect(screen_w - 140.0f, 16.0f, 124.0f, 32.0f, 0.05f, 0.05f, 0.05f, 0.75f);
        flush_verts(0);
        draw_text(screen_w - 132.0f, 20.0f, 0.75f, fps_str, 0.3f, 1.0f, 0.4f, 1.0f);
        flush_verts(1);
        cleanup_gui_gl_state();
        return;
    }

    if (!g_open) {
        cleanup_gui_gl_state();
        return;
    }

    /* Solid shapes pass (mode = 0) */
    /* Dark semi-transparent backdrop */
    draw_rect(60.0f, 40.0f, screen_w - 120.0f, screen_h - 80.0f, 0.05f, 0.07f, 0.12f, 0.94f);

    /* Tab header bar */
    draw_rect(60.0f, 40.0f, screen_w - 120.0f, 54.0f, 0.09f, 0.13f, 0.22f, 0.98f);

    /* Active tab highlight */
    float tab_spacing = (screen_w - 160.0f) / NUM_TABS;
    float tab_x = 80.0f + g_tab * tab_spacing;
    draw_rect(tab_x - 6.0f, 44.0f, tab_spacing - 8.0f, 46.0f, 0.18f, 0.38f, 0.72f, 0.95f);

    /* Active row highlight with vertical scrolling */
    int count = s_tab_counts[g_tab];
    int max_vis = 11;
    int scroll_top = (g_row >= max_vis) ? (g_row - max_vis + 1) : 0;
    int end_vis = scroll_top + max_vis;
    if (end_vis > count) end_vis = count;

    float row_y = 120.0f + (g_row - scroll_top) * 42.0f;
    draw_rect(75.0f, row_y - 4.0f, screen_w - 150.0f, 38.0f, 0.16f, 0.32f, 0.60f, 0.65f);

    /* Bottom help box */
    draw_rect(75.0f, screen_h - 110.0f, screen_w - 150.0f, 55.0f, 0.07f, 0.10f, 0.16f, 0.88f);
    flush_verts(0);

    /* Text pass (mode = 1) */
    /* Draw tab titles */
    for (int t = 0; t < NUM_TABS; t++) {
        float tx = 80.0f + t * tab_spacing;
        if (t == g_tab) {
            draw_text(tx, 56.0f, 1.0f, kTabNames[t], 1.0f, 1.0f, 1.0f, 1.0f);
        } else {
            draw_text(tx, 56.0f, 1.0f, kTabNames[t], 0.6f, 0.65f, 0.75f, 0.8f);
        }
    }

    /* Draw visible rows in the current tab */
    MenuRow* rows = s_tab_rows[g_tab];
    for (int r = scroll_top; r < end_vis; r++) {
        float ry = 124.0f + (r - scroll_top) * 42.0f;
        int active = (r == g_row);
        float cr = active ? 1.0f : 0.82f;
        float cg = active ? 1.0f : 0.85f;
        float cb = active ? 1.0f : 0.90f;

        draw_text(90.0f, ry, 0.95f, rows[r].name, cr, cg, cb, 1.0f);

        /* Value / choice */
        int cur_val = rows[r].cur;
        if (cur_val >= 0 && cur_val < rows[r].num_opts) {
            char val_buf[64];
            if (rows[r].num_opts > 1) {
                snprintf(val_buf, sizeof val_buf, "<  %s  >", rows[r].opts[cur_val]);
            } else {
                snprintf(val_buf, sizeof val_buf, "%s", rows[r].opts[cur_val]);
            }
            float vr = active ? 0.35f : 0.70f;
            float vg = active ? 0.85f : 0.75f;
            float vb = active ? 1.00f : 0.85f;
            draw_text(screen_w - 480.0f, ry, 0.95f, val_buf, vr, vg, vb, 1.0f);
        }
    }

    /* Scroll indicators if needed */
    if (scroll_top > 0) {
        draw_text(screen_w / 2 - 20.0f, 105.0f, 0.8f, "^ More ^", 0.5f, 0.8f, 1.0f, 0.7f);
    }
    if (end_vis < count) {
        draw_text(screen_w / 2 - 20.0f, 120.0f + max_vis * 42.0f, 0.8f, "v More v", 0.5f, 0.8f, 1.0f, 0.7f);
    }

    /* Help text */
    if (g_row >= 0 && g_row < count && rows[g_row].help) {
        draw_text(90.0f, screen_h - 96.0f, 0.85f, rows[g_row].help, 0.85f, 0.90f, 0.95f, 0.95f);
    }

    /* Status message */
    if (s_status_timer > 0 && s_status_msg) {
        s_status_timer--;
        draw_text(screen_w - 460.0f, screen_h - 70.0f, 0.85f, s_status_msg, 0.3f, 1.0f, 0.4f, 1.0f);
    }

    /* Controller guide footer */
    draw_text(90.0f, screen_h - 30.0f, 0.75f,
              "L/R, ZL/ZR: Change Tab  |  D-Pad/Stick: Navigate  |  Left/Right, A: Change Value  |  B: Close Menu",
              0.55f, 0.60f, 0.70f, 0.9f);

    flush_verts(1);

    cleanup_gui_gl_state();
}
