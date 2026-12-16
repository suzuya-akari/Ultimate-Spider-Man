package com.usm.android;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.Settings;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Settings and saves live in a visible folder on shared storage (/sdcard/Ultimate Spider-Man) so they survive an
 * uninstall and can be edited or backed up. Writing there needs "All files access" on Android 11+ (a normal storage
 * permission on Android 10 and older), so the launcher asks for it before it lets you in.
 */
final class StorageAccess {
    static final int REQ_PERMISSION = 2;
    static final int REQ_ALL_FILES = 3;

    private StorageAccess() {}

    static boolean granted(Context c) {
        if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager();
        return c.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    /** the folder settings.ini, resolution.txt and the game's saves are written to once access is granted */
    static File sharedSaveDir() {
        return new File(Environment.getExternalStorageDirectory(), "Ultimate Spider-Man");
    }

    static void request(Activity a) {
        if (Build.VERSION.SDK_INT >= 30) {
            Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + a.getPackageName()));
            try {
                a.startActivityForResult(i, REQ_ALL_FILES);
            } catch (Exception e) {
                a.startActivityForResult(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION), REQ_ALL_FILES);
            }
        } else {
            a.requestPermissions(new String[]{Manifest.permission.WRITE_EXTERNAL_STORAGE, Manifest.permission.READ_EXTERNAL_STORAGE}, REQ_PERMISSION);
        }
    }

    /** true when the user ticked "don't ask again" (Android 10 and older): the permission can only be given in App info */
    static boolean mustOpenAppSettings(Activity a) {
        return Build.VERSION.SDK_INT < 30 && !granted(a)
                && !a.shouldShowRequestPermissionRationale(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                && Prefs.p(a).getBoolean("asked_storage", false);
    }

    static void openAppSettings(Activity a) {
        a.startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + a.getPackageName())));
    }

    /** one time, after access is granted: bring over settings and saves from the old app-private folder */
    static void migrate(Context c) {
        if (Prefs.p(c).getBoolean("saves_migrated", false) || !granted(c)) return;
        File from = new File(c.getFilesDir(), "save");
        File to = sharedSaveDir();
        to.mkdirs();
        if (!to.isDirectory()) return;   // not writable yet: try again next time
        copyMissing(from, to);
        Prefs.p(c).edit().putBoolean("saves_migrated", true).apply();
    }

    private static void copyMissing(File from, File to) {
        File[] l = from.listFiles();
        if (l == null) return;
        for (File f : l) {
            File t = new File(to, f.getName());
            if (f.isDirectory()) {
                t.mkdirs();
                copyMissing(f, t);
            } else if (!t.exists()) {
                try (InputStream in = new FileInputStream(f); OutputStream out = new FileOutputStream(t)) {
                    byte[] buf = new byte[64 * 1024];
                    for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
                } catch (Exception ignored) {}
            }
        }
    }
}
