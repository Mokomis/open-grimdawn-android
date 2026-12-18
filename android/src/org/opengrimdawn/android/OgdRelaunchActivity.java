package org.opengrimdawn.android;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

import java.io.File;

/**
 * Runs in an isolated :relaunch process to cleanly restart OgdActivity or OgdSteamActivity after
 * the main process exits (e.g. switching Vulkan drivers).
 */
public final class OgdRelaunchActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        final String gameRoot = getIntent() != null
                ? getIntent().getStringExtra(OgdSetupActivity.EXTRA_GAME_ROOT) : null;
        final File rootFile = (gameRoot != null && !gameRoot.isEmpty()) ? new File(gameRoot) : null;
        Handler h = new Handler(Looper.getMainLooper());
        h.postDelayed(() -> {
            Intent next = new Intent(this, OgdActivity.activityClassForRoot(rootFile));
            next.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            if (gameRoot != null && !gameRoot.isEmpty()) {
                next.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, gameRoot);
            }
            startActivity(next);
            finish();
            h.postDelayed(() -> Runtime.getRuntime().exit(0), 150L);
        }, 300L);
    }
}
