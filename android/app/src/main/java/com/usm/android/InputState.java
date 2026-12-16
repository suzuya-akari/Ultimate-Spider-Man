package com.usm.android;

import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;

/**
 * Merges the physical gamepad and the touch controls into the single pad state the game polls (once per frame,
 * ~30 Hz). A press shorter than a frame would be lost, so every press is stretched to MIN_HOLD_MS.
 */
final class InputState {
    // Switch Npad bit layout (src/android/android_compat.h)
    static final long A = 1L << 0, B = 1L << 1, X = 1L << 2, Y = 1L << 3, STICK_L = 1L << 4, STICK_R = 1L << 5,
            L = 1L << 6, R = 1L << 7, ZL = 1L << 8, ZR = 1L << 9, PLUS = 1L << 10, MINUS = 1L << 11,
            LEFT = 1L << 12, UP = 1L << 13, RIGHT = 1L << 14, DOWN = 1L << 15;

    private static final long MIN_HOLD_MS = 60;
    private static final Handler H = new Handler(Looper.getMainLooper());

    private long padButtons, touchButtons;
    private int padLx, padLy, padRx, padRy, touchLx, touchLy, touchRx, touchRy;
    private final long[] holdUntil = new long[64];
    private long lastSent = -1;
    private int sLx, sLy, sRx, sRy;
    private final Runnable expire = this::push;

    synchronized void setPad(long buttons, int lx, int ly, int rx, int ry) {
        stretch(buttons & ~padButtons);
        padButtons = buttons; padLx = lx; padLy = ly; padRx = rx; padRy = ry;
        push();
    }

    synchronized void setTouch(long buttons, int lx, int ly, int rx, int ry) {
        stretch(buttons & ~touchButtons);
        touchButtons = buttons; touchLx = lx; touchLy = ly; touchRx = rx; touchRy = ry;
        push();
    }

    /** a one-shot press (e.g. the Back key) */
    synchronized void tap(long bit) {
        stretch(bit);
        push();
    }

    private void stretch(long newlyDown) {
        long now = SystemClock.uptimeMillis();
        for (int i = 0; i < 64; i++)
            if ((newlyDown >> i & 1) != 0) holdUntil[i] = now + MIN_HOLD_MS;
    }

    private void push() {
        long now = SystemClock.uptimeMillis();
        long b = padButtons | touchButtons;
        long pending = 0;
        for (int i = 0; i < 64; i++)
            if (holdUntil[i] > now) { b |= 1L << i; pending = Math.max(pending, holdUntil[i]); }
        int lx = padLx != 0 || padLy != 0 ? padLx : touchLx, ly = padLx != 0 || padLy != 0 ? padLy : touchLy;
        int rx = padRx != 0 || padRy != 0 ? padRx : touchRx, ry = padRx != 0 || padRy != 0 ? padRy : touchRy;
        if (b != lastSent || lx != sLx || ly != sLy || rx != sRx || ry != sRy) {
            lastSent = b; sLx = lx; sLy = ly; sRx = rx; sRy = ry;
            NativeBridge.setPad(b, lx, ly, rx, ry);
        }
        H.removeCallbacks(expire);
        if (pending > now) H.postDelayed(expire, pending - now + 1);
    }
}
