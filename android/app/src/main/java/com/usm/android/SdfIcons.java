package com.usm.android;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;

import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;

/**
 * The spider button icons of the round touch controls: assets/touch/sdf_icons.png is a signed distance field atlas
 * (256 px cells, 4 per row, 0.5 = the edge, spread 16 texels). Each icon is rendered once at the exact size it is drawn,
 * so it stays sharp at any button size (the CPU form of the pack's sdf_icon.frag).
 */
final class SdfIcons {
    private static final int CELL = 256;
    private static final float SPREAD = 16f;
    /** button label -> cell in the atlas, row-major */
    private static final String[] CELLS = {null, null, "SWING", "PUNCH", "KICK", "ZIP", "JUMP", "II", "MENU", "MAP", "CAM", "ACT"};

    private byte[] field;
    private int width;
    private final Map<String, Bitmap> cache = new HashMap<>();

    SdfIcons(Context c) {
        try (InputStream in = c.getAssets().open("touch/sdf_icons.png")) {
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inScaled = false;
            Bitmap a = BitmapFactory.decodeStream(in, null, o);
            if (a == null || a.getWidth() != 4 * CELL || a.getHeight() != 3 * CELL) return;
            width = a.getWidth();
            int[] px = new int[width * a.getHeight()];
            a.getPixels(px, 0, width, 0, 0, width, a.getHeight());
            field = new byte[px.length];
            for (int i = 0; i < px.length; i++) field[i] = (byte) Color.red(px[i]);
            a.recycle();
        } catch (Exception e) {
            field = null;   // the buttons keep their text labels
        }
    }

    /** the icon for a button, size x size px, white on transparent; null = draw the label instead */
    Bitmap get(String label, int size) {
        int cell = -1;
        for (int i = 0; i < CELLS.length; i++) if (label.equals(CELLS[i])) cell = i;
        if (field == null || cell < 0 || size < 8 || size > 1024) return null;
        Bitmap b = cache.get(label);
        if (b != null && b.getWidth() == size) return b;
        int ox = cell % 4 * CELL, oy = cell / 4 * CELL;
        float step = CELL / (float) size;     // atlas texels per screen pixel
        int[] out = new int[size * size];
        for (int y = 0; y < size; y++) {
            float v = Math.max(0, Math.min(CELL - 1.001f, (y + 0.5f) * step - 0.5f));
            int y0 = (int) v;
            float fy = v - y0;
            int row = (oy + y0) * width + ox;
            for (int x = 0; x < size; x++) {
                float u = Math.max(0, Math.min(CELL - 1.001f, (x + 0.5f) * step - 0.5f));
                int x0 = (int) u;
                float fx = u - x0;
                int p = row + x0;
                float top = (field[p] & 255) + ((field[p + 1] & 255) - (field[p] & 255)) * fx;
                float bottom = (field[p + width] & 255) + ((field[p + width + 1] & 255) - (field[p + width] & 255)) * fx;
                float distance = ((top + (bottom - top) * fy) / 255f - 0.5f) * 2 * SPREAD;
                float alpha = Math.max(0, Math.min(1, distance / step + 0.5f));
                out[y * size + x] = Color.argb(Math.round(alpha * 255), 255, 255, 255);
            }
        }
        b = Bitmap.createBitmap(out, size, size, Bitmap.Config.ARGB_8888);
        cache.put(label, b);
        return b;
    }
}
