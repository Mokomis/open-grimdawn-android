package org.opengrimdawn.android;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.ColorStateList;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.CombinedVibration;
import android.os.Handler;
import android.os.Looper;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.text.InputType;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;

import java.io.File;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * NativeActivity subclass that keeps immersive fullscreen and lets native Dear ImGui
 * launch OgdSetupActivity cleanly for Steam & GOG file / DLC management.
 */
public class OgdActivity extends NativeActivity {

    static Class<? extends OgdActivity> activityClassForRoot(File root) {
        if (root != null && "steam".equalsIgnoreCase(root.getName())) {
            return OgdSteamActivity.class;
        }
        return OgdActivity.class;
    }
    private final Handler launchClearHandler = new Handler(Looper.getMainLooper());
    private volatile String pendingTextInput = null;
    private AlertDialog textPrompt;
    private final AtomicBoolean driverDownloading = new AtomicBoolean(false);
    private volatile String driverDownloadStatus = "";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        applyImmersiveMode();
    }

    @Override
    protected void onStop() {
        super.onStop();
        triggerAutoSaveBackup();
    }

    @Override
    protected void onDestroy() {
        triggerAutoSaveBackup();
        if (textPrompt != null && textPrompt.isShowing()) textPrompt.dismiss();
        super.onDestroy();
    }

    private void triggerAutoSaveBackup() {
        if (!OgdSaveBackupManager.isEnabled(this)) return;
        File root = OgdSetupActivity.resolveGameRoot(this, null);
        String edition = (this instanceof OgdSteamActivity) ? "steam" : "gog";
        OgdSaveBackupManager.backupAsync(getApplicationContext(), root, edition, false, null);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
        }
    }

    public void markFirstFramePresented() {
        runOnUiThread(() -> OgdCrashReportActivity.clearLaunchStarted(this));
    }

    public String getUpdateStatusText() {
        return "";
    }

    public String getUpdateDownloadUrl() {
        return "";
    }

    public String getSelectedDriverDir() {
        return OgdDriverManager.getSelectedDriverDir(this);
    }

    public String getSelectedDriverLib() {
        return OgdDriverManager.getSelectedDriverLib(this);
    }

    public String getSelectedDriverName() {
        return OgdDriverManager.getSelectedDriverName(this);
    }

    public String getNativeLibDir() {
        return OgdDriverManager.getNativeLibDir(this);
    }

    public String getDriverTmpDir() {
        return OgdDriverManager.getDriverTmpDir(this);
    }

    public String getDriverList() {
        return OgdDriverManager.formatDriverList(this);
    }

    public void selectDriverId(String id) {
        OgdDriverManager.setSelectedDriverId(this, id);
    }

    public String getDriverDownloadStatus() {
        return driverDownloadStatus;
    }

    public void downloadLatestTurnip() {
        if (!driverDownloading.compareAndSet(false, true)) return;
        driverDownloadStatus = "Checking GitHub for latest Turnip...";
        new Thread(() -> {
            try {
                OgdDriverManager.DriverInfo info = OgdDriverManager.downloadLatestTurnip(
                        this, status -> driverDownloadStatus = status);
                driverDownloadStatus = "Installed & selected: " + info.displayName()
                        + ". Tap Apply & Restart Game.";
            } catch (Exception e) {
                String msg = e.getMessage();
                driverDownloadStatus = "Download failed: "
                        + (msg != null && !msg.isEmpty() ? msg : e.getClass().getSimpleName());
            } finally {
                driverDownloading.set(false);
            }
        }, "OgdTurnipDownload").start();
    }

    public void restartGame() {
        runOnUiThread(() -> {
            OgdCrashReportActivity.clearLaunchStarted(this);
            Intent relaunch = new Intent(this, OgdRelaunchActivity.class);
            String root = getGameRoot();
            if (root != null) {
                relaunch.putExtra(OgdSetupActivity.EXTRA_GAME_ROOT, root);
            }
            startActivity(relaunch);
            finishAffinity();
            launchClearHandler.postDelayed(() -> Runtime.getRuntime().exit(0), 50L);
        });
    }

    public void openTextInput() {
        runOnUiThread(() -> {
            if (isFinishing() || isDestroyed()) return;
            if (textPrompt != null && textPrompt.isShowing()) return;
            EditText field = new EditText(this);
            field.setSingleLine(true);
            field.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
            field.setTextColor(0xffece5d3);
            field.setHint("Type text...");
            field.setHintTextColor(0xff908a7b);
            field.setBackgroundTintList(ColorStateList.valueOf(0xffaa9365));
            field.setImeOptions(EditorInfo.IME_ACTION_DONE
                    | EditorInfo.IME_FLAG_NO_EXTRACT_UI
                    | EditorInfo.IME_FLAG_NO_FULLSCREEN);
            int padding = OgdDialogs.dp(this, 24);
            field.setPadding(padding, padding / 2, padding, padding / 2);

            AlertDialog prompt = OgdDialogs.show(new AlertDialog.Builder(this)
                    .setTitle("Enter Text")
                    .setView(field)
                    .setCancelable(true)
                    .setNegativeButton("Cancel", null)
                    .setPositiveButton("OK", null), field);
            textPrompt = prompt;
            Window w = prompt.getWindow();
            if (w != null) {
                WindowManager.LayoutParams lp = w.getAttributes();
                lp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
                lp.y = OgdDialogs.dp(this, 16);
                w.setAttributes(lp);
            }
            final boolean[] resolved = {false};
            Runnable commit = () -> {
                if (resolved[0]) return;
                resolved[0] = true;
                synchronized (OgdActivity.this) {
                    pendingTextInput = "1:" + field.getText().toString();
                }
                InputMethodManager imm = (InputMethodManager) getSystemService(INPUT_METHOD_SERVICE);
                if (imm != null) imm.hideSoftInputFromWindow(field.getWindowToken(), 0);
                prompt.dismiss();
                applyImmersiveMode();
            };
            prompt.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> commit.run());
            field.setOnEditorActionListener((v, actionId, event) -> {
                boolean submit = actionId == EditorInfo.IME_ACTION_DONE
                        || actionId == EditorInfo.IME_ACTION_GO
                        || actionId == EditorInfo.IME_ACTION_SEND
                        || actionId == EditorInfo.IME_ACTION_NEXT
                        || actionId == EditorInfo.IME_ACTION_UNSPECIFIED
                        || (event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER
                            && event.getAction() == KeyEvent.ACTION_DOWN);
                if (!submit) return false;
                commit.run();
                return true;
            });
            field.setOnKeyListener((v, keyCode, event) -> {
                if ((keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_NUMPAD_ENTER)
                        && event.getAction() == KeyEvent.ACTION_UP) {
                    commit.run();
                    return true;
                }
                if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_BUTTON_B) {
                    if (event.getAction() == KeyEvent.ACTION_UP) {
                        prompt.dismiss();
                    }
                    return true;
                }
                if (KeyEvent.isGamepadButton(keyCode) || keyCode == KeyEvent.KEYCODE_DPAD_UP
                        || keyCode == KeyEvent.KEYCODE_DPAD_DOWN || keyCode == KeyEvent.KEYCODE_DPAD_LEFT
                        || keyCode == KeyEvent.KEYCODE_DPAD_RIGHT) {
                    return true;
                }
                return false;
            });
            prompt.setOnDismissListener(d -> {
                if (!resolved[0]) {
                    resolved[0] = true;
                    synchronized (OgdActivity.this) {
                        pendingTextInput = "0:";
                    }
                }
                if (textPrompt == prompt) textPrompt = null;
                applyImmersiveMode();
            });
            field.post(() -> {
                field.requestFocus();
                InputMethodManager imm = (InputMethodManager) getSystemService(INPUT_METHOD_SERVICE);
                if (imm != null && !imm.showSoftInput(field, InputMethodManager.SHOW_IMPLICIT)) {
                    imm.showSoftInput(field, InputMethodManager.SHOW_FORCED);
                }
            });
        });
    }

    public synchronized String consumeTextInput() {
        String s = pendingTextInput;
        pendingTextInput = null;
        return s != null ? s : "";
    }

    public String getBatteryTelemetry() {
        try {
            Intent bat = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (bat == null) return "-1:-1";
            int level = bat.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
            int scale = bat.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
            int pct = (level >= 0 && scale > 0) ? (level * 100 / scale) : -1;
            int tempTenths = bat.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, -1);
            return pct + ":" + tempTenths;
        } catch (Throwable t) {
            return "-1:-1";
        }
    }

    @SuppressWarnings("deprecation")
    public void triggerRumble(int durationMs, int lowAmp, int highAmp) {
        int dur = Math.max(15, Math.min(400, durationMs));
        int low = Math.max(0, Math.min(255, lowAmp));
        int high = Math.max(0, Math.min(255, highAmp));
        if (low == 0 && high == 0) return;

        try {
            int[] devIds = InputDevice.getDeviceIds();
            for (int id : devIds) {
                InputDevice dev = InputDevice.getDevice(id);
                if (dev == null) continue;
                int sources = dev.getSources();
                boolean isPad = ((sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD)
                        || ((sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK);
                if (!isPad) continue;

                if (Build.VERSION.SDK_INT >= 31) {
                    VibratorManager vm = dev.getVibratorManager();
                    int[] vIds = vm.getVibratorIds();
                    if (vIds != null && vIds.length >= 2) {
                        CombinedVibration.ParallelCombination combo = CombinedVibration.startParallel();
                        boolean added = false;
                        int amp0 = low > 0 ? low : high;
                        int amp1 = high > 0 ? high : low;
                        if (amp0 > 0) {
                            combo.addVibrator(vIds[0], VibrationEffect.createOneShot(dur, amp0));
                            added = true;
                        }
                        if (amp1 > 0) {
                            combo.addVibrator(vIds[1], VibrationEffect.createOneShot(dur, amp1));
                            added = true;
                        }
                        if (added) {
                            vm.vibrate(combo.combine());
                            return;
                        }
                    } else if (vIds != null && vIds.length == 1) {
                        vm.vibrate(CombinedVibration.createParallel(
                                VibrationEffect.createOneShot(dur, Math.max(low, high))));
                        return;
                    }
                }
                Vibrator padVib = dev.getVibrator();
                if (padVib != null && padVib.hasVibrator()) {
                    int amp = padVib.hasAmplitudeControl()
                            ? Math.max(low, high) : VibrationEffect.DEFAULT_AMPLITUDE;
                    padVib.vibrate(VibrationEffect.createOneShot(dur, amp));
                    return;
                }
            }

            Vibrator sysVib = null;
            if (Build.VERSION.SDK_INT >= 31) {
                VibratorManager vm = (VibratorManager) getSystemService(VIBRATOR_MANAGER_SERVICE);
                if (vm != null) sysVib = vm.getDefaultVibrator();
            } else {
                sysVib = (Vibrator) getSystemService(VIBRATOR_SERVICE);
            }
            if (sysVib != null && sysVib.hasVibrator()) {
                int amp = sysVib.hasAmplitudeControl()
                        ? Math.max(low, high) : VibrationEffect.DEFAULT_AMPLITUDE;
                sysVib.vibrate(VibrationEffect.createOneShot(dur, amp));
            }
        } catch (Throwable ignored) {
        }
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
