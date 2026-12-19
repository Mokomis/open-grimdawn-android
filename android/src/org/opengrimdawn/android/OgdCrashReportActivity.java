package org.opengrimdawn.android;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.system.Os;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.RandomAccessFile;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * Collects Vulkan, runtime, and Android exit diagnostics (no game assets or saves),
 * bundles open-grimdawn-crash-report.zip, and pre-fills a GitHub Issue report.
 */
public final class OgdCrashReportActivity extends Activity {
    static final String EXTRA_FROM_CRASH = "from_crash";
    static final String GITHUB_ISSUES_URL = "https://github.com/Mokomis/open-grimdawn-android/issues/new";
    private static final String PREF_LAST_CRASH_TS = "last_seen_crash_ts";
    private static final String PREF_LAUNCH_IN_PROGRESS = "launch_in_progress";
    private static final long LOG_LIMIT = 4L * 1024 * 1024;
    private static final long TRACE_LIMIT = 2L * 1024 * 1024;

    private TextView summaryView;
    private TextView statusView;
    private Button shareBtn;
    private Button githubBtn;
    private File gameRoot;
    private boolean fromCrash;
    private String cachedSummary = "";
    private String cachedGpuLine = "";
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    static ApplicationExitInfo findUnseenCrash(Context ctx) {
        if (Build.VERSION.SDK_INT < 30 || ctx == null) return null;
        try {
            ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
            if (am == null) return null;
            List<ApplicationExitInfo> exits = am.getHistoricalProcessExitReasons(ctx.getPackageName(), 0, 5);
            if (exits == null || exits.isEmpty()) return null;
            ApplicationExitInfo latest = exits.get(0);
            int r = latest.getReason();
            boolean isCrash = (r == ApplicationExitInfo.REASON_CRASH_NATIVE
                    || r == ApplicationExitInfo.REASON_CRASH
                    || r == ApplicationExitInfo.REASON_ANR
                    || r == ApplicationExitInfo.REASON_LOW_MEMORY
                    || r == ApplicationExitInfo.REASON_SIGNALED
                    || (r == ApplicationExitInfo.REASON_EXIT_SELF && latest.getStatus() != 0));
            if (!isCrash) return null;
            SharedPreferences prefs = ctx.getSharedPreferences(OgdSetupActivity.PREFS_NAME, MODE_PRIVATE);
            long seen = prefs.getLong(PREF_LAST_CRASH_TS, 0L);
            if (latest.getTimestamp() > seen) {
                return latest;
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    static void markCrashSeen(Context ctx, long timestamp) {
        if (ctx == null || timestamp <= 0L) return;
        ctx.getSharedPreferences(OgdSetupActivity.PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putLong(PREF_LAST_CRASH_TS, timestamp)
                .apply();
    }

    static void markLaunchStarted(Context ctx) {
        if (ctx == null) return;
        ctx.getSharedPreferences(OgdSetupActivity.PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(PREF_LAUNCH_IN_PROGRESS, true)
                .commit();
    }

    static void clearLaunchStarted(Context ctx) {
        if (ctx == null) return;
        ctx.getSharedPreferences(OgdSetupActivity.PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(PREF_LAUNCH_IN_PROGRESS, false)
                .apply();
    }

    static boolean wasStartupCrash(Context ctx) {
        if (ctx == null) return false;
        SharedPreferences prefs = ctx.getSharedPreferences(OgdSetupActivity.PREFS_NAME, MODE_PRIVATE);
        boolean active = prefs.getBoolean(PREF_LAUNCH_IN_PROGRESS, false);
        if (active) {
            prefs.edit().putBoolean(PREF_LAUNCH_IN_PROGRESS, false).commit();
        }
        return active;
    }

    private static String exitReasonName(int reason) {
        if (Build.VERSION.SDK_INT < 30) return String.valueOf(reason);
        switch (reason) {
            case ApplicationExitInfo.REASON_EXIT_SELF: return "EXIT_SELF";
            case ApplicationExitInfo.REASON_SIGNALED: return "SIGNALED";
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "LOW_MEMORY";
            case ApplicationExitInfo.REASON_CRASH: return "JAVA_CRASH";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "NATIVE_CRASH";
            case ApplicationExitInfo.REASON_ANR: return "ANR";
            case ApplicationExitInfo.REASON_USER_REQUESTED: return "USER_REQUESTED";
            case ApplicationExitInfo.REASON_USER_STOPPED: return "USER_STOPPED";
            default: return "REASON_" + reason;
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Intent launch = getIntent();
        fromCrash = launch != null && launch.getBooleanExtra(EXTRA_FROM_CRASH, false);
        String extraRoot = launch != null ? launch.getStringExtra(OgdSetupActivity.EXTRA_GAME_ROOT) : null;
        gameRoot = OgdSetupActivity.resolveGameRoot(this, extraRoot);

        int pad = OgdDialogs.dp(this, 24);
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setGravity(Gravity.CENTER_HORIZONTAL);
        panel.setBackgroundColor(0xff101516);
        panel.setPadding(pad, OgdDialogs.dp(this, 14), pad, OgdDialogs.dp(this, 14));

        TextView title = new TextView(this);
        title.setText(fromCrash
                ? "Open Grim Dawn \u2014 Previous Crash Detected"
                : "Open Grim Dawn \u2014 Crash & Diagnostic Report");
        title.setTextSize(20);
        title.setTextColor(fromCrash ? 0xffffb480 : 0xffe5d3ad);
        title.setGravity(Gravity.CENTER);
        panel.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Creates a diagnostic .zip (logs, GPU/Mali caps, scaling.ini, Android exit trace) "
                + "to attach to a GitHub Issue. Zero game archives, PE binaries, or character saves are included.");
        subtitle.setTextSize(12);
        subtitle.setTextColor(0xffc9c0ae);
        subtitle.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        subLp.topMargin = OgdDialogs.dp(this, 6);
        panel.addView(subtitle, subLp);

        summaryView = new TextView(this);
        summaryView.setTextSize(11);
        summaryView.setTypeface(Typeface.MONOSPACE);
        summaryView.setTextColor(0xffece5d3);
        summaryView.setBackgroundColor(0xff161e20);
        summaryView.setPadding(pad / 2, OgdDialogs.dp(this, 8), pad / 2, OgdDialogs.dp(this, 8));
        LinearLayout.LayoutParams sumLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        sumLp.topMargin = OgdDialogs.dp(this, 10);
        panel.addView(summaryView, sumLp);

        statusView = new TextView(this);
        statusView.setTextSize(12);
        statusView.setTextColor(0xffd7bd7b);
        statusView.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        stLp.topMargin = OgdDialogs.dp(this, 8);
        panel.addView(statusView, stLp);

        int gap = OgdDialogs.dp(this, 10);

        LinearLayout row1 = new LinearLayout(this);
        row1.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams r1Lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        r1Lp.topMargin = OgdDialogs.dp(this, 10);
        panel.addView(row1, r1Lp);

        shareBtn = new Button(this);
        shareBtn.setText("Create & Share Report (.zip)");
        OgdDialogs.styleActionButton(shareBtn, true);
        shareBtn.setOnClickListener(v -> createReport(true));
        LinearLayout.LayoutParams b1 = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        row1.addView(shareBtn, b1);

        githubBtn = new Button(this);
        githubBtn.setText("Open GitHub Issue");
        OgdDialogs.styleActionButton(githubBtn, false);
        githubBtn.setOnClickListener(v -> createAndOpenGithub());
        LinearLayout.LayoutParams b2 = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        b2.leftMargin = gap;
        row1.addView(githubBtn, b2);

        LinearLayout row2 = new LinearLayout(this);
        row2.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams r2Lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        r2Lp.topMargin = OgdDialogs.dp(this, 8);
        panel.addView(row2, r2Lp);

        Button copyBtn = new Button(this);
        copyBtn.setText("Copy Summary");
        OgdDialogs.styleChoiceButton(copyBtn, false);
        copyBtn.setOnClickListener(v -> copySummaryToClipboard());
        LinearLayout.LayoutParams b3 = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        row2.addView(copyBtn, b3);

        boolean canLaunch = fromCrash && gameRoot != null && OgdSetupActivity.isBaseInstalled(gameRoot);
        Button setupBtn = new Button(this);
        setupBtn.setText("Open Setup");
        OgdDialogs.styleChoiceButton(setupBtn, false);
        setupBtn.setOnClickListener(v -> {
            Intent intent = new Intent(this, OgdSetupActivity.class);
            intent.putExtra("force_setup", true);
            if (gameRoot != null) {
                intent.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, gameRoot.getAbsolutePath());
            }
            startActivity(intent);
            finish();
        });
        LinearLayout.LayoutParams b4Setup = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        b4Setup.leftMargin = gap;
        row2.addView(setupBtn, b4Setup);

        if (canLaunch) {
            Button safeVkBtn = new Button(this);
            safeVkBtn.setText("Safe Vulkan");
            OgdDialogs.styleChoiceButton(safeVkBtn, false);
            safeVkBtn.setOnClickListener(v -> {
                enableSafeVulkan(gameRoot);
                OgdCrashReportActivity.markLaunchStarted(this);
                Intent intent = new Intent(this, OgdActivity.activityClassForRoot(gameRoot));
                intent.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, gameRoot.getAbsolutePath());
                startActivity(intent);
                finish();
            });
            LinearLayout.LayoutParams b4Safe = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            b4Safe.leftMargin = gap;
            row2.addView(safeVkBtn, b4Safe);
        }

        Button closeOrPlayBtn = new Button(this);
        closeOrPlayBtn.setText(canLaunch ? "Launch Game" : "Close");
        OgdDialogs.styleChoiceButton(closeOrPlayBtn, false);
        closeOrPlayBtn.setOnClickListener(v -> {
            if (canLaunch) {
                OgdCrashReportActivity.markLaunchStarted(this);
                Intent intent = new Intent(this, OgdActivity.activityClassForRoot(gameRoot));
                intent.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, gameRoot.getAbsolutePath());
                startActivity(intent);
            }
            finish();
        });
        LinearLayout.LayoutParams b4 = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        b4.leftMargin = gap;
        row2.addView(closeOrPlayBtn, b4);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(0xff101516);
        scroll.addView(panel);
        setContentView(scroll);

        cachedSummary = buildSummary(gameRoot);
        summaryView.setText(cachedSummary);
        statusView.setText(fromCrash
                ? "Tap 'Create & Share Report (.zip)' to save/send logs, or 'Open GitHub Issue' to file a bug."
                : "Ready to bundle diagnostic logs.");
    }

    private String buildSummary(File root) {
        StringBuilder sb = new StringBuilder();
        sb.append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL);
        if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL != null && !Build.SOC_MODEL.isEmpty()) {
            sb.append(" (SoC: ").append(Build.SOC_MODEL).append(')');
        }
        sb.append(" | HW: ").append(Build.HARDWARE).append('\n');
        sb.append("Android: ").append(Build.VERSION.RELEASE)
                .append(" (API ").append(Build.VERSION.SDK_INT).append(')');
        try {
            PackageInfo info = getPackageManager().getPackageInfo(getPackageName(), 0);
            sb.append(" | App: ").append(info.versionName);
        } catch (Exception ignored) {
        }
        sb.append('\n');

        boolean isSd = root != null && root.getAbsolutePath().startsWith("/storage/")
                && !root.getAbsolutePath().startsWith("/storage/emulated/");
        sb.append("Storage: ").append(root == null ? "unavailable" : (isSd ? "SD Card" : "Internal"))
                .append('\n');

        cachedGpuLine = "";
        if (root != null) {
            File infoFile = new File(root, "install_info.txt");
            if (infoFile.isFile()) {
                try (BufferedReader br = new BufferedReader(
                        new InputStreamReader(new FileInputStream(infoFile), StandardCharsets.UTF_8))) {
                    String line = br.readLine();
                    if (line != null && !line.trim().isEmpty()) {
                        sb.append("Install: ").append(line.trim()).append('\n');
                    }
                } catch (Exception ignored) {
                }
            }
            sb.append("Binaries: Engine.dll=[")
                    .append(OgdPeRebaser.describePeFile(new File(root, "rebased/Engine.dll")))
                    .append("] | Game.dll=[")
                    .append(OgdPeRebaser.describePeFile(new File(root, "rebased/Game.dll")))
                    .append("]\n");
            File vkLog = new File(root, "ogd_vulkan.log");
            appendMatchingLines(vkLog, sb, new String[]{
                    "GPU ", "GPU_DRIVER ", "GPU_CAPS ", "VULKAN_SAFE_MODE ", "AF device", "OGD_VK"
            }, 6);
            File rtLog = new File(root, "pc-runtime.log");
            appendMatchingLines(rtLog, sb, new String[]{
                    "OGD_APP ", "FATAL:", "OGD_AUTOPRESET:", "OGD_FONT", "OGD_WATCHDOG_ARMED",
                    "HANG_WATCHDOG:", "HANG_HLE:"
            }, 24);
            File ini = new File(root, "scaling.ini");
            if (ini.isFile()) {
                sb.append("scaling.ini: ");
                String inline = readCompactIni(ini);
                sb.append(inline).append('\n');
            }
        }

        if (Build.VERSION.SDK_INT >= 30) {
            try {
                ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
                List<ApplicationExitInfo> exits = am != null
                        ? am.getHistoricalProcessExitReasons(getPackageName(), 0, 5) : null;
                if (exits != null && !exits.isEmpty()) {
                    SimpleDateFormat fmt = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT);
                    ApplicationExitInfo e = exits.get(0);
                    sb.append("Latest exit: ").append(exitReasonName(e.getReason()))
                            .append(" status=").append(e.getStatus())
                            .append(" @ ").append(fmt.format(new Date(e.getTimestamp())));
                    if (e.getDescription() != null && !e.getDescription().isEmpty()) {
                        sb.append(" (").append(e.getDescription()).append(')');
                    }
                    sb.append('\n');
                }
            } catch (Exception ignored) {
            }
        }
        return sb.toString().trim();
    }

    private void appendMatchingLines(File logFile, StringBuilder sb, String[] prefixes, int maxLines) {
        if (!logFile.isFile()) return;
        int count = 0;
        try (BufferedReader br = new BufferedReader(
                new InputStreamReader(new FileInputStream(logFile), StandardCharsets.UTF_8))) {
            String line;
            while ((line = br.readLine()) != null) {
                for (String p : prefixes) {
                    if (line.contains(p)) {
                        String trimmed = line.trim();
                        if (p.equals("GPU ") && cachedGpuLine.isEmpty()) {
                            cachedGpuLine = trimmed;
                        }
                        sb.append(trimmed).append('\n');
                        count++;
                        break;
                    }
                }
                if (count >= maxLines) break;
            }
        } catch (IOException ignored) {
        }
    }

    private static String readCompactIni(File ini) {
        StringBuilder out = new StringBuilder();
        try (BufferedReader br = new BufferedReader(
                new InputStreamReader(new FileInputStream(ini), StandardCharsets.UTF_8))) {
            String line;
            while ((line = br.readLine()) != null) {
                line = line.trim();
                if (line.isEmpty() || line.startsWith("#") || line.startsWith("[")) continue;
                if (out.length() > 0) out.append(", ");
                out.append(line.replace(" = ", "="));
            }
        } catch (IOException ignored) {
        }
        return out.toString();
    }

    private void createReport(boolean shareAfter) {
        shareBtn.setEnabled(false);
        githubBtn.setEnabled(false);
        statusView.setText("Bundling diagnostic report...");
        new Thread(() -> {
            try {
                File report = OgdCrashReportProvider.reportFile(this);
                File parent = report.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new IOException("Cannot create diagnostics folder.");
                }
                File tmp = new File(parent, OgdCrashReportProvider.NAME + ".partial");
                try {
                    writeReport(tmp);
                    Os.rename(tmp.getPath(), report.getPath());
                } finally {
                    Files.deleteIfExists(tmp.toPath());
                }
                mainHandler.post(() -> {
                    shareBtn.setEnabled(true);
                    githubBtn.setEnabled(true);
                    if (shareAfter) {
                        shareReport(report);
                    }
                });
            } catch (Exception err) {
                mainHandler.post(() -> {
                    shareBtn.setEnabled(true);
                    githubBtn.setEnabled(true);
                    statusView.setText("Could not create report: " + err.getMessage());
                });
            }
        }, "ogd-crash-report").start();
    }

    private void createAndOpenGithub() {
        shareBtn.setEnabled(false);
        githubBtn.setEnabled(false);
        statusView.setText("Preparing diagnostics & opening GitHub Issue...");
        new Thread(() -> {
            File saved = null;
            try {
                File report = OgdCrashReportProvider.reportFile(this);
                File parent = report.getParentFile();
                if (parent != null && (parent.isDirectory() || parent.mkdirs())) {
                    File tmp = new File(parent, OgdCrashReportProvider.NAME + ".partial");
                    try {
                        writeReport(tmp);
                        Os.rename(tmp.getPath(), report.getPath());
                        saved = report;
                    } finally {
                        Files.deleteIfExists(tmp.toPath());
                    }
                }
            } catch (Exception ignored) {
            }
            final File finalReport = saved;
            mainHandler.post(() -> {
                shareBtn.setEnabled(true);
                githubBtn.setEnabled(true);
                openGithubIssue(finalReport);
            });
        }, "ogd-github-issue").start();
    }

    private void writeReport(File output) throws IOException {
        StringBuilder fullSummary = new StringBuilder();
        fullSummary.append("Open Grim Dawn Diagnostic Report\n");
        fullSummary.append("================================\n");
        fullSummary.append(buildSummary(gameRoot)).append("\n\n");
        appendExitHistory(fullSummary);

        try (ZipOutputStream zip = new ZipOutputStream(Files.newOutputStream(output.toPath()))) {
            zip.putNextEntry(new ZipEntry("report.txt"));
            zip.write(fullSummary.toString().getBytes(StandardCharsets.UTF_8));
            zip.closeEntry();

            if (gameRoot != null) {
                addLogTail(zip, new File(gameRoot, "scaling.ini"), "scaling.ini", 64 * 1024);
                addLogTail(zip, new File(gameRoot, "ogd_vulkan.log"), "ogd_vulkan.log", LOG_LIMIT);
                addLogTail(zip, new File(gameRoot, "pc-runtime.log"), "pc-runtime.log", LOG_LIMIT);
                addLogTail(zip, new File(gameRoot, "pc-runtime.prev.log"), "pc-runtime.prev.log", LOG_LIMIT);
            }
            addExitTraces(zip);
        }
    }

    private static void addLogTail(ZipOutputStream zip, File file, String entryName, long limit) throws IOException {
        if (!file.isFile()) return;
        zip.putNextEntry(new ZipEntry(entryName));
        try (RandomAccessFile input = new RandomAccessFile(file, "r")) {
            long len = input.length();
            long rem = Math.min(len, limit);
            input.seek(len - rem);
            byte[] buf = new byte[64 * 1024];
            int n;
            while (rem > 0 && (n = input.read(buf, 0, (int) Math.min(buf.length, rem))) != -1) {
                zip.write(buf, 0, n);
                rem -= n;
            }
        }
        zip.closeEntry();
    }

    private void appendExitHistory(StringBuilder sb) {
        if (Build.VERSION.SDK_INT < 30) {
            sb.append("Android exit history requires Android 11+.\n");
            return;
        }
        try {
            ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
            List<ApplicationExitInfo> exits = am != null
                    ? am.getHistoricalProcessExitReasons(getPackageName(), 0, 8) : null;
            sb.append("Recorded process exits: ").append(exits == null ? 0 : exits.size()).append('\n');
            if (exits != null) {
                for (ApplicationExitInfo e : exits) {
                    sb.append("  time=").append(e.getTimestamp())
                            .append(" reason=").append(exitReasonName(e.getReason()))
                            .append(" status=").append(e.getStatus())
                            .append(" detail=").append(e.getDescription()).append('\n');
                }
            }
        } catch (Exception ignored) {
        }
    }

    private void addExitTraces(ZipOutputStream zip) throws IOException {
        if (Build.VERSION.SDK_INT < 30) return;
        ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return;
        List<ApplicationExitInfo> exits = am.getHistoricalProcessExitReasons(getPackageName(), 0, 8);
        if (exits == null) return;
        int traces = 0;
        for (ApplicationExitInfo exit : exits) {
            if (traces >= 2) break;
            try (InputStream trace = exit.getTraceInputStream()) {
                if (trace == null) continue;
                String ext = exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE ? ".pb" : ".txt";
                zip.putNextEntry(new ZipEntry("android-exit-trace-" + (++traces) + ext));
                byte[] buf = new byte[64 * 1024];
                long rem = TRACE_LIMIT;
                int n;
                while (rem > 0 && (n = trace.read(buf, 0, (int) Math.min(buf.length, rem))) != -1) {
                    zip.write(buf, 0, n);
                    rem -= n;
                }
                zip.closeEntry();
            } catch (IOException ignored) {
            }
        }
    }

    private void shareReport(File reportFile) {
        if (isFinishing() || isDestroyed()) return;
        Uri uri = new Uri.Builder()
                .scheme("content")
                .authority(getPackageName() + ".crashreports")
                .path("latest")
                .build();
        try (InputStream check = getContentResolver().openInputStream(uri)) {
            if (check == null || check.read() != 'P' || check.read() != 'K') {
                throw new IOException("Report ZIP could not be opened.");
            }
        } catch (IOException error) {
            statusView.setText(error.getMessage());
            return;
        }
        Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("application/zip");
        send.putExtra(Intent.EXTRA_STREAM, uri);
        send.putExtra(Intent.EXTRA_SUBJECT, "Open Grim Dawn Crash Report");
        send.putExtra(Intent.EXTRA_TEXT, cachedSummary);
        send.setClipData(ClipData.newRawUri(OgdCrashReportProvider.NAME, uri));
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivity(Intent.createChooser(send, "Share Open Grim Dawn Crash Report"));
        statusView.setText("Saved: " + reportFile.getAbsolutePath());
    }

    private void openGithubIssue(File savedReport) {
        String title = "[Crash] " + Build.MANUFACTURER + " " + Build.MODEL
                + (!cachedGpuLine.isEmpty() ? " - " + cachedGpuLine.replace("GPU ", "") : "");
        if (title.length() > 110) title = title.substring(0, 110);
        StringBuilder body = new StringBuilder();
        body.append("### What Happened\nDescribe what you were doing when the crash or visual issue occurred:\n\n");
        body.append("### Device & Diagnostics\n```\n").append(cachedSummary).append("\n```\n\n");
        body.append("### Attached Diagnostic ZIP\n");
        body.append("Please drag-and-drop / attach `open-grimdawn-crash-report.zip`");
        if (savedReport != null) {
            body.append(" from:\n`").append(savedReport.getAbsolutePath()).append("`");
        }
        body.append('\n');

        try {
            String url = GITHUB_ISSUES_URL
                    + "?title=" + URLEncoder.encode(title, "UTF-8")
                    + "&labels=" + URLEncoder.encode("bug,crash", "UTF-8")
                    + "&body=" + URLEncoder.encode(body.toString(), "UTF-8");
            Intent browser = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            startActivity(browser);
            statusView.setText(savedReport != null
                    ? "Opened GitHub Issues. Attach: " + savedReport.getAbsolutePath()
                    : "Opened GitHub Issues.");
        } catch (Exception err) {
            statusView.setText("Could not open browser: " + err.getMessage());
        }
    }

    private static void enableSafeVulkan(File root) {
        if (root == null) return;
        File ini = new File(root, "scaling.ini");
        StringBuilder out = new StringBuilder();
        if (ini.isFile()) {
            try (BufferedReader br = new BufferedReader(
                    new InputStreamReader(new FileInputStream(ini), StandardCharsets.UTF_8))) {
                String line;
                while ((line = br.readLine()) != null) {
                    String t = line.trim().toLowerCase(Locale.ROOT);
                    if (t.startsWith("safe_vulkan") || t.startsWith("upscaler")
                            || t.startsWith("3d_scale") || t.startsWith("present_mode")) {
                        continue;
                    }
                    out.append(line).append('\n');
                }
            } catch (Exception ignored) {
            }
        }
        out.append("safe_vulkan = 1\n");
        out.append("upscaler = none\n");
        out.append("3d_scale = 0\n");
        out.append("present_mode = fifo\n");
        try (FileOutputStream fos = new FileOutputStream(ini, false)) {
            fos.write(out.toString().getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    private void copySummaryToClipboard() {
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm != null) {
            String md = "### Device & Diagnostics\n```\n" + cachedSummary + "\n```\n";
            cm.setPrimaryClip(ClipData.newPlainText("Open Grim Dawn Diagnostics", md));
            statusView.setText("Copied diagnostic summary to clipboard.");
        }
    }
}
