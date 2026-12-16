package org.opengrimdawn.android;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.view.WindowManager;

import java.io.File;

/**
 * NativeActivity subclass that keeps immersive fullscreen and lets native Dear ImGui
 * launch OgdSetupActivity cleanly for Steam & GOG file / DLC management.
 */
public final class OgdActivity extends NativeActivity {
    private final Handler launchClearHandler = new Handler(Looper.getMainLooper());
    private final Runnable launchClearRunnable = () -> OgdCrashReportActivity.clearLaunchStarted(this);
    private OgdUpdateBadge updateBadge;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        applyImmersiveMode();
        updateBadge = OgdUpdateBadge.createHeadless(this);
        launchClearHandler.postDelayed(launchClearRunnable, 15000L);
    }

    @Override
    protected void onDestroy() {
        launchClearHandler.removeCallbacks(launchClearRunnable);
        if (updateBadge != null) updateBadge.destroy();
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
        }
    }

    public String getUpdateStatusText() {
        return updateBadge != null ? updateBadge.getStatusText() : "";
    }

    public String getUpdateDownloadUrl() {
        return updateBadge != null ? updateBadge.getDownloadUrl() : "";
    }

    public String getGameRoot() {
        Intent intent = getIntent();
        String extra = intent != null ? intent.getStringExtra(OgdSetupActivity.EXTRA_GAME_ROOT) : null;
        File root = OgdSetupActivity.resolveGameRoot(this, extra);
        if (root != null) {
            if (!root.exists()) root.mkdirs();
            OgdSetupActivity.saveGameRoot(this, root);
            return root.getAbsolutePath();
        }
        return null;
    }

    public void openSetup() {
        runOnUiThread(() -> {
            Intent i = new Intent(this, OgdSetupActivity.class);
            i.putExtra("force_setup", true);
            String root = getGameRoot();
            if (root != null) {
                i.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, root);
            }
            startActivity(i);
        });
    }

    public void openCrashReport() {
        runOnUiThread(() -> {
            Intent i = new Intent(this, OgdCrashReportActivity.class);
            String root = getGameRoot();
            if (root != null) {
                i.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, root);
            }
            startActivity(i);
        });
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveMode() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_FULLSCREEN
        );
    }
}
