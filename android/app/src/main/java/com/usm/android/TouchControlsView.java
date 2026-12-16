package com.usm.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.util.SparseArray;
import android.view.MotionEvent;
import android.view.View;

import java.io.InputStream;
import java.util.function.Consumer;

/**
 * On-screen controls (landscape): a floating move stick on the left, camera by dragging the right half, face buttons
 * bottom right, web buttons above them, Pause / Map / Menu at the top. Buttons are named for the Switch bit the port
 * expects (README controls table). While the game's options menu is open (NativeBridge.menuOpen) the overlay switches to
 * menu mode: a D-pad, SELECT (A) / BACK (B), TAB < / TAB > (L / R) and CLOSE, since the menu is driven by those. Positions, per-button size, overall size and opacity come from the launcher's layout
 * editor (SharedPreferences "usm": tc_<label>_x / _y / _s, tc_scale, tc_alpha); in edit mode buttons can be dragged.
 *
 * Styles (pref "tcstyle"): 0 = the round labelled buttons above, 1 = Xbox, 2 = DualShock 4. The two pad styles are a
 * full on-screen gamepad drawn from the icons in assets/touch/<xbox|ds4>/: two analog sticks (left = move, right =
 * camera), D-pad, face buttons, L1/L2/R1/R2, L3/R3, Select and Start. Each style keeps its own layout in the
 * preferences (tc_xb_<key>_x ..., tc_ds_<key>_x ...).
 */
final class TouchControlsView extends View {
    private static final class Btn {
        final String label; final long bit;
        String name, asset;                       // pad styles: shown in the layout editor; icon file (assets/touch/<style>/<asset>.png)
        Bitmap img, img2;                         // pad styles: the icon (a stick: its base and thumb), null = a plain circle
        boolean stick, right;                     // an analog stick (right: the camera one)
        float fx, fy, scale = 1, dfx, dfy, r0, size0;   // position as a fraction of the view, size multiplier, defaults (size0: pad styles, longer side in px)
        float cx, cy, r, w, h;                    // in pixels, after layout (w, h: the icon's size)
        Btn(String label, long bit) { this.label = label; this.bit = bit; }
        Btn pad(String name, String asset) { this.name = name; this.asset = asset; return this; }
    }

    private final InputState input;       // null in edit mode
    private final boolean edit;
    private final SharedPreferences sp;
    private final Btn jump = new Btn("JUMP", InputState.B), act = new Btn("ACT", InputState.A),
            punch = new Btn("PUNCH", InputState.Y), kick = new Btn("KICK", InputState.X),
            zip = new Btn("ZIP", InputState.L), swing = new Btn("SWING", InputState.R),
            pause = new Btn("II", InputState.PLUS), map = new Btn("MAP", InputState.STICK_L),
            menu = new Btn("MENU", InputState.MINUS), cam = new Btn("CAM", InputState.STICK_R);
    private final Btn[] all = {jump, act, punch, kick, zip, swing, pause, map, menu, cam};

    // gamepad styles (Xbox / DualShock 4): the same actions, laid out like a pad. Bits are the Switch ones the game expects
    // (cross / A = Jump = Switch B, circle / B = Action = Switch A, square / X = Punch = Switch Y, triangle / Y = Kick = Switch X).
    private final Btn pCross = new Btn("cross", InputState.B).pad("Jump", "cross"),
            pCircle = new Btn("circle", InputState.A).pad("Action", "circle"),
            pSquare = new Btn("square", InputState.Y).pad("Punch", "square"),
            pTriangle = new Btn("triangle", InputState.X).pad("Kick", "triangle"),
            pUp = new Btn("up", InputState.UP).pad("D-pad up", "up"), pDown = new Btn("down", InputState.DOWN).pad("D-pad down", "down"),
            pLeft = new Btn("left", InputState.LEFT).pad("D-pad left", "left"), pRight = new Btn("right", InputState.RIGHT).pad("D-pad right", "right"),
            pL1 = new Btn("l1", InputState.L).pad("L1 (Web zip)", "l1"), pL2 = new Btn("l2", InputState.ZL).pad("L2 (Web zip)", "l2"),
            pR1 = new Btn("r1", InputState.R).pad("R1 (Web swing)", "r1"), pR2 = new Btn("r2", InputState.ZR).pad("R2 (Web swing)", "r2"),
            pL3 = new Btn("l3", InputState.STICK_L).pad("L3 (Map)", "l3"), pR3 = new Btn("r3", InputState.STICK_R).pad("R3 (Centre camera)", "r3"),
            pSelect = new Btn("select", InputState.MINUS).pad("Select (Menu)", "select"), pStart = new Btn("start", InputState.PLUS).pad("Start (Pause)", "start"),
            pLStick = new Btn("lstick", 0).pad("Left stick (Move)", "analog_stick_left"), pRStick = new Btn("rstick", 0).pad("Right stick (Camera)", "analog_stick_right");
    private final Btn[] padAll = {pLStick, pRStick, pCross, pCircle, pSquare, pTriangle, pUp, pDown, pLeft, pRight,
            pL1, pL2, pR1, pR2, pL3, pR3, pSelect, pStart};
    private final int style;                  // 0 round buttons, 1 Xbox, 2 DualShock 4
    private final String keyPrefix;           // preference key part of the style: "", "xb_", "ds_"
    private float unit;                       // 1% of the short side, px
    private SdfIcons sdf;                     // the round style's icons

    // menu mode (fixed layout, not editable)
    private final Btn mUp = new Btn("^", InputState.UP), mDown = new Btn("v", InputState.DOWN),
            mLeft = new Btn("<", InputState.LEFT), mRight = new Btn(">", InputState.RIGHT),
            mSel = new Btn("SELECT", InputState.A), mBack = new Btn("BACK", InputState.B),
            mTabL = new Btn("TAB <", InputState.L), mTabR = new Btn("TAB >", InputState.R),
            mClose = new Btn("CLOSE", InputState.MINUS);
    private final Btn[] menuAll = {mUp, mDown, mLeft, mRight, mSel, mBack, mTabL, mTabR, mClose};
    private boolean menuMode;
    private final Runnable menuPoll = new Runnable() {
        @Override public void run() {
            boolean m = false;
            try { m = NativeBridge.menuOpen(); } catch (Throwable ignored) {}
            if (m != menuMode) {
                menuMode = m;
                fingers.clear();
                publish();
                invalidate();
            }
            if (isAttachedToWindow()) postDelayed(this, 100);
        }
    };

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG), icon = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final RectF dst = new RectF();
    private final float dp;
    private Btn selected, dragging;
    private float dragDx, dragDy;
    private Consumer<String> onSelect;

    /** per finger: what it is doing */
    private static final int STICK = 1, LOOK = 2, BUTTON = 3, ANALOG = 4;   // ANALOG: a finger on a pad style's on-screen stick
    private static final class Finger { int mode; Btn btn; float x0, y0, x, y; }
    private final SparseArray<Finger> fingers = new SparseArray<>();

    TouchControlsView(Context c, InputState input, boolean edit) {
        super(c);
        this.input = input;
        this.edit = edit;
        this.sp = Prefs.p(c);
        this.style = Prefs.touchStyle(c);
        this.keyPrefix = style == 1 ? "xb_" : style == 2 ? "ds_" : "";
        pLStick.stick = true; pRStick.stick = true; pRStick.right = true;
        if (style != 0) loadIcons(c);
        else sdf = new SdfIcons(c);
        dp = c.getResources().getDisplayMetrics().density;
        line.setStyle(Paint.Style.STROKE);
        line.setStrokeWidth(2 * dp);
        text.setTextAlign(Paint.Align.CENTER);
        setFocusable(false);
    }

    /** reads the style's icons from assets/touch/<xbox|ds4>/; a missing file leaves that control a plain circle */
    private void loadIcons(Context c) {
        String dir = style == 1 ? "touch/xbox/" : "touch/ds4/";
        for (Btn b : padAll) {
            b.img = loadIcon(c, dir + (b.stick ? "analog_base" : b.asset) + ".png");
            if (b.stick) b.img2 = loadIcon(c, dir + b.asset + ".png");
        }
    }

    private static Bitmap loadIcon(Context c, String path) {
        try (InputStream in = c.getAssets().open(path)) {
            return BitmapFactory.decodeStream(in);
        } catch (Exception e) {
            return null;
        }
    }

    private String key(Btn b) { return "tc_" + keyPrefix + b.label; }

    /** the controls of the current style (edited, laid out and, outside the menu, drawn and touched) */
    private Btn[] layout() { return style == 0 ? all : padAll; }

    void setOnSelect(Consumer<String> l) { onSelect = l; }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        if (!edit && input != null) post(menuPoll);
    }

    @Override protected void onDetachedFromWindow() {
        removeCallbacks(menuPoll);
        super.onDetachedFromWindow();
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        float u = Math.min(w, h) / 100f;   // layout unit: 1% of the short side
        unit = u;
        float R = 11 * u;
        defPad(u);
        def(jump, w - 24 * u, h - 14 * u, R, w, h);
        def(act, w - 10 * u, h - 30 * u, R, w, h);
        def(punch, w - 38 * u, h - 30 * u, R, w, h);
        def(kick, w - 24 * u, h - 46 * u, R, w, h);
        def(zip, 12 * u, 14 * u, 9 * u, w, h);
        def(swing, w - 12 * u, 14 * u, 9 * u, w, h);
        def(pause, w / 2f + 16 * u, 7 * u, 6 * u, w, h);
        def(map, w / 2f, 7 * u, 6 * u, w, h);
        def(menu, w / 2f - 16 * u, 7 * u, 6 * u, w, h);
        def(cam, w - 38 * u, h - 8 * u, 6 * u, w, h);
        // menu mode: D-pad bottom left, SELECT / BACK bottom right, tabs at the top corners, CLOSE top centre
        float dx = 24 * u, dy = h - 34 * u, step = 13 * u, dr = 8.5f * u;
        fixed(mUp, dx, dy - step, dr); fixed(mDown, dx, dy + step, dr);
        fixed(mLeft, dx - step, dy, dr); fixed(mRight, dx + step, dy, dr);
        fixed(mSel, w - 18 * u, h - 32 * u, 12 * u); fixed(mBack, w - 42 * u, h - 20 * u, 10 * u);
        fixed(mTabL, 16 * u, 14 * u, 9 * u); fixed(mTabR, w - 16 * u, 14 * u, 9 * u);
        fixed(mClose, w / 2f, 9 * u, 8 * u);
        reload();
    }

    private void fixed(Btn b, float x, float y, float r) { b.cx = x; b.cy = y; b.r = r; }

    private Btn[] active() { return menuMode ? menuAll : layout(); }

    private void def(Btn b, float x, float y, float r, int w, int h) {
        b.dfx = x / w; b.dfy = y / h; b.r0 = r;
    }

    private void defPad(float u, Btn b, float fx, float fy, float size) {
        b.dfx = fx; b.dfy = fy; b.size0 = size * u;
    }

    /** default pad layout: positions are fractions of the screen (the DualShock 4 layout file's landscape layout), sizes the
     *  longer side of the icon in layout units. The Xbox shoulder buttons are thin, so they are drawn longer. */
    private void defPad(float u) {
        boolean xb = style == 1;
        defPad(u, pLStick, 0.113f, 0.858f, 26);  defPad(u, pRStick, 0.735f, 0.880f, 22);
        defPad(u, pCross, 0.876f, 0.838f, 12);   defPad(u, pCircle, 0.943f, 0.748f, 12);
        defPad(u, pSquare, 0.809f, 0.748f, 12);  defPad(u, pTriangle, 0.877f, 0.658f, 12);
        defPad(u, pUp, 0.095f, 0.515f, 8.5f);     defPad(u, pDown, 0.096f, 0.655f, 8.5f);
        defPad(u, pLeft, 0.047f, 0.585f, 8.5f);   defPad(u, pRight, 0.144f, 0.585f, 8.5f);
        defPad(u, pL1, 0.100f, 0.415f, xb ? 16 : 14);  defPad(u, pL2, 0.099f, 0.298f, xb ? 16 : 11);
        defPad(u, pR1, 0.906f, 0.431f, xb ? 16 : 14);  defPad(u, pR2, 0.911f, 0.299f, xb ? 16 : 11);
        defPad(u, pL3, 0.215f, 0.745f, xb ? 9 : 8);    defPad(u, pR3, 0.685f, 0.745f, xb ? 9 : 8);
        defPad(u, pSelect, 0.466f, 0.925f, xb ? 8 : 14);  defPad(u, pStart, 0.560f, 0.924f, xb ? 8 : 14);
    }

    /** re-reads positions / sizes / opacity from the preferences */
    void reload() {
        int w = getWidth(), h = getHeight();
        float global = sp.getInt("tc_scale", 100) / 100f;
        for (Btn b : layout()) {
            b.fx = sp.getFloat(key(b) + "_x", b.dfx);
            b.fy = sp.getFloat(key(b) + "_y", b.dfy);
            b.scale = sp.getFloat(key(b) + "_s", 1f);
            b.cx = b.fx * w; b.cy = b.fy * h;
            if (style == 0) {
                b.r = b.r0 * b.scale * global; b.w = b.h = 2 * b.r;
                b.img = sdf.get(b.label, Math.round(1.8f * b.r));   // 90% of the diameter, as the art is laid out
                continue;
            }
            float size = b.size0 * b.scale * global;   // the icon's longer side
            if (b.img != null) {
                float iw = b.img.getWidth(), ih = b.img.getHeight();
                if (iw >= ih) { b.w = size; b.h = size * ih / iw; } else { b.h = size; b.w = size * iw / ih; }
                b.r = Math.max(b.w, b.h) / 2;
            } else { b.r = size / 2; b.w = b.h = size; }   // icon missing: a circle with the label
        }
        int a = sp.getInt("tc_alpha", 60);
        fill.setColor(Color.argb(a * 255 / 100 * 6 / 10, 255, 255, 255));
        line.setColor(Color.argb(Math.min(255, a * 255 / 100 + 40), 255, 255, 255));
        text.setColor(Color.argb(Math.min(255, a * 255 / 100 + 60), 255, 255, 255));
        text.setTextSize(12 * dp);
        icon.setAlpha(Math.min(255, a * 255 / 100));
        invalidate();
    }

    void resetLayout() {
        SharedPreferences.Editor e = sp.edit();
        for (Btn b : layout()) e.remove(key(b) + "_x").remove(key(b) + "_y").remove(key(b) + "_s");
        e.remove("tc_scale").remove("tc_alpha").apply();
        selected = null;
        reload();
    }

    float selectedScale() { return selected == null ? 1f : selected.scale; }

    void setSelectedScale(float s) {
        if (selected == null) return;
        selected.scale = s;
        sp.edit().putFloat(key(selected) + "_s", s).apply();
        reload();
    }

    private Btn hit(float x, float y) {
        Btn best = null; float bd = Float.MAX_VALUE;
        for (Btn b : active()) {
            float dx = x - b.cx, dy = y - b.cy, d;
            if (!menuMode && style != 0 && b.img != null) {   // an icon: an ellipse a little bigger than it, at least ~9 units across
                float hw = Math.max(b.w * 0.5f * 1.12f, 4.5f * unit), hh = Math.max(b.h * 0.5f * 1.12f, 4.5f * unit);
                if (b.stick) hw = hh = b.w * 0.5f * 1.1f;
                d = (dx * dx) / (hw * hw) + (dy * dy) / (hh * hh);
                if (d <= 1 && d < bd) { best = b; bd = d; }
            } else {
                float r = b.r * (menuMode ? 1.1f : 1.25f);
                d = (dx * dx + dy * dy) / (r * r);
                if (d <= 1 && d < bd) { best = b; bd = d; }
            }
        }
        return best;
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (edit) return editTouch(e);
        int a = e.getActionMasked();
        if (a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN) {
            int i = e.getActionIndex();
            Finger f = new Finger();
            f.x0 = f.x = e.getX(i); f.y0 = f.y = e.getY(i);
            Btn b = hit(f.x, f.y);
            if (b != null) { f.mode = b.stick && !menuMode ? ANALOG : BUTTON; f.btn = b; }
            else if (menuMode) f.mode = 0;   // the menu has no stick or camera: touches off the buttons do nothing
            else if (style != 0) f.mode = 0; // a pad style has its own sticks: touches off the controls do nothing
            else f.mode = f.x < getWidth() * 0.45f ? STICK : LOOK;
            fingers.put(e.getPointerId(i), f);
        } else if (a == MotionEvent.ACTION_MOVE) {
            for (int i = 0; i < e.getPointerCount(); i++) {
                Finger f = fingers.get(e.getPointerId(i));
                if (f != null) { f.x = e.getX(i); f.y = e.getY(i); }
            }
        } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP || a == MotionEvent.ACTION_CANCEL) {
            if (a == MotionEvent.ACTION_CANCEL) fingers.clear();
            else fingers.remove(e.getPointerId(e.getActionIndex()));
        }
        publish();
        invalidate();
        return true;
    }

    private boolean editTouch(MotionEvent e) {
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN: {
                Btn b = hit(e.getX(), e.getY());
                dragging = b;
                if (b != null) {
                    selected = b;
                    dragDx = b.cx - e.getX(); dragDy = b.cy - e.getY();
                    if (onSelect != null) onSelect.accept(b.name != null ? b.name : b.label);
                }
                break;
            }
            case MotionEvent.ACTION_MOVE:
                if (dragging != null) {
                    dragging.cx = Math.max(0, Math.min(getWidth(), e.getX() + dragDx));
                    dragging.cy = Math.max(0, Math.min(getHeight(), e.getY() + dragDy));
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                if (dragging != null) {
                    dragging.fx = dragging.cx / getWidth(); dragging.fy = dragging.cy / getHeight();
                    sp.edit().putFloat(key(dragging) + "_x", dragging.fx)
                            .putFloat(key(dragging) + "_y", dragging.fy).apply();
                    dragging = null;
                }
                break;
            default: break;
        }
        invalidate();
        return true;
    }

    private void publish() {
        long buttons = 0;
        int lx = 0, ly = 0, rx = 0, ry = 0;
        float reach = 14 * Math.min(getWidth(), getHeight()) / 100f;   // drag distance for full deflection
        for (int i = 0; i < fingers.size(); i++) {
            Finger f = fingers.valueAt(i);
            if (f.mode == BUTTON) buttons |= f.btn.bit;
            else if (f.mode == ANALOG) {   // an on-screen stick: how far the finger is from its centre, full at 35% of the base's width
                float travel = Math.max(1f, f.btn.w * 0.35f);
                float dx = (f.x - f.btn.cx) / travel, dy = (f.y - f.btn.cy) / travel;
                float m = (float) Math.hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                if (m < 0.12f) { dx = 0; dy = 0; }
                int sx = Math.round(dx * 32767), sy = Math.round(-dy * 32767);   // y up
                if (f.btn.right) { rx = sx; ry = sy; } else { lx = sx; ly = sy; }
            } else if (f.mode != 0) {
                float dx = (f.x - f.x0) / reach, dy = (f.y - f.y0) / reach;
                float m = (float) Math.hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                if (m < 0.12f) { dx = 0; dy = 0; }
                int sx = Math.round(dx * 32767), sy = Math.round(-dy * 32767);  // y up
                if (f.mode == STICK) { lx = sx; ly = sy; } else { rx = sx; ry = sy; }
            }
        }
        if (input != null) input.setTouch(buttons, lx, ly, rx, ry);
    }

    @Override
    protected void onDraw(Canvas c) {
        int baseFill = fill.getAlpha(), baseIcon = icon.getAlpha();
        for (Btn b : active()) {
            Finger on = null;
            for (int i = 0; i < fingers.size(); i++) {
                Finger f = fingers.valueAt(i);
                if ((f.mode == BUTTON || f.mode == ANALOG) && f.btn == b) on = f;
            }
            boolean down = on != null;
            if (!menuMode && style != 0 && b.img != null) {
                drawIcon(c, b, on, down, baseIcon);
                continue;
            }
            fill.setAlpha(down ? Math.min(255, baseFill + 80) : baseFill);
            c.drawCircle(b.cx, b.cy, b.r, fill);
            if (edit && b == selected) {
                int old = line.getColor();
                line.setColor(Color.YELLOW);
                c.drawCircle(b.cx, b.cy, b.r + 3 * dp, line);
                line.setColor(old);
            }
            c.drawCircle(b.cx, b.cy, b.r, line);
            if (!menuMode && style == 0 && b.img != null) {
                icon.setAlpha(down ? 255 : Math.min(255, baseIcon + 60));
                c.drawBitmap(b.img, b.cx - b.img.getWidth() / 2f, b.cy - b.img.getHeight() / 2f, icon);
                continue;
            }
            text.setTextSize((menuMode && b.label.length() == 1 ? 20 : b.r > 8 * dp ? 12 : 10) * dp);
            c.drawText(b.label, b.cx, b.cy + text.getTextSize() / 3f, text);
        }
        fill.setAlpha(baseFill);
        icon.setAlpha(baseIcon);
        for (int i = 0; i < fingers.size(); i++) {
            Finger f = fingers.valueAt(i);
            if (f.mode == STICK || f.mode == LOOK) {
                c.drawCircle(f.x0, f.y0, 36 * dp, line);
                c.drawCircle(f.x, f.y, 18 * dp, fill);
            }
        }
    }

    /** a pad style's control: its icon (a stick: the base, and the thumb pushed the way the finger is); brighter while held */
    private void drawIcon(Canvas c, Btn b, Finger on, boolean down, int baseAlpha) {
        icon.setAlpha(down ? Math.min(255, baseAlpha + 90) : baseAlpha);
        dst.set(b.cx - b.w / 2, b.cy - b.h / 2, b.cx + b.w / 2, b.cy + b.h / 2);
        if (edit && b == selected) {
            int old = line.getColor();
            line.setColor(Color.YELLOW);
            c.drawRoundRect(dst.left - 3 * dp, dst.top - 3 * dp, dst.right + 3 * dp, dst.bottom + 3 * dp, 8 * dp, 8 * dp, line);
            line.setColor(old);
        }
        c.drawBitmap(b.img, null, dst, icon);
        if (b.stick && b.img2 != null) {
            float tw = b.w * b.img2.getWidth() / (float) b.img.getWidth(), th = tw * b.img2.getHeight() / b.img2.getWidth();
            float ox = 0, oy = 0;
            if (on != null) {
                float travel = Math.max(1f, b.w * 0.35f), dx = on.x - b.cx, dy = on.y - b.cy, m = (float) Math.hypot(dx, dy);
                if (m > travel) { dx *= travel / m; dy *= travel / m; }
                ox = dx; oy = dy;
            }
            dst.set(b.cx + ox - tw / 2, b.cy + oy - th / 2, b.cx + ox + tw / 2, b.cy + oy + th / 2);
            c.drawBitmap(b.img2, null, dst, icon);
        }
    }
}
