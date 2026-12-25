package org.opengrimdawn.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.provider.Settings;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Checks GitHub latest stable release and provides a safe 1-tap in-app APK updater with browser fallback. */
final class OgdUpdateBadge {
    private static final String UP_TO_DATE = "Up To Date";
    private static final String REPO = "Mokomis/open-grimdawn-android";
    private static final String RELEASES = "https://github.com/" + REPO + "/releases";
    private static final Pattern STABLE_TAG = Pattern.compile("v?([0-9]{1,8})\\.([0-9]{1,8})\\.([0-9]{1,8})");
    private static final long MAX_APK_BYTES = 256L * 1024L * 1024L;
    private static final int MAX_REDIRECTS = 5;

    private final Activity activity;
    private final Button button;
    private boolean started;
    private volatile String statusText = "Checking...";
    private volatile String downloadUrl = "";
    private volatile String latestTag = "";
    private volatile String releaseNotes = "";
    private volatile String apkDownloadUrl = "";
    private volatile long apkSizeBytes = -1L;
    private Uri download;
    private volatile boolean pendingInstall = false;
    private AlertDialog progressDialog;

    private OgdUpdateBadge(Activity activity, boolean inline) {
        this.activity = activity;
        this.button = inline ? makeButton("Checking for updates\u2026", false) : null;
        if (this.button != null) {
            this.button.setOnClickListener(v -> open());
            this.button.setClickable(false);
        }
    }

    static Button createInlineButton(Activity activity) {
        OgdUpdateBadge badge = new OgdUpdateBadge(activity, true);
        badge.startCheck();
        return badge.button;
    }

    static OgdUpdateBadge createHeadless(Activity activity) {
        OgdUpdateBadge badge = new OgdUpdateBadge(activity, false);
        badge.startCheck();
        return badge;
    }

    static void cleanupStaleApks(Context context) {
        if (context == null) return;
        File dir = OgdApkUpdateProvider.updatesDir(context);
        if (!dir.isDirectory()) return;
        File[] files = dir.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (f.isFile()) {
                //noinspection ResultOfMethodCallIgnored
                f.delete();
            }
        }
    }

    String getStatusText() {
        return statusText;
    }

    String getDownloadUrl() {
        return downloadUrl;
    }

    void openDownload() {
        if (download == null && downloadUrl != null && !downloadUrl.isEmpty()) {
            download = Uri.parse(downloadUrl);
        }
        open();
    }

    void maybeResumePendingInstall() {
        if (!pendingInstall) return;
        if (activity.getPackageManager().canRequestPackageInstalls()) {
            pendingInstall = false;
            File apk = OgdApkUpdateProvider.apkFile(activity);
            if (apk.isFile() && apk.length() > 0L) {
                launchInstaller(apk);
            }
        }
    }

    void destroy() {
        if (progressDialog != null && progressDialog.isShowing()) {
            progressDialog.dismiss();
        }
        progressDialog = null;
    }

    private Button makeButton(String text, boolean highlight) {
        Button action = new Button(activity);
        action.setTextSize(12);
        action.setAllCaps(false);
        action.setSingleLine(true);
        action.setText(text);
        styleButton(action, highlight);
        action.setPadding(dp(12), 0, dp(12), 0);
        action.setMinHeight(dp(42));
        action.setMinimumHeight(dp(42));
        return action;
    }

    private void styleButton(Button action, boolean highlight) {
        action.setTextColor(highlight ? 0xfffff0cc : 0xffdcd3c0);
        GradientDrawable border = new GradientDrawable();
        border.setColor(highlight ? 0xdd3b2316 : 0xbb141c1e);
        border.setStroke(dp(1), highlight ? 0xffd7bd7b : 0x66aa9365);
        border.setCornerRadius(dp(6));
        action.setBackground(border);
    }

    private int dp(int value) {
        return Math.round(value * activity.getResources().getDisplayMetrics().density);
    }

    private void startCheck() {
        if (started) return;
        started = true;
        new Thread(this::check, "ogd-release-check").start();
    }

    private void check() {
        HttpURLConnection connection = null;
        String message = "No Updates";
        Uri release = null;
        String foundTag = "";
        String foundNotes = "";
        String foundApkUrl = "";
        long foundApkSize = -1L;
        try {
            String version = activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0).versionName;
            connection = (HttpURLConnection) new URL("https://api.github.com/repos/" + REPO + "/releases/latest").openConnection();
            connection.setConnectTimeout(5000);
            connection.setReadTimeout(5000);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestProperty("Accept", "application/vnd.github+json");
            connection.setRequestProperty("User-Agent", "OpenGrimDawn-Android/" + version);
            int status = connection.getResponseCode();
            if (status == 200) {
                JSONObject latest = new JSONObject(readResponse(connection));
                String tag = latest.getString("tag_name");
                Uri page = Uri.parse(latest.getString("html_url"));
                if (!latest.optBoolean("draft") && !latest.optBoolean("prerelease")
                        && STABLE_TAG.matcher(tag).matches() && STABLE_TAG.matcher(version).matches()
                        && allowed(page)) {
                    if (newer(tag, version)) {
                        message = "OGD Update Available";
                        release = page;
                        foundTag = tag;
                        foundNotes = formatReleaseNotes(latest.optString("body", ""));
                        JSONArray assets = latest.optJSONArray("assets");
                        if (assets != null) {
                            for (int i = 0; i < assets.length(); i++) {
                                JSONObject asset = assets.optJSONObject(i);
                                if (asset == null) continue;
                                String name = asset.optString("name", "");
                                String url = asset.optString("browser_download_url", "");
                                if (name.toLowerCase(Locale.ROOT).endsWith(".apk")
                                        && !url.isEmpty() && allowedApkUrl(Uri.parse(url))) {
                                    foundApkUrl = url;
                                    foundApkSize = asset.optLong("size", -1L);
                                    break;
                                }
                            }
                        }
                    } else {
                        message = UP_TO_DATE;
                    }
                }
            }
        } catch (Exception error) {
            android.util.Log.i("OgdUpdates", "GitHub release check unavailable", error);
        } finally {
            if (connection != null) connection.disconnect();
        }
        final String text = message;
        final Uri target = release;
        statusText = text;
        downloadUrl = (target != null) ? target.toString() : "";
        latestTag = foundTag;
        releaseNotes = foundNotes;
        apkDownloadUrl = foundApkUrl;
        apkSizeBytes = foundApkSize;
        if (button == null) return;
        activity.runOnUiThread(() -> {
            if (activity.isDestroyed()) return;
            download = target;
            button.setText(text);
            button.setClickable(target != null);
            styleButton(button, target != null);
        });
    }

    private static String readResponse(HttpURLConnection connection) throws IOException {
        try (InputStream input = connection.getInputStream(); ByteArrayOutputStream response = new ByteArrayOutputStream()) {
            byte[] buffer = new byte[8192];
            int count;
            while ((count = input.read(buffer)) != -1) {
                if (response.size() + count > 262144) throw new IOException("GitHub release response exceeded 256 KiB");
                response.write(buffer, 0, count);
            }
            return new String(response.toByteArray(), StandardCharsets.UTF_8);
        }
    }

    private static boolean newer(String release, String installed) {
        Matcher latest = STABLE_TAG.matcher(release);
        Matcher current = STABLE_TAG.matcher(installed);
        if (!latest.matches() || !current.matches()) return false;
        for (int i = 1; i <= 3; i++) {
            int comparison = Integer.compare(Integer.parseInt(latest.group(i)), Integer.parseInt(current.group(i)));
            if (comparison != 0) return comparison > 0;
        }
        return false;
    }

    private static boolean allowed(Uri page) {
        return "https".equals(page.getScheme()) && "github.com".equals(page.getHost())
                && page.toString().startsWith(RELEASES + "/tag/");
    }

    private static boolean allowedApkUrl(Uri uri) {
        if (uri == null || !"https".equalsIgnoreCase(uri.getScheme())) return false;
        String host = uri.getHost();
        if (host == null) return false;
        String low = host.toLowerCase(Locale.ROOT);
        return "github.com".equals(low) || low.endsWith(".githubusercontent.com");
    }

    private static String formatReleaseNotes(String raw) {
        if (raw == null) return "";
        String text = raw.replace("\r\n", "\n").replace('\r', '\n').trim();
        if (text.isEmpty()) return "";
        /* Convert markdown links [label](url) -> label */
        text = text.replaceAll("\\[([^\\]]+)\\]\\([^)]+\\)", "$1");
        StringBuilder out = new StringBuilder();
        int blankRun = 0;
        String[] lines = text.split("\n");
        for (String line : lines) {
            String t = line.trim();
            if (t.isEmpty()) {
                blankRun++;
                if (blankRun <= 1 && out.length() > 0) {
                    out.append('\n');
                }
                continue;
            }
            blankRun = 0;
            /* Strip leading markdown heading markers */
            if (t.startsWith("#")) {
                t = t.replaceFirst("^#+\\s*", "");
            } else if (t.startsWith("- ") || t.startsWith("* ")) {
                t = "\u2022 " + t.substring(2).trim();
            }
            /* Avoid duplicating the dialog's gold "What's New" header */
            if (out.length() == 0 && t.equalsIgnoreCase("What's New")) {
                continue;
            }
            /* Strip simple inline emphasis/code wrappers */
            t = t.replace("**", "").replace("__", "").replace("`", "");
            out.append(t).append('\n');
        }
        String cleaned = out.toString().trim();
        if (cleaned.length() > 4000) {
            cleaned = cleaned.substring(0, 4000).trim() + "\n\u2026";
        }
        return cleaned;
    }

    private View buildUpdateDialogContent(String headerText, boolean withProgress,
                                          TextView[] outStatusView, ProgressBar[] outBar) {
        LinearLayout root = new LinearLayout(activity);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(18), dp(10), dp(18), dp(8));

        TextView status = new TextView(activity);
        status.setText(headerText);
        status.setTextSize(13);
        status.setTextColor(0xffe7e2d8);
        root.addView(status, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        if (outStatusView != null && outStatusView.length > 0) {
            outStatusView[0] = status;
        }

        if (withProgress) {
            ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
            bar.setMax(100);
            bar.setProgress(0);
            bar.setIndeterminate(true);
            bar.setProgressTintList(ColorStateList.valueOf(0xffd7bd7b));
            bar.setIndeterminateTintList(ColorStateList.valueOf(0xffd7bd7b));
            bar.setProgressBackgroundTintList(ColorStateList.valueOf(0x44aa9365));
            LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            bp.topMargin = dp(8);
            root.addView(bar, bp);
            if (outBar != null && outBar.length > 0) {
                outBar[0] = bar;
            }
        }

        String notes = releaseNotes;
        if (notes != null && !notes.isEmpty()) {
            TextView heading = new TextView(activity);
            heading.setText("What's New");
            heading.setTextSize(12.5f);
            heading.setTextColor(0xffe5c98b);
            heading.setTypeface(Typeface.SERIF, Typeface.BOLD);
            LinearLayout.LayoutParams hp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            hp.topMargin = dp(12);
            root.addView(heading, hp);

            ScrollView scroll = new ScrollView(activity);
            scroll.setBackground(OgdDialogs.makePanelCardBg(activity));
            scroll.setPadding(dp(10), dp(8), dp(10), dp(8));
            TextView body = new TextView(activity);
            body.setText(notes);
            body.setTextSize(12);
            body.setTextColor(0xffdcd3c0);
            body.setLineSpacing(0f, 1.15f);
            scroll.addView(body, new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            LinearLayout.LayoutParams sp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(170));
            sp.topMargin = dp(4);
            root.addView(scroll, sp);
        }

        return root;
    }

    private void open() {
        if (download == null && (apkDownloadUrl == null || apkDownloadUrl.isEmpty())) return;
        String installedVer = "";
        try {
            installedVer = activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0).versionName;
        } catch (Exception ignored) {
        }
        String tagLabel = (latestTag != null && !latestTag.isEmpty()) ? latestTag : "latest release";
        StringBuilder msg = new StringBuilder();
        msg.append("Installed: v").append(installedVer).append("\n");
        msg.append("Available: ").append(tagLabel);
        if (apkSizeBytes > 0L) {
            msg.append(String.format(Locale.ROOT, " (%.1f MB)", apkSizeBytes / (1024.0 * 1024.0)));
        }
        msg.append("\nIn-place updates preserve all installed game files and saves.");

        View content = buildUpdateDialogContent(msg.toString(), false, null, null);
        AlertDialog.Builder builder = new AlertDialog.Builder(activity)
                .setTitle("Update Available: " + tagLabel)
                .setView(content)
                .setNegativeButton("Later", null);

        if (apkDownloadUrl != null && !apkDownloadUrl.isEmpty()) {
            builder.setPositiveButton("Download & Update", (d, w) -> startApkDownload(tagLabel, apkDownloadUrl, apkSizeBytes));
            builder.setNeutralButton("Open on GitHub", (d, w) -> openBrowser());
        } else {
            builder.setPositiveButton("Open on GitHub", (d, w) -> openBrowser());
        }
        OgdDialogs.show(builder);
    }

    private void startApkDownload(String tagLabel, String initialUrl, long expectedSize) {
        final AtomicBoolean cancelled = new AtomicBoolean(false);
        final TextView[] statusHolder = new TextView[1];
        final ProgressBar[] barHolder = new ProgressBar[1];
        View content = buildUpdateDialogContent("Connecting to GitHub\u2026", true, statusHolder, barHolder);
        AlertDialog dialog = OgdDialogs.show(new AlertDialog.Builder(activity)
                .setTitle("Downloading " + tagLabel)
                .setView(content)
                .setCancelable(false)
                .setNegativeButton("Cancel", (d, w) -> cancelled.set(true)));
        progressDialog = dialog;

        new Thread(() -> {
            File dir = OgdApkUpdateProvider.updatesDir(activity);
            if (!dir.isDirectory() && !dir.mkdirs()) {
                postDownloadError("Cannot create temporary update directory.");
                return;
            }
            File tmp = new File(dir, OgdApkUpdateProvider.NAME + ".tmp");
            File dest = OgdApkUpdateProvider.apkFile(activity);
            if (tmp.exists()) //noinspection ResultOfMethodCallIgnored
                tmp.delete();

            HttpURLConnection conn = null;
            try {
                conn = openValidatedConnection(initialUrl);
                long total = conn.getContentLengthLong();
                if (total <= 0L) total = expectedSize;
                if (total > MAX_APK_BYTES) {
                    throw new IOException("APK exceeds maximum allowed size.");
                }
                long written = 0L;
                long lastUiUpdate = 0L;
                byte[] buf = new byte[64 * 1024];
                try (InputStream in = conn.getInputStream();
                     FileOutputStream out = new FileOutputStream(tmp)) {
                    int n;
                    while ((n = in.read(buf)) != -1) {
                        if (cancelled.get()) {
                            //noinspection ResultOfMethodCallIgnored
                            tmp.delete();
                            activity.runOnUiThread(this::dismissProgress);
                            return;
                        }
                        written += n;
                        if (written > MAX_APK_BYTES) {
                            throw new IOException("APK exceeded maximum allowed size.");
                        }
                        out.write(buf, 0, n);
                        long now = System.currentTimeMillis();
                        if (now - lastUiUpdate > 120L) {
                            lastUiUpdate = now;
                            final long wSnap = written;
                            final long tSnap = total;
                            activity.runOnUiThread(() -> {
                                if (progressDialog != null && progressDialog.isShowing()) {
                                    TextView sv = statusHolder[0];
                                    ProgressBar pb = barHolder[0];
                                    if (tSnap > 0L) {
                                        int pct = (int) Math.min(100L, (wSnap * 100L) / tSnap);
                                        if (sv != null) {
                                            sv.setText(String.format(Locale.ROOT,
                                                    "Downloading %s\u2026 %d%% (%.1f / %.1f MB)",
                                                    tagLabel, pct, wSnap / (1024.0 * 1024.0), tSnap / (1024.0 * 1024.0)));
                                        }
                                        if (pb != null) {
                                            pb.setIndeterminate(false);
                                            pb.setProgress(pct);
                                        }
                                    } else {
                                        if (sv != null) {
                                            sv.setText(String.format(Locale.ROOT,
                                                    "Downloading %s\u2026 %.1f MB",
                                                    tagLabel, wSnap / (1024.0 * 1024.0)));
                                        }
                                        if (pb != null) {
                                            pb.setIndeterminate(true);
                                        }
                                    }
                                }
                            });
                        }
                    }
                }
                if (dest.exists()) //noinspection ResultOfMethodCallIgnored
                    dest.delete();
                if (!tmp.renameTo(dest)) {
                    throw new IOException("Failed to finalize downloaded APK.");
                }

                verifyAndInstall(dest);
            } catch (Exception ex) {
                //noinspection ResultOfMethodCallIgnored
                tmp.delete();
                //noinspection ResultOfMethodCallIgnored
                dest.delete();
                if (!cancelled.get()) {
                    postDownloadError("Update download failed: " + ex.getMessage());
                } else {
                    activity.runOnUiThread(this::dismissProgress);
                }
            } finally {
                if (conn != null) conn.disconnect();
            }
        }, "ogd-apk-download").start();
    }

    private static HttpURLConnection openValidatedConnection(String startUrl) throws IOException {
        String current = startUrl;
        for (int i = 0; i <= MAX_REDIRECTS; i++) {
            Uri uri = Uri.parse(current);
            if (!allowedApkUrl(uri)) {
                throw new IOException("Blocked untrusted download host: " + uri.getHost());
            }
            HttpURLConnection conn = (HttpURLConnection) new URL(current).openConnection();
            conn.setConnectTimeout(15000);
            conn.setReadTimeout(30000);
            conn.setInstanceFollowRedirects(false);
            conn.setRequestProperty("User-Agent", "OpenGrimDawn-Android-Updater");
            int code = conn.getResponseCode();
            if (code == HttpURLConnection.HTTP_OK) {
                return conn;
            }
            if (code == HttpURLConnection.HTTP_MOVED_TEMP
                    || code == HttpURLConnection.HTTP_MOVED_PERM
                    || code == HttpURLConnection.HTTP_SEE_OTHER
                    || code == 307 || code == 308) {
                String loc = conn.getHeaderField("Location");
                conn.disconnect();
                if (loc == null || loc.isEmpty()) throw new IOException("Invalid redirect");
                current = new URL(new URL(current), loc).toString();
                continue;
            }
            conn.disconnect();
            throw new IOException("HTTP " + code);
        }
        throw new IOException("Too many redirects");
    }

    private void verifyAndInstall(File apk) {
        PackageManager pm = activity.getPackageManager();
        PackageInfo archive = pm.getPackageArchiveInfo(apk.getAbsolutePath(), 0);
        long installedCode;
        try {
            installedCode = pm.getPackageInfo(activity.getPackageName(), 0).getLongVersionCode();
        } catch (Exception e) {
            //noinspection ResultOfMethodCallIgnored
            apk.delete();
            postDownloadError("Cannot verify installed package version.");
            return;
        }
        if (archive == null || !activity.getPackageName().equals(archive.packageName)) {
            //noinspection ResultOfMethodCallIgnored
            apk.delete();
            postDownloadError("Downloaded APK package name does not match Open Grim Dawn.");
            return;
        }
        if (archive.getLongVersionCode() <= installedCode) {
            //noinspection ResultOfMethodCallIgnored
            apk.delete();
            postDownloadError("Downloaded APK is not newer than the installed version.");
            return;
        }
        activity.runOnUiThread(() -> {
            dismissProgress();
            if (activity.isDestroyed()) return;
            if (!pm.canRequestPackageInstalls()) {
                pendingInstall = true;
                OgdDialogs.show(new AlertDialog.Builder(activity)
                        .setTitle("Allow App Installs")
                        .setMessage("Android requires a one-time permission to install updates from Open Grim Dawn.\n\nEnable \"Allow from this source\", then return here to finish updating.")
                        .setPositiveButton("Open Settings", (d, w) -> {
                            try {
                                Intent i = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                                        Uri.parse("package:" + activity.getPackageName()));
                                activity.startActivity(i);
                            } catch (Exception ex) {
                                pendingInstall = false;
                                openBrowser();
                            }
                        })
                        .setNeutralButton("Open on GitHub", (d, w) -> {
                            pendingInstall = false;
                            openBrowser();
                        })
                        .setNegativeButton("Cancel", (d, w) -> pendingInstall = false));
                return;
            }
            launchInstaller(apk);
        });
    }

    private void launchInstaller(File apk) {
        try {
            Intent install = new Intent(Intent.ACTION_VIEW);
            install.setDataAndType(OgdApkUpdateProvider.contentUri(activity),
                    "application/vnd.android.package-archive");
            install.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            activity.startActivity(install);
        } catch (Exception ex) {
            postDownloadError("Could not launch installer: " + ex.getMessage());
        }
    }

    private void postDownloadError(String message) {
        activity.runOnUiThread(() -> {
            dismissProgress();
            if (activity.isDestroyed()) return;
            OgdDialogs.show(new AlertDialog.Builder(activity)
                    .setTitle("Update Failed")
                    .setMessage(message + "\n\nYou can still install manually from GitHub.")
                    .setPositiveButton("Open on GitHub", (d, w) -> openBrowser())
                    .setNegativeButton("OK", null));
        });
    }

    private void dismissProgress() {
        if (progressDialog != null && progressDialog.isShowing()) {
            progressDialog.dismiss();
        }
        progressDialog = null;
    }

    private void openBrowser() {
        Uri target = (download != null) ? download : Uri.parse(RELEASES);
        try {
            activity.startActivity(new Intent(Intent.ACTION_VIEW, target));
        } catch (ActivityNotFoundException error) {
            OgdDialogs.show(new AlertDialog.Builder(activity)
                    .setTitle("Open Grim Dawn updates")
                    .setMessage("Open " + RELEASES + " in a browser.")
                    .setPositiveButton("OK", null));
        }
    }
}
