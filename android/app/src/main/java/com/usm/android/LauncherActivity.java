package com.usm.android;

import android.animation.ObjectAnimator;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Matrix;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.util.DisplayMetrics;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.function.Consumer;
import java.util.function.IntConsumer;

/**
 * Start screen.
 *  1. Title: the game art with the logo in its empty half, "Ported by Revilxh", and a pulsing "Tap to enter".
 *  2. Without game files: import them. With them: Home (Play / Settings).
 *  3. Settings: a tabbed panel that mirrors the game's built-in options menu (draw distance, fog, texture quality, FXAA,
 *     sharpening, frame rate, frame generation, traffic, camera, rumble, intro skip ...) plus the Android-only
 *     display and touch-control options. Everything is written to the game's settings.ini when Play is pressed.
 */
public class LauncherActivity extends Activity {
    private static final int REQ_TREE = 1, REQ_MOD = 2;

    // palette taken from the artwork: suit red, symbiote violet, chrome from the logo
    private static final int RED = Color.rgb(229, 37, 42);
    private static final int VIOLET = Color.rgb(98, 74, 196);
    private static final int VIOLET_LIGHT = Color.rgb(168, 150, 245);
    private static final int CHROME = Color.rgb(224, 228, 238);
    private static final int MUTED = Color.rgb(148, 150, 170);
    private static final int PANEL = Color.argb(240, 9, 8, 19);
    private static final int ROW = Color.argb(255, 21, 18, 36);

    private static final int HOME = 0, SETTINGS = 1;
    private static final String[] TABS = {"Display", "Graphics", "Performance", "Controls", "Gameplay", "System", "Mods"};

    /** how far into the artwork (0..1 of its width) the empty black half reaches */
    private static final float ART_START = 0.70f;

    // controller reference, same Xbox-layout mapping the in-game menu lists
    private static final String[][] PAD_MAP = {
            {"Jump", "A"}, {"Wall crawl / sprint", "B"}, {"Punch / light attack", "X"}, {"Kick / heavy attack", "Y"},
            {"Web zip", "LB / LT"}, {"Web swing", "RB / RT"}, {"Pause", "Start"}, {"City map", "Left stick click"},
            {"Center camera", "Right stick click"}};

    private ImageView bg;
    private FrameLayout leftPane;
    private TextView status, resInfo;
    private SharedPreferences prefs;
    private ObjectAnimator pulse;
    private volatile boolean busy;
    private String note;        // a message to keep showing after a re-render (import result)
    private boolean entered;    // the title screen was tapped
    private int screen = HOME;
    private int tab = 0;

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private int shortSide() {
        DisplayMetrics dm = getResources().getDisplayMetrics();
        return Math.min(dm.widthPixels, dm.heightPixels);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        prefs = Prefs.p(this);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        bg = new ImageView(this);
        bg.setScaleType(ImageView.ScaleType.MATRIX);   // positioned in fit(): pinned right so the art never gets cropped
        bg.setImageResource(R.drawable.launcher_bg);
        root.addView(bg, new FrameLayout.LayoutParams(-1, -1));
        leftPane = new FrameLayout(this);
        root.addView(leftPane, new FrameLayout.LayoutParams(dp(360), -1));
        root.setOnClickListener(v -> { if (!entered) enter(); });
        root.addOnLayoutChangeListener((v, l, t, r, bt, ol, ot, or, ob) -> fit(r - l, bt - t));
        setContentView(root);
    }

    /**
     * The art is drawn as tall as the screen and pinned to the right edge; whatever is left over on the left is black
     * (as is the picture's own left side), so every aspect ratio shows both characters in full. The content column
     * takes the space to the left of the characters.
     */
    private void fit(int w, int h) {
        if (w <= 0 || h <= 0) return;
        Drawable d = bg.getDrawable();
        if (d == null || d.getIntrinsicWidth() <= 0) return;
        float iw = d.getIntrinsicWidth(), ih = d.getIntrinsicHeight();
        float sc = h / ih;
        Matrix m = new Matrix();
        m.setScale(sc, sc);
        m.postTranslate(w - iw * sc, 0);
        bg.setImageMatrix(m);

        float artLeft = w - iw * sc * (1f - ART_START);
        int lw = Math.min(w, Math.max(dp(300), Math.round(artLeft) - dp(12)));
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) leftPane.getLayoutParams();
        if (lp.width != lw) { lp.width = lw; leftPane.setLayoutParams(lp); }
    }

    @Override
    protected void onResume() {
        super.onResume();
        render();
    }

    @Override
    public void onWindowFocusChanged(boolean f) {
        super.onWindowFocusChanged(f);
        if (f) getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    @Override
    public boolean onKeyDown(int code, KeyEvent e) {
        // a gamepad's A / Start also gets you past the title
        if (!entered && code != KeyEvent.KEYCODE_BACK && code != KeyEvent.KEYCODE_VOLUME_UP && code != KeyEvent.KEYCODE_VOLUME_DOWN) {
            enter();
            return true;
        }
        return super.onKeyDown(code, e);
    }

    // Back from Settings returns to Home. Predictive back (on by default when targeting Android 16+) no longer calls
    // onBackPressed(), so on API 33+ a back callback is registered only while Settings is showing (elsewhere the system's
    // default back applies); onBackPressed() stays for older systems.
    private Object backCb;   // android.window.OnBackInvokedCallback, typed Object so old systems never load that class

    private void syncBackCallback() {
        if (Build.VERSION.SDK_INT < 33) return;
        boolean want = entered && screen == SETTINGS;
        android.window.OnBackInvokedDispatcher d = getOnBackInvokedDispatcher();
        if (want && backCb == null) {
            android.window.OnBackInvokedCallback cb = () -> { screen = HOME; render(); };
            backCb = cb;
            d.registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb);
        } else if (!want && backCb != null) {
            d.unregisterOnBackInvokedCallback((android.window.OnBackInvokedCallback) backCb);
            backCb = null;
        }
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (entered && screen == SETTINGS) { screen = HOME; render(); return; }
        super.onBackPressed();
    }

    private void enter() {
        entered = true;
        render();
        leftPane.setAlpha(0f);
        leftPane.animate().alpha(1f).setDuration(260).start();
    }

    // ------------------------------------------------------------------------------------------ small widgets
    private Typeface cond(boolean bold) { return Typeface.create("sans-serif-condensed", bold ? Typeface.BOLD : Typeface.NORMAL); }

    private TextView label(String s, int sp, int color) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        return t;
    }

    private GradientDrawable box(int fill, int radiusDp, int stroke, int strokeDp) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(dp(radiusDp));
        if (strokeDp > 0) g.setStroke(dp(strokeDp), stroke);
        return g;
    }

    private Drawable pressable(int fill, int radiusDp, int stroke, int strokeDp) {
        return new RippleDrawable(ColorStateList.valueOf(Color.argb(70, 255, 255, 255)),
                box(fill, radiusDp, stroke, strokeDp), box(Color.WHITE, radiusDp, 0, 0));
    }

    private ImageView logo(float maxHeightFraction) {
        ImageView i = new ImageView(this);
        i.setImageResource(R.drawable.launcher_logo);
        i.setScaleType(ImageView.ScaleType.FIT_CENTER);
        i.setAdjustViewBounds(true);
        i.setMaxHeight(Math.round(shortSide() * maxHeightFraction));
        i.setContentDescription("Ultimate Spider-Man");
        return i;
    }

    private TextView credit(int sp) {
        TextView t = label("Ported by Revilxh", sp, CHROME);
        t.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        t.setLetterSpacing(0.08f);
        t.setGravity(Gravity.CENTER);
        return t;
    }

    private TextView bigButton(String text, boolean primary, Runnable r) {
        TextView t = label(text, primary ? 22 : 16, primary ? Color.WHITE : CHROME);
        t.setTypeface(cond(true));
        t.setLetterSpacing(0.12f);
        t.setGravity(Gravity.CENTER);
        t.setBackground(primary ? pressable(RED, 10, 0, 0) : pressable(Color.argb(140, 12, 10, 24), 10, VIOLET, 1));
        t.setOnClickListener(v -> r.run());
        return t;
    }

    private LinearLayout.LayoutParams lp(int w, int h, int topDp) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, h);
        p.topMargin = dp(topDp);
        return p;
    }

    private void updateResInfo() {
        if (resInfo == null) return;
        int[] r = Prefs.resolution(this);
        resInfo.setText("The game renders at " + r[0] + " x " + r[1]);
    }

    // ------------------------------------------------------------------------------------------ screens
    private void render() {
        if (pulse != null) { pulse.cancel(); pulse = null; }
        leftPane.removeAllViews();
        status = null;
        resInfo = null;
        boolean access = StorageAccess.granted(this);
        if (access) StorageAccess.migrate(this);
        boolean ready = access && GameFiles.isReady(this) && !busy;
        if (!ready) screen = HOME;
        syncBackCallback();
        if (!entered) titleScreen();
        else if (!access) accessScreen();
        else if (!ready) setupScreen();
        else if (screen == SETTINGS) settingsScreen();
        else homeScreen();
    }

    /** the logo in the black half of the art, the credit, and a pulsing prompt */
    private void titleScreen() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER);
        col.setPadding(dp(28), dp(16), dp(28), dp(16));

        ImageView lg = logo(0.52f);
        col.addView(lg, new LinearLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));
        TextView by = credit(16);
        col.addView(by, lp(-1, -2, 14));
        TextView tap = label("Tap to enter", 20, RED);
        tap.setTypeface(cond(true));
        tap.setLetterSpacing(0.16f);
        tap.setGravity(Gravity.CENTER);
        col.addView(tap, lp(-1, -2, 20));
        leftPane.addView(col, new FrameLayout.LayoutParams(-1, -1));

        // one reveal: the logo settles in, then the credit, then the prompt starts to pulse
        lg.setAlpha(0f); lg.setScaleX(0.94f); lg.setScaleY(0.94f);
        by.setAlpha(0f);
        tap.setAlpha(0f);
        lg.animate().alpha(1f).scaleX(1f).scaleY(1f).setDuration(700).start();
        by.animate().alpha(1f).setStartDelay(450).setDuration(450).start();
        tap.animate().alpha(1f).setStartDelay(850).setDuration(400).withEndAction(() -> {
            if (entered) return;
            pulse = ObjectAnimator.ofFloat(tap, "alpha", 1f, 0.3f);
            pulse.setDuration(1000);
            pulse.setRepeatCount(ObjectAnimator.INFINITE);
            pulse.setRepeatMode(ObjectAnimator.REVERSE);
            pulse.start();
        }).start();
    }

    /** shown after the title until storage access is granted: settings and saves can't be written without it */
    private void accessScreen() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER);
        col.setPadding(dp(28), dp(12), dp(28), dp(12));
        col.addView(logo(0.30f), new LinearLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));

        boolean settingsOnly = StorageAccess.mustOpenAppSettings(this);
        TextView msg = label("Storage permission needed\n", 15, CHROME);
        msg.setTypeface(cond(true));
        msg.setGravity(Gravity.CENTER);
        col.addView(msg, lp(-1, -2, 10));
        TextView why = label("Your settings and game progress are saved to a folder you can see and back up:\n"
                + StorageAccess.sharedSaveDir().getPath() + "\n\n"
                + (Build.VERSION.SDK_INT >= 30
                ? "Tap Grant access, switch on \"Allow access to manage all files\" for this app, then come back."
                : settingsOnly ? "Open App info, choose Permissions > Files and media (or Storage), and allow it."
                : "Tap Grant access and allow the permission."), 12, MUTED);
        why.setGravity(Gravity.CENTER);
        col.addView(why, lp(-1, -2, 0));

        col.addView(bigButton(settingsOnly ? "Open app settings" : "Grant access", true, () -> {
            if (settingsOnly) { StorageAccess.openAppSettings(this); return; }
            prefs.edit().putBoolean("asked_storage", true).apply();
            StorageAccess.request(this);
        }), lp(dp(260), dp(50), 14));
        leftPane.addView(col, new FrameLayout.LayoutParams(-1, -1));
    }

    private void setupScreen() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER);
        col.setPadding(dp(28), dp(12), dp(28), dp(12));
        col.addView(logo(0.30f), new LinearLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));

        status = label("", 13, MUTED);
        status.setGravity(Gravity.CENTER);
        col.addView(status, lp(-1, -2, 12));

        TextView imp = bigButton("Select game folder", false, () ->
                startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQ_TREE));
        imp.setEnabled(!busy);
        imp.setAlpha(busy ? 0.4f : 1f);
        col.addView(imp, lp(dp(260), dp(46), 12));

        if (!busy) {
            status.setText((note != null ? note + "\n\n" : "")
                    + "No game files yet. This app does not include the game: pick the folder with USM.exe and Data from your "
                    + "own PC copy of Ultimate Spider-Man (2005), or copy them with a file manager or from a PC into:\n"
                    + GameFiles.mediaGameDir(this));
        }
        leftPane.addView(col, new FrameLayout.LayoutParams(-1, -1));
    }

    private void homeScreen() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER);
        col.setPadding(dp(28), dp(12), dp(28), dp(12));
        col.addView(logo(0.40f), new LinearLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));

        if (note != null) {
            status = label(note, 12, MUTED);
            status.setGravity(Gravity.CENTER);
            col.addView(status, lp(-1, -2, 8));
        }
        col.addView(bigButton("PLAY", true, () -> startActivity(new Intent(this, GameActivity.class))), lp(dp(260), dp(54), 16));
        col.addView(bigButton("Settings", false, () -> { screen = SETTINGS; render(); }), lp(dp(260), dp(44), 10));
        TextView by = credit(12);
        by.setTextColor(MUTED);
        col.addView(by, lp(-1, -2, 14));
        leftPane.addView(col, new FrameLayout.LayoutParams(-1, -1));
    }

    // ------------------------------------------------------------------------------------------ settings panel
    private void settingsScreen() {
        Prefs.syncFromGame(this);   // values saved in the game's own Options menu
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setBackground(box(PANEL, 16, Color.argb(160, 98, 74, 196), 1));
        panel.setPadding(dp(14), dp(8), dp(14), dp(8));

        // header
        LinearLayout head = new LinearLayout(this);
        head.setOrientation(LinearLayout.HORIZONTAL);
        head.setGravity(Gravity.CENTER_VERTICAL);
        TextView back = label("‹  Back", 14, CHROME);
        back.setGravity(Gravity.CENTER);
        back.setPadding(dp(10), 0, dp(14), 0);
        back.setBackground(pressable(Color.TRANSPARENT, 8, 0, 0));
        back.setOnClickListener(v -> { screen = HOME; render(); });
        head.addView(back, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(38)));
        TextView title = label("Settings", 19, CHROME);
        title.setTypeface(cond(true));
        title.setLetterSpacing(0.06f);
        title.setPadding(dp(6), 0, 0, 0);
        head.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        panel.addView(head, new LinearLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));

        // tabs
        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        final TextView[] names = new TextView[TABS.length];
        final View[] bars = new View[TABS.length];
        for (int i = 0; i < TABS.length; i++) {
            LinearLayout cell = new LinearLayout(this);
            cell.setOrientation(LinearLayout.VERTICAL);
            names[i] = label(TABS[i], 11, MUTED);
            names[i].setGravity(Gravity.CENTER);
            names[i].setSingleLine(true);
            names[i].setPadding(dp(2), dp(8), dp(2), dp(7));
            bars[i] = new View(this);
            bars[i].setBackgroundColor(RED);
            cell.addView(names[i], new LinearLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));
            cell.addView(bars[i], new LinearLayout.LayoutParams(-1, dp(2)));
            tabs.addView(cell, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        }
        panel.addView(tabs, lp(-1, -2, 4));
        View rule = new View(this);
        rule.setBackgroundColor(Color.argb(90, 168, 150, 245));
        panel.addView(rule, new LinearLayout.LayoutParams(-1, 1));

        // page
        final LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(2), 0, dp(10));
        final ScrollView sv = new ScrollView(this);
        sv.setVerticalScrollBarEnabled(false);
        sv.addView(page, new FrameLayout.LayoutParams(-1, ViewGroup.LayoutParams.WRAP_CONTENT));
        panel.addView(sv, new LinearLayout.LayoutParams(-1, 0, 1f));

        final IntConsumer[] select = new IntConsumer[1];
        select[0] = i -> {
            tab = i;
            for (int k = 0; k < TABS.length; k++) {
                names[k].setTextColor(k == i ? CHROME : MUTED);
                names[k].setTypeface(Typeface.create("sans-serif-medium", k == i ? Typeface.BOLD : Typeface.NORMAL));
                bars[k].setVisibility(k == i ? View.VISIBLE : View.INVISIBLE);
            }
            page.removeAllViews();
            resInfo = null;
            fillTab(page, i, () -> select[0].accept(tab));
            sv.scrollTo(0, 0);
        };
        for (int i = 0; i < TABS.length; i++) {
            final int idx = i;
            ((View) names[i].getParent()).setOnClickListener(v -> select[0].accept(idx));
        }
        select[0].accept(Math.max(0, Math.min(TABS.length - 1, tab)));

        FrameLayout.LayoutParams plp = new FrameLayout.LayoutParams(-1, -1);
        plp.setMargins(dp(8), dp(10), 0, dp(10));
        leftPane.addView(panel, plp);
    }

    private void fillTab(LinearLayout p, int which, Runnable refresh) {
        switch (which) {
            case 0:   // Display (Android only)
                section(p, "Screen");
                choice(p, "Aspect ratio", null, Prefs.ASPECT_NAMES, "aspect", 0, this::updateResInfo);
                choice(p, "HUD width", "Undoes the HUD stretching on wide screens (4:3 proportions, left and right items stay at the edges of this width); the 3D still fills the screen. Off = stretched as the game draws it", Prefs.HUD_NAMES, "hudar", 1, null);
                choice(p, "Internal resolution", null, Prefs.HEIGHT_NAMES, "height", 2, this::updateResInfo);
                resInfo = hint(p, "");
                updateResInfo();
                toggle(p, "Stretch to fill the screen", "Off keeps the aspect ratio with black bars", "fill", false, null);
                toggle(p, "Ignore notch / camera cut-out", "Draw full screen underneath it", "ignorenotch", false, null);
                hint(p, "Wider than 16:9 is experimental. Use HUD width to keep the HUD from stretching.");
                break;
            case 1:   // Graphics
                section(p, "World");
                choice(p, "Draw distance", "How far the city is drawn before fog", Prefs.VIEW_DIST_NAMES, "viewdist", 5, null);
                toggle(p, "Far city fog", "Distance fog over Manhattan", "fog", true, null);
                choice(p, "Far object distance", "How far buildings, tunnels and props are built, as in FusionFix. 1 is the game's own (fastest), 2 is FusionFix (farthest, heaviest), 3 balanced sits between (restart)", Prefs.FAR_OBJ_NAMES, "drawdist", 0, null);
                choice(p, "Texture quality", "Smaller textures use less memory and bandwidth on a mid-range GPU (restart)", Prefs.TEXQ_NAMES, "texq", 0, null);
                section(p, "Image quality");
                choice(p, "Anti-aliasing (FXAA)", "Smooths jagged edges", Prefs.FXAA_NAMES, "fxaa", 0, null);
                choice(p, "Rescaling / sharpening", "Image reconstruction when upscaling", Prefs.SHARPEN_NAMES, "sharpen", 0, null);
                choice(p, "Anisotropic filtering", "Sharper roads and walls seen at an angle", Prefs.ANISO_NAMES, "aniso", 2, null);
                section(p, "Experimental (restart the game)");
                choice(p, "GPU capabilities", "High Quality offers the game its shader 2.0 paths; effects the port cannot translate yet are skipped", Prefs.CAPS_NAMES, "hqcaps", 0, null);
                toggle(p, "Detailed shadows", "The game's own detailed-shadows option", "shadows", false, null);
                toggle(p, "Chrome reflections", "The game's shiny reflection pass", "chrome", false, null);
                break;
            case 2:   // Performance
                section(p, "Frame rate");
                choice(p, "Frame rate cap", "Interpolated = 30 real + 30 blended frames; native = real 60 (heavy)", Prefs.FPS_NAMES, "fps", 4, null);
                toggle(p, "Frame generation", "Experimental: adds in-between frames", "fgen", false, null);
                toggle(p, "VSync", null, "vsync", true, null);
                toggle(p, "Show FPS counter", null, "showfps", false, null);
                section(p, "City");
                choice(p, "Traffic & pedestrians", "Lower is lighter on the CPU", Prefs.DENSITY_NAMES, "density", 4, null);
                prefs.edit().putBoolean("culling", Prefs.culling(this)).apply();   // culling.txt is the truth: the game's menu may have changed it
                toggle(p, "Enable culling", "Skips the city beyond the draw distance, where fog hides it: more FPS. Needs a draw distance below Max. Writes culling.txt", "culling", false, on -> Prefs.setCulling(this, on));
                section(p, "Stutter prevention");
                toggle(p, "Shader cache", "Keeps compiled shaders on disk, so each one is compiled once, not every launch", "shadercache", true, on -> refresh.run());
                toggle(p, "Pre-load shaders at start", "Links every cached shader while the game loads, so none stalls a frame later", "shaderwarm", true, null);
                long[] ci = Prefs.shaderCacheInfo(this);
                hint(p, ci[0] == 0 ? "Nothing cached yet. The cache fills as you play (a few stutters on the first run), then stays smooth."
                        : ci[0] + " shaders cached (" + (ci[1] / 1024) + " KB). Clear it after a GPU driver or game update.");
                action(p, "Clear shader cache", true, () -> {
                    int n = Prefs.clearShaderCache(this);
                    Toast.makeText(this, n + " cached shaders removed", Toast.LENGTH_SHORT).show();
                    refresh.run();
                });
                break;
            case 3:   // Controls
                section(p, "Control scheme");
                toggle(p, "On-screen touch controls", "Turn off when you play with a gamepad", "touch", true, null);
                choice(p, "Touch control style", null, Prefs.TOUCH_STYLE_NAMES, "tcstyle", 0, null);
                action(p, "Edit touch layout", false, () -> startActivity(new Intent(this, LayoutEditorActivity.class)));
                action(p, "Reset touch layout", false, () -> {
                    SharedPreferences.Editor e = prefs.edit();
                    for (String k : prefs.getAll().keySet()) if (k.startsWith("tc_")) e.remove(k);
                    e.apply();
                    Toast.makeText(this, "Touch layout reset", Toast.LENGTH_SHORT).show();
                });
                section(p, "Camera");
                toggle(p, "Invert camera X", null, "invx", false, null);
                toggle(p, "Invert camera Y", null, "invy", false, null);
                choice(p, "Look sensitivity", null, Prefs.SENS_NAMES, "sens", 2, null);
                section(p, "Buttons");
                toggle(p, "Swap Jump / Action", "Off: B jumps, A acts. On: A jumps, B acts", "swapab", false, null);
                toggle(p, "Vibration", "Rumble on hits and web swinging", "rumble", true, null);
                section(p, "Gamepad layout");
                padMap(p);
                break;
            case 4:   // Gameplay (the game's QoL tab)
                section(p, "Quality of life");
                toggle(p, "Skip intro movies", "Go straight past the splash screens", "skipintro", false, null);
                break;
            default:  // System
                section(p, "Game files");
                hint(p, GameFiles.mediaGameDir(this).getPath());
                action(p, "Change game folder", false, () ->
                        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQ_TREE));
                section(p, "Settings and saves");
                hint(p, GameFiles.saveDir(this).getPath());
                action(p, "Reset settings to defaults", true, () ->
                        new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                                .setTitle("Reset settings?")
                                .setMessage("Every launcher setting goes back to its default. Your touch layout is kept.")
                                .setNegativeButton("Cancel", null)
                                .setPositiveButton("Reset", (d, w) -> {
                                    SharedPreferences.Editor e = prefs.edit();
                                    for (String k : Prefs.DEFAULT_KEYS) e.remove(k);
                                    e.apply();
                                    Prefs.resetIni(this);
                                    refresh.run();
                                }).show());
                hint(p, "Settings you changed here are written to the game's settings.ini when you press Play. If you save in the game's own Options menu instead, those values show up here next time (unless you changed them here too: then this screen wins).");
                section(p, "Debug");
                toggle(p, "Write session log", "Detailed diagnostics in log.txt", "log", false, null);
                break;
            case 6:
                modsTab(p, refresh);
                break;
        }
    }

    private void modsTab(LinearLayout p, Runnable refresh) {
        section(p, "Mods");
        action(p, "Import mods (.tpf / .zip)", false, () -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                    .putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
            startActivityForResult(i, REQ_MOD);
        });
        if (note != null) hint(p, note);
        java.util.List<File> mods = TexmodMods.list(this);
        if (mods.isEmpty()) hint(p, "No mods yet.");
        for (File m : mods) modRow(p, m, refresh);
        hint(p, "Changes apply the next time the game starts. Hold a mod to delete it. If two mods change the same texture, the later name wins.");
    }

    private void modRow(LinearLayout p, File mod, Runnable refresh) {
        LinearLayout r = row(p);
        r.addView(textBlock(TexmodMods.title(mod), (mod.length() >> 10) + " KB"),
                new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        Switch sw = new Switch(this);
        sw.setThumbTintList(new ColorStateList(new int[][]{{android.R.attr.state_checked}, {}}, new int[]{RED, Color.rgb(170, 172, 190)}));
        sw.setChecked(TexmodMods.enabled(mod));
        sw.setClickable(false);
        r.addView(sw, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(44)));
        r.setBackground(pressable(ROW, 10, 0, 0));
        r.setOnClickListener(v -> {
            if (!TexmodMods.setEnabled(mod, !TexmodMods.enabled(mod)))
                Toast.makeText(this, "Could not change this mod", Toast.LENGTH_SHORT).show();
            applyMods();
            refresh.run();   // the file was renamed: rebuild the rows
        });
        r.setOnLongClickListener(v -> {
            new AlertDialog.Builder(this).setTitle("Delete " + TexmodMods.title(mod) + "?")
                    .setNegativeButton("Cancel", null)
                    .setPositiveButton("Delete", (d, w) -> { mod.delete(); applyMods(); refresh.run(); }).show();
            return true;
        });
    }

    private void applyMods() {
        String bad = ModApply.rebuild(this);   // a few MB: quick enough to do on the tap
        note = bad.isEmpty() ? null : bad.trim();
    }

    private void importMods(Intent data) {
        java.util.List<Uri> uris = new java.util.ArrayList<>();
        if (data.getClipData() != null)
            for (int i = 0; i < data.getClipData().getItemCount(); i++) uris.add(data.getClipData().getItemAt(i).getUri());
        else if (data.getData() != null) uris.add(data.getData());
        note = "Importing…";
        render();
        new Thread(() -> {
            StringBuilder bad = new StringBuilder();
            int ok = 0;
            for (Uri u : uris) {
                String why = TexmodMods.importFile(this, u);
                if (why == null) ok++;
                else bad.append('\n').append(why);
            }
            final String m = "Imported " + ok + " of " + uris.size() + bad + ModApply.rebuild(this);
            runOnUiThread(() -> { note = m; render(); });
        }).start();
    }

    // ------------------------------------------------------------------------------------------ settings rows
    private void section(LinearLayout p, String s) {
        TextView t = label(s, 13, VIOLET_LIGHT);
        t.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        t.setLetterSpacing(0.04f);
        p.addView(t, lp(-1, -2, p.getChildCount() == 0 ? 8 : 16));
    }

    private TextView hint(LinearLayout p, String s) {
        TextView t = label(s, 11, MUTED);
        p.addView(t, lp(-1, -2, 6));
        return t;
    }

    private LinearLayout row(LinearLayout p) {
        LinearLayout r = new LinearLayout(this);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setMinimumHeight(dp(52));
        r.setPadding(dp(12), dp(4), dp(6), dp(4));
        r.setBackground(box(ROW, 10, 0, 0));
        p.addView(r, lp(-1, -2, 6));
        return r;
    }

    private LinearLayout textBlock(String name, String help) {
        LinearLayout b = new LinearLayout(this);
        b.setOrientation(LinearLayout.VERTICAL);
        b.addView(label(name, 14, CHROME));
        if (help != null) {
            TextView h = label(help, 11, MUTED);
            h.setPadding(0, dp(1), 0, 0);
            b.addView(h);
        }
        return b;
    }

    /** a stepper: tap the arrows or the value to move through the options (the same lists the in-game menu has) */
    private void choice(LinearLayout p, String name, String help, String[] items, String key, int def, Runnable after) {
        final int[] cur = {Math.max(0, Math.min(items.length - 1, prefs.getInt(key, def)))};
        LinearLayout r = row(p);
        r.addView(textBlock(name, help), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        final TextView val = label(items[cur[0]], 13, CHROME);
        val.setGravity(Gravity.CENTER);
        val.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        val.setMinWidth(dp(96));
        val.setMaxWidth(dp(150));
        TextView prev = arrow("‹"), next = arrow("›");
        final Runnable apply = () -> {
            val.setText(items[cur[0]]);
            prefs.edit().putInt(key, cur[0]).apply();
            if (after != null) after.run();
        };
        prev.setOnClickListener(v -> { cur[0] = (cur[0] + items.length - 1) % items.length; apply.run(); });
        View.OnClickListener fwd = v -> { cur[0] = (cur[0] + 1) % items.length; apply.run(); };
        next.setOnClickListener(fwd);
        val.setOnClickListener(fwd);
        r.addView(prev, new LinearLayout.LayoutParams(dp(38), dp(44)));
        r.addView(val, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(44)));
        r.addView(next, new LinearLayout.LayoutParams(dp(38), dp(44)));
    }

    private TextView arrow(String s) {
        TextView t = label(s, 24, RED);
        t.setGravity(Gravity.CENTER);
        t.setBackground(pressable(Color.TRANSPARENT, 22, 0, 0));
        return t;
    }

    private void toggle(LinearLayout p, String name, String help, String key, boolean def, Consumer<Boolean> after) {
        LinearLayout r = row(p);
        r.addView(textBlock(name, help), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        Switch sw = new Switch(this);
        sw.setThumbTintList(new ColorStateList(new int[][]{{android.R.attr.state_checked}, {}}, new int[]{RED, Color.rgb(170, 172, 190)}));
        sw.setTrackTintList(new ColorStateList(new int[][]{{android.R.attr.state_checked}, {}}, new int[]{Color.argb(130, 229, 37, 42), Color.argb(90, 255, 255, 255)}));
        sw.setChecked(prefs.getBoolean(key, def));
        sw.setClickable(false);   // the whole row is the target
        sw.setOnCheckedChangeListener((v, on) -> {
            prefs.edit().putBoolean(key, on).apply();
            if (after != null) after.accept(on);
        });
        r.addView(sw, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(44)));
        r.setBackground(pressable(ROW, 10, 0, 0));
        r.setOnClickListener(v -> sw.toggle());
    }

    private void action(LinearLayout p, String text, boolean danger, Runnable r) {
        TextView t = label(text, 14, danger ? Color.rgb(255, 120, 120) : CHROME);
        t.setGravity(Gravity.CENTER);
        t.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        t.setBackground(pressable(Color.TRANSPARENT, 10, danger ? Color.argb(170, 229, 37, 42) : VIOLET, 1));
        t.setOnClickListener(v -> r.run());
        p.addView(t, lp(-1, dp(44), 6));
    }

    private void padMap(LinearLayout p) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(12), dp(6), dp(12), dp(6));
        card.setBackground(box(ROW, 10, 0, 0));
        for (String[] m : PAD_MAP) {
            LinearLayout r = new LinearLayout(this);
            r.setOrientation(LinearLayout.HORIZONTAL);
            r.setPadding(0, dp(5), 0, dp(5));
            r.addView(label(m[0], 13, CHROME), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            TextView k = label(m[1], 13, VIOLET_LIGHT);
            k.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            r.addView(k);
            card.addView(r);
        }
        p.addView(card, lp(-1, -2, 6));
        hint(p, "Xbox layout. With a gamepad connected, Minus (or L + R + Plus) opens the in-game options overlay.");
    }

    @Override
    public void onRequestPermissionsResult(int req, String[] perms, int[] results) {
        super.onRequestPermissionsResult(req, perms, results);
        render();
    }

    // ------------------------------------------------------------------------------------------ import
    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_MOD) {
            if (res == RESULT_OK && data != null) importMods(data);
            return;
        }
        if (req != REQ_TREE || res != RESULT_OK || data == null || data.getData() == null) return;
        final Uri tree = data.getData();
        busy = true;
        note = null;
        render();
        new Thread(() -> {
            String msg = null;
            try {
                GameFiles.importTree(this, tree, (what, bytes) -> runOnUiThread(() -> {
                    if (status != null) status.setText("Copying… " + (bytes >> 20) + " MB\n" + what);
                }));
                File exe = GameFiles.child(GameFiles.gameDir(this), "USM.exe");
                if (exe != null && !GameFiles.EXE_SHA256.equalsIgnoreCase(GameFiles.exeSha256(exe)))
                    msg = "Imported, but this USM.exe is not the supported version (SHA-256 mismatch). The port was "
                            + "recompiled from one specific executable and will most likely crash with another.";
            } catch (Exception e) {
                msg = "Import failed: " + e.getMessage();
            }
            final String m = msg;
            runOnUiThread(() -> {
                busy = false;
                note = m;
                render();   // with the files in place this shows the home screen
            });
        }).start();
    }
}
