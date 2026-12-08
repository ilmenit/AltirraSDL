package org.altirra.app;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.os.PersistableBundle;
import android.os.Process;
import android.util.AtomicFile;
import android.util.Log;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.TimeZone;

/** Displays crash diagnostics before the emulator loads any native libraries. */
public final class AltirraLauncherActivity extends Activity {
    private static final String TAG = "AltirraSDL";
    private static final String JAVA_FAILURE = "android_last_crash.txt";
    private static final int MAX_REPORT_BYTES = 16 * 1024;
    private static boolean handlerInstalled;

    static synchronized void installCrashHandler(Context context) {
        if (handlerInstalled) {
            return;
        }
        Thread.UncaughtExceptionHandler original = Thread.getDefaultUncaughtExceptionHandler();
        if (original == null) {
            return;
        }
        Thread.setDefaultUncaughtExceptionHandler((thread, error) -> {
            try {
                recordJavaFailure(context, error);
            } finally {
                original.uncaughtException(thread, error);
            }
        });
        handlerInstalled = true;
    }

    static synchronized void recordJavaFailure(Context context, Throwable error) {
        AtomicFile file = javaCrashFile(context);
        FileOutputStream stream = null;
        try {
            StringWriter message = new StringWriter();
            error.printStackTrace(new PrintWriter(message));
            byte[] bytes = message.toString().getBytes(StandardCharsets.UTF_8);
            stream = file.startWrite();
            stream.write(bytes, 0, Math.min(bytes.length, MAX_REPORT_BYTES));
            file.finishWrite(stream);
        } catch (IOException | RuntimeException failure) {
            if (stream != null) {
                file.failWrite(stream);
            }
            Log.w(TAG, "Could not save Java crash diagnostics", failure);
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);

        SharedPreferences prefs = getSharedPreferences("android_crash_reports", MODE_PRIVATE);
        PackageInfo installed;
        ApplicationInfo app;
        try {
            installed = getPackageManager().getPackageInfo(getPackageName(), 0);
            app = getPackageManager().getApplicationInfo(getPackageName(), PackageManager.GET_META_DATA);
        } catch (PackageManager.NameNotFoundException failure) {
            openEmulator();
            return;
        }

        long seen = prefs.getLong("shown", 0);
        long reportTime = seen;
        StringBuilder report = new StringBuilder();

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            ApplicationExitInfo exit = latestCrash(seen);
            if (exit != null) {
                reportTime = exit.getTimestamp();
                report.append("Process exit: ").append(exitReason(exit.getReason()))
                        .append(" (status ").append(exit.getStatus()).append(")\n")
                        .append(formatTime(reportTime)).append('\n');
                if (exit.getDescription() != null && !exit.getDescription().isEmpty()) {
                    report.append(exit.getDescription()).append('\n');
                }
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                        && exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                    NativeCrashTrace.append(exit, report);
                }
            }
        }

        AtomicFile javaReport = javaCrashFile(this);
        long javaTime = javaReport.getBaseFile().lastModified();
        if (javaTime > seen && appendReport(report, "Java exception", javaTime, javaReport)) {
            reportTime = Math.max(reportTime, javaTime);
        }

        // The native top-level exception handler already produces this file.
        // Read it here as well in case the next launch cannot reach ImGui.
        File nativeLog = new File(getFilesDir(), "last_crash.txt");
        long nativeTime = nativeLog.lastModified();
        boolean hasNativeLog = nativeTime > seen
                && appendReport(report, "Emulator error", nativeTime, new AtomicFile(nativeLog));
        if (hasNativeLog) {
            reportTime = Math.max(reportTime, nativeTime);
        }

        if (report.length() == 0) {
            openEmulator();
            return;
        }

        long displayedTime = reportTime;
        String commit = app.metaData == null ? "unknown"
                : app.metaData.getString("org.altirra.app.BUILD_COMMIT", "unknown");
        long versionCode = Build.VERSION.SDK_INT >= Build.VERSION_CODES.P
                ? installed.getLongVersionCode() : installed.versionCode;
        String header = displayedTime < installed.lastUpdateTime
                ? "This failure was recorded before the current APK was installed.\n\n"
                : "";
        String text = header + "Installed AltirraSDL " + installed.versionName
                + " (APK " + versionCode + ")\n"
                + "Build: " + commit + "\n"
                + "Device: " + Build.MANUFACTURER + " " + Build.MODEL + "\n"
                + "Android: " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")\n"
                + "Process: " + (Process.is64Bit() ? "64-bit" : "32-bit") + "\n"
                + "Device ABIs: " + Arrays.toString(Build.SUPPORTED_ABIS) + "\n"
                + "Latest failure: " + formatTime(displayedTime) + "\n\n"
                + report;

        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle("Altirra closed unexpectedly")
                .setMessage(text)
                .setNeutralButton("Copy", null)
                .setNegativeButton("Close", (view, which) -> {
                    acknowledge(prefs, displayedTime, hasNativeLog ? nativeLog : null, nativeTime);
                    finish();
                })
                .setPositiveButton("Open", (view, which) -> {
                    acknowledge(prefs, displayedTime, hasNativeLog ? nativeLog : null, nativeTime);
                    openEmulator();
                })
                .setOnCancelListener(view -> finish())
                .create();
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(view -> {
            ClipData clip = ClipData.newPlainText("AltirraSDL crash report", text);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                PersistableBundle extras = new PersistableBundle();
                extras.putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, true);
                clip.getDescription().setExtras(extras);
            }
            getSystemService(ClipboardManager.class).setPrimaryClip(clip);
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
                Toast.makeText(this, "Crash report copied", Toast.LENGTH_SHORT).show();
            }
        });
    }

    private void openEmulator() {
        startActivity(new Intent(Intent.ACTION_MAIN).setClass(this, AltirraActivity.class));
        finish();
    }

    private void acknowledge(SharedPreferences prefs, long time, File nativeLog, long nativeTime) {
        prefs.edit().putLong("shown", time).apply();
        if (nativeLog != null && nativeLog.lastModified() == nativeTime) {
            // Prevent the in-emulator viewer from showing the same report again.
            nativeLog.renameTo(new File(getFilesDir(), "last_crash.txt.seen"));
        }
    }

    private static AtomicFile javaCrashFile(Context context) {
        return new AtomicFile(new File(context.getNoBackupFilesDir(), JAVA_FAILURE));
    }

    private static boolean appendReport(StringBuilder report, String heading, long timestamp,
            AtomicFile file) {
        try (FileInputStream stream = file.openRead()) {
            // Read to EOF or the cap. A single FileInputStream read can be short.
            byte[] bytes = new byte[MAX_REPORT_BYTES];
            int total = 0;
            while (total < bytes.length) {
                int count = stream.read(bytes, total, bytes.length - total);
                if (count < 0) {
                    break;
                }
                total += count;
            }
            if (total > 0) {
                report.append('\n').append(heading).append(":\n")
                        .append(formatTime(timestamp)).append('\n')
                        .append(new String(bytes, 0, total, StandardCharsets.UTF_8));
                return true;
            }
        } catch (IOException error) {
            Log.w(TAG, "Could not read " + heading + " diagnostics", error);
        }
        return false;
    }

    @android.annotation.TargetApi(Build.VERSION_CODES.R)
    private ApplicationExitInfo latestCrash(long seen) {
        ActivityManager manager = getSystemService(ActivityManager.class);
        try {
            for (ApplicationExitInfo exit : manager.getHistoricalProcessExitReasons(
                    getPackageName(), 0, 16)) {
                if (exit.getTimestamp() <= seen) {
                    break;
                }
                if (getPackageName().equals(exit.getProcessName())
                        && (exit.getReason() == ApplicationExitInfo.REASON_CRASH
                            || exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE
                            || exit.getReason() == ApplicationExitInfo.REASON_INITIALIZATION_FAILURE)) {
                    return exit;
                }
            }
        } catch (RuntimeException error) {
            Log.w(TAG, "Could not query Android process exit information", error);
        }
        return null;
    }

    private static String exitReason(int reason) {
        switch (reason) {
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "native crash";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "initialization failed";
            default: return "Java crash";
        }
    }

    private static String formatTime(long timestamp) {
        SimpleDateFormat format = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss 'UTC'", Locale.ROOT);
        format.setTimeZone(TimeZone.getTimeZone("UTC"));
        return format.format(new Date(timestamp));
    }
}
