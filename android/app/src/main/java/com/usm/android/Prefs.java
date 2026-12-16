package com.usm.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.DisplayMetrics;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.util.ArrayList;

/** Launcher settings (SharedPreferences "usm") and how they reach the game. */
final class Prefs {
    static final String[] ASPECT_NAMES = {"16:9", "18:9", "19.5:9", "20:9", "21:9 (ultrawide)", "4:3", "Match my screen"};
    static final float[] ASPECT = {16f / 9, 2f, 19.5f / 9, 20f / 9, 21f / 9, 4f / 3, 0};
    /** bump when ASPECT_NAMES changes order; migrateAspect() remaps the saved index (v2 added 20:9 at index 3) */
    private static final int ASPECT_VERSION = 2;
    private static boolean aspectMigrated;
    /** keeps the HUD inside a centred region of this ratio on wider screens (the widescreen fix's HudAspectRatioConstraint) */
    static final String[] HUD_NAMES = {"Off (stretch to screen)", "16:9 (recommended)", "4:3", "18:9", "19.5:9", "20:9", "21:9"};
    static final float[] HUD_AR = {0f, 16f / 9, 4f / 3, 2f, 19.5f / 9, 20f / 9, 21f / 9};
    static final String[] HEIGHT_NAMES = {"480p", "540p", "720p (recommended)", "900p", "1080p"};
    static final int[] HEIGHTS = {480, 540, 720, 900, 1080};
    static final String[] TOUCH_STYLE_NAMES = {"Default (round buttons)", "Xbox gamepad", "DualShock 4 gamepad"};
    static final String[] FPS_NAMES = {"20", "30 (original)", "40", "60 (interpolated)", "60 (native)"};
    // the same choices, in the same order, as the game's built-in options menu (settings.ini stores the index)
    static final String[] VIEW_DIST_NAMES = {"80 m", "100 m", "120 m (Vita)", "150 m", "200 m", "Max (far city, default)"};
    /** how far the city's objects are built and drawn (drawdist.txt = index + 1): 1 the game's own 167 m, 2 FusionFix (x2), 3 balanced (x1.5) */
    static final String[] FAR_OBJ_NAMES = {"1: Original (167 m)", "2: FusionFix (x2)", "3: Balanced (x1.5)"};
    static final String[] ANISO_NAMES = {"Off", "2x", "4x (default)", "8x", "16x"};
    static final String[] CAPS_NAMES = {"Safe (Vita profile)", "High Quality (untested)"};
    static final String[] TEXQ_NAMES = {"Full (default)", "High (1024)", "Medium (512)", "Low (256)"};
    static final String[] FXAA_NAMES = {"Off", "Low", "Medium", "High"};
    static final String[] SHARPEN_NAMES = {"Bilinear", "Bicubic sharp", "FSR 1.0", "FSR ultra sharp"};
    static final String[] SENS_NAMES = {"0.5x", "0.75x", "1.0x (normal)", "1.25x", "1.5x"};
    static final String[] DENSITY_NAMES = {"None", "Very low", "Medium (Vita)", "High", "Full (PC, default)"};

    /** every launcher setting that is not the touch layout: key -> default (Boolean or Integer). Used by "Reset settings". */
    static final String[] DEFAULT_KEYS = {"shadercache", "shaderwarm", "aspect", "hudar", "height", "fill", "ignorenotch", "fps", "vsync", "showfps", "fgen",
            "density", "viewdist", "fog", "texq", "fxaa", "sharpen", "touch", "tcstyle", "swapab", "invx", "invy",
            "sens", "rumble", "skipintro", "log", "aniso", "hqcaps", "shadows", "chrome", "culling", "drawdist"};


    /** {section, settings.ini key, launcher key, "i" int or "b" boolean}: the settings the launcher and the game's Options menu share */
    private static final String[][] MAP = {
            {"graphics", "view_dist", "viewdist", "i"}, {"graphics", "fog", "fog", "b"},
            {"graphics", "texq", "texq", "i"}, {"graphics", "fxaa", "fxaa", "i"}, {"graphics", "sharpen", "sharpen", "i"},
            {"graphics", "aniso", "aniso", "i"}, {"graphics", "hq_caps", "hqcaps", "i"},
            {"graphics", "shadows", "shadows", "b"}, {"graphics", "chrome", "chrome", "b"},
            {"controls", "invert_x", "invx", "b"}, {"controls", "invert_y", "invy", "b"}, {"controls", "sens", "sens", "i"},
            {"controls", "rumble", "rumble", "b"}, {"controls", "swap_ab", "swapab", "b"},
            {"performance", "fps_cap", "fps", "i"}, {"performance", "frame_gen", "fgen", "b"},
            {"performance", "vsync", "vsync", "b"}, {"performance", "show_fps", "showfps", "b"},
            {"performance", "density", "density", "i"},
            {"qol", "skip_intro", "skipintro", "b"}, {"debug", "log", "log", "b"},
    };

    /** the launcher's values as one string: it changes when the player changes something here */
    private static String stateHash(SharedPreferences sp) {
        java.util.Map<String, ?> all = sp.getAll();
        StringBuilder b = new StringBuilder();
        for (String[] m : MAP) b.append(all.containsKey(m[2]) ? String.valueOf(all.get(m[2])) : "-").append(',');
        return b.toString();
    }

    /**
     * The game's own Options menu saves settings.ini too. When it did so after the last time the launcher wrote the file, and
     * nothing was changed in the launcher since, the file's values are taken over, so the two never undo each other. If the
     * launcher was changed, the launcher wins (applyIni writes its values over the file's).
     */
    static void syncFromGame(Context c) {
        SharedPreferences sp = p(c);
        File f = new File(GameFiles.saveDir(c), "settings.ini");
        if (!f.isFile()) return;
        if (f.lastModified() <= sp.getLong("ini_applied", 0) + 1500) return;   // not saved by the game since
        String now = stateHash(sp);
        if (!now.equals(sp.getString("ini_hash", now))) return;               // the launcher changed something: it wins
        java.util.HashMap<String, String> ini = new java.util.HashMap<>();
        try (BufferedReader r = new BufferedReader(new FileReader(f))) {
            for (String l; (l = r.readLine()) != null; ) {
                int eq = l.indexOf('=');
                if (eq > 0) ini.put(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
            }
        } catch (Exception e) { return; }
        SharedPreferences.Editor e = sp.edit();
        for (String[] m : MAP) {
            String v = ini.get(m[1]);
            if (v == null) continue;
            try {
                int n = Integer.parseInt(v);
                if (m[3].equals("b")) e.putBoolean(m[2], n == 1); else e.putInt(m[2], n);
            } catch (NumberFormatException ignored) {}
        }
        e.commit();
        sp.edit().putString("ini_hash", stateHash(sp)).putLong("ini_applied", f.lastModified()).apply();
    }

    /**
     * culling.txt in the save folder is the one place the culling choice lives (the game's Options menu writes it too, while it
     * runs): 1 = skip what lies beyond the draw distance, 0 or no file = draw everything.
     */
    static boolean culling(Context c) {
        File f = new File(GameFiles.saveDir(c), "culling.txt");
        if (!f.isFile()) return false;
        try (BufferedReader r = new BufferedReader(new FileReader(f))) {
            String l = r.readLine();
            return l != null && l.trim().equals("1");
        } catch (Exception e) { return false; }
    }

    static void setCulling(Context c, boolean on) {
        File dir = GameFiles.saveDir(c);
        dir.mkdirs();
        try (FileWriter w = new FileWriter(new File(dir, "culling.txt"))) { w.write(on ? "1\n" : "0\n"); } catch (Exception ignored) {}
    }

    /** "Reset settings": the game's file goes too, so it starts from its own defaults (chosen for the GPU) again */
    static void resetIni(Context c) {
        new File(GameFiles.saveDir(c), "culling.txt").delete();
        new File(GameFiles.saveDir(c), "settings.ini").delete();
        p(c).edit().remove("ini_applied").remove("ini_hash").apply();
    }

    private Prefs() {}

    static SharedPreferences p(Context c) {
        SharedPreferences sp = c.getSharedPreferences("usm", Context.MODE_PRIVATE);
        if (!aspectMigrated) { aspectMigrated = true; migrateAspect(sp); }
        return sp;
    }

    /** the list gained 20:9 at index 3, so a saved choice of 21:9 / 4:3 / Match-my-screen moves up by one */
    private static void migrateAspect(SharedPreferences sp) {
        if (sp.getInt("aspect_v", 1) >= ASPECT_VERSION) return;
        SharedPreferences.Editor e = sp.edit().putInt("aspect_v", ASPECT_VERSION);
        int old = sp.getInt("aspect", 0);
        if (old >= 3) e.putInt("aspect", old + 1);
        e.apply();
    }

    /**
     * The game's internal 3D resolution {w, h} (also the window buffer, which the compositor scales to the display).
     * The game accepts 160x90 .. 1920x1080, so a very wide aspect at a high height is reduced to fit.
     */
    static int[] resolution(Context c) {
        SharedPreferences sp = p(c);
        int ai = Math.max(0, Math.min(ASPECT.length - 1, sp.getInt("aspect", 0)));
        int hi = Math.max(0, Math.min(HEIGHTS.length - 1, sp.getInt("height", 2)));
        float ar = ASPECT[ai];
        if (ar == 0) {
            DisplayMetrics dm = c.getResources().getDisplayMetrics();
            ar = (float) Math.max(dm.widthPixels, dm.heightPixels) / Math.min(dm.widthPixels, dm.heightPixels);
        }
        int h = HEIGHTS[hi];
        int w = Math.round(h * ar);
        if (w > 1920) { w = 1920; h = Math.round(w / ar); }
        w = Math.max(160, w & ~3);
        h = Math.max(90, Math.min(1080, h & ~1));
        return new int[]{w, h};
    }

    static boolean fill(Context c) { return p(c).getBoolean("fill", false); }
    /** true: draw under the notch / camera cut-out (full screen); false: keep the picture and controls clear of it */
    static boolean ignoreNotch(Context c) { return p(c).getBoolean("ignorenotch", false); }
    static boolean touch(Context c) { return p(c).getBoolean("touch", true); }
    /** the on-screen controls' look: 0 round labelled buttons, 1 Xbox, 2 DualShock 4 (each keeps its own layout) */
    static int touchStyle(Context c) { return Math.max(0, Math.min(TOUCH_STYLE_NAMES.length - 1, p(c).getInt("tcstyle", 0))); }

    /**
     * Writes the launcher's choices into save/settings.ini, using the same keys the game's own options menu reads and
     * saves (the game loads the file line by line, so only the key names matter). Only settings the player has changed
     * here are written (everything else keeps what the file has, or the game's own defaults, which are picked for the
     * GPU on a first run). Keys this launcher does not own (aniso, shadows, ...) are left as they are.
     */
    /** The renderer's anti-stutter switches are flag files in the save folder (the native side reads them at start). */
    static void applyShaderFlags(Context c) {
        SharedPreferences sp = p(c);
        File dir = GameFiles.saveDir(c);
        dir.mkdirs();
        flag(new File(dir, "no-shader-cache.txt"), !sp.getBoolean("shadercache", true));
        flag(new File(dir, "no-shader-warmup.txt"), !sp.getBoolean("shaderwarm", true));
    }

    private static void flag(File f, boolean present) {
        try {
            if (present) { if (!f.exists()) f.createNewFile(); }
            else if (f.exists()) f.delete();
        } catch (Exception ignored) {}
    }

    /** {programs cached, bytes} of the compiled-shader cache the game builds while you play */
    static long[] shaderCacheInfo(Context c) {
        long n = 0, bytes = 0;
        File[] fs = new File(GameFiles.saveDir(c), "shadercache").listFiles();
        if (fs != null) for (File f : fs) if (f.isFile()) { n++; bytes += f.length(); }
        return new long[]{n, bytes};
    }

    static int clearShaderCache(Context c) {
        int n = 0;
        File[] fs = new File(GameFiles.saveDir(c), "shadercache").listFiles();
        if (fs != null) for (File f : fs) if (f.isFile() && f.delete()) n++;
        return n;
    }

    static void applyIni(Context c) {
        applyShaderFlags(c);
        SharedPreferences sp = p(c);
        // {section, key, value}
        ArrayList<String[]> kvl = new ArrayList<>();
        syncFromGame(c);   // the game's own Options menu may have saved settings.ini since
        for (String[] m : MAP) {
            if (!sp.contains(m[2])) continue;   // never changed in the launcher: not written
            String v = m[3].equals("b") ? (sp.getBoolean(m[2], false) ? "1" : "0") : String.valueOf(sp.getInt(m[2], 0));
            kvl.add(new String[]{m[0], m[1], v});
        }
        String[][] kv = kvl.toArray(new String[0][]);

        File dir = GameFiles.saveDir(c);
        dir.mkdirs();
        File f = new File(dir, "settings.ini");
        ArrayList<String> lines = new ArrayList<>();
        if (f.isFile()) {
            try (BufferedReader r = new BufferedReader(new FileReader(f))) {
                for (String l; (l = r.readLine()) != null; ) lines.add(l);
            } catch (Exception ignored) {}
        }
        for (String[] e : kv) {
            boolean done = false;
            for (int i = 0; i < lines.size(); i++)
                if (lines.get(i).startsWith(e[1] + "=")) { lines.set(i, e[1] + "=" + e[2]); done = true; }
            if (!done) {
                String sec = "[" + e[0] + "]";
                int at = lines.indexOf(sec);
                if (at < 0) { lines.add(sec); at = lines.size() - 1; }
                lines.add(at + 1, e[1] + "=" + e[2]);
            }
        }
        // No file and nothing to put in it: leave it absent. The game treats a missing settings.ini as a first run and picks
        // defaults that fit the GPU (options_menu.c apply_gpu_tier_defaults); an empty file made every run look like a repeat.
        if (f.isFile() || !lines.isEmpty()) {
            try (FileWriter w = new FileWriter(f)) {
                for (String l : lines) w.write(l + "\n");
            } catch (Exception ignored) {}
        }
        sp.edit().putString("ini_hash", stateHash(sp)).putLong("ini_applied", f.lastModified()).apply();
    }

    /** resolution.txt: the game's 3D resolution, read at start (shims_misc.c) */
    static void applyResolution(Context c) {
        int[] r = resolution(c);
        File dir = GameFiles.saveDir(c);
        dir.mkdirs();
        try (FileWriter w = new FileWriter(new File(dir, "resolution.txt"))) { w.write(r[0] + "x" + r[1] + "\n"); } catch (Exception ignored) {}
        int hi = Math.max(0, Math.min(HUD_AR.length - 1, p(c).getInt("hudar", 1)));
        try (FileWriter w = new FileWriter(new File(dir, "hud_ar.txt"))) { w.write(HUD_AR[hi] + "\n"); } catch (Exception ignored) {}
        // drawdist.txt: far object distance, 1 original / 2 FusionFix / 3 balanced (android_platform.c, read at start)
        int dd = Math.max(0, Math.min(FAR_OBJ_NAMES.length - 1, p(c).getInt("drawdist", 0))) + 1;
        try (FileWriter w = new FileWriter(new File(dir, "drawdist.txt"))) { w.write(dd + "\n"); } catch (Exception ignored) {}
        // prompt_style.txt: how the tutorial prompts name the buttons (prompts.c): 0 the round touch buttons' own labels
        // (JUMP, ACT, PUNCH ...), 1 Xbox letters (A B X Y LB RB), 2 PlayStation icons. With the touch controls off a real
        // pad is in use, and Android pads are Xbox-laid-out, so that is style 1.
        int ps = touch(c) ? touchStyle(c) : 1;
        try (FileWriter w = new FileWriter(new File(dir, "prompt_style.txt"))) { w.write(ps + "\n"); } catch (Exception ignored) {}
    }
}
