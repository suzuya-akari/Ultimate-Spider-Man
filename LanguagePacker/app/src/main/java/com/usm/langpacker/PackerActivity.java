package com.usm.langpacker;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * USMDroid Language Packer: moves a language pack (the other languages' PC data: usm_lt?.usm and the dubbed sound/ folder)
 * into USMDroid's game folder and tells the port which language to use.
 *
 * A pack's sound/ folder is stored as Data/sound_<letter> next to the English one (USMDroid takes the files a pack has from
 * there, the rest from sound/), and usm_lt<letter>.usm goes into Data/. The language itself is <storage>/Ultimate
 * Spider-Man/language.txt: 0 English, 1 French, 2 German, 3 Spanish, 4 Italian. Sources are deleted file by file right
 * after each copy is checked, so the phone never holds a whole second copy of the pack.
 */
public class PackerActivity extends Activity {
    private static final String[] NAMES = {"English", "French", "German", "Spanish", "Italian"};
    private static final String LETTERS = "efgsi";
    private static final int REQ_FOLDER = 1, REQ_ZIP = 2, REQ_ACCESS = 3;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean cancel, busy;

    private TextView current, status, access;
    private ProgressBar bar;
    private Button grant, bFolder, bZip, bUse, bRemove, bCancel;
    private int selected = 3;   // Spanish: the first pack tested

    // ------------------------------------------------------------------------------------------------ paths
    private File gameData() {
        return new File(Environment.getExternalStorageDirectory(), "Android/media/com.usm.android/game/Data");
    }

    private File saveDir() {
        return new File(Environment.getExternalStorageDirectory(), "Ultimate Spider-Man");
    }

    private boolean hasAccess() {
        return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
    }

    /** case-insensitive child lookup (the pack comes from Windows, Android's file system is case-sensitive) */
    private static File child(File dir, String name) {
        File[] l = dir.listFiles();
        if (l != null) for (File f : l) if (f.getName().equalsIgnoreCase(name)) return f;
        return null;
    }

    private File textFile(int lang) {
        return child(gameData(), "usm_lt" + LETTERS.charAt(lang) + ".usm");
    }

    private File soundDir(int lang) {
        return child(gameData(), "sound_" + LETTERS.charAt(lang));
    }

    private int currentLanguage() {
        try (java.util.Scanner s = new java.util.Scanner(new File(saveDir(), "language.txt"))) {
            int n = s.nextInt();
            if (n >= 0 && n < NAMES.length) return n;
        } catch (Exception ignored) { }
        return 0;
    }

    // ------------------------------------------------------------------------------------------------ UI
    private static final int RED = 0xFFD8232A, PURPLE = 0xFF6A55C8, GREEN = 0xFF4CD27A, MUTED = 0xFFA9AFBD, WHITE = 0xFFFFFFFF;
    private static final String[] CODES = {"EN", "FR", "DE", "ES", "IT"};
    private float density;
    private LinearLayout[] rows = new LinearLayout[5];
    private TextView[] rowStatus = new TextView[5], rowTag = new TextView[5];

    private int dp(int v) {
        return Math.round(v * density);
    }

    /** the game's wallpaper, scaled to the screen height and pinned to the right so Spider-Man and Venom stay in view */
    private static final class BgView extends android.widget.ImageView {
        BgView(android.content.Context c) {
            super(c);
            setScaleType(ScaleType.MATRIX);
            setImageResource(R.drawable.lp_bg);
        }

        @Override
        protected void onSizeChanged(int w, int h, int ow, int oh) {
            super.onSizeChanged(w, h, ow, oh);
            if (getDrawable() == null || h == 0) return;
            float s = (float) h / getDrawable().getIntrinsicHeight();
            android.graphics.Matrix m = new android.graphics.Matrix();
            m.setScale(s, s);
            m.postTranslate(w - getDrawable().getIntrinsicWidth() * s, 0);
            setImageMatrix(m);
        }
    }

    private android.graphics.drawable.GradientDrawable shape(int fill, int stroke, int strokeDp, int radiusDp) {
        android.graphics.drawable.GradientDrawable g = new android.graphics.drawable.GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(dp(radiusDp));
        if (strokeDp > 0) g.setStroke(dp(strokeDp), stroke);
        return g;
    }

    @Override
    protected void onCreate(android.os.Bundle b) {
        super.onCreate(b);
        density = getResources().getDisplayMetrics().density;
        try {
            getWindow().setStatusBarColor(0);
            getWindow().setNavigationBarColor(0xFF08080C);
        } catch (Throwable ignored) { }

        android.widget.FrameLayout frame = new android.widget.FrameLayout(this);
        frame.setBackgroundColor(0xFF08080C);
        BgView bg = new BgView(this);
        bg.setAlpha(0.55f);
        frame.addView(bg, new android.widget.FrameLayout.LayoutParams(-1, -1));

        ScrollView sv = new ScrollView(this);
        sv.setFillViewport(true);
        sv.setOverScrollMode(View.OVER_SCROLL_NEVER);
        frame.addView(sv, new android.widget.FrameLayout.LayoutParams(-1, -1));
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        sv.addView(col, new ScrollView.LayoutParams(-1, -2));

        // hero: the comic-panel banner fading into the page, with the game's logo over it
        android.widget.FrameLayout hero = new android.widget.FrameLayout(this);
        android.widget.ImageView hi = new android.widget.ImageView(this);
        hi.setImageResource(R.drawable.lp_hero);
        hi.setScaleType(android.widget.ImageView.ScaleType.CENTER_CROP);
        hero.addView(hi, new android.widget.FrameLayout.LayoutParams(-1, -1));
        View fade = new View(this);
        fade.setBackground(new android.graphics.drawable.GradientDrawable(android.graphics.drawable.GradientDrawable.Orientation.TOP_BOTTOM,
                new int[]{0x66000000, 0x00000000, 0xFF08080C}));
        hero.addView(fade, new android.widget.FrameLayout.LayoutParams(-1, -1));
        android.widget.ImageView logo = new android.widget.ImageView(this);
        logo.setImageResource(R.drawable.lp_logo);
        logo.setAdjustViewBounds(true);
        android.widget.FrameLayout.LayoutParams lpl = new android.widget.FrameLayout.LayoutParams(dp(210), -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        lpl.bottomMargin = dp(10);
        hero.addView(logo, lpl);
        col.addView(hero, new LinearLayout.LayoutParams(-1, dp(210)));

        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(16), 0, dp(16), dp(24));
        col.addView(body, new LinearLayout.LayoutParams(-1, -2));

        TextView title = label("USMLangPacker", 24, WHITE, true);
        title.setGravity(Gravity.CENTER);
        body.addView(title);
        TextView sub = label("Move a language pack into the game and pick the language.\nThe original files are deleted as they go, so nothing takes space twice.", 13, MUTED, false);
        sub.setGravity(Gravity.CENTER);
        body.addView(sub);

        access = label("", 13, 0xFFFFB454, false);
        access.setGravity(Gravity.CENTER);
        body.addView(access);
        grant = button("Allow file access", 0, v -> StorageAccessRequest());
        body.addView(grant, bp(8));

        current = label("", 12, GREEN, true);
        current.setLetterSpacing(0.12f);
        current.setPadding(dp(4), dp(18), 0, dp(6));
        body.addView(current);

        for (int i = 0; i < NAMES.length; i++) {
            final int idx = i;
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(12), dp(12), dp(12), dp(12));
            row.setClickable(true);
            row.setOnClickListener(v -> {
                selected = idx;
                refresh();
            });
            TextView badge = label(CODES[i], 14, WHITE, true);
            badge.setGravity(Gravity.CENTER);
            android.graphics.drawable.GradientDrawable bgd = new android.graphics.drawable.GradientDrawable(
                    android.graphics.drawable.GradientDrawable.Orientation.TL_BR, new int[]{RED, PURPLE});
            bgd.setShape(android.graphics.drawable.GradientDrawable.OVAL);
            badge.setBackground(bgd);
            row.addView(badge, new LinearLayout.LayoutParams(dp(44), dp(44)));
            LinearLayout mid = new LinearLayout(this);
            mid.setOrientation(LinearLayout.VERTICAL);
            mid.setPadding(dp(14), 0, dp(8), 0);
            mid.addView(label(NAMES[i], 17, WHITE, true));
            rowStatus[i] = label("", 12, MUTED, false);
            mid.addView(rowStatus[i]);
            row.addView(mid, new LinearLayout.LayoutParams(0, -2, 1f));
            rowTag[i] = label("IN USE", 10, 0xFF06110A, true);
            rowTag[i].setLetterSpacing(0.1f);
            rowTag[i].setPadding(dp(8), dp(3), dp(8), dp(3));
            rowTag[i].setBackground(shape(GREEN, 0, 0, 20));
            row.addView(rowTag[i]);
            rows[i] = row;
            LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(-1, -2);
            rp.topMargin = dp(8);
            body.addView(row, rp);
        }

        bFolder = button("Import pack folder", 1, v -> pickFolder());
        bZip = button("Import pack .zip", 2, v -> pickZip());
        bUse = button("Use the selected language", 3, v -> useSelected());
        bRemove = button("Remove the selected pack", 4, v -> removeSelected());
        body.addView(bFolder, bp(18));
        body.addView(bZip, bp(8));
        body.addView(bUse, bp(8));
        body.addView(bRemove, bp(4));

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setIndeterminate(true);
        bar.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(RED));
        bar.setVisibility(View.GONE);
        body.addView(bar, bp(14));
        bCancel = button("Cancel", 4, v -> cancel = true);
        bCancel.setVisibility(View.GONE);
        body.addView(bCancel, bp(4));

        status = label("", 13, 0xFFE6E9EE, false);
        status.setPadding(dp(4), dp(14), dp(4), 0);
        body.addView(status);

        frame.setOnApplyWindowInsetsListener((v, ins) -> {
            col.setPadding(0, 0, 0, ins.getSystemWindowInsetBottom());
            return ins;
        });
        setContentView(frame);
    }

    private LinearLayout.LayoutParams bp(int topDp) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-1, dp(52));
        p.topMargin = dp(topDp);
        return p;
    }

    private TextView label(String s, int sp, int color, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        if (bold) t.setTypeface(android.graphics.Typeface.DEFAULT_BOLD);
        t.setPadding(0, dp(3), 0, dp(3));
        return t;
    }

    /** kind: 0 amber outline, 1 red (main), 2 purple outline, 3 purple filled, 4 plain text */
    private Button button(String s, int kind, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTypeface(android.graphics.Typeface.DEFAULT_BOLD);
        b.setTextColor(kind == 4 ? MUTED : WHITE);
        b.setStateListAnimator(null);
        b.setGravity(Gravity.CENTER);
        android.graphics.drawable.Drawable d;
        if (kind == 1) d = shape(RED, 0, 0, 14);
        else if (kind == 3) d = shape(PURPLE, 0, 0, 14);
        else if (kind == 2) d = shape(0x66101018, PURPLE, 2, 14);
        else if (kind == 0) d = shape(0x66101018, 0xFFFFB454, 2, 14);
        else d = shape(0x00000000, 0, 0, 14);
        b.setBackground(new android.graphics.drawable.RippleDrawable(android.content.res.ColorStateList.valueOf(0x33FFFFFF), d, null));
        b.setOnClickListener(l);
        return b;
    }

    @Override
    protected void onResume() {
        super.onResume();
        refresh();
    }

    private void refresh() {
        boolean ok = hasAccess();
        File data = gameData();
        boolean game = data.isDirectory();
        grant.setVisibility(ok ? View.GONE : View.VISIBLE);
        access.setText(!ok ? "File access is needed to write into the USMDroid game folder."
                : !game ? "USMDroid's game files were not found. Open USMDroid and import the game first." : "");
        access.setVisibility(access.getText().length() == 0 ? View.GONE : View.VISIBLE);
        int cur = currentLanguage();
        current.setText("LANGUAGE");
        for (int i = 0; i < NAMES.length; i++) {
            String st;
            int col = MUTED;
            if (i == 0) st = "Built in";
            else {
                boolean t = game && textFile(i) != null, s = game && soundDir(i) != null;
                st = t && s ? "Text + voices installed" : t ? "Text installed, no voices" : s ? "Voices only, no text" : "Not installed";
                if (t) col = GREEN;
            }
            rowStatus[i].setText(st);
            rowStatus[i].setTextColor(col);
            rowTag[i].setVisibility(i == cur ? View.VISIBLE : View.GONE);
            boolean sel = i == selected;
            rows[i].setBackground(shape(sel ? 0xE61E1A2E : 0xCC12121A, sel ? RED : 0x33FFFFFF, sel ? 2 : 1, 16));
        }
        boolean enabled = ok && game && !busy;
        for (Button x : new Button[]{bFolder, bZip, bRemove}) x.setAlpha(1f);
        bFolder.setEnabled(enabled && selected != 0);
        bZip.setEnabled(enabled && selected != 0);
        bUse.setEnabled(ok && !busy);
        bRemove.setEnabled(enabled && selected != 0);
        for (Button x : new Button[]{bFolder, bZip, bUse, bRemove}) x.setAlpha(x.isEnabled() ? 1f : 0.4f);
    }

    private void StorageAccessRequest() {
        if (Build.VERSION.SDK_INT >= 30) {
            Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()));
            try {
                startActivityForResult(i, REQ_ACCESS);
            } catch (Exception e) {
                startActivityForResult(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION), REQ_ACCESS);
            }
        } else {
            requestPermissions(new String[]{android.Manifest.permission.WRITE_EXTERNAL_STORAGE, android.Manifest.permission.READ_EXTERNAL_STORAGE}, REQ_ACCESS);
        }
    }

    private void setStatus(String s) {
        ui.post(() -> status.setText(s));
    }

    private void setBusy(boolean b) {
        busy = b;
        ui.post(() -> {
            bar.setVisibility(b ? View.VISIBLE : View.GONE);
            bCancel.setVisibility(b ? View.VISIBLE : View.GONE);
            refresh();
        });
    }

    // ------------------------------------------------------------------------------------------------ actions
    private void pickFolder() {
        if (selected == 0) return;
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQ_FOLDER);
    }

    private void pickZip() {
        if (selected == 0) return;
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
        startActivityForResult(i, REQ_ZIP);
    }

    private void useSelected() {
        int n = selected;
        if (n != 0 && (textFile(n) == null)) {
            status.setText(NAMES[n] + " has no text file installed (usm_lt" + LETTERS.charAt(n) + ".usm): import its pack first. The game would fall back to English.");
            return;
        }
        File dir = saveDir();
        dir.mkdirs();
        try (FileWriter w = new FileWriter(new File(dir, "language.txt"))) {
            w.write(n + "\n");
            status.setText("Done: the game will use " + NAMES[n] + " the next time it starts.");
        } catch (IOException e) {
            status.setText("Could not write " + new File(dir, "language.txt") + ": " + e.getMessage());
        }
        refresh();
    }

    private void removeSelected() {
        final int n = selected;
        new AlertDialog.Builder(this).setTitle("Remove " + NAMES[n] + " pack?")
                .setMessage("Deletes usm_lt" + LETTERS.charAt(n) + ".usm and the sound_" + LETTERS.charAt(n) + " folder from the game folder.")
                .setNegativeButton("Cancel", null)
                .setPositiveButton("Remove", (d, w) -> new Thread(() -> {
                    setBusy(true);
                    setStatus("Removing...");
                    File t = textFile(n), s = soundDir(n);
                    if (t != null) t.delete();
                    if (s != null) deleteTree(s);
                    if (currentLanguage() == n) {
                        try (FileWriter fw = new FileWriter(new File(saveDir(), "language.txt"))) { fw.write("0\n"); } catch (IOException ignored) { }
                    }
                    setStatus(NAMES[n] + " pack removed.");
                    setBusy(false);
                }).start()).show();
    }

    private static void deleteTree(File f) {
        File[] l = f.listFiles();
        if (l != null) for (File c : l) deleteTree(c);
        f.delete();
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_ACCESS) {
            refresh();
            return;
        }
        if (res != RESULT_OK || data == null || data.getData() == null || busy) return;
        final Uri uri = data.getData();
        final int lang = selected;
        cancel = false;
        setBusy(true);
        new Thread(() -> {
            try {
                String msg = req == REQ_FOLDER ? importFolder(uri, lang) : importZip(uri, lang);
                setStatus(msg);
            } catch (Exception e) {
                setStatus("Stopped: " + e.getMessage() + "\nNothing that was already moved is lost; run it again to continue.");
            } finally {
                setBusy(false);
            }
        }).start();
    }

    // ------------------------------------------------------------------------------------------------ folder import
    private static final class Doc {
        final String id, name;
        final boolean dir;
        final long size;

        Doc(String id, String name, boolean dir, long size) {
            this.id = id;
            this.name = name;
            this.dir = dir;
            this.size = size;
        }
    }

    private Doc[] list(Uri tree, String parentId) {
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId);
        ArrayList<Doc> out = new ArrayList<>();
        try (Cursor c = getContentResolver().query(kids, new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE}, null, null, null)) {
            while (c != null && c.moveToNext())
                out.add(new Doc(c.getString(0), c.getString(1), DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2)),
                        c.isNull(3) ? -1 : c.getLong(3)));
        }
        return out.toArray(new Doc[0]);
    }

    /** the folder that holds usm_lt<letter>.usm (the pack's "usm" folder), up to three levels down */
    private String findPackDir(Uri tree, String id, String textName, int depth) {
        Doc[] kids = list(tree, id);
        for (Doc d : kids) if (!d.dir && d.name.equalsIgnoreCase(textName)) return id;
        if (depth >= 3) return null;
        for (Doc d : kids)
            if (d.dir) {
                String r = findPackDir(tree, d.id, textName, depth + 1);
                if (r != null) return r;
            }
        return null;
    }

    private long moved;

    private String importFolder(Uri tree, int lang) throws IOException {
        char l = LETTERS.charAt(lang);
        String textName = "usm_lt" + l + ".usm";
        String root = DocumentsContract.getTreeDocumentId(tree);
        setStatus("Looking for " + textName + "...");
        String pack = findPackDir(tree, root, textName, 0);
        if (pack == null)
            throw new IOException(textName + " was not found in that folder. Is it the " + NAMES[lang] + " pack?");
        File data = gameData();
        if (!data.isDirectory()) throw new IOException("The USMDroid game folder was not found: " + data);
        moved = 0;
        int files = 0;
        for (Doc d : list(tree, pack)) {
            if (cancel) throw new IOException("cancelled");
            if (!d.dir && d.name.equalsIgnoreCase(textName)) {
                moveFile(tree, d, new File(data, textName));
                files++;
            } else if (d.dir && d.name.equalsIgnoreCase("sound")) {
                files += moveDir(tree, d, new File(data, "sound_" + l));
            }
        }
        // the pack's own note, then every folder that is empty now (a folder with other things in it stays)
        for (Doc d : list(tree, pack)) if (!d.dir && d.name.equalsIgnoreCase("INSTRUCTIONS.txt")) deleteDoc(tree, d.id);
        for (Doc d : list(tree, root)) if (!d.dir && d.name.equalsIgnoreCase("INSTRUCTIONS.txt")) deleteDoc(tree, d.id);
        prune(tree, root, true);
        return "Done: " + NAMES[lang] + " pack moved in (" + files + " files, " + mb(moved) + ").\nNow press \"Use the selected language\".";
    }

    private int moveDir(Uri tree, Doc dir, File to) throws IOException {
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException("Cannot create " + to);
        int n = 0;
        for (Doc d : list(tree, dir.id)) {
            if (cancel) throw new IOException("cancelled");
            File t = new File(to, d.name);
            if (d.dir) n += moveDir(tree, d, t);
            else {
                moveFile(tree, d, t);
                n++;
            }
        }
        return n;
    }

    /** copy to name.part, check the size, rename, and only then delete the source */
    private void moveFile(Uri tree, Doc d, File to) throws IOException {
        Uri u = DocumentsContract.buildDocumentUriUsingTree(tree, d.id);
        File part = new File(to.getParentFile(), to.getName() + ".part");
        long n = 0;
        try (InputStream in = getContentResolver().openInputStream(u); OutputStream out = new FileOutputStream(part)) {
            if (in == null) throw new IOException("Cannot read " + d.name);
            byte[] buf = new byte[1 << 17];
            for (int r; (r = in.read(buf)) > 0; ) {
                if (cancel) throw new IOException("cancelled");
                out.write(buf, 0, r);
                n += r;
                if ((n & 0xFFFFF) < (1 << 17)) setStatus("Moving " + d.name + "  (" + mb(moved + n) + ")");
            }
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        if (d.size >= 0 && part.length() != d.size) {
            part.delete();
            throw new IOException(d.name + " did not copy completely (storage full?)");
        }
        if (to.exists()) to.delete();
        if (!part.renameTo(to)) {
            part.delete();
            throw new IOException("Cannot write " + to);
        }
        moved += n;
        deleteDoc(tree, d.id);
    }

    private void deleteDoc(Uri tree, String id) {
        try {
            DocumentsContract.deleteDocument(getContentResolver(), DocumentsContract.buildDocumentUriUsingTree(tree, id));
        } catch (Exception ignored) { }
    }

    /** deletes sub-folders that are empty (and the folder itself, if allowed and empty); returns whether it is gone */
    private boolean prune(Uri tree, String id, boolean top) {
        Doc[] kids = list(tree, id);
        boolean empty = true;
        for (Doc d : kids) {
            if (d.dir && prune(tree, d.id, false)) continue;
            empty = false;
        }
        if (empty) {
            try {
                DocumentsContract.deleteDocument(getContentResolver(), DocumentsContract.buildDocumentUriUsingTree(tree, id));
                return true;
            } catch (Exception e) {
                return false;
            }
        }
        return false;
    }

    // ------------------------------------------------------------------------------------------------ zip import
    private String importZip(Uri zip, int lang) throws IOException {
        char l = LETTERS.charAt(lang);
        String textName = "usm_lt" + l + ".usm";
        File data = gameData();
        if (!data.isDirectory()) throw new IOException("The USMDroid game folder was not found: " + data);
        moved = 0;
        int files = 0;
        boolean gotText = false;
        try (InputStream raw = getContentResolver().openInputStream(zip)) {
            if (raw == null) throw new IOException("Cannot read that file");
            ZipInputStream zin = new ZipInputStream(new java.io.BufferedInputStream(raw, 1 << 17));
            byte[] buf = new byte[1 << 17];
            for (ZipEntry e; (e = zin.getNextEntry()) != null; ) {
                if (cancel) throw new IOException("cancelled");
                if (e.isDirectory()) continue;
                String name = e.getName().replace('\\', '/');
                String low = name.toLowerCase(Locale.ROOT);
                File dest = null;
                if (low.endsWith("/" + textName) || low.equals(textName)) dest = new File(data, textName);
                else {
                    int k = low.indexOf("/sound/");
                    int off = k >= 0 ? k + 7 : low.startsWith("sound/") ? 6 : -1;
                    if (off >= 0) {
                        String rel = name.substring(off);
                        if (rel.contains("..")) continue;
                        dest = new File(new File(data, "sound_" + l), rel);
                    }
                }
                if (dest == null) continue;
                File dir = dest.getParentFile();
                if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("Cannot create " + dir);
                File part = new File(dir, dest.getName() + ".part");
                long n = 0;
                try (OutputStream out = new FileOutputStream(part)) {
                    for (int r; (r = zin.read(buf)) > 0; ) {
                        if (cancel) throw new IOException("cancelled");
                        out.write(buf, 0, r);
                        n += r;
                    }
                } catch (IOException ex) {
                    part.delete();
                    throw ex;
                }
                if (e.getSize() >= 0 && n != e.getSize()) {
                    part.delete();
                    throw new IOException(dest.getName() + " did not extract completely (storage full?)");
                }
                if (dest.exists()) dest.delete();
                if (!part.renameTo(dest)) throw new IOException("Cannot write " + dest);
                moved += n;
                files++;
                gotText |= dest.getName().equalsIgnoreCase(textName);
                setStatus("Extracting " + dest.getName() + "  (" + mb(moved) + ")");
            }
        }
        if (files == 0 || !gotText)
            throw new IOException(textName + " was not found in that zip. Is it the " + NAMES[lang] + " pack, and not a zip inside a zip?");
        boolean deleted = false;
        try {
            deleted = DocumentsContract.deleteDocument(getContentResolver(), zip);
        } catch (Exception ignored) { }
        return "Done: " + NAMES[lang] + " pack extracted (" + files + " files, " + mb(moved) + ")."
                + (deleted ? " The zip was deleted." : " The zip could not be deleted from here: delete it yourself to free the space.")
                + "\nNow press \"Use the selected language\".";
    }

    private static String mb(long b) {
        return String.format(Locale.ROOT, "%.0f MB", b / 1048576.0);
    }
}
