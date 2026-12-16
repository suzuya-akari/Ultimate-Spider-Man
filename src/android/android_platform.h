/* Window / lifecycle hooks shared between android_platform.c and the renderer / mixer. */
#pragma once
#include <stdint.h>
#include <android/native_window.h>

/* the window the Activity handed over; blocks until there is one */
ANativeWindow* usm_android_wait_window(uint32_t* gen);
/* 1 when the window changed since *gen (then *gen, *out are updated; *out may be NULL while backgrounded) */
int usm_android_window_changed(uint32_t* gen, ANativeWindow** out);
/* blocks while the app is in the background */
void usm_android_wait_foreground(void);
int usm_android_paused(void);
