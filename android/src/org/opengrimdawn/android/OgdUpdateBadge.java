package org.opengrimdawn.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.graphics.PixelFormat;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.IBinder;
import android.view.Gravity;
import android.view.WindowManager;
import android.widget.Button;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Checks GitHub latest stable release and opens the download page when tapped. */
final class OgdUpdateBadge {
    private static final String UP_TO_DATE = "Up To Date";
    private static final String REPO = "Mokomis/open-grimdawn-android";
    private static final String RELEASES = "https://github.com/" + REPO + "/releases";
    private static final Pattern STABLE_TAG = Pattern.compile("v?([0-9]{1,8})\\.([0-9]{1,8})\\.([0-9]{1,8})");

    private final Activity activity;
    private final Button button;
    private final boolean overlayOnlyOnUpdate;
    private boolean started;
    private boolean visible;
    private boolean hasFocus = true;
    private Uri download;

    private OgdUpdateBadge(Activity activity, boolean overlayOnlyOnUpdate) {
        this.activity = activity;
        this.overlayOnlyOnUpdate = overlayOnlyOnUpdate;
        this.button = makeButton("Checking for updates…", false);
        this.button.setOnClickListener(v -> open());
        this.button.setClickable(false);
    }

    static Button createInlineButton(Activity activity) {
        OgdUpdateBadge badge = new OgdUpdateBadge(activity, false);
        badge.startCheck();
        return badge.button;
    }

    static OgdUpdateBadge createOverlay(Activity activity) {
        OgdUpdateBadge badge = new OgdUpdateBadge(activity, true);
        badge.startCheck();
        return badge;
    }

    void onWindowFocusChanged(boolean focus) {
        hasFocus = focus;
        if (overlayOnlyOnUpdate) {
            showOverlay(focus);
        }
    }

    void destroy() {
        showOverlay(false);
    }

    private Button makeButton(String text, boolean highlight) {
        Button action = new Button(activity);
        action.setTextSize(12);
        action.setAllCaps(false);
        action.setSingleLine(true);
        action.setText(text);
        styleButton(action, highlight);
        action.setPadding(dp(12), 0, dp(12), 0);
        action.setMinHeight(dp(34));
        action.setMinimumHeight(dp(34));
        return action;
    }

    private void styleButton(Button action, boolean highlight) {
        action.setTextColor(highlight ? 0xfffff0cc : 0xffc9c0ae);
        GradientDrawable border = new GradientDrawable();
        border.setColor(highlight ? 0xf03b2316 : 0xe5121919);
        border.setStroke(dp(1), highlight ? 0xffd7bd7b : 0xff7c6d4e);
        border.setCornerRadius(dp(4));
        action.setBackground(border);
    }

    private int dp(int value) {
        return Math.round(value * activity.getResources().getDisplayMetrics().density);
    }

    private void showOverlay(boolean show) {
        if (show == visible) return;
        if (!show) {
            try {
                activity.getWindowManager().removeViewImmediate(button);
            } catch (Exception ignored) {
            }
            visible = false;
            return;
        }
        if (activity.isDestroyed() || activity.isFinishing()) return;
        IBinder token = activity.getWindow().getDecorView().getWindowToken();
        if (token == null) return;
        WindowManager.LayoutParams params = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.WRAP_CONTENT, dp(34),
                WindowManager.LayoutParams.TYPE_APPLICATION_PANEL,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
                PixelFormat.TRANSLUCENT);
        params.token = token;
        params.gravity = Gravity.TOP | Gravity.RIGHT;
        params.x = dp(12);
        params.y = dp(8);
        try {
            activity.getWindowManager().addView(button, params);
            visible = true;
        } catch (Exception ignored) {
        }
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
        activity.runOnUiThread(() -> {
            if (activity.isDestroyed()) return;
            download = target;
            button.setText(text);
            button.setClickable(target != null);
            styleButton(button, target != null);
            if (overlayOnlyOnUpdate && hasFocus) {
                showOverlay(true);
            }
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

    private void open() {
        if (download == null) return;
        try {
            activity.startActivity(new Intent(Intent.ACTION_VIEW, download));
        } catch (ActivityNotFoundException error) {
            OgdDialogs.show(new AlertDialog.Builder(activity)
                    .setTitle("Open Grim Dawn updates")
                    .setMessage("Open " + RELEASES + " in a browser.")
                    .setPositiveButton("OK", null));
        }
    }
}
