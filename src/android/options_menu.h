#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void gl_bind_main_vao(void);

void options_menu_init(void);
void options_menu_cleanup(void);
int options_menu_is_open(void);
void options_menu_toggle(void);
void options_menu_update(uint64_t kDown, uint64_t kHeld, int32_t lx, int32_t ly);
void options_menu_render(uint32_t screen_w, uint32_t screen_h);
void input_poll(void);

/* Settings queries */
float options_get_density(void);
float options_get_view_distance(void);
float options_startup_view_distance(void);  /* from settings.ini, before the menu is initialised */
int options_get_fps_cap(void);
int options_fps_native(void);
int options_get_vsync(void);
int options_get_render_scale(void);  /* 50..100 */
int options_show_fps(void);
int options_get_skip_intro(void);          /* "Skip intro movies" (bink.c) */
int options_get_log(void);                 /* "Write session log.txt" (android_platform.c vlog) */
int options_get_swap_ab(void);
int options_get_cam_invert_x(void);
int options_get_cam_invert_y(void);
float options_get_sensitivity(void);

/* Graphics post-processing and frame generation */
int options_get_frame_gen(void);
int options_get_fxaa(void);
int options_get_sharpen(void);
int options_get_tex_cap(void);             /* texture size cap from "Texture quality": 0 (full), 1024, 512 or 256 */
int options_get_aniso(void);               /* anisotropic filtering level: 1 (off), 2, 4, 8 or 16 */
int options_startup_flag(const char* key);   /* 0/1 key of settings.ini at startup, -1 if absent */
int options_startup_hq_caps(void);         /* "GPU capabilities: High Quality" from settings.ini (read at device creation) */

#ifdef __cplusplus
}
#endif
