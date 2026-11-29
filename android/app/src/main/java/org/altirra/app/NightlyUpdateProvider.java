package org.altirra.app;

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
import java.io.IOException;
import java.util.List;

/** Read-only access to a staged APK through the installer's URI grant. */
public final class NightlyUpdateProvider extends ContentProvider {
    private static final String MIME = "application/vnd.android.package-archive";

    static Uri forFile(Context context, File file) {
        File stage = file.getParentFile();
        if (stage == null) return null;
        Uri uri = new Uri.Builder().scheme("content")
                .authority(context.getPackageName() + ".nightlyupdate")
                .appendPath(stage.getName()).appendPath(file.getName()).build();
        try {
            return resolve(context, uri).equals(file.getCanonicalFile()) ? uri : null;
        } catch (IOException exception) {
            return null;
        }
    }

    private static File resolve(Context context, Uri uri) throws IOException {
        List<String> path = uri.getPathSegments();
        if (path.size() != 2 || !path.get(0).matches("\\.altirrasdl-update-[0-9a-f]{40}")
                || !path.get(1).matches("AltirraSDL-nightly-android-(arm64-v8a|armeabi-v7a)\\.apk")) {
            throw new FileNotFoundException("Invalid Nightly package address");
        }
        File root = new File(context.getFilesDir(), "updates").getCanonicalFile();
        File file = new File(new File(root, path.get(0)), path.get(1));
        if (!file.equals(file.getCanonicalFile()) || !file.isFile()) {
            throw new FileNotFoundException("Nightly package is unavailable");
        }
        return file;
    }

    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri uri) { return MIME; }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("Read-only package");
        try {
            return ParcelFileDescriptor.open(resolve(getContext(), uri),
                    ParcelFileDescriptor.MODE_READ_ONLY);
        } catch (IOException exception) {
            throw new FileNotFoundException(exception.getMessage());
        }
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection,
            String[] selectionArgs, String sortOrder) {
        String[] columns = projection != null ? projection :
                new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor cursor = new MatrixCursor(columns);
        try {
            File file = resolve(getContext(), uri);
            MatrixCursor.RowBuilder row = cursor.newRow();
            for (String column : columns) {
                if (OpenableColumns.DISPLAY_NAME.equals(column)) row.add(file.getName());
                else if (OpenableColumns.SIZE.equals(column)) row.add(file.length());
                else row.add(null);
            }
        } catch (IOException exception) {
            // Return an empty cursor when an earlier update was removed.
        }
        return cursor;
    }

    @Override public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException();
    }

    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }

    @Override public int delete(Uri uri, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }
}
