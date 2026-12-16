package com.usm.android;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Texmod packs in <save>/texmod/ (read by texmod.c). A mod is switched off by adding ".off" to its file name,
 * which the native loader does not match, so there is no list to keep in step with the folder.
 */
final class TexmodMods {
    private static final String OFF = ".off";

    static File dir(Context c) { return new File(GameFiles.saveDir(c), "texmod"); }

    /** a pack, or a loose replacement named *_0xHASH.ext */
    private static boolean usable(String name) {
        return name.matches("(?i).+\\.(tpf|zip|usmmod)") || name.matches("(?i).*0x[0-9a-f]{1,8}\\.(dds|png|jpg|jpeg|bmp)");
    }

    static boolean enabled(File f) { return !f.getName().endsWith(OFF); }

    static String title(File f) {
        String n = f.getName();
        return enabled(f) ? n : n.substring(0, n.length() - OFF.length());
    }

    static List<File> list(Context c) {
        List<File> out = new ArrayList<>();
        File[] all = dir(c).listFiles();
        if (all != null)
            for (File f : all) if (f.isFile() && usable(title(f))) out.add(f);
        out.sort((a, b) -> title(a).compareToIgnoreCase(title(b)));
        return out;
    }

    static boolean setEnabled(File f, boolean on) {
        if (on == enabled(f)) return true;
        return f.renameTo(new File(f.getParentFile(), on ? title(f) : f.getName() + OFF));
    }

    /** copies one picked file into the mod folder (switched on); returns null, or why it was refused */
    static String importFile(Context c, Uri uri) {
        String name = "mod";
        try (Cursor q = c.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (q != null && q.moveToFirst() && q.getString(0) != null) name = q.getString(0);
        } catch (RuntimeException ignored) { }
        name = name.replace('/', '_').replace('\\', '_');
        if (name.startsWith(".") || !usable(name))
            return name + ": not a .tpf, a Texmod .zip or a _0xHASH texture";
        File d = dir(c);
        if (!d.isDirectory() && !d.mkdirs()) return "Cannot create " + d;
        File part = new File(d, name + ".part");
        try {
            try (InputStream in = c.getContentResolver().openInputStream(uri); OutputStream out = new FileOutputStream(part)) {
                if (in == null) throw new IOException("cannot open");
                byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            }
            if (name.toLowerCase().endsWith(".zip") && !has(part, "(.*/)?texmod\\.def")) {
                if (!has(part, ".+/.+\\.(dds|mesh)")) return name + ": neither a Texmod nor a Mod Manager mod";
                name = name.substring(0, name.length() - 4) + ".usmmod";
            }
            Files.deleteIfExists(new File(d, name + OFF).toPath());
            Files.deleteIfExists(new File(d, name).toPath());
            if (!part.renameTo(new File(d, name))) return name + ": could not be saved";
            return null;
        } catch (IOException | RuntimeException e) {
            return name + ": " + e.getMessage();
        } finally {
            part.delete();   // gone already after a successful rename
        }
    }

    private static boolean has(File zip, String pattern) throws IOException {
        try (ZipInputStream z = new ZipInputStream(Files.newInputStream(zip.toPath()))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; )
                if (e.getName().toLowerCase().matches(pattern)) return true;
        }
        return false;
    }
}
