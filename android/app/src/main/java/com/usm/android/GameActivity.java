package com.usm.android;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.util.DisplayMetrics;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.lang.ref.WeakReference;

/** The game: a letterboxed SurfaceView the native renderer draws into, the gamepad, and optional touch controls. */
public class GameActivity extends Activity implements SurfaceHolder.Callback {
    private final InputState input = new InputState();
    private SurfaceView surface;
    private TouchControlsView touch;
    private FrameLayout root;
    private int bufW = 1280, bufH = 720;
    /** the buffer size the renderer draws at now (bufW x bufH times the Options menu's Render scale) */
    private int curW, curH;
    private android.hardware.display.DisplayManager.DisplayListener displayListener;
    private boolean surfaceUp;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        if (!StorageAccess.granted(this)) { finish(); return; }   // the launcher asks for it; without it nothing can be saved
        NativeBridge.game = new WeakReference<>(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // notch / camera cut-out: "Ignore notch" draws under it (full screen); otherwise the system keeps the window
        // out of it and the insets listener below pads the picture and the controls away from it
        if (android.os.Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = !Prefs.ignoreNotch(this)
                    ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT
                    : android.os.Build.VERSION.SDK_INT >= 30
                    ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                    : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }

        // the launcher's choices: the game's 3D resolution (also the window buffer), settings.ini, resolution.txt
        int[] res = Prefs.resolution(this);
        bufW = res[0];
        bufH = res[1];
        curW = bufW;
        curH = bufH;
        Prefs.applyResolution(this);
        Prefs.applyIni(this);

        root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        root.addView(surface, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        touch = new TouchControlsView(this, input, false);
        touch.setVisibility(Prefs.touch(this) ? View.VISIBLE : View.GONE);
        root.addView(touch, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setContentView(root);
        root.setOnApplyWindowInsetsListener((v, ins) -> {
            int pl = 0, pt = 0, pr = 0, pb = 0;
            if (!Prefs.ignoreNotch(this) && android.os.Build.VERSION.SDK_INT >= 28) {
                android.view.DisplayCutout dc = ins.getDisplayCutout();
                if (dc != null) {
                    pl = dc.getSafeInsetLeft(); pt = dc.getSafeInsetTop(); pr = dc.getSafeInsetRight(); pb = dc.getSafeInsetBottom();
                }
            }
            if (v.getPaddingLeft() != pl || v.getPaddingTop() != pt || v.getPaddingRight() != pr || v.getPaddingBottom() != pb)
                v.setPadding(pl, pt, pr, pb);
            return ins;
        });
        root.addOnLayoutChangeListener((v, l, t, r, bt, ol, ot, or, ob) ->
                letterbox(r - l - v.getPaddingLeft() - v.getPaddingRight(), bt - t - v.getPaddingTop() - v.getPaddingBottom()));
        root.requestApplyInsets();
        hideSystemUi();
        listenForRefreshRate();

        // Targeting Android 16+ turns predictive back on: KEYCODE_BACK is no longer delivered and onBackPressed() is not
        // called, so Back (gesture / nav bar) = pause menu goes through a back callback. Older systems keep the key path.
        if (android.os.Build.VERSION.SDK_INT >= 33) {
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, () -> input.tap(InputState.PLUS));
        }
    }

    /** keeps the game's 16:9 (or whatever the buffer is) by sizing the surface inside the black frame */
    private void letterbox(int w, int h) {
        if (w <= 0 || h <= 0) return;
        float want = (float) bufW / bufH;
        int sw = w, sh = h;
        if (!Prefs.fill(this)) {
            if ((float) w / h > want) sw = Math.round(h * want); else sh = Math.round(w / want);
        }
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(sw, sh, android.view.Gravity.CENTER);
        if (surface.getLayoutParams() instanceof FrameLayout.LayoutParams
                && ((FrameLayout.LayoutParams) surface.getLayoutParams()).width == sw
                && ((FrameLayout.LayoutParams) surface.getLayoutParams()).height == sh) return;
        surface.setLayoutParams(lp);
    }

    /** Render scale (Options menu): the renderer draws a smaller buffer; the SurfaceView keeps its size and scales it */
    void setBufferSize(int w, int h) {
        if (w <= 0 || h <= 0 || (w == curW && h == curH)) return;
        curW = w;
        curH = h;
        if (surface != null) surface.getHolder().setFixedSize(w, h);
    }

    /** the display's refresh rate now (it changes when the 30 FPS frame-rate hint switches a 120 Hz panel to 60 or 90) */
    @SuppressWarnings("deprecation")
    private void sendRefreshRate() {
        try {
            android.view.Display d = getWindowManager().getDefaultDisplay();
            if (d != null) NativeBridge.setRefreshRate(d.getRefreshRate());
        } catch (Throwable ignored) {}
    }

    private void listenForRefreshRate() {
        android.hardware.display.DisplayManager dm = (android.hardware.display.DisplayManager) getSystemService(DISPLAY_SERVICE);
        if (dm == null) return;
        displayListener = new android.hardware.display.DisplayManager.DisplayListener() {
            @Override public void onDisplayAdded(int id) {}
            @Override public void onDisplayRemoved(int id) {}
            @Override public void onDisplayChanged(int id) { sendRefreshRate(); }
        };
        dm.registerDisplayListener(displayListener, null);
    }

    @Override protected void onDestroy() {
        android.hardware.display.DisplayManager dm = (android.hardware.display.DisplayManager) getSystemService(DISPLAY_SERVICE);
        if (dm != null && displayListener != null) dm.unregisterDisplayListener(displayListener);
        super.onDestroy();
    }

    private void hideSystemUi() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    @Override public void onWindowFocusChanged(boolean f) {
        super.onWindowFocusChanged(f);
        if (f) hideSystemUi();
    }

    // ---------------------------------------------------------------- surface / lifecycle
    @Override public void surfaceCreated(SurfaceHolder h) {
        h.setFixedSize(curW, curH);   // the compositor scales this buffer to the view: the GPU renders only curW x curH
        sendRefreshRate();
        surfaceUp = true;
        NativeBridge.setSurface(h.getSurface());
        NativeBridge.setPaused(false);
        if (NativeBridge.fatalMessage != null) showFatal(NativeBridge.fatalMessage);
        else NativeBridge.start(GameFiles.gameDir(this).getAbsolutePath(), GameFiles.saveDir(this).getAbsolutePath(), bufW, bufH);
    }
    @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hgt) {}
    @Override public void surfaceDestroyed(SurfaceHolder h) {
        surfaceUp = false;
        NativeBridge.setPaused(true);
        NativeBridge.setSurface(null);
    }
    @Override protected void onPause() {
        super.onPause();
        NativeBridge.setPaused(true);
        input.setPad(0, 0, 0, 0, 0);
        input.setTouch(0, 0, 0, 0, 0);
    }
    @Override protected void onResume() {
        super.onResume();
        sendRefreshRate();
        if (surfaceUp) NativeBridge.setPaused(false);
    }

    void showFatal(String msg) {
        TextView t = new TextView(this);
        t.setText(msg + "\n\nTap to go back.");
        t.setTextColor(Color.WHITE);
        t.setBackgroundColor(Color.BLACK);
        t.setTextSize(18);
        t.setPadding(48, 48, 48, 48);
        t.setOnClickListener(v -> finishAndRemoveTask());
        root.addView(t, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    // ---------------------------------------------------------------- gamepad
    private long padButtons;

    private static boolean isPad(InputDevice d) {
        if (d == null) return false;
        int s = d.getSources();
        return (s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    /** Xbox-style Android layout -> the Switch bit the game port expects (Android A = bottom = Switch B) */
    private static long bit(int key) {
        switch (key) {
            case KeyEvent.KEYCODE_BUTTON_A: return InputState.B;
            case KeyEvent.KEYCODE_BUTTON_B: return InputState.A;
            case KeyEvent.KEYCODE_BUTTON_X: return InputState.Y;
            case KeyEvent.KEYCODE_BUTTON_Y: return InputState.X;
            case KeyEvent.KEYCODE_BUTTON_L1: return InputState.L;
            case KeyEvent.KEYCODE_BUTTON_R1: return InputState.R;
            case KeyEvent.KEYCODE_BUTTON_L2: return InputState.ZL;
            case KeyEvent.KEYCODE_BUTTON_R2: return InputState.ZR;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return InputState.STICK_L;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return InputState.STICK_R;
            case KeyEvent.KEYCODE_BUTTON_START: return InputState.PLUS;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return InputState.MINUS;
            case KeyEvent.KEYCODE_DPAD_UP: return InputState.UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return InputState.DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return InputState.LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return InputState.RIGHT;
            default: return 0;
        }
    }

    private int lx, ly, rx, ry;

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        int k = e.getKeyCode();
        if (k == KeyEvent.KEYCODE_BACK) {  // Back = pause menu
            if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) input.tap(InputState.PLUS);
            return true;
        }
        long b = bit(k);
        if (b != 0 && (isPad(e.getDevice()) || (e.getSource() & InputDevice.SOURCE_DPAD) != 0)) {
            if (touch.getVisibility() == View.VISIBLE) touch.setVisibility(View.GONE);  // a pad is in use: hide the overlay
            if (e.getAction() == KeyEvent.ACTION_DOWN) padButtons |= b; else if (e.getAction() == KeyEvent.ACTION_UP) padButtons &= ~b;
            input.setPad(padButtons, lx, ly, rx, ry);
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    private static float axis(MotionEvent e, InputDevice d, int a) {
        InputDevice.MotionRange r = d.getMotionRange(a, e.getSource());
        if (r == null) return 0;
        float v = e.getAxisValue(a);
        return Math.abs(v) > Math.max(r.getFlat(), 0.08f) ? v : 0;
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        InputDevice d = e.getDevice();
        if (e.getAction() == MotionEvent.ACTION_MOVE && isPad(d)) {
            lx = Math.round(axis(e, d, MotionEvent.AXIS_X) * 32767);
            ly = Math.round(-axis(e, d, MotionEvent.AXIS_Y) * 32767);   // Android y is down, libnx y is up
            int ax = d.getMotionRange(MotionEvent.AXIS_Z, e.getSource()) != null ? MotionEvent.AXIS_Z : MotionEvent.AXIS_RX;
            int ay = d.getMotionRange(MotionEvent.AXIS_RZ, e.getSource()) != null ? MotionEvent.AXIS_RZ : MotionEvent.AXIS_RY;
            rx = Math.round(axis(e, d, ax) * 32767);
            ry = Math.round(-axis(e, d, ay) * 32767);
            long b = padButtons & ~(InputState.UP | InputState.DOWN | InputState.LEFT | InputState.RIGHT | InputState.ZL | InputState.ZR);
            b |= padButtons & (InputState.UP | InputState.DOWN | InputState.LEFT | InputState.RIGHT);
            float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X), hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
            if (hx < -0.5f) b |= InputState.LEFT; else if (hx > 0.5f) b |= InputState.RIGHT;
            if (hy < -0.5f) b |= InputState.UP; else if (hy > 0.5f) b |= InputState.DOWN;
            float lt = Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE));
            float rt = Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS));
            if (lt > 0.4f) b |= InputState.ZL;
            if (rt > 0.4f) b |= InputState.ZR;
            input.setPad(b, lx, ly, rx, ry);
            return true;
        }
        return super.dispatchGenericMotionEvent(e);
    }
}
