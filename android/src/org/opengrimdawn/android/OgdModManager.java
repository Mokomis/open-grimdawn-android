package org.opengrimdawn.android;

import android.content.ContentResolver;
import android.content.Context;
import android.net.Uri;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Manages Rainbow Filter (settings/text_*) and custom mods (mods/<Name>/)
 * with strict zip-slip protection and non-destructive enable/disable toggles.
 */
final class OgdModManager {
    private static final String SETTINGS_DIR = "settings";
    private static final String MODS_DIR = "mods";
    private static final String MODS_DISABLED_DIR = "mods_disabled";
    private static final String DISABLED_SUFFIX = ".disabled";

    static final class RainbowStatus {
        final boolean installed;
        final boolean enabled;
        final int fileCount;
        final String summary;

        RainbowStatus(boolean installed, boolean enabled, int fileCount, String summary) {
            this.installed = installed;
            this.enabled = enabled;
            this.fileCount = fileCount;
            this.summary = summary;
        }
    }

    static final class ModEntry {
        final String name;
        final boolean enabled;
        final long sizeBytes;

        ModEntry(String name, boolean enabled, long sizeBytes) {
            this.name = name;
            this.enabled = enabled;
            this.sizeBytes = sizeBytes;
        }
    }

    private OgdModManager() {}

    static RainbowStatus inspectRainbow(File gameRoot) {
        if (gameRoot == null) {
            return new RainbowStatus(false, false, 0, "Not Installed");
        }
        File settings = new File(gameRoot, SETTINGS_DIR);
        if (!settings.isDirectory()) {
            return new RainbowStatus(false, false, 0, "Not Installed");
        }
        File[] children = settings.listFiles();
        if (children == null) {
            return new RainbowStatus(false, false, 0, "Not Installed");
        }
        int enabledFiles = 0;
        int disabledFiles = 0;
        for (File child : children) {
            if (!child.isDirectory()) continue;
            String n = child.getName().toLowerCase(Locale.US);
            if (n.startsWith("text_") && n.endsWith(DISABLED_SUFFIX)) {
                disabledFiles += countTxtFiles(child);
            } else if (n.startsWith("text_")) {
                enabledFiles += countTxtFiles(child);
            }
        }
        if (enabledFiles > 0) {
            return new RainbowStatus(true, true, enabledFiles,
                    "Enabled (" + enabledFiles + " file" + (enabledFiles == 1 ? "" : "s") + ")");
        }
        if (disabledFiles > 0) {
            return new RainbowStatus(true, false, disabledFiles,
                    "Disabled (" + disabledFiles + " file" + (disabledFiles == 1 ? "" : "s") + ")");
        }
        return new RainbowStatus(false, false, 0, "Not Installed");
    }

    static String installRainbowFiles(Context ctx, List<Uri> uris, File gameRoot) throws IOException {
        if (gameRoot == null) throw new IOException("No game install folder selected.");
        if (uris == null || uris.isEmpty()) throw new IOException("No Rainbow Filter files selected.");
        if (uris.size() == 1) {
            Uri single = uris.get(0);
            String name = OgdDriverManager.queryDisplayName(ctx, single);
            if (isZipFileOrName(ctx, single, name)) {
                return installRainbowZip(ctx, single, gameRoot);
            }
        }
        File settingsRoot = new File(gameRoot, SETTINGS_DIR);
        if (!settingsRoot.exists() && !settingsRoot.mkdirs()) {
            throw new IOException("Could not create settings folder: " + settingsRoot.getAbsolutePath());
        }
        File disabledDir = new File(settingsRoot, "text_en" + DISABLED_SUFFIX);
        if (disabledDir.exists()) deleteRecursive(disabledDir);
        File textEnDir = new File(settingsRoot, "text_en");
        if (!textEnDir.exists() && !textEnDir.mkdirs()) {
            throw new IOException("Could not create folder: " + textEnDir.getAbsolutePath());
        }
        String textEnCanon = textEnDir.getCanonicalPath();
        ContentResolver cr = ctx.getContentResolver();
        byte[] buf = new byte[16384];
        int copied = 0;
        for (int i = 0; i < uris.size(); ++i) {
            Uri uri = uris.get(i);
            String rawName = OgdDriverManager.queryDisplayName(ctx, uri);
            String cleanName = sanitizeTxtFilename(rawName, i);
            File outFile = new File(textEnDir, cleanName);
            ensureUnderRoot(textEnCanon, outFile);
            try (InputStream raw = cr.openInputStream(uri)) {
                if (raw == null) throw new IOException("Could not open selected file: " + cleanName);
                try (InputStream in = new BufferedInputStream(raw);
                     OutputStream out = new FileOutputStream(outFile)) {
                    copyStream(in, out, buf);
                }
            }
            copied++;
        }
        return "Installed Rainbow Filter (" + copied + " .txt file" + (copied == 1 ? "" : "s")
                + " into settings/text_en/).";
    }

    private static boolean isZipFileOrName(Context ctx, Uri uri, String name) {
        if (name != null && name.toLowerCase(Locale.US).endsWith(".zip")) return true;
        try (InputStream in = ctx.getContentResolver().openInputStream(uri)) {
            if (in == null) return false;
            byte[] magic = new byte[4];
            int n = in.read(magic);
            return n == 4 && magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4;
        } catch (Exception ignored) {
            return false;
        }
    }

    private static String sanitizeTxtFilename(String raw, int index) {
        String s = (raw == null) ? "" : raw.trim().replace('\\', '/');
        int slash = s.lastIndexOf('/');
        if (slash >= 0) s = s.substring(slash + 1);
        s = s.replace("\0", "");
        if (s.isEmpty() || ".".equals(s) || "..".equals(s)) {
            s = "tags_rainbow_" + (index + 1) + ".txt";
        }
        if (!s.toLowerCase(Locale.US).endsWith(".txt")) {
            s = s + ".txt";
        }
        return s;
    }

    static String installRainbowZip(Context ctx, Uri zipUri, File gameRoot) throws IOException {
        if (gameRoot == null) throw new IOException("No game install folder selected.");
        File tmp = copyUriToTempFile(ctx, zipUri, "rainbow_import");
        try {
            return installRainbowZipFromFile(tmp, gameRoot);
        } finally {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
        }
    }

    static String installRainbowZipFromFile(File zipFile, File gameRoot) throws IOException {
        if (gameRoot == null) throw new IOException("No game install folder selected.");
        File settingsRoot = new File(gameRoot, SETTINGS_DIR);
        if (!settingsRoot.exists() && !settingsRoot.mkdirs()) {
            throw new IOException("Could not create settings folder: " + settingsRoot.getAbsolutePath());
        }
        String settingsCanon = settingsRoot.getCanonicalPath();
        Map<String, String> plan = new HashMap<>(); // zip entry name -> relative path under settings/
        Set<String> langDirs = new HashSet<>();

        try (ZipFile zf = new ZipFile(zipFile)) {
            Enumeration<? extends ZipEntry> entries = zf.entries();
            while (entries.hasMoreElements()) {
                ZipEntry e = entries.nextElement();
                if (e.isDirectory()) continue;
                String rel = normalizeZipPath(e.getName());
                if (rel == null) continue;
                String mapped = mapRainbowEntry(rel);
                if (mapped != null) {
                    plan.put(e.getName(), mapped);
                    int slash = mapped.indexOf('/');
                    if (slash > 0) langDirs.add(mapped.substring(0, slash));
                }
            }
            if (plan.isEmpty()) {
                throw new IOException("No Rainbow Filter .txt tag files found in ZIP.");
            }
            for (String lang : langDirs) {
                File disabledDir = new File(settingsRoot, lang + DISABLED_SUFFIX);
                if (disabledDir.exists()) deleteRecursive(disabledDir);
            }
            int extracted = 0;
            byte[] buf = new byte[16384];
            for (Map.Entry<String, String> item : plan.entrySet()) {
                ZipEntry ze = zf.getEntry(item.getKey());
                if (ze == null) continue;
                File outFile = new File(settingsRoot, item.getValue());
                ensureUnderRoot(settingsCanon, outFile);
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists() && !parent.mkdirs()) {
                    throw new IOException("Failed to create folder: " + parent.getAbsolutePath());
                }
                try (InputStream in = zf.getInputStream(ze);
                     OutputStream out = new FileOutputStream(outFile)) {
                    copyStream(in, out, buf);
                }
                extracted++;
            }
            return "Installed Rainbow Filter (" + extracted + " file" + (extracted == 1 ? "" : "s")
                    + " across " + langDirs.size() + " folder" + (langDirs.size() == 1 ? "" : "s") + ").";
        }
    }

    static boolean setRainbowEnabled(File gameRoot, boolean enable) {
        if (gameRoot == null) return false;
        File settings = new File(gameRoot, SETTINGS_DIR);
        if (!settings.isDirectory()) return false;
        File[] children = settings.listFiles();
        if (children == null) return false;
        boolean changed = false;
        for (File child : children) {
            if (!child.isDirectory()) continue;
            String name = child.getName();
            String lower = name.toLowerCase(Locale.US);
            if (!lower.startsWith("text_")) continue;
            if (enable && lower.endsWith(DISABLED_SUFFIX)) {
                String targetName = name.substring(0, name.length() - DISABLED_SUFFIX.length());
                File dst = new File(settings, targetName);
                if (dst.exists()) deleteRecursive(dst);
                if (child.renameTo(dst)) changed = true;
            } else if (!enable && !lower.endsWith(DISABLED_SUFFIX)) {
                File dst = new File(settings, name + DISABLED_SUFFIX);
                if (dst.exists()) deleteRecursive(dst);
                if (child.renameTo(dst)) changed = true;
            }
        }
        return changed;
    }

    static boolean removeRainbow(File gameRoot) {
        if (gameRoot == null) return false;
        File settings = new File(gameRoot, SETTINGS_DIR);
        if (!settings.isDirectory()) return false;
        File[] children = settings.listFiles();
        if (children == null) return false;
        boolean removed = false;
        for (File child : children) {
            if (!child.isDirectory()) continue;
            String lower = child.getName().toLowerCase(Locale.US);
            if (lower.startsWith("text_")) {
                deleteRecursive(child);
                removed = true;
            }
        }
        return removed;
    }

    static List<ModEntry> listMods(File gameRoot) {
        List<ModEntry> out = new ArrayList<>();
        if (gameRoot == null) return out;
        addModDirs(new File(gameRoot, MODS_DIR), true, out);
        addModDirs(new File(gameRoot, MODS_DISABLED_DIR), false, out);
        Collections.sort(out, new Comparator<ModEntry>() {
            @Override
            public int compare(ModEntry a, ModEntry b) {
                return a.name.compareToIgnoreCase(b.name);
            }
        });
        return out;
    }

    static String installModZip(Context ctx, Uri zipUri, File gameRoot) throws IOException {
        if (gameRoot == null) throw new IOException("No game install folder selected.");
        File tmp = copyUriToTempFile(ctx, zipUri, "mod_import");
        try {
            return installModZipFromFile(tmp, gameRoot);
        } finally {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
        }
    }

    static String installModZipFromFile(File zipFile, File gameRoot) throws IOException {
        if (gameRoot == null) throw new IOException("No game install folder selected.");
        File modsRoot = new File(gameRoot, MODS_DIR);
        if (!modsRoot.exists() && !modsRoot.mkdirs()) {
            throw new IOException("Could not create mods folder: " + modsRoot.getAbsolutePath());
        }
        String modsCanon = modsRoot.getCanonicalPath();
        Map<String, String> plan = new HashMap<>(); // zip entry name -> relative path under mods/
        Set<String> validModNames = new HashSet<>();
        Set<String> detectedMods = new HashSet<>();

        try (ZipFile zf = new ZipFile(zipFile)) {
            Enumeration<? extends ZipEntry> entries = zf.entries();
            while (entries.hasMoreElements()) {
                ZipEntry e = entries.nextElement();
                if (e.isDirectory()) continue;
                String rel = normalizeZipPath(e.getName());
                if (rel == null) continue;
                String mapped = mapModEntry(rel, validModNames);
                if (mapped != null) {
                    plan.put(e.getName(), mapped);
                    int slash = mapped.indexOf('/');
                    if (slash > 0) detectedMods.add(mapped.substring(0, slash));
                }
            }
            if (validModNames.isEmpty()) {
                throw new IOException("No valid Grim Dawn mod found (expected database/ or resources/ folder).");
            }
            // Keep only entries belonging to mods that actually contain database/ or resources/.
            int extracted = 0;
            byte[] buf = new byte[16384];
            Set<String> installedMods = new HashSet<>();
            for (String modName : validModNames) {
                File disabled = new File(new File(gameRoot, MODS_DISABLED_DIR), modName);
                if (disabled.exists()) deleteRecursive(disabled);
            }
            for (Map.Entry<String, String> item : plan.entrySet()) {
                String relOut = item.getValue();
                int slash = relOut.indexOf('/');
                if (slash <= 0) continue;
                String modName = relOut.substring(0, slash);
                if (!validModNames.contains(modName)) continue;
                ZipEntry ze = zf.getEntry(item.getKey());
                if (ze == null) continue;
                File outFile = new File(modsRoot, relOut);
                ensureUnderRoot(modsCanon, outFile);
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists() && !parent.mkdirs()) {
                    throw new IOException("Failed to create folder: " + parent.getAbsolutePath());
                }
                try (InputStream in = zf.getInputStream(ze);
                     OutputStream out = new FileOutputStream(outFile)) {
                    copyStream(in, out, buf);
                }
                installedMods.add(modName);
                extracted++;
            }
            if (installedMods.isEmpty() || extracted == 0) {
                throw new IOException("Mod ZIP contained no extractable files.");
            }
            List<String> names = new ArrayList<>(installedMods);
            Collections.sort(names);
            return "Installed mod" + (names.size() == 1 ? ": " : "s: ")
                    + joinNames(names) + " (" + extracted + " file" + (extracted == 1 ? "" : "s") + ").";
        }
    }

    static boolean setModEnabled(File gameRoot, String modName, boolean enable) {
        if (gameRoot == null || !isSafeSegment(modName) || isOfficialDlc(modName)) return false;
        File srcRoot = new File(gameRoot, enable ? MODS_DISABLED_DIR : MODS_DIR);
        File dstRoot = new File(gameRoot, enable ? MODS_DIR : MODS_DISABLED_DIR);
        File src = new File(srcRoot, modName);
        if (!src.isDirectory()) return false;
        if (!dstRoot.exists() && !dstRoot.mkdirs()) return false;
        File dst = new File(dstRoot, modName);
        if (dst.exists()) deleteRecursive(dst);
        return src.renameTo(dst);
    }

    static boolean removeMod(File gameRoot, String modName, boolean enabled) {
        if (gameRoot == null || !isSafeSegment(modName) || isOfficialDlc(modName)) return false;
        File root = new File(gameRoot, enabled ? MODS_DIR : MODS_DISABLED_DIR);
        File target = new File(root, modName);
        if (!target.exists()) return false;
        deleteRecursive(target);
        return !target.exists();
    }

    static String formatSize(long bytes) {
        if (bytes >= 1024L * 1024L) {
            return String.format(Locale.US, "%.1f MB", bytes / (1024.0 * 1024.0));
        }
        return String.format(Locale.US, "%d KB", Math.max(1L, (bytes + 1023L) / 1024L));
    }

    private static String mapRainbowEntry(String rel) {
        if (!rel.toLowerCase(Locale.US).endsWith(".txt")) return null;
        String[] parts = rel.split("/");
        for (int i = 0; i < parts.length - 1; ++i) {
            String seg = parts[i];
            String lower = seg.toLowerCase(Locale.US);
            if (lower.startsWith("text_") && !lower.endsWith(DISABLED_SUFFIX)) {
                StringBuilder sb = new StringBuilder();
                sb.append(seg);
                for (int j = i + 1; j < parts.length; ++j) {
                    if (!isSafeSegment(parts[j])) return null;
                    sb.append('/').append(parts[j]);
                }
                return sb.toString();
            }
        }
        String file = parts[parts.length - 1];
        if (file.toLowerCase(Locale.US).startsWith("tags_") && isSafeSegment(file)) {
            return "text_en/" + file;
        }
        return null;
    }

    private static String mapModEntry(String rel, Set<String> validModNames) {
        String[] parts = rel.split("/");
        if (parts.length < 3) return null;
        // Case 1: mods/<ModName>/... or <wrapper>/mods/<ModName>/...
        for (int i = 0; i < parts.length - 2; ++i) {
            if (parts[i].equalsIgnoreCase(MODS_DIR)) {
                String modName = parts[i + 1];
                if (!isSafeSegment(modName)) return null;
                String sub = parts[i + 2].toLowerCase(Locale.US);
                if (sub.equals("database") || sub.equals("resources")) {
                    validModNames.add(modName);
                }
                return buildModRel(modName, parts, i + 2);
            }
        }
        // Case 2: <ModName>/database/... or <ModName>/resources/...
        for (int i = 1; i < parts.length - 1; ++i) {
            String sub = parts[i].toLowerCase(Locale.US);
            if (sub.equals("database") || sub.equals("resources")) {
                String modName = parts[i - 1];
                if (!isSafeSegment(modName)) return null;
                validModNames.add(modName);
                return buildModRel(modName, parts, i);
            }
        }
        return null;
    }

    private static String buildModRel(String modName, String[] parts, int startIdx) {
        StringBuilder sb = new StringBuilder();
        sb.append(modName);
        for (int j = startIdx; j < parts.length; ++j) {
            if (!isSafeSegment(parts[j])) return null;
            sb.append('/').append(parts[j]);
        }
        return sb.toString();
    }

    private static void addModDirs(File dir, boolean enabled, List<ModEntry> out) {
        if (!dir.isDirectory()) return;
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File child : children) {
            if (!child.isDirectory()) continue;
            if (isOfficialDlc(child.getName())) continue;
            out.add(new ModEntry(child.getName(), enabled, folderSize(child)));
        }
    }

    private static boolean isOfficialDlc(String name) {
        if (name == null) return false;
        String lower = name.toLowerCase(Locale.US);
        return lower.equals("survivalmode") || lower.equals("gdx1")
                || lower.equals("gdx2") || lower.equals("gdx3");
    }

    private static int countTxtFiles(File dir) {
        File[] files = dir.listFiles();
        if (files == null) return 0;
        int n = 0;
        for (File f : files) {
            if (f.isDirectory()) n += countTxtFiles(f);
            else if (f.getName().toLowerCase(Locale.US).endsWith(".txt")) n++;
        }
        return n;
    }

    private static long folderSize(File dir) {
        File[] files = dir.listFiles();
        if (files == null) return 0L;
        long total = 0L;
        for (File f : files) {
            total += f.isDirectory() ? folderSize(f) : f.length();
        }
        return total;
    }

    private static String normalizeZipPath(String raw) {
        if (raw == null || raw.isEmpty()) return null;
        String s = raw.replace('\\', '/');
        while (s.startsWith("/")) s = s.substring(1);
        if (s.isEmpty() || s.contains("\0")) return null;
        String[] parts = s.split("/");
        StringBuilder clean = new StringBuilder();
        for (String p : parts) {
            if (p.isEmpty() || ".".equals(p)) continue;
            if ("..".equals(p)) return null;
            if (clean.length() > 0) clean.append('/');
            clean.append(p);
        }
        return clean.length() > 0 ? clean.toString() : null;
    }

    private static boolean isSafeSegment(String seg) {
        return seg != null && !seg.isEmpty()
                && !".".equals(seg) && !"..".equals(seg)
                && !seg.contains("/") && !seg.contains("\\") && !seg.contains("\0");
    }

    private static void ensureUnderRoot(String rootCanon, File outFile) throws IOException {
        String outCanon = outFile.getCanonicalPath();
        if (!outCanon.startsWith(rootCanon + File.separator)) {
            throw new IOException("Blocked unsafe ZIP entry path: " + outFile.getName());
        }
    }

    private static File copyUriToTempFile(Context ctx, Uri uri, String prefix) throws IOException {
        File tmp = File.createTempFile(prefix, ".zip", ctx.getCacheDir());
        ContentResolver cr = ctx.getContentResolver();
        try (InputStream raw = cr.openInputStream(uri)) {
            if (raw == null) throw new IOException("Could not open selected ZIP file.");
            try (InputStream in = new BufferedInputStream(raw);
                 OutputStream out = new FileOutputStream(tmp)) {
                copyStream(in, out, new byte[16384]);
            }
        } catch (IOException ex) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw ex;
        }
        return tmp;
    }

    private static void copyStream(InputStream in, OutputStream out, byte[] buf) throws IOException {
        int n;
        while ((n = in.read(buf)) != -1) {
            out.write(buf, 0, n);
        }
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File k : kids) deleteRecursive(k);
            }
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }

    private static String joinNames(List<String> names) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < names.size(); ++i) {
            if (i > 0) sb.append(", ");
            sb.append(names.get(i));
        }
        return sb.toString();
    }
}
