package com.usm.android;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.util.Locale;

/** Where the player's own game files live, and importing them from a folder picked with the system file picker. */
final class GameFiles {
    static final String EXE_SHA256 = "5d554ef69e8066eed9e327a4fe331992124aee6de16af54bd7ac5c5dcb0488b8";

    interface Progress {
        void onProgress(String what, long bytes);
    }

    /**
     * Android/media/<package>/game: unlike Android/data, file managers and the PC can open it on Android 11+, and
     * the app reads it with no permission. Game files already in the old app-private folder are still used.
     */
    static File mediaGameDir(Context c) {
        File[] media = c.getExternalMediaDirs();
        File base = media != null && media.length > 0 ? media[0] : null;
        if (base == null) base = c.getExternalFilesDir(null);
        if (base == null) base = c.getFilesDir();
        return new File(base, "game");
    }

    static File legacyGameDir(Context c) {
        File base = c.getExternalFilesDir(null);
        return base == null ? null : new File(base, "game");
    }

    private static boolean hasGame(File g) {
        if (g == null) return false;
        File exe = child(g, "USM.exe"), data = child(g, "Data");
        return exe != null && exe.isFile() && data != null && data.isDirectory();
    }

    /** where the game is read from: Android/media/<package>/game, else the old Android/data location if it has it */
    static File gameDir(Context c) {
        File m = mediaGameDir(c);
        if (!hasGame(m) && hasGame(legacyGameDir(c))) return legacyGameDir(c);
        return m;
    }

    /** settings.ini, resolution.txt and the saves: the shared folder once access is granted (see StorageAccess) */
    static File saveDir(Context c) {
        return StorageAccess.granted(c) ? StorageAccess.sharedSaveDir() : new File(c.getFilesDir(), "save");
    }

    /** case-insensitive child lookup (the Windows install is case-insensitive, Android's file system is not) */
    static File child(File dir, String name) {
        File[] l = dir.listFiles();
        if (l != null) for (File f : l) if (f.getName().equalsIgnoreCase(name)) return f;
        return null;
    }

    static boolean isReady(Context c) {
        return hasGame(gameDir(c));
    }

    static String exeSha256(File exe) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        try (InputStream in = new java.io.FileInputStream(exe)) {
            byte[] b = new byte[1 << 16];
            for (int n; (n = in.read(b)) > 0; ) md.update(b, 0, n);
        }
        StringBuilder sb = new StringBuilder();
        for (byte x : md.digest()) sb.append(String.format(Locale.ROOT, "%02x", x));
        return sb.toString();
    }

    // ------------------------------------------------------------------------------------------ import
    private static final class Doc {
        final String id, name, mime;
        Doc(String id, String name, String mime) { this.id = id; this.name = name; this.mime = mime; }
        boolean dir() { return DocumentsContract.Document.MIME_TYPE_DIR.equals(mime); }
    }

    private static Doc[] list(ContentResolver cr, Uri tree, String parentId) {
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId);
        java.util.ArrayList<Doc> out = new java.util.ArrayList<>();
        try (Cursor c = cr.query(kids, new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            while (c != null && c.moveToNext()) out.add(new Doc(c.getString(0), c.getString(1), c.getString(2)));
        }
        return out.toArray(new Doc[0]);
    }

    /**
     * Copies USM.exe and the Data folder out of the picked folder (or, if the pick is a parent, out of the first
     * sub-folder that has USM.exe) into gameDir. Everything else in the install folder is skipped.
     */
    static void importTree(Context ctx, Uri tree, Progress p) throws IOException {
        ContentResolver cr = ctx.getContentResolver();
        String root = DocumentsContract.getTreeDocumentId(tree);
        String found = findRoot(cr, tree, root, 0);
        if (found == null) throw new IOException("USM.exe was not found in that folder.");
        File dest = gameDir(ctx);
        if (!dest.isDirectory() && !dest.mkdirs()) throw new IOException("Cannot create " + dest);
        long[] total = {0};
        for (Doc d : list(cr, tree, found)) {
            if (!d.dir() && d.name.equalsIgnoreCase("USM.exe")) copyFile(cr, tree, d, new File(dest, "USM.exe"), total, p);
            else if (d.dir() && d.name.equalsIgnoreCase("Data")) copyDir(cr, tree, d, new File(dest, "Data"), total, p);
        }
    }

    private static String findRoot(ContentResolver cr, Uri tree, String id, int depth) {
        Doc[] kids = list(cr, tree, id);
        for (Doc d : kids) if (!d.dir() && d.name.equalsIgnoreCase("USM.exe")) return id;
        if (depth >= 2) return null;
        for (Doc d : kids)
            if (d.dir()) {
                String r = findRoot(cr, tree, d.id, depth + 1);
                if (r != null) return r;
            }
        return null;
    }

    private static void copyDir(ContentResolver cr, Uri tree, Doc dir, File to, long[] total, Progress p) throws IOException {
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException("Cannot create " + to);
        for (Doc d : list(cr, tree, dir.id)) {
            File t = new File(to, d.name);
            if (d.dir()) copyDir(cr, tree, d, t, total, p);
            else copyFile(cr, tree, d, t, total, p);
        }
    }

    private static void copyFile(ContentResolver cr, Uri tree, Doc d, File to, long[] total, Progress p) throws IOException {
        Uri u = DocumentsContract.buildDocumentUriUsingTree(tree, d.id);
        try (InputStream in = cr.openInputStream(u); OutputStream out = new FileOutputStream(to)) {
            if (in == null) throw new IOException("Cannot read " + d.name);
            byte[] buf = new byte[1 << 17];
            for (int n; (n = in.read(buf)) > 0; ) {
                out.write(buf, 0, n);
                total[0] += n;
            }
        }
        p.onProgress(d.name, total[0]);
    }
}
