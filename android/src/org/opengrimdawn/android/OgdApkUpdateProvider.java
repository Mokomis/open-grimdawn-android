package org.opengrimdawn.android;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/** Read-only content provider serving the verified downloaded update APK to Android's package installer. */
public final class OgdApkUpdateProvider extends ContentProvider {
    static final String NAME = "open-grimdawn-update.apk";

    static File updatesDir(Context context) {
        return new File(context.getCacheDir(), "updates");
    }

    static File apkFile(Context context) {
        return new File(updatesDir(context), NAME);
    }

    static Uri contentUri(Context context) {
        return Uri.parse("content://" + context.getPackageName() + ".apkupdates/latest");
    }

    private boolean valid(Uri uri) {
        Context ctx = getContext();
        return ctx != null
                && uri != null
                && "/latest".equals(uri.getPath())
                && (ctx.getPackageName() + ".apkupdates").equals(uri.getAuthority());
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public String getType(Uri uri) {
        return valid(uri) ? "application/vnd.android.package-archive" : null;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!valid(uri) || !"r".equals(mode)) {
            throw new FileNotFoundException("Update APK unavailable");
        }
        return ParcelFileDescriptor.open(apkFile(getContext()), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection,
                        String[] selectionArgs, String sortOrder) {
        if (!valid(uri)) return null;
        String[] columns = projection == null
                ? new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}
                : projection;
        MatrixCursor result = new MatrixCursor(columns);
        Object[] row = new Object[columns.length];
        File file = apkFile(getContext());
        for (int i = 0; i < columns.length; ++i) {
            if (OpenableColumns.DISPLAY_NAME.equals(columns[i])) {
                row[i] = NAME;
            } else if (OpenableColumns.SIZE.equals(columns[i])) {
                row[i] = file.length();
            }
        }
        result.addRow(row);
        return result;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException();
    }

    @Override
    public int delete(Uri uri, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }
}
