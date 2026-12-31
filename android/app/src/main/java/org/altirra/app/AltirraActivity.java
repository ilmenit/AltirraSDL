package org.altirra.app;

import android.Manifest;
import android.content.Context;
import android.content.ClipData;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.graphics.drawable.Icon;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.provider.Settings;
import android.util.Log;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.UUID;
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
    private final ExecutorService mediaRequests = Executors.newSingleThreadExecutor();

    private SecondaryKeyboard secondaryKeyboard;
    private boolean hasLaunchMedia;
    private boolean activityRestored;
    private GameShortcut launchShortcut;
    private static final String ACTION_GAME_SHORTCUT = "org.altirra.app.GAME_SHORTCUT";
    private static final String EXTRA_SHORTCUT_ID = "shortcut_id";

    private static final class GameShortcut {
        final String path;
        final boolean resume;

        GameShortcut(String path, boolean resume) {
            this.path = path;
            this.resume = resume;
        }

        void queue() {
            nativeQueueGameShortcut(path.getBytes(StandardCharsets.UTF_8), resume);
        }
    }

    private static final int NIGHTLY_INSTALL_REQUEST = 0x4155;

    private static native void nativeNightlyInstallerClosed(boolean failed);
    private static native void nativeNoteMediaIntent();
    private static native void nativeNoteActivityRestored();
    private static native boolean nativeDetectOpenedMedia(byte[] name, byte[] header, int length);
    private static native void nativeQueueOpenedMedia(byte[] path);
    private static native void nativeQueueGameShortcut(byte[] path, boolean resume);

    @Override
    protected void onCreate(Bundle state) {
        AltirraLauncherActivity.installCrashHandler(getApplicationContext());
        Intent launch = getIntent();
        // Android passes saved state when it closed the app in the background
        // and the user returns to it. A start by the user has none.
        activityRestored = state != null;
        // A restored activity still has its original intent. That game was
        // opened already, so repeating the intent would discard its progress.
        launchShortcut = activityRestored ? null : getGameShortcut(launch);
        boolean missingShortcut = !activityRestored && isGameShortcutIntent(launch)
                && launchShortcut == null;
        Uri media = activityRestored ? null : getMediaUri(launch);
        hasLaunchMedia = media != null;
        if (launch != null && launch.getData() != null) {
            // SDLActivity would otherwise send a second load using getPath(),
            // which discards the content provider and its read grant.
            Intent sdlLaunch = new Intent(launch);
            sdlLaunch.setDataAndType(null, launch.getType());
            setIntent(sdlLaunch);
        }
        super.onCreate(state);
        if (!mBrokenLibraries) secondaryKeyboard = new SecondaryKeyboard(this);
        if (missingShortcut) {
            showMissingGameShortcut();
        }
        if (hasLaunchMedia && !mBrokenLibraries) {
            openMedia(media, launch.getFlags());
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        GameShortcut shortcut = getGameShortcut(intent);
        if (shortcut != null && !mBrokenLibraries) {
            shortcut.queue();
            return;
        }
        if (isGameShortcutIntent(intent)) {
            showMissingGameShortcut();
            return;
        }
        Uri media = getMediaUri(intent);
        if (media != null && !mBrokenLibraries) {
            nativeNoteMediaIntent();
            openMedia(media, intent.getFlags());
        }
    }

    private SharedPreferences gameShortcuts() {
        return getSharedPreferences("game_shortcuts", MODE_PRIVATE);
    }

    private static boolean isGameShortcutIntent(Intent intent) {
        return intent != null && ACTION_GAME_SHORTCUT.equals(intent.getAction())
                && (intent.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) == 0;
    }

    private void showMissingGameShortcut() {
        Toast.makeText(this, "Open the game in Altirra and add a new shortcut.",
                Toast.LENGTH_LONG).show();
    }

    private GameShortcut getGameShortcut(Intent intent) {
        if (!isGameShortcutIntent(intent)) {
            return null;
        }
        try {
            String id = intent.getStringExtra(EXTRA_SHORTCUT_ID);
            if (id == null || id.length() != 36) return null;
            SharedPreferences shortcuts = gameShortcuts();
            String path = shortcuts.getString(id, null);
            return path == null ? null : new GameShortcut(path,
                    shortcuts.getBoolean(id + ".resume", false));
        } catch (RuntimeException exception) {
            Log.w("AltirraSDL", "Could not read the shortcut", exception);
            return null;
        }
    }

    public void pinGameShortcut(byte[] pathBytes, byte[] titleBytes, boolean resume) {
        mediaRequests.execute(() -> {
            String path = new String(pathBytes, StandardCharsets.UTF_8);
            String title = new String(titleBytes, StandardCharsets.UTF_8);
            String id = UUID.nameUUIDFromBytes(((resume ? "continue:" : "fresh:") + path)
                    .getBytes(StandardCharsets.UTF_8)).toString();
            try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    ShortcutManager shortcuts = getSystemService(ShortcutManager.class);
                    if (shortcuts != null && shortcuts.isRequestPinShortcutSupported()
                            && gameShortcuts().edit().putString(id, path)
                                    .putBoolean(id + ".resume", resume).commit()) {
                        Intent launch = new Intent(ACTION_GAME_SHORTCUT)
                                .setClass(this, AltirraActivity.class)
                                .putExtra(EXTRA_SHORTCUT_ID, id);
                        String verb = resume ? "Continue" : "Start fresh";
                        ShortcutInfo shortcut = new ShortcutInfo.Builder(this, id)
                                .setShortLabel((resume ? "↻ " : "▶ ") + title)
                                .setLongLabel(verb + " · " + title)
                                .setIcon(Icon.createWithResource(this, R.mipmap.ic_launcher))
                                .setIntent(launch)
                                .build();
                        if (shortcuts.requestPinShortcut(shortcut, null)) return;
                    }
                }
            } catch (RuntimeException exception) {
                Log.w("AltirraSDL", "Could not request a pinned shortcut", exception);
            }
            runOnUiThread(() -> Toast.makeText(this,
                    "Could not add a shortcut with this Android launcher.", Toast.LENGTH_LONG).show());
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (secondaryKeyboard != null) secondaryKeyboard.resume();
    }

    @Override
    protected void onPause() {
        if (secondaryKeyboard != null) secondaryKeyboard.pause();
        super.onPause();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (secondaryKeyboard != null) secondaryKeyboard.refresh();
    }

    // Called by the emulator thread when keyboard placement or modifiers change.
    public void setSecondaryKeyboard(boolean visible, int modifiers, boolean is5200,
                                     boolean gamingMode) {
        runOnUiThread(() -> {
            if (secondaryKeyboard != null && !isDestroyed()) {
                secondaryKeyboard.update(visible, modifiers, is5200, gamingMode);
            }
        });
    }

    @Override
    protected void onDestroy() {
        mediaRequests.shutdownNow();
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

    private void openMedia(Uri uri, int flags) {
        mediaRequests.execute(() -> {
            try {
                AndroidDocument document = new AndroidDocument(this);
                String path = document.reference(uri);
                byte[] header = new byte[16];
                int length = 0;
                try (InputStream input = getContentResolver().openInputStream(uri)) {
                    if (input == null) {
                        throw new IOException("Provider returned no stream");
                    }
                    while (length < header.length && !Thread.currentThread().isInterrupted()) {
                        int count = input.read(header, length, header.length - length);
                        if (count <= 0) break;
                        length += count;
                    }
                }
                if (!nativeDetectOpenedMedia(path.getBytes(StandardCharsets.UTF_8), header, length)) {
                    throw new IOException("Unsupported Atari media format");
                }
                if (!Thread.currentThread().isInterrupted()) {
                    document.persistReadAccess(uri, flags);
                    nativeQueueOpenedMedia(path.getBytes(StandardCharsets.UTF_8));
                }
            } catch (IOException | RuntimeException exception) {
                if (Thread.currentThread().isInterrupted()) return;
                Log.w("AltirraSDL", "Could not read the file sent by Android", exception);
                runOnUiThread(() -> Toast.makeText(this,
                        "Altirra could not open the selected file.", Toast.LENGTH_LONG).show());
            }
        });
    }

    // SDL forwards the picker URI as text. Resolve its display name on the
    // emulation thread when the file dialog result is consumed.
    public byte[] documentReference(byte[] uri) {
        String path = new AndroidDocument(this).reference(
                Uri.parse(new String(uri, StandardCharsets.UTF_8)));
        return path.getBytes(StandardCharsets.UTF_8);
    }

    public int openDocument(byte[] reference) {
        return new AndroidDocument(this).open(new String(reference, StandardCharsets.UTF_8));
    }

    public long documentSize(byte[] reference) {
        return new AndroidDocument(this).size(new String(reference, StandardCharsets.UTF_8));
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
            // The SDL thread can start as soon as the surface is ready.
            if (activityRestored) nativeNoteActivityRestored();
            if (hasLaunchMedia) nativeNoteMediaIntent();
            if (launchShortcut != null) {
                launchShortcut.queue();
                launchShortcut = null;
            }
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
            if (resultCode == RESULT_OK && data != null) {
                AndroidDocument documents = new AndroidDocument(this);
                documents.persistReadAccess(data.getData(), data.getFlags());
                ClipData clips = data.getClipData();
                if (clips != null) {
                    for (int i = 0; i < clips.getItemCount(); ++i) {
                        documents.persistReadAccess(clips.getItemAt(i).getUri(), data.getFlags());
                    }
                }
            }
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
