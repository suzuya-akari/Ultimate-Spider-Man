/* Controller prompts in the tutorial popups and the Controls menu: a port of the Vita build's native.c (f_820890,
   f_7791a0, f_779570, f_81c580) to the Android DirectInput layout (input.c).

   Without it a prompt reads PRESS "" TO PUNCH! (the token loop at 0x5953a3 takes the first of an action's three bindings
   that has a name: the keyboard ones come first, and an unbound or fake keyboard has an empty name) or PRESS "SPACE"
   TO JUMP, and the pad shows as "BTN 3" / "AXIS LX+".

   - 820890 (the display name of a binding): keyboard and mouse names are skipped by the prompt loop (its three call
     sites, return addresses 595664 / 59567b / 595692), so it falls through to the pad slot. Pad names: Button 1..6 are
     icon characters (Cross, Circle, Square, Triangle, L, R), the rest words. Codes: 1..12 axis directions, 0x11..0x14
     PoV, 0x15+ buttons, as input.c's pad_state fills them (Button 1 Jump, 2 Act, 3 Punch, 4 Kick, 5 Zip, 6 Swing,
     8 Start, 9 Map, 10 Camera centre).
   - 7791a0 (font from its descriptor): 6 characters no English text uses become square glyphs whose texcoords sit at
     u 1000+k, v -1000; gl.c icon_quad swaps in the icon atlas (glyphs.h) for those quads.
   - 779570 (text layout): the quotes around an icon token go (PRESS ~square TO PUNCH), as on the PS2.
   - 81c580 (text table lookup): RESUME is hardcoded as PRESS "SPACE" TO RESUME; here Start pauses and resumes.

   If the linker reports duplicate f_820890 / f_7791a0 / f_779570 / f_81c580, delete those functions from the file that
   defines them now: these are the complete versions.

   <save>/prompt_style.txt (the launcher writes it from "Touch control style"; touch controls off = 1) picks the names:
     0  the round touch buttons' own labels: JUMP, ACT, PUNCH, KICK, ZIP, SWING (START = PAUSE)
     1  Xbox gamepad: A, B, X, Y, LB, RB
     2  DualShock 4: the PlayStation icons (Cross, Circle, Square, Triangle, L, R)
   Missing file = 2. It is read once per run: change the style in the launcher, then start the game. */
#include <stdio.h>
#include <string.h>
#include "usm_android.h"

void fo_820890(Ctx* c); void fo_7791a0(Ctx* c); void fo_779570(Ctx* c); void fo_81c580(Ctx* c);

static void ret_n(Ctx* c, uint32_t pop) { uint32_t ra = LD32(c->esp); c->target = ra; c->esp += 4 + pop; }

/* 0 touch labels, 1 Xbox letters, 2 PlayStation icons */
static int prompt_style(void) {
    static int st = -1;
    if (st < 0) {
        int v = 2;
        FILE* f = fopen(USM_DIR "prompt_style.txt", "r");
        if (f) { if (fscanf(f, "%d", &v) != 1 || v < 0 || v > 2) v = 2; fclose(f); }
        st = v;
        vlog("prompts: style %d (%s, prompt_style.txt)\n", st, st == 0 ? "touch labels" : st == 1 ? "Xbox" : "PlayStation icons");
    }
    return st;
}
static int icons_on(void) { return prompt_style() == 2; }

/* 6 characters no English text uses stand for the icons (slot k of the glyphs.h atlas: cross, circle, square, triangle, L, R) */
static const uint8_t icon_char[6] = {0x80, 0x81, 0x8d, 0x8f, 0x90, 0x9d};
static int is_icon_char(uint8_t ch) { return memchr(icon_char, ch, sizeof icon_char) != NULL; }

void f_820890(Ctx* c) {  /* thiscall (input manager, device, code), returns a string; ret 8 */
    static const char* const ibtn[] = {"\x80", "\x81", "\x8d", "\x8f", "\x90", "\x9d"};
    static const char* const tbtn[] = {"JUMP", "ACT", "PUNCH", "KICK", "ZIP", "SWING"};  /* the touch buttons' labels */
    static const char* const xbtn[] = {"A", "B", "X", "Y", "LB", "RB"};
    static const char* const ax[] = {"LEFT STICK RIGHT", "LEFT STICK LEFT", "LEFT STICK DOWN", "LEFT STICK UP",
                                     "RIGHT STICK RIGHT", "RIGHT STICK LEFT", 0, 0, 0, 0, "RIGHT STICK DOWN", "RIGHT STICK UP"};
    static const char* const pov[] = {"D-PAD RIGHT", "D-PAD LEFT", "D-PAD DOWN", "D-PAD UP"};
    uint32_t dev = ARG(1), code = ARG(2), from = LD32(c->esp);
    const char* s = NULL;
    /* the tutorial token loop: no name for keyboard / mouse there, so it falls through to the pad binding */
    if (dev <= 2 && (from == 0x595664 || from == 0x59567b || from == 0x595692)) {
        c->eax = 0;
        ret_n(c, 8);
        return;
    }
    if (dev >= 3 && dev <= 12) {
        int st = prompt_style();
        if (code >= 0x15 && code <= 0x1a) s = st == 2 ? ibtn[code - 0x15] : st == 1 ? xbtn[code - 0x15] : tbtn[code - 0x15];
        else if (code == 0x1c) s = st == 0 ? "PAUSE" : "START";
        else if (code == 0x1d) s = "MAP";
        else if (code == 0x1e) s = "R3";
        else if (code >= 1 && code <= 12) s = ax[code - 1];
        else if (code >= 0x11 && code <= 0x14) s = pov[code - 0x11];
    }
    if (!s) { fo_820890(c); return; }
    uint32_t buf = 0x987a20;  /* the original's own 80-byte result buffer for pad buttons */
    memset(H(buf), 0, 80);
    strcpy((char*)H(buf), s);
    c->eax = buf;
    ret_n(c, 8);
}

/* 7791a0: font: +0x24 texture, +0x28 glyphs (7 ints: x, y, w, h, offset x, offset y, advance), +0x38 first char,
   +0x3c count, +0x4c texcoords {u0 v0 u1 v1}. The tables grow if the font stops before 0x9d. */
void f_7791a0(Ctx* c) {  /* cdecl (name, descriptor text), returns the font */
    fo_7791a0(c);
    uint32_t f = c->eax;
    if (!f || !icons_on()) return;
    uint32_t first = LD32(f + 0x38), num = LD32(f + 0x3c), gl = LD32(f + 0x28), uv = LD32(f + 0x4c);
    if (!gl || !uv || first > 'A' || first + num <= 'A') return;
    if (first + num <= 0x9d) {
        uint32_t n = 0x9e - first, g2 = G(guest_alloc(n * 0x1c)), u2 = G(guest_alloc(n * 16));
        memcpy(H(g2), H(gl), num * 0x1c), memcpy(H(u2), H(uv), num * 16);
        for (uint32_t i = num; i < n; i++)  /* new chars draw as a space */
            memcpy(H(g2 + i * 0x1c), H(gl + (' ' - first) * 0x1c), 0x1c), memcpy(H(u2 + i * 16), H(uv + (' ' - first) * 16), 16);
        ST32(f + 0x28, gl = g2), ST32(f + 0x4c, uv = u2), ST32(f + 0x3c, num = n);
    }
    uint32_t a = gl + ('A' - first) * 0x1c;
    int32_t ay = (int32_t)LD32(a + 20), ah = (int32_t)LD32(a + 12), s = ah * 5 / 4;
    for (int k = 0; k < 6; k++) {
        uint32_t g = gl + (icon_char[k] - first) * 0x1c, t = uv + (icon_char[k] - first) * 16;
        ST32(g + 8, (uint32_t)s), ST32(g + 12, (uint32_t)s), ST32(g + 16, 0), ST32(g + 20, (uint32_t)(ay + ah / 2 - s / 2));
        ST32(g + 24, (uint32_t)(s - s / 16));
        STF32(t, 1000.f + k), STF32(t + 4, -1000.f), STF32(t + 8, 1001.f + k), STF32(t + 12, -999.f);
    }
}

/* 779570: the layout keeps pointers into the string until the frame is drawn, so the unquoted copy lives in a small
   cache keyed by the original text (the same strings come back every frame). */
void f_779570(Ctx* c) {  /* cdecl (font, out, x, y, sx, sy, color, text, count) */
    uint32_t sp = c->esp, text = ARG(8);
    const uint8_t* s = (const uint8_t*)H(text);
    int has = 0;
    for (const uint8_t* p = s; p && *p; p++)
        if (*p == '"' && (is_icon_char(p[1]) || (p > s && is_icon_char(p[-1])))) { has = 1; break; }
    if (!has || strlen((const char*)s) >= 256) { fo_779570(c); return; }
    static struct { char key[256]; uint32_t copy; } cache[32];
    static unsigned next;
    int k = -1;
    for (int i = 0; i < 32; i++)
        if (cache[i].copy && !strcmp(cache[i].key, (const char*)s)) { k = i; break; }
    if (k < 0) {
        k = (int)(next++ % 32);
        strcpy(cache[k].key, (const char*)s);
        if (!cache[k].copy) cache[k].copy = G(guest_alloc(256));
        char* o = (char*)H(cache[k].copy);
        for (const uint8_t* p = s; *p; p++)
            if (!(*p == '"' && (is_icon_char(p[1]) || (p > s && is_icon_char(p[-1]))))) *o++ = (char)*p;
        *o = 0;
    }
    ST32(sp + 4 * 8, cache[k].copy);
    fo_779570(c);
    ST32(sp + 4 * 8, text);  /* the caller's argument slot as it was */
}

void f_81c580(Ctx* c) {  /* cdecl (table, key) -> string */
    static uint32_t resume;
    const char* key = (const char*)H(ARG(2));
    if (key && strcmp(key, "RESUME") == 0) {
        if (!resume) resume = G(guest_alloc(32)), strcpy((char*)H(resume), prompt_style() == 0 ? "PRESS \"PAUSE\" TO RESUME" : "PRESS \"START\" TO RESUME");
        c->eax = resume;
        ret_n(c, 0);
        return;
    }
    fo_81c580(c);
}
