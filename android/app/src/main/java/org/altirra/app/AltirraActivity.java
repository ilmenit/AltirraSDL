package org.altirra.app;

import android.Manifest;
import android.content.Context;
import android.content.ClipData;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.provider.Settings;
import android.provider.OpenableColumns;
import android.util.Base64;
import android.util.Log;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import org.libsdl.app.SDLActivity;

/**
 * Altirra Android activity.
 *
 * Extends SDL3's SDLActivity which handles:
 * - GL surface creation and lifecycle
 * - Native library loading (libmain.so via libSDL3.so)
 * - Touch event routing to SDL
 * - Gamepad/keyboard input
 * - Audio device management
 *
 * Altirra also handles file-open intents and runtime storage permissions.
 *
 * Uses the platform APIs (Activity.checkSelfPermission /
 * requestPermissions) directly to avoid a dependency on AndroidX.
 */
public class AltirraActivity extends SDLActivity {

    private static final int PERM_REQUEST_STORAGE = 0x4154;  // "AT"
    private final ExecutorService mediaImports = Executors.newSingleThreadExecutor();

    private static final int NIGHTLY_INSTALL_REQUEST = 0x4155;

    private static native void nativeNightlyInstallerClosed(boolean failed);
    private static native void nativeNoteMediaIntent();
    private static native boolean nativeDetectOpenedMedia(byte[] name, byte[] header, int length);
    private static native void nativeQueueOpenedMedia(byte[] path);

    @Override
    protected void onCreate(Bundle state) {
        AltirraLauncherActivity.installCrashHandler(getApplicationContext());
        Intent launch = getIntent();
        Uri media = getMediaUri(launch);
        if (launch != null && launch.getData() != null) {
            // SDLActivity would otherwise send a second load using getPath(),
            // which discards the content provider and its read grant.
            Intent sdlLaunch = new Intent(launch);
            sdlLaunch.setDataAndType(null, launch.getType());
            setIntent(sdlLaunch);
        }
        super.onCreate(state);
        if (media != null && !mBrokenLibraries) {
            nativeNoteMediaIntent();
            importAndBoot(media, true);
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        Uri media = getMediaUri(intent);
        if (media != null && !mBrokenLibraries) {
            nativeNoteMediaIntent();
            importAndBoot(media, false);
        }
    }

    @Override
    protected void onDestroy() {
        mediaImports.shutdownNow();
        super.onDestroy();
    }

    private static Uri getMediaUri(Intent intent) {
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction())
                || (intent.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) != 0) {
            return null;
        }
        Uri uri = intent.getData();
        if (uri == null || (!"content".equals(uri.getScheme())
                && !"file".equals(uri.getScheme()))) {
            return null;
        }
        return uri;
    }

    private void importAndBoot(Uri uri, boolean launch) {
        mediaImports.execute(() -> {
            try {
                File image = importOpenedMedia(uri);
                if (!Thread.currentThread().isInterrupted()) {
                    nativeQueueOpenedMedia(image.getAbsolutePath()
                            .getBytes(StandardCharsets.UTF_8));
                }
            } catch (IOException | RuntimeException exception) {
                if (Thread.currentThread().isInterrupted()) {
                    return;
                }
                Log.w("AltirraSDL", "Could not read the file sent by Android", exception);
                if (launch) {
                    nativeQueueOpenedMedia(new byte[0]);
                }
                runOnUiThread(() -> Toast.makeText(this,
                        "Altirra could not open the selected file.", Toast.LENGTH_LONG).show());
            }
        });
    }

    private String openedMediaName(Uri uri) {
        String name = null;
        if ("content".equals(uri.getScheme())) {
            try (Cursor cursor = getContentResolver().query(uri,
                    new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
                if (cursor != null && cursor.moveToFirst()) {
                    int column = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                    if (column >= 0) {
                        name = cursor.getString(column);
                    }
                }
            } catch (RuntimeException exception) {
                // Some providers offer a stream but no document metadata.
            }
        }
        if (name == null || name.isEmpty()) {
            name = uri.getLastPathSegment();
        }
        if (name == null || name.isEmpty() || name.equals(".") || name.equals("..")) {
            return "Atari media";
        }
        name = name.replaceAll("[\\\\/:\\p{Cntrl}]", "_");
        if (name.getBytes(StandardCharsets.UTF_8).length > 240) {
            // Preserve the extension for media whose format needs it.
            int dot = name.lastIndexOf('.');
            String suffix = dot >= 0 && name.length() - dot <= 16 ? name.substring(dot) : "";
            name = name.substring(0, name.offsetByCodePoints(0,
                    Math.min(40, name.codePointCount(0, name.length())))) + suffix;
        }
        return name;
    }

    private File importOpenedMedia(Uri uri) throws IOException {
        String name = openedMediaName(uri);
        if ("file".equals(uri.getScheme())
                && (uri.getPath() == null || !new File(uri.getPath()).isFile())) {
            throw new IOException("Expected a local file");
        }
        // The URI grant is temporary. Keep the imported image available to
        // Recent Files and session restore without needing the grant again.
        File directory = new File(getNoBackupFilesDir(), "opened-media");
        if (!directory.isDirectory() && !directory.mkdirs()) {
            throw new IOException("Could not create the media directory");
        }
        File temp = File.createTempFile("import-", ".part", directory);
        try {
            MessageDigest digest;
            try {
                digest = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException exception) {
                throw new IOException(exception);
            }
            try (InputStream in = getContentResolver().openInputStream(uri);
                 FileOutputStream out = new FileOutputStream(temp)) {
                if (in == null) {
                    throw new IOException("Provider returned no input stream");
                }
                byte[] buffer = new byte[65536];
                int headerLength = 0;
                while (headerLength < 16) {
                    if (Thread.currentThread().isInterrupted()) {
                        throw new IOException("Import cancelled");
                    }
                    int count = in.read(buffer, headerLength, 16 - headerLength);
                    if (count < 0) {
                        break;
                    }
                    headerLength += count;
                }
                if (!nativeDetectOpenedMedia(name.getBytes(StandardCharsets.UTF_8),
                        buffer, headerLength)) {
                    throw new IOException("Unsupported Atari media format");
                }
                digest.update(buffer, 0, headerLength);
                out.write(buffer, 0, headerLength);
                int count;
                while ((count = in.read(buffer)) != -1) {
                    if (Thread.currentThread().isInterrupted()) {
                        throw new IOException("Import cancelled");
                    }
                    digest.update(buffer, 0, count);
                    out.write(buffer, 0, count);
                }
            }
            String key = Base64.encodeToString(digest.digest(),
                    Base64.URL_SAFE | Base64.NO_WRAP | Base64.NO_PADDING);
            File destination = new File(directory, key);
            if (!destination.isDirectory() && !destination.mkdir()) {
                throw new IOException("Could not create the image directory");
            }
            File image = new File(destination, name);
            if (!image.isFile() && !temp.renameTo(image)) {
                throw new IOException("Could not save the imported image");
            }
            return image;
        } finally {
            temp.delete();
        }
    }

    /**
     * When true, the next call to {@link #finish()} (typically from
     * SDLActivity's SDLMain after our native main loop returns) is
     * redirected to {@link #finishAndRemoveTask()} so the recents
     * entry disappears, and we kill the OS process so Android cannot
     * warm-start a new activity into our half-torn-down state.
     *
     * Set from native via {@link #requestQuitAndRemoveTask()} when the
     * user picks "Exit Emulator" from the hamburger menu — that path
     * promises a true exit, not a normal back-stack pop.  Other
     * finish() callers (broken-libraries dialog, system back stack
     * navigation, etc.) leave this false and get the standard
     * Android behaviour.
     */
    private volatile boolean mQuitAndRemoveTask = false;

    @Override
    protected String[] getLibraries() {
        return new String[]{
            "SDL3",
            "main"  // Our native library (AltirraSDL compiled as libmain.so)
        };
    }

    @Override
    protected String getMainFunction() {
        return "main";
    }

    @Override
    public void loadLibraries() {
        try {
            super.loadLibraries();
        } catch (UnsatisfiedLinkError | RuntimeException error) {
            AltirraLauncherActivity.recordJavaFailure(getApplicationContext(), error);
            throw error;
        }
    }

    /** Opens Android's installer for an already verified Nightly APK. */
    public boolean installNightly(String path) {
        if (Build.VERSION.SDK_INT >= 26 && !getPackageManager().canRequestPackageInstalls()) {
            runOnUiThread(() -> {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                            Uri.parse("package:" + getPackageName())));
                } catch (RuntimeException exception) {
                    Toast.makeText(this, "Android did not allow installation from Altirra.",
                            Toast.LENGTH_LONG).show();
                }
            });
            return false;
        }
        File apk = new File(path);
        Uri uri = NightlyUpdateProvider.forFile(this, apk);
        android.content.pm.PackageInfo info =
                getPackageManager().getPackageArchiveInfo(path, 0);
        if (uri == null || info == null || !getPackageName().equals(info.packageName)) {
            return false;
        }
        runOnUiThread(() -> {
            try {
                // The system installer owns confirmation and its final
                // Open action, including after Android replaces this process.
                Intent install = new Intent(Intent.ACTION_INSTALL_PACKAGE);
                install.setData(uri);
                install.setClipData(ClipData.newRawUri("Nightly update", uri));
                install.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                startActivityForResult(install, NIGHTLY_INSTALL_REQUEST);
            } catch (RuntimeException exception) {
                nativeNightlyInstallerClosed(true);
                Log.w("AltirraSDL", "Could not open the Android installer", exception);
                Toast.makeText(this, "Android could not open the package installer.",
                        Toast.LENGTH_LONG).show();
            }
        });
        return true;
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == NIGHTLY_INSTALL_REQUEST) {
            nativeNightlyInstallerClosed(false);
        } else {
            super.onActivityResult(requestCode, resultCode, data);
        }
    }

    /**
     * Called from native via JNI by the "Exit Emulator" menu handler
     * before it asks the SDL event loop to shut down.  Marks the
     * activity so the eventual finish() call removes the task from
     * recents and kills the process.
     */
    public void requestQuitAndRemoveTask() {
        mQuitAndRemoveTask = true;
    }

    @Override
    public void finish() {
        if (mQuitAndRemoveTask) {
            // True exit path requested by the user via Exit Emulator.
            // finishAndRemoveTask() drops the recents entry so tapping
            // the task chip cannot warm-start the app — without this,
            // Android keeps the chip and re-launches into a new
            // activity, which looks like the app "didn't really quit".
            // We deliberately don't follow up with Process.killProcess:
            // finishAndRemoveTask is asynchronous, killing the process
            // immediately afterwards races the task-removal commit and
            // can leave a stale chip in recents.  Android cleans up the
            // process on its own once all activities are finished.
            finishAndRemoveTask();
        } else {
            super.finish();
        }
    }

    /**
     * Called from native via JNI to fire the runtime storage permission
     * dialog.  No-op if permission is already granted or the platform
     * doesn't require it (API >= 33 where scoped storage is used).
     *
     * The result is NOT reported back to native — native code polls
     * {@link #hasStoragePermission()} after the dialog would have been
     * dismissed (typically on the next file-browser open).
     */
    public void requestStoragePermission() {
        // API 33+ uses scoped storage / MediaStore / SAF.  The legacy
        // READ_EXTERNAL_STORAGE permission is declared with
        // maxSdkVersion="32" in the manifest so there is nothing to
        // request at runtime on newer devices — actual access to ROM
        // files there is mediated via SAF from the file browser.
        if (Build.VERSION.SDK_INT >= 33) {
            return;
        }

        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) {
            // API < 23 grants all manifest permissions at install time;
            // no runtime request needed.  (minSdk is 24, but guard anyway.)
            return;
        }

        if (checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
                == PackageManager.PERMISSION_GRANTED) {
            return;
        }

        requestPermissions(
            new String[] { Manifest.permission.READ_EXTERNAL_STORAGE },
            PERM_REQUEST_STORAGE);
    }

    /**
     * Returns true if the app can read public external storage
     * (Downloads, /sdcard/**).
     *
     * On API 30+ (Android 11+) this is true iff the user has granted
     * MANAGE_EXTERNAL_STORAGE ("All files access") via the system
     * Settings page.  Our app needs this because users pick arbitrary
     * ROM / disk-image / cassette files from anywhere.
     *
     * Below API 30 we fall back to READ_EXTERNAL_STORAGE.
     */
    public boolean hasStoragePermission() {
        if (Build.VERSION.SDK_INT >= 30) {
            return Environment.isExternalStorageManager();
        }
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) {
            return true;
        }
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
            == PackageManager.PERMISSION_GRANTED;
    }

    /**
     * Opens the system Settings screen where the user can grant
     * "All files access" (MANAGE_EXTERNAL_STORAGE) to Altirra.
     * On pre-30 devices this falls back to the ordinary runtime
     * permission dialog.
     *
     * Called from native (JNI) when the user taps a "Grant access"
     * button in the mobile file browser's permission prompt.
     */
    public void openManageStoragePermissionSettings() {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                Intent intent = new Intent(
                    Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                intent.setData(Uri.parse("package:" + getPackageName()));
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                startActivity(intent);
            } catch (Exception e) {
                // Fallback: generic "All files access" list screen
                try {
                    Intent intent = new Intent(
                        Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION);
                    intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    startActivity(intent);
                } catch (Exception e2) {
                    // Give up silently — user will have to find it in Settings.
                }
            }
        } else {
            requestStoragePermission();
        }
    }

    /**
     * Returns a simple text encoding of mounted storage volumes.
     * Each volume is one line: "path\tlabel\tremovable\n"
     * where removable is "1" or "0".
     *
     * Uses StorageManager.getStorageVolumes() (API 24+, our minSdk).
     * On API 30+ we get the directory directly from StorageVolume;
     * below that we derive it from the volume UUID or use the primary
     * external storage path.
     *
     * Called from native (JNI) to populate the file browser shortcut
     * bar with SD card / USB drive entries.
     */
    /**
     * Toggle Android's immersive mode.  When enabled, the system status
     * bar and navigation bar are hidden and the emulator canvas
     * occupies the entire physical screen.  Swiping from the top or
     * bottom edge transiently reveals them, then they auto-hide again
     * (BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE on API 30+, IMMERSIVE_STICKY
     * on older devices).
     *
     * Called from native via JNI when the user toggles the "Full
     * Screen" setting in Gaming Mode.  Must be invoked on the UI
     * thread; we marshal via runOnUiThread so the JNI caller can be on
     * any thread.
     */
    public void setImmersiveMode(final boolean enabled) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                applyImmersiveMode(enabled);
            }
        });
    }

    private void applyImmersiveMode(boolean enabled) {
        Window window = getWindow();
        if (window == null) return;

        if (Build.VERSION.SDK_INT >= 30) {
            // API 30+ uses WindowInsetsController and decor-fits-system-
            // windows = false to draw under the bars.  This is the
            // modern, non-deprecated path.
            window.setDecorFitsSystemWindows(!enabled);
            WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                if (enabled) {
                    controller.hide(WindowInsets.Type.statusBars()
                                  | WindowInsets.Type.navigationBars());
                    controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                } else {
                    controller.show(WindowInsets.Type.statusBars()
                                  | WindowInsets.Type.navigationBars());
                }
            }
        } else {
            // Pre-30: legacy setSystemUiVisibility flags.  Sticky-immersive
            // means the bars come back transiently on a swipe gesture
            // and auto-hide.  Same UX as the modern API above.
            View decor = window.getDecorView();
            if (decor == null) return;
            int flags;
            if (enabled) {
                flags = View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                      | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                      | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                      | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                      | View.SYSTEM_UI_FLAG_FULLSCREEN
                      | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY;
            } else {
                flags = View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                      | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN;
            }
            decor.setSystemUiVisibility(flags);
        }
    }

    public String getStorageVolumes() {
        StorageManager sm = (StorageManager) getSystemService(Context.STORAGE_SERVICE);
        if (sm == null) return "";

        List<StorageVolume> volumes = sm.getStorageVolumes();
        StringBuilder sb = new StringBuilder();

        for (StorageVolume vol : volumes) {
            // Skip volumes that aren't mounted.  Accept both
            // read-write and read-only since the emulator only reads.
            String state = vol.getState();
            if (state == null
                    || (!state.equals(Environment.MEDIA_MOUNTED)
                        && !state.equals(Environment.MEDIA_MOUNTED_READ_ONLY)))
                continue;

            String path = null;

            if (Build.VERSION.SDK_INT >= 30) {
                // API 30+: StorageVolume.getDirectory() returns the
                // mount point directly.
                File dir = vol.getDirectory();
                if (dir != null)
                    path = dir.getAbsolutePath();
            }

            if (path == null) {
                // Fallback for API 24-29: primary volume is
                // Environment.getExternalStorageDirectory(); secondary
                // volumes are at /storage/<uuid>.
                if (vol.isPrimary()) {
                    path = Environment.getExternalStorageDirectory()
                            .getAbsolutePath();
                } else {
                    String uuid = vol.getUuid();
                    if (uuid != null)
                        path = "/storage/" + uuid;
                }
            }

            if (path == null) continue;

            String label = vol.getDescription(this);
            if (label == null) label = path;

            sb.append(path);
            sb.append('\t');
            sb.append(label);
            sb.append('\t');
            sb.append(vol.isRemovable() ? '1' : '0');
            sb.append('\n');
        }

        return sb.toString();
    }
}
