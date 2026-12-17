package org.opengrimdawn.android;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Manages AdrenoTools custom Vulkan driver packages (.zip with meta.json + .so)
 * stored in app-private internal files so dlopen / linkernsbypass can execute them.
 */
public final class OgdDriverManager {
    private static final String DRIVERS_DIR = "drivers";
    private static final String SELECTED_FILE = "selected.txt";

    public static final class DriverInfo {
        public final String id;
        public final String name;
        public final String version;
        public final String libraryName;
        public final File dir;

        DriverInfo(String id, String name, String version, String libraryName, File dir) {
            this.id = id;
            this.name = name;
            this.version = version;
            this.libraryName = libraryName;
            this.dir = dir;
        }

        public String displayName() {
            if (version != null && !version.isEmpty() && !name.contains(version)) {
                return name + " (" + version + ")";
            }
            return name;
        }
    }

    private OgdDriverManager() {}

    public static File getDriversRoot(Context ctx) {
        File dir = new File(ctx.getFilesDir(), DRIVERS_DIR);
        if (!dir.exists()) dir.mkdirs();
        return dir;
    }

    public static String getNativeLibDir(Context ctx) {
        String dir = ctx.getApplicationInfo().nativeLibraryDir;
        if (dir == null) return "";
        return dir.endsWith("/") ? dir : (dir + "/");
    }

    public static String getDriverTmpDir(Context ctx) {
        File tmp = new File(ctx.getCacheDir(), "adrenotools_tmp");
        if (!tmp.exists()) tmp.mkdirs();
        String p = tmp.getAbsolutePath();
        return p.endsWith("/") ? p : (p + "/");
    }

    public static String getSelectedDriverId(Context ctx) {
        File f = new File(getDriversRoot(ctx), SELECTED_FILE);
        if (!f.isFile()) return "";
        try {
            String raw = readTextFile(f).trim();
            if (raw.equals("system")) return "";
            return raw;
        } catch (IOException ignored) {
            return "";
        }
    }

    public static void setSelectedDriverId(Context ctx, String id) {
        File root = getDriversRoot(ctx);
        File f = new File(root, SELECTED_FILE);
        String val = (id == null || id.trim().isEmpty() || "system".equals(id.trim()))
                ? "" : id.trim();
        try (FileOutputStream out = new FileOutputStream(f, false)) {
            out.write(val.getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    public static List<DriverInfo> listDrivers(Context ctx) {
        List<DriverInfo> list = new ArrayList<>();
        File root = getDriversRoot(ctx);
        File[] children = root.listFiles();
        if (children == null) return list;
        Arrays.sort(children, Comparator.comparing(File::getName));
        for (File dir : children) {
            if (!dir.isDirectory()) continue;
            DriverInfo info = readDriverInfo(dir);
            if (info != null) list.add(info);
        }
        return list;
    }

    public static DriverInfo getSelectedDriver(Context ctx) {
        String id = getSelectedDriverId(ctx);
        if (id.isEmpty()) return null;
        File dir = new File(getDriversRoot(ctx), id);
        if (!dir.isDirectory()) return null;
        return readDriverInfo(dir);
    }

    public static String getSelectedDriverName(Context ctx) {
        DriverInfo d = getSelectedDriver(ctx);
        return d != null ? d.displayName() : "System Default";
    }

    public static String getSelectedDriverDir(Context ctx) {
        DriverInfo d = getSelectedDriver(ctx);
        if (d == null) return "";
        String p = d.dir.getAbsolutePath();
        return p.endsWith("/") ? p : (p + "/");
    }

    public static String getSelectedDriverLib(Context ctx) {
        DriverInfo d = getSelectedDriver(ctx);
        return d != null ? d.libraryName : "";
    }

    public static boolean deleteDriver(Context ctx, String id) {
        if (id == null || id.trim().isEmpty()) return false;
        File dir = new File(getDriversRoot(ctx), id);
        if (!dir.exists()) return false;
        if (id.equals(getSelectedDriverId(ctx))) {
            setSelectedDriverId(ctx, "");
        }
        return deleteRecursive(dir);
    }

    public interface ProgressListener {
        void onStatus(String status);
    }

    public static String formatDriverList(Context ctx) {
        String selectedId = getSelectedDriverId(ctx);
        StringBuilder sb = new StringBuilder();
        sb.append("system|System Default (Qualcomm / Device Vulkan)|")
          .append(selectedId.isEmpty() ? "1" : "0")
          .append('\n');
        for (DriverInfo d : listDrivers(ctx)) {
            sb.append(d.id.replace('|', '_')).append('|')
              .append(d.displayName().replace('|', ' ')).append('|')
              .append(d.id.equals(selectedId) ? "1" : "0")
              .append('\n');
        }
        return sb.toString();
    }

    public static DriverInfo importZip(Context ctx, Uri uri) throws IOException {
        String fallbackName = queryDisplayName(ctx, uri);
        try (InputStream rawIn = ctx.getContentResolver().openInputStream(uri)) {
            if (rawIn == null) throw new IOException("Cannot open selected .zip file");
            return importZipStream(ctx, rawIn, fallbackName);
        }
    }

    public static DriverInfo importZipStream(Context ctx, InputStream rawIn, String fallbackName) throws IOException {
        if (rawIn == null) throw new IOException("Cannot read driver .zip stream");
        if (fallbackName == null) fallbackName = "";
        if (fallbackName.toLowerCase(Locale.ROOT).endsWith(".zip")) {
            fallbackName = fallbackName.substring(0, fallbackName.length() - 4);
        }
        if (fallbackName.isEmpty()) fallbackName = "Custom Driver";

        File stage = new File(getDriversRoot(ctx), ".staging_" + System.currentTimeMillis());
        if (!stage.mkdirs() && !stage.isDirectory()) {
            throw new IOException("Cannot create driver staging directory");
        }
        try {
            String metaJsonText = null;
            List<String> soFiles = new ArrayList<>();
            byte[] buf = new byte[65536];
            try (ZipInputStream zin = new ZipInputStream(rawIn)) {
                String canonStage = stage.getCanonicalPath() + File.separator;
                ZipEntry entry;
                while ((entry = zin.getNextEntry()) != null) {
                    if (entry.isDirectory()) {
                        zin.closeEntry();
                        continue;
                    }
                    String entryName = entry.getName();
                    if (entryName == null || entryName.isEmpty()) {
                        zin.closeEntry();
                        continue;
                    }
                    String baseName = new File(entryName).getName();
                    if (baseName.isEmpty() || baseName.equals(".") || baseName.equals("..")) {
                        zin.closeEntry();
                        continue;
                    }
                    File outFile = new File(stage, baseName);
                    if (!outFile.getCanonicalPath().startsWith(canonStage)) {
                        throw new IOException("Blocked unsafe zip entry: " + entryName);
                    }
                    boolean isMeta = "meta.json".equalsIgnoreCase(baseName);
                    boolean isSo = baseName.toLowerCase(Locale.ROOT).endsWith(".so");
                    if (!isMeta && !isSo) {
                        zin.closeEntry();
                        continue;
                    }
                    try (FileOutputStream fout = new FileOutputStream(outFile)) {
                        int r;
                        while ((r = zin.read(buf)) > 0) {
                            fout.write(buf, 0, r);
                        }
                    }
                    outFile.setReadable(true, false);
                    if (isSo) {
                        outFile.setExecutable(true, false);
                        soFiles.add(baseName);
                    } else if (isMeta) {
                        metaJsonText = readTextFile(outFile);
                    }
                    zin.closeEntry();
                }
            }

            if (soFiles.isEmpty()) {
                throw new IOException("No .so Vulkan driver libraries found inside .zip");
            }

            String name = fallbackName;
            String version = "";
            String libraryName = "";
            if (metaJsonText != null && !metaJsonText.isEmpty()) {
                try {
                    JSONObject obj = new JSONObject(metaJsonText);
                    if (obj.has("name")) name = obj.optString("name", name).trim();
                    if (obj.has("driverVersion")) version = obj.optString("driverVersion", "").trim();
                    if (obj.has("libraryName")) libraryName = obj.optString("libraryName", "").trim();
                } catch (Exception ignored) {
                }
            }
            if (libraryName.isEmpty()) {
                for (String s : soFiles) {
                    if (s.startsWith("vulkan.") || s.contains("freedreno") || s.contains("turnip") || s.contains("adreno")) {
                        libraryName = s;
                        break;
                    }
                }
                if (libraryName.isEmpty()) libraryName = soFiles.get(0);
            }
            File libFile = new File(stage, libraryName);
            if (!libFile.isFile()) {
                throw new IOException("meta.json references missing libraryName: " + libraryName);
            }

            try {
                JSONObject norm = metaJsonText != null && !metaJsonText.isEmpty()
                        ? new JSONObject(metaJsonText) : new JSONObject();
                norm.put("name", name);
                if (!version.isEmpty()) norm.put("driverVersion", version);
                norm.put("libraryName", libraryName);
                try (FileOutputStream mout = new FileOutputStream(new File(stage, "meta.json"), false)) {
                    mout.write(norm.toString(2).getBytes(StandardCharsets.UTF_8));
                }
            } catch (Exception ignored) {
            }

            String baseId = sanitizeId(name + (version.isEmpty() ? "" : "_" + version));
            String finalId = baseId;
            File targetDir = new File(getDriversRoot(ctx), finalId);
            if (targetDir.exists()) {
                deleteRecursive(targetDir);
            }
            if (!stage.renameTo(targetDir)) {
                throw new IOException("Failed to install driver folder");
            }
            DriverInfo installed = readDriverInfo(targetDir);
            if (installed == null) {
                throw new IOException("Imported driver failed validation");
            }
            setSelectedDriverId(ctx, installed.id);
            return installed;
        } finally {
            if (stage.exists()) deleteRecursive(stage);
        }
    }

    public static DriverInfo downloadLatestTurnip(Context ctx, ProgressListener progress) throws IOException {
        final String apiUrl = "https://api.github.com/repos/whitebelyash/freedreno_turnip-CI/releases?per_page=5";
        if (progress != null) progress.onStatus("Checking GitHub for latest Turnip...");
        HttpURLConnection conn = (HttpURLConnection) new URL(apiUrl).openConnection();
        conn.setConnectTimeout(15000);
        conn.setReadTimeout(15000);
        conn.setInstanceFollowRedirects(true);
        conn.setRequestProperty("Accept", "application/vnd.github+json");
        conn.setRequestProperty("User-Agent", "OpenGrimDawn-Android");
        String jsonBody;
        try {
            int code = conn.getResponseCode();
            if (code < 200 || code >= 300) {
                throw new IOException("GitHub API HTTP " + code);
            }
            try (InputStream in = conn.getInputStream();
                 ByteArrayOutputStream out = new ByteArrayOutputStream()) {
                byte[] b = new byte[8192];
                int r;
                while ((r = in.read(b)) > 0) out.write(b, 0, r);
                jsonBody = new String(out.toByteArray(), StandardCharsets.UTF_8);
            }
        } finally {
            conn.disconnect();
        }

        String assetName = null;
        String assetUrl = null;
        try {
            JSONArray releases = new JSONArray(jsonBody);
            for (int i = 0; i < releases.length(); i++) {
                JSONObject rel = releases.optJSONObject(i);
                if (rel == null || rel.optBoolean("draft", false)) continue;
                JSONArray assets = rel.optJSONArray("assets");
                if (assets == null) continue;
                String fallbackZipName = null;
                String fallbackZipUrl = null;
                for (int j = 0; j < assets.length(); j++) {
                    JSONObject a = assets.optJSONObject(j);
                    if (a == null) continue;
                    String n = a.optString("name", "");
                    String u = a.optString("browser_download_url", "");
                    if (!n.toLowerCase(Locale.ROOT).endsWith(".zip") || u.isEmpty()) continue;
                    String nl = n.toLowerCase(Locale.ROOT);
                    if (nl.contains("mainline-turnip-v") && !nl.contains("sync")) {
                        assetName = n;
                        assetUrl = u;
                        break;
                    }
                    if (fallbackZipUrl == null) {
                        fallbackZipName = n;
                        fallbackZipUrl = u;
                    }
                }
                if (assetUrl == null && fallbackZipUrl != null) {
                    assetName = fallbackZipName;
                    assetUrl = fallbackZipUrl;
                }
                if (assetUrl != null) break;
            }
        } catch (Exception e) {
            throw new IOException("Invalid GitHub release metadata: " + e.getMessage(), e);
        }

        if (assetUrl == null || assetName == null) {
            throw new IOException("No Turnip .zip asset found on GitHub");
        }

        File tmpFile = File.createTempFile("turnip_dl_", ".zip", ctx.getCacheDir());
        try {
            HttpURLConnection dlConn = null;
            String curUrl = assetUrl;
            for (int hop = 0; hop < 6; hop++) {
                dlConn = (HttpURLConnection) new URL(curUrl).openConnection();
                dlConn.setConnectTimeout(15000);
                dlConn.setReadTimeout(30000);
                dlConn.setInstanceFollowRedirects(false);
                dlConn.setRequestProperty("User-Agent", "OpenGrimDawn-Android");
                int code = dlConn.getResponseCode();
                if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                    String next = dlConn.getHeaderField("Location");
                    dlConn.disconnect();
                    if (next == null || next.isEmpty()) {
                        throw new IOException("Empty redirect during Turnip download");
                    }
                    curUrl = next;
                    dlConn = null;
                    continue;
                }
                if (code < 200 || code >= 300) {
                    dlConn.disconnect();
                    throw new IOException("Download HTTP " + code);
                }
                break;
            }
            if (dlConn == null) {
                throw new IOException("Too many redirects downloading Turnip");
            }
            try {
                long total = dlConn.getContentLengthLong();
                long downloaded = 0;
                long lastReport = 0;
                byte[] buf = new byte[65536];
                try (InputStream in = dlConn.getInputStream();
                     FileOutputStream fout = new FileOutputStream(tmpFile)) {
                    int r;
                    while ((r = in.read(buf)) > 0) {
                        fout.write(buf, 0, r);
                        downloaded += r;
                        long now = System.currentTimeMillis();
                        if (progress != null && (now - lastReport >= 150)) {
                            lastReport = now;
                            if (total > 0) {
                                progress.onStatus(String.format(Locale.US,
                                        "Downloading %s (%.2f / %.2f MB)...",
                                        assetName, downloaded / (1024.0 * 1024.0), total / (1024.0 * 1024.0)));
                            } else {
                                progress.onStatus(String.format(Locale.US,
                                        "Downloading %s (%.2f MB)...",
                                        assetName, downloaded / (1024.0 * 1024.0)));
                            }
                        }
                    }
                }
            } finally {
                dlConn.disconnect();
            }

            if (progress != null) progress.onStatus("Installing " + assetName + "...");
            try (FileInputStream fin = new FileInputStream(tmpFile)) {
                return importZipStream(ctx, fin, assetName);
            }
        } finally {
            tmpFile.delete();
        }
    }

    private static DriverInfo readDriverInfo(File dir) {
        if (!dir.isDirectory() || dir.getName().startsWith(".")) return null;
        File meta = new File(dir, "meta.json");
        if (!meta.isFile()) return null;
        try {
            JSONObject obj = new JSONObject(readTextFile(meta));
            String name = obj.optString("name", dir.getName()).trim();
            String ver = obj.optString("driverVersion", "").trim();
            String lib = obj.optString("libraryName", "").trim();
            if (lib.isEmpty()) return null;
            File libFile = new File(dir, lib);
            if (!libFile.isFile()) return null;
            return new DriverInfo(dir.getName(), name, ver, lib, dir);
        } catch (Exception e) {
            return null;
        }
    }

    private static String sanitizeId(String s) {
        String clean = s.replaceAll("[^A-Za-z0-9._-]+", "_").replaceAll("^_+|_+$", "");
        if (clean.isEmpty()) clean = "driver";
        if (clean.length() > 64) clean = clean.substring(0, 64);
        return clean;
    }

    private static String queryDisplayName(Context ctx, Uri uri) {
        try (Cursor c = ctx.getContentResolver().query(uri,
                new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                String n = c.getString(0);
                if (n != null && !n.trim().isEmpty()) return n.trim();
            }
        } catch (Exception ignored) {
        }
        String last = uri.getLastPathSegment();
        return last != null ? new File(last).getName() : "";
    }

    private static String readTextFile(File f) throws IOException {
        try (FileInputStream in = new FileInputStream(f);
             ByteArrayOutputStream out = new ByteArrayOutputStream()) {
            byte[] b = new byte[4096];
            int r;
            while ((r = in.read(b)) > 0) out.write(b, 0, r);
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        }
    }

    private static boolean deleteRecursive(File f) {
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File c : children) deleteRecursive(c);
            }
        }
        return f.delete();
    }
}
