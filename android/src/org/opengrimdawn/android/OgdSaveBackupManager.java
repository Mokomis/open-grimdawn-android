package org.opengrimdawn.android;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Mirrors character saves to a user-chosen SAF directory on clean exit or demand
 * so uninstalling the app never deletes progress.
 */
final class OgdSaveBackupManager {
    private static final String TAG = "OgdSaveBackup";
    private static final String PREFS = "ogd_setup";
    private static final String KEY_URI = "auto_backup_uri";
    private static final String KEY_LABEL = "auto_backup_label";
    private static final String KEY_LAST_MS = "auto_backup_last_ms";
    private static final String KEY_LAST_STATUS = "auto_backup_last_status";

    private static final String DIR_MIME = DocumentsContract.Document.MIME_TYPE_DIR;
    private static final String SAVE_REL_PATH = "Users/GrimDawn/Documents/My Games/Grim Dawn/save";
    private static final String BACKUP_ROOT_NAME = "OpenGrimDawn-AutoBackup";
    private static final long MIN_INTERVAL_MS = 30_000L;

    private static final AtomicBoolean RUNNING = new AtomicBoolean(false);
    private static volatile long lastAttemptMs = 0L;

    private static final class DocInfo {
        final String id;
        final String name;
        final boolean isDir;
        final long size;
        final long lastModified;

        DocInfo(String id, String name, boolean isDir, long size, long lastModified) {
            this.id = id;
            this.name = name;
            this.isDir = isDir;
            this.size = size;
            this.lastModified = lastModified;
        }
    }

    private OgdSaveBackupManager() {
    }

    static boolean isEnabled(Context ctx) {
        String raw = prefs(ctx).getString(KEY_URI, "");
        return raw != null && !raw.isEmpty();
    }

    static void setBackupTree(Context ctx, Uri treeUri) {
        if (ctx == null || treeUri == null) return;
        try {
            int flags = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
            ctx.getContentResolver().takePersistableUriPermission(treeUri, flags);
        } catch (SecurityException se) {
            Log.w(TAG, "Persistable URI permission not granted", se);
        }
        String label = formatTreeLabel(treeUri);
        prefs(ctx).edit()
                .putString(KEY_URI, treeUri.toString())
                .putString(KEY_LABEL, label)
                .putString(KEY_LAST_STATUS, "Pending first backup")
                .apply();
    }

    static void clearBackupTree(Context ctx) {
        if (ctx == null) return;
        SharedPreferences p = prefs(ctx);
        String raw = p.getString(KEY_URI, "");
        if (raw != null && !raw.isEmpty()) {
            try {
                ctx.getContentResolver().releasePersistableUriPermission(
                        Uri.parse(raw),
                        Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            } catch (Exception ignored) {
            }
        }
        p.edit()
                .remove(KEY_URI)
                .remove(KEY_LABEL)
                .remove(KEY_LAST_MS)
                .remove(KEY_LAST_STATUS)
                .apply();
    }

    static String getLastStatus(Context ctx) {
        return prefs(ctx).getString(KEY_LAST_STATUS, "");
    }

    static String getSummary(Context ctx) {
        SharedPreferences p = prefs(ctx);
        String raw = p.getString(KEY_URI, "");
        if (raw == null || raw.isEmpty()) {
            return "Disabled\nPick a persistent folder (e.g. Documents or SD card) to mirror saves automatically on game exit so uninstalling never loses characters.";
        }
        String label = p.getString(KEY_LABEL, "Selected folder");
        long lastMs = p.getLong(KEY_LAST_MS, 0L);
        String status = p.getString(KEY_LAST_STATUS, "");
        String lastStr = (lastMs > 0L)
                ? new SimpleDateFormat("MMM d, HH:mm", Locale.getDefault()).format(new Date(lastMs))
                : "Not yet";
        StringBuilder sb = new StringBuilder();
        sb.append("Active \u00b7 ").append(label).append("\n");
        sb.append("Last: ").append(lastStr);
        if (status != null && !status.isEmpty()) {
            sb.append(" \u00b7 ").append(status);
        }
        return sb.toString();
    }

    static void backupAsync(Context ctx, File gameRoot, String editionId, boolean force, Runnable onDone) {
        if (ctx == null || gameRoot == null) {
            postDone(onDone);
            return;
        }
        final Context app = ctx.getApplicationContext();
        String rawUri = prefs(app).getString(KEY_URI, "");
        if (rawUri == null || rawUri.isEmpty()) {
            postDone(onDone);
            return;
        }
        long now = System.currentTimeMillis();
        if (!force && (now - lastAttemptMs) < MIN_INTERVAL_MS) {
            postDone(onDone);
            return;
        }
        if (!RUNNING.compareAndSet(false, true)) {
            postDone(onDone);
            return;
        }
        lastAttemptMs = now;
        final Uri treeUri = Uri.parse(rawUri);
        final String ed = (editionId == null || editionId.isEmpty()) ? "gog" : editionId.toLowerCase(Locale.ROOT);
        new Thread(() -> {
            try {
                runBackup(app, treeUri, gameRoot, ed);
            } catch (Throwable t) {
                Log.w(TAG, "Auto-backup failed", t);
                prefs(app).edit()
                        .putString(KEY_LAST_STATUS, "Failed: " + safeMsg(t))
                        .apply();
            } finally {
                RUNNING.set(false);
                postDone(onDone);
            }
        }, "ogd-auto-backup").start();
    }

    private static void runBackup(Context app, Uri treeUri, File gameRoot, String editionId) throws IOException {
        File saveDir = new File(gameRoot, SAVE_REL_PATH);
        List<File> files = new ArrayList<>();
        List<String> relPaths = new ArrayList<>();
        if (saveDir.isDirectory()) {
            collectLocalFiles(saveDir, "", files, relPaths);
        }
        if (files.isEmpty()) {
            prefs(app).edit()
                    .putLong(KEY_LAST_MS, System.currentTimeMillis())
                    .putString(KEY_LAST_STATUS, "No save files found yet")
                    .apply();
            return;
        }

        ContentResolver cr = app.getContentResolver();
        String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
        String backupRootId = ensureDir(cr, treeUri, rootDocId, BACKUP_ROOT_NAME);
        String edDirId = ensureDir(cr, treeUri, backupRootId, editionId);

        Map<String, String> dirIdCache = new HashMap<>();
        Map<String, List<DocInfo>> dirListingCache = new HashMap<>();
        dirIdCache.put("", edDirId);

        byte[] buf = new byte[128 * 1024];
        int updated = 0;
        int total = files.size();

        for (int i = 0; i < total; ++i) {
            File src = files.get(i);
            String rel = relPaths.get(i);
            String[] parts = rel.split("/");
            String curKey = "";
            String curDirId = edDirId;
            for (int p = 0; p < parts.length - 1; ++p) {
                String seg = parts[p];
                String nextKey = curKey.isEmpty() ? seg : (curKey + "/" + seg);
                String cached = dirIdCache.get(nextKey);
                if (cached == null) {
                    cached = ensureDirCached(cr, treeUri, curDirId, seg, dirListingCache);
                    dirIdCache.put(nextKey, cached);
                }
                curKey = nextKey;
                curDirId = cached;
            }
            String fileName = parts[parts.length - 1];
            List<DocInfo> siblings = listChildrenCached(cr, treeUri, curDirId, dirListingCache);
            DocInfo existing = findChildCI(siblings, fileName, false);
            long localSize = src.length();
            long localMtime = src.lastModified();
            if (existing != null && existing.size == localSize
                    && existing.lastModified > 0L && existing.lastModified >= localMtime - 2000L) {
                continue;
            }
            if (existing != null) {
                try {
                    DocumentsContract.deleteDocument(cr,
                            DocumentsContract.buildDocumentUriUsingTree(treeUri, existing.id));
                } catch (Exception ignored) {
                }
            }
            Uri parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, curDirId);
            Uri docUri = DocumentsContract.createDocument(cr, parentUri, "application/octet-stream", fileName);
            if (docUri == null) throw new IOException("Cannot create " + rel);
            try (InputStream in = new FileInputStream(src);
                 OutputStream out = cr.openOutputStream(docUri, "wt")) {
                if (out == null) throw new IOException("Cannot write " + rel);
                int n;
                while ((n = in.read(buf)) >= 0) {
                    if (n > 0) out.write(buf, 0, n);
                }
            }
            updated++;
        }

        String status = String.format(Locale.ROOT, "Backed up %d updated (%d total) files", updated, total);
        Log.i(TAG, status + " [" + editionId + "]");
        prefs(app).edit()
                .putLong(KEY_LAST_MS, System.currentTimeMillis())
                .putString(KEY_LAST_STATUS, status)
                .apply();
    }

    private static List<DocInfo> listChildrenCached(ContentResolver cr, Uri treeUri, String parentDocId,
                                                    Map<String, List<DocInfo>> cache) {
        List<DocInfo> list = cache.get(parentDocId);
        if (list == null) {
            list = listChildren(cr, treeUri, parentDocId);
            cache.put(parentDocId, list);
        }
        return list;
    }

    private static String ensureDirCached(ContentResolver cr, Uri treeUri, String parentDocId, String name,
                                          Map<String, List<DocInfo>> cache) throws IOException {
        List<DocInfo> list = listChildrenCached(cr, treeUri, parentDocId, cache);
        DocInfo existing = findChildCI(list, name, true);
        if (existing != null) return existing.id;
        String createdId = createDir(cr, treeUri, parentDocId, name);
        list.add(new DocInfo(createdId, name, true, -1L, 0L));
        return createdId;
    }

    private static String ensureDir(ContentResolver cr, Uri treeUri, String parentDocId, String name)
            throws IOException {
        DocInfo existing = findChildCI(listChildren(cr, treeUri, parentDocId), name, true);
        if (existing != null) return existing.id;
        return createDir(cr, treeUri, parentDocId, name);
    }

    private static String createDir(ContentResolver cr, Uri treeUri, String parentDocId, String name)
            throws IOException {
        Uri parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, parentDocId);
        try {
            Uri created = DocumentsContract.createDocument(cr, parentUri, DIR_MIME, name);
            if (created != null) return DocumentsContract.getDocumentId(created);
        } catch (Exception e) {
            throw new IOException("Cannot create folder " + name + ": " + e.getMessage());
        }
        throw new IOException("Cannot create folder " + name);
    }

    private static List<DocInfo> listChildren(ContentResolver cr, Uri treeUri, String parentDocId) {
        List<DocInfo> out = new ArrayList<>();
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId);
        String[] cols = new String[]{
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE,
                DocumentsContract.Document.COLUMN_LAST_MODIFIED
        };
        try (Cursor c = cr.query(childrenUri, cols, null, null, null)) {
            if (c == null) return out;
            while (c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                long size = c.isNull(3) ? -1L : c.getLong(3);
                long mtime = c.isNull(4) ? 0L : c.getLong(4);
                if (id != null && name != null) {
                    out.add(new DocInfo(id, name, DIR_MIME.equals(mime), size, mtime));
                }
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    private static DocInfo findChildCI(List<DocInfo> entries, String name, boolean wantDir) {
        for (DocInfo e : entries) {
            if (e.isDir == wantDir && e.name.equalsIgnoreCase(name)) return e;
        }
        return null;
    }

    private static void collectLocalFiles(File dir, String relPrefix, List<File> filesOut, List<String> relOut) {
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File f : children) {
            String rel = relPrefix.isEmpty() ? f.getName() : (relPrefix + "/" + f.getName());
            if (f.isDirectory()) {
                collectLocalFiles(f, rel, filesOut, relOut);
            } else if (f.isFile()) {
                filesOut.add(f);
                relOut.add(rel);
            }
        }
    }

    private static String formatTreeLabel(Uri treeUri) {
        try {
            String docId = DocumentsContract.getTreeDocumentId(treeUri);
            if (docId != null && !docId.isEmpty()) {
                int colon = docId.indexOf(':');
                String tail = (colon >= 0) ? docId.substring(colon + 1) : docId;
                if (!tail.isEmpty()) return tail + "/" + BACKUP_ROOT_NAME;
                if (colon > 0) return docId.substring(0, colon) + "/" + BACKUP_ROOT_NAME;
            }
        } catch (Exception ignored) {
        }
        return BACKUP_ROOT_NAME;
    }

    private static SharedPreferences prefs(Context ctx) {
        return ctx.getApplicationContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    private static String safeMsg(Throwable t) {
        String m = t.getMessage();
        return (m != null && !m.isEmpty()) ? m : t.getClass().getSimpleName();
    }

    private static void postDone(Runnable onDone) {
        if (onDone == null) return;
        new Handler(Looper.getMainLooper()).post(onDone);
    }
}
