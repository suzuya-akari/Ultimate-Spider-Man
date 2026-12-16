package com.usm.android;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.Map;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Mod Manager mods (files named after resources inside a .PCPACK), kept as texmod/NAME.usmmod. The game's files are
 * never changed: from the clean packs, rebuild() generates
 *   .dds  : a Texmod replacement in texmod/_modmanager/, named by the hash of the original texture (any size works)
 *   .mesh : a patched copy of the pack in modpacks/ (opened instead of the original), only if it fits the old slot
 * Everything generated is deleted first, so switching a mod off restores the original.
 */
final class ModApply {
    private static final int TEXTURE = 6, MESH = 21;

    /** returns "" or one line per resource that could not be applied */
    static String rebuild(Context c) {
        File texOut = new File(TexmodMods.dir(c), "_modmanager"), packOut = new File(GameFiles.saveDir(c), "modpacks");
        StringBuilder bad = new StringBuilder();
        clear(texOut);
        clear(packOut);
        Map<String, File> packs = new HashMap<>();
        index(GameFiles.gameDir(c), packs, 0);
        Map<String, byte[]> loaded = new HashMap<>();
        Map<String, byte[]> patched = new HashMap<>();
        for (File mod : TexmodMods.list(c)) {
            if (!mod.getName().endsWith(".usmmod")) continue;   // switched off ones end in .off
            try (ZipFile zip = new ZipFile(mod)) {
                for (Enumeration<? extends ZipEntry> en = zip.entries(); en.hasMoreElements(); ) {
                    ZipEntry e = en.nextElement();
                    String[] seg = e.getName().split("/");
                    String file = seg[seg.length - 1].toLowerCase();
                    int type = file.endsWith(".dds") ? TEXTURE : file.endsWith(".mesh") ? MESH : 0;
                    if (e.isDirectory() || type == 0) continue;
                    String res = file.substring(0, file.lastIndexOf('.')), pack = null;
                    for (int i = 0; i < seg.length - 1; i++)
                        if (packs.containsKey(seg[i].toUpperCase())) pack = seg[i].toUpperCase();
                    if (pack == null) { bad.append('\n').append(file).append(": its .PCPACK was not found"); continue; }
                    byte[] orig = loaded.get(pack);
                    if (orig == null) loaded.put(pack, orig = Files.readAllBytes(packs.get(pack).toPath()));
                    ByteBuffer b = ByteBuffer.wrap(orig).order(ByteOrder.LITTLE_ENDIAN);
                    int[] at = find(b, hash(res), type);
                    if (at == null) { bad.append('\n').append(file).append(": not in ").append(pack); continue; }
                    byte[] data = read(zip, e);
                    if (type == TEXTURE) {
                        int h = b.getInt(at[0] + 12), w = b.getInt(at[0] + 16), cc = b.getInt(at[0] + 84);
                        int bpp = cc == 0x31545844 ? 4 : cc == 0x33545844 || cc == 0x35545844 ? 8 : b.getInt(at[0] + 88);
                        CRC32 crc = new CRC32();   // Texmod's hash: CRC32 of level 0 without the final inversion
                        crc.update(orig, at[0] + 128, (int) Math.min((long) w * h * bpp / 8, at[1] - 128));
                        texOut.mkdirs();
                        Files.write(new File(texOut, res + String.format("_0x%08X.dds", ~(int) crc.getValue())).toPath(), data);
                    } else if (data.length <= at[1]) {
                        byte[] out = patched.get(pack);
                        if (out == null) patched.put(pack, out = orig.clone());
                        java.util.Arrays.fill(out, at[0], at[0] + at[1], (byte) 0);
                        System.arraycopy(data, 0, out, at[0], data.length);
                    } else bad.append('\n').append(file).append(": model is bigger than the original");
                }
            } catch (IOException | RuntimeException ex) {
                bad.append('\n').append(mod.getName()).append(": ").append(ex.getMessage());
            }
        }
        try {
            for (Map.Entry<String, byte[]> p : patched.entrySet()) {
                packOut.mkdirs();
                Files.write(new File(packOut, p.getKey() + ".PCPACK").toPath(), p.getValue());
            }
        } catch (IOException ex) {
            bad.append('\n').append("Could not save the modded pack: ").append(ex.getMessage());
        }
        return bad.toString();
    }

    private static int hash(String s) {
        int h = 0;
        for (int i = 0; i < s.length(); i++) h = h * 33 + s.charAt(i);
        return h;
    }

    /** directory records are {hash, type, offset from the data start, size}; returns {absolute offset, size} */
    private static int[] find(ByteBuffer b, int hash, int type) {
        int base = b.getInt(0x1c);
        for (int o = 0x30; o + 16 <= base; o += 4) {
            if (b.getInt(o) != hash || b.getInt(o + 4) != type) continue;
            int off = b.getInt(o + 8), size = b.getInt(o + 12);
            if (off >= 0 && size > 128 && (long) base + off + size <= b.capacity()) return new int[]{base + off, size};
        }
        return null;
    }

    private static byte[] read(ZipFile zip, ZipEntry e) throws IOException {
        try (InputStream in = zip.getInputStream(e)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[1 << 16];
            for (int n; (n = in.read(buf)) > 0; ) {
                out.write(buf, 0, n);
                if (out.size() > 32 << 20) throw new IOException(e.getName() + " is too large");
            }
            return out.toByteArray();
        }
    }

    private static void index(File d, Map<String, File> out, int depth) {
        File[] all = d.listFiles();
        if (all == null) return;
        for (File f : all) {
            String n = f.getName().toUpperCase();
            if (f.isDirectory()) {
                if (depth < 4 && !n.equals("MODPACKS")) index(f, out, depth + 1);
            }
            else if (n.endsWith(".PCPACK")) out.put(n.substring(0, n.length() - 7), f);
        }
    }

    private static void clear(File d) {
        File[] all = d.listFiles();
        if (all != null) for (File f : all) f.delete();
    }
}
