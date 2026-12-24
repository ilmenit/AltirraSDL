package org.altirra.app;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.util.Log;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

final class AndroidDocument {
    private static final String PREFIX = "androiddoc://";
    private final Context context;
    private final ContentResolver resolver;

    AndroidDocument(Context context) {
        this.context = context;
        resolver = context.getContentResolver();
    }

    void persistReadAccess(Uri uri, int flags) {
        int required = Intent.FLAG_GRANT_READ_URI_PERMISSION
                | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION;
        if (uri == null || !"content".equals(uri.getScheme()) || (flags & required) != required) {
            return;
        }
        try {
            resolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException exception) {
            // Some senders can only grant access for this activity.
            Log.d("AltirraSDL", "Document access is temporary", exception);
        }
    }

    String reference(Uri uri) {
        if ("file".equals(uri.getScheme())) {
            return uri.getPath();
        }
        String name = null;
        try (Cursor cursor = resolver.query(uri,
                new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                name = cursor.getString(0);
            }
        } catch (RuntimeException exception) {
            // Some providers offer a stream without document metadata.
        }
        String uriName = uri.getLastPathSegment();
        if (name == null || name.isEmpty()) name = uriName;
        if (name == null || name.isEmpty() || name.equals(".") || name.equals("..")) {
            name = "Atari media";
        }
        name = name.replaceAll("[\\\\/:\\p{Cntrl}]", "_");
        if (uriName != null) {
            String lowerUriName = uriName.toLowerCase(Locale.ROOT);
            if (lowerUriName.endsWith(".a52") || lowerUriName.endsWith(".hyb")) {
                int dot = name.lastIndexOf('.');
                String extension = dot > 0 ? name.substring(dot).toLowerCase(Locale.ROOT) : "";
                // Some providers report a bare title or generic ROM name.
                // Keep the 5200 hint for both probing and loading the stream.
                if (extension.isEmpty() || ".bin".equals(extension) || ".rom".equals(extension)) {
                    String suffix = uriName.substring(uriName.length() - 4);
                    name = (dot > 0 ? name.substring(0, dot) : name) + suffix;
                }
            }
        }
        if (name.getBytes(StandardCharsets.UTF_8).length > 240) {
            int dot = name.lastIndexOf('.');
            String suffix = dot >= 0 && name.length() - dot <= 16 ? name.substring(dot) : "";
            name = name.substring(0, name.offsetByCodePoints(0,
                    Math.min(40, name.codePointCount(0, name.length())))) + suffix;
        }
        // Keep the entire provider URI, including any query, separate from
        // the display name used for media detection and library labels.
        return PREFIX + Uri.encode(uri.toString()) + "/" + name;
    }

    private Uri source(String reference) {
        int separator = reference.indexOf('/', PREFIX.length());
        Uri uri = Uri.parse(Uri.decode(reference.substring(PREFIX.length(), separator)));
        if (!"content".equals(uri.getScheme())) {
            throw new IllegalArgumentException("Expected an Android content URI");
        }
        return uri;
    }

    // A nonnegative size means the document can be opened. -1 is an
    // unknown length, -2 is a missing source and -3 is unavailable.
    long size(String reference) {
        try (AssetFileDescriptor asset = resolver.openAssetFileDescriptor(source(reference), "r")) {
            return asset == null ? -3 : asset.getLength();
        } catch (FileNotFoundException exception) {
            return -2;
        } catch (IOException | RuntimeException exception) {
            return -3;
        }
    }

    int open(String reference) {
        try (AssetFileDescriptor asset = resolver.openAssetFileDescriptor(source(reference), "r")) {
            if (asset == null) return -1;
            ParcelFileDescriptor descriptor = asset.getParcelFileDescriptor();
            long size = descriptor.getStatSize();
            long length = asset.getLength();
            if (asset.getStartOffset() == 0 && size >= 0 && length == size
                    && !descriptor.canDetectErrors()) {
                return descriptor.detachFd();
            }

            // Pipes and slices need a seekable view. Unlink the scratch file
            // while it is still empty so a process kill cannot leave a copy.
            File scratch = File.createTempFile("document-", ".tmp", context.getCacheDir());
            try (ParcelFileDescriptor input = ParcelFileDescriptor.open(
                    scratch, ParcelFileDescriptor.MODE_READ_ONLY)) {
                try (FileOutputStream output = new FileOutputStream(scratch);
                        InputStream stream = asset.createInputStream()) {
                    if (!scratch.delete()) {
                        throw new IOException("Cannot unlink document scratch file");
                    }
                    byte[] buffer = new byte[65536];
                    long copied = 0;
                    int count;
                    while ((count = stream.read(buffer)) != -1) {
                        output.write(buffer, 0, count);
                        copied += count;
                    }
                    descriptor.checkError();
                    if (length >= 0 && copied != length) {
                        throw new IOException("Incomplete Android document");
                    }
                }
                return input.detachFd();
            } finally {
                scratch.delete();
            }
        } catch (IOException | RuntimeException exception) {
            Log.w("AltirraSDL", "Cannot read the Android document", exception);
            return -1;
        }
    }
}
