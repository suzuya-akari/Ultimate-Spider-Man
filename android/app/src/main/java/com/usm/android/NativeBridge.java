package com.usm.android;

import android.app.Activity;
import android.view.Surface;

import java.lang.ref.WeakReference;

/** JNI surface of libusm.so (src/android/android_platform.c). */
public final class NativeBridge {
    static {
        System.loadLibrary("usm");
    }

    private NativeBridge() {}

    static volatile WeakReference<Activity> game = new WeakReference<>(null);
    static volatile String fatalMessage;

    /** Boots the game once per process: loads USM.exe from gameDir, saves go to saveDir. w x h = window buffer size. */
    public static native void start(String gameDir, String saveDir, int w, int h);
    public static native void setSurface(Surface surface);   // null when the surface is gone
    public static native void setPaused(boolean paused);
    /** buttons: Switch Npad bit layout (see InputState); sticks -32767..32767, y up. */
    public static native void setPad(long buttons, int lx, int ly, int rx, int ry);
    /** the display's refresh rate: the renderer locks 30 FPS to every Nth vsync with it */
    public static native void setRefreshRate(float hz);
    /** true while the game's in-game options menu is open (the touch overlay then shows a D-pad) */
    public static native boolean menuOpen();

    /** called from native (game thread) when the game quits */
    @SuppressWarnings("unused")
    static void onNativeExit() {
        Activity a = game.get();
        if (a != null) a.runOnUiThread(a::finishAndRemoveTask);
    }

    /** called from native (render thread) when the Options menu's Render scale changes the window buffer size */
    @SuppressWarnings("unused")
    static void onBufferSize(int w, int h) {
        Activity a = game.get();
        if (a != null) a.runOnUiThread(() -> ((GameActivity) a).setBufferSize(w, h));
    }

    /** called from native when the game cannot start */
    @SuppressWarnings("unused")
    static void onNativeFatal(String msg) {
        fatalMessage = msg;
        Activity a = game.get();
        if (a != null) a.runOnUiThread(() -> ((GameActivity) a).showFatal(msg));
    }
}
