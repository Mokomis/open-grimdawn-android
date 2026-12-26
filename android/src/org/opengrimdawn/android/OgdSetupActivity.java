package org.opengrimdawn.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Typeface;
import android.graphics.drawable.ClipDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import org.opengrimdawn.android.installer.OgdEditionInstaller;
import org.opengrimdawn.android.installer.OgdEditionRegistry;
import org.opengrimdawn.android.installer.steam.OgdSteamInstaller;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Edition-isolated Setup Wizard and install manager activity.
 * Auto-launches OgdActivity when base game files are already present unless force_setup=true.
 */
public final class OgdSetupActivity extends Activity {
    private static final int REQ_WIZARD_PRIMARY_TREE = 101;
    private static final int REQ_EXPORT_SAVES = 102;
    private static final int REQ_IMPORT_SAVES = 103;
    private static final int REQ_IMPORT_DRIVER_NOW = 104;
    private static final int REQ_WIZARD_EXTRA_DLC = 105;
    private static final int REQ_WIZARD_SAVE_RESTORE = 106;
    private static final int REQ_WIZARD_DRIVER_ZIP = 107;
    private static final int REQ_MANAGE_IMPORT_TREE = 108;
    private static final int REQ_INSTALL_RAINBOW_ZIP = 109;
    private static final int REQ_INSTALL_MOD_ZIP = 110;
    private static final int REQ_SET_AUTO_BACKUP_DIR = 112;

    private static final String DIR_MIME = DocumentsContract.Document.MIME_TYPE_DIR;
    private static final String SAVE_REL_PATH = "Users/GrimDawn/Documents/My Games/Grim Dawn/save";
    private static final String OPTIONS_REL_PATH = "Users/GrimDawn/Documents/My Games/Grim Dawn/Settings/options.txt";

    static final String PREFS_NAME = "ogd_prefs";
    static final String PREF_GAME_ROOT = "game_root";
    static final String PREF_EDITION = "game_edition";
    static final String PREF_INSTALL_SCHEMA = "install_schema";
    static final int CURRENT_INSTALL_SCHEMA = 2;
    private static final String LEGACY_SAVES_BACKUP_DIR = "_legacy_saves_backup";
    static final String EXTRA_GAME_ROOT = "game_root";

    private static final int PAGE_HOME = 0;
    private static final int PAGE_INSTALL = 1;
    private static final int PAGE_MODS = 2;
    private static final int PAGE_SAVES = 3;
    private static final int PAGE_SETTINGS = 4;

    private static final int STEP_EDITION = 1;
    private static final int STEP_STORAGE = 2;
    private static final int STEP_FOLDERS = 3;
    private static final int STEP_DRIVER = 4;
    private static final int STEP_SHADERS = 5;
    private static final int STEP_INSTALL = 6;

    private static final int DRIVER_SYSTEM = 0;
    private static final int DRIVER_DOWNLOAD_TURNIP = 1;
    private static final int DRIVER_IMPORT_ZIP = 2;
    private static final int DRIVER_EXISTING = 3;

    private static final Set<String> GAME_SUBDIRS = new HashSet<>(Arrays.asList(
            "database", "resources", "video", "mods", "dlc",
            "survivalmode1", "survivalmode2", "survivalmode3",
            "gdx1", "gdx2", "gdx3"
    ));
    private static final Set<String> DLC_BUNDLE_SUBDIRS = new HashSet<>(Arrays.asList(
            "mods", "dlc",
            "survivalmode1", "survivalmode2", "survivalmode3",
            "gdx1", "gdx2", "gdx3"
    ));

    static final class StorageTarget {
        final File dir;
        final String label;
        final boolean isSdCard;

        StorageTarget(File dir, String label, boolean isSdCard) {
            this.dir = dir;
            this.label = label;
            this.isSdCard = isSdCard;
        }
    }

    private static final class DocEntry {
        final String id;
        final String name;
        final boolean isDir;
        final long size;

        DocEntry(String id, String name, boolean isDir, long size) {
            this.id = id;
            this.name = name;
            this.isDir = isDir;
            this.size = size;
        }
    }

    private static final class FolderInspection {
        Uri treeUri;
        boolean valid;
        boolean hasBase;
        boolean hasCrucible;
        String crucibleDetail = "";
        boolean hasGdx1, hasGdx2, hasGdx3;
        String standaloneDlc;
        boolean dlcBundle;
        String editionLabel = "";
        DocEntry[] peDocs;
        final List<String> binaryDetails = new ArrayList<>();
        final List<String> versionMismatches = new ArrayList<>();
        final List<String[]> copyPlan = new ArrayList<>();
        long totalBytes;
        String errorMessage;
    }

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService executor = Executors.newSingleThreadExecutor();

    private List<StorageTarget> storageTargets;
    private File selectedRoot;

    private LinearLayout rootPanel;
    private ImageView heroBgView;
    private View heroScrimView;
    private LinearLayout stepContainer;
    private LinearLayout footerRow;
    private TextView headerTitleView;
    private TextView headerSubView;

    /* Shared background-work state */
    private boolean busy;

    /* Launcher & page state */
    private int currentPage = PAGE_HOME;
    private boolean wizardMode;
    private boolean upgradeMigrationRequired;
    private boolean legacyInstallDetected;
    private int legacySaveFileCount;
    private int wizardStep = STEP_EDITION;
    private OgdUpdateBadge updateBadge;
    private View homeUpdateDot;
    private TextView homeUpdatePill;
    private android.animation.ObjectAnimator homeUpdatePulse;
    private TextView homeSettingsBtn;
    private Button homePrimaryBtn;
    private final Runnable updateDotPoll = new Runnable() {
        @Override
        public void run() {
            if (isFinishing() || isDestroyed() || updateBadge == null) return;
            refreshHomeUpdateDot();
            if ("Checking...".equals(updateBadge.getStatusText())) {
                mainHandler.postDelayed(this, 600);
            }
        }
    };
    private OgdEditionInstaller selectedEdition = OgdEditionRegistry.defaultEnabled();
    private int selectedStorageIndex = 0;
    private FolderInspection primaryInspection;
    private FolderInspection extraDlcInspection;
    private Uri queuedSaveTreeUri;
    private List<String[]> queuedSavePlan = new ArrayList<>();
    private String queuedSaveSummary = "";
    private int driverMode = DRIVER_SYSTEM;
    private String existingDriverId = "";
    private Uri queuedDriverZipUri;
    private String queuedDriverZipName = "";
    private boolean precompileShaders = true;
    private String uiScaleChoice = "0.82";
    private OgdGpuDetector.GpuInfo gpuInfo;
    private boolean safeVulkanMode;
    private int installProgressPermille;
    private String installStatusText = "";
    private boolean installFinished;
    private boolean installSucceeded;
    private ProgressBar wizardProgressBar;
    private TextView wizardInstallStatusView;
    private TextView stepStatusView;

    /* Manage-existing-install state */
    private TextView manageChecklistView;
    private TextView manageStatusView;
    private TextView managePathView;
    private TextView manageDriverView;

    static List<StorageTarget> getStorageTargets(Context ctx) {
        List<StorageTarget> targets = new ArrayList<>();
        File[] dirs = ctx.getExternalFilesDirs(null);
        int sdIndex = 0;
        if (dirs != null) {
            for (int i = 0; i < dirs.length; ++i) {
                File dir = dirs[i];
                if (dir == null) continue;
                String state = Environment.getExternalStorageState(dir);
                if (!Environment.MEDIA_MOUNTED.equals(state)) continue;
                if (!dir.exists()) dir.mkdirs();
                if (!dir.isDirectory()) continue;
                boolean isSd = i > 0;
                String label;
                if (!isSd) {
                    label = "Internal Storage";
                } else {
                    sdIndex++;
                    label = sdIndex == 1 ? "SD Card" : "SD Card " + sdIndex;
                }
                targets.add(new StorageTarget(dir, label, isSd));
            }
        }
        if (targets.isEmpty()) {
            File fallback = ctx.getExternalFilesDir(null);
            if (fallback != null) {
                if (!fallback.exists()) fallback.mkdirs();
                targets.add(new StorageTarget(fallback, "Internal Storage", false));
            }
        }
        return targets;
    }

    private static boolean matchesKnownRoot(List<StorageTarget> targets, String path) {
        if (path == null || path.isEmpty()) return false;
        File candidate = new File(path);
        String abs = candidate.getAbsolutePath();
        for (StorageTarget t : targets) {
            String base = t.dir.getAbsolutePath();
            if (abs.equals(base)) return true;
            for (OgdEditionInstaller ed : OgdEditionRegistry.all()) {
                if (abs.equals(new File(t.dir, ed.installSubdir()).getAbsolutePath())) {
                    return true;
                }
            }
        }
        return false;
    }

    static File resolveGameRoot(Context ctx, String preferredPath) {
        List<StorageTarget> targets = getStorageTargets(ctx);
        if (targets.isEmpty()) return ctx.getExternalFilesDir(null);

        if (matchesKnownRoot(targets, preferredPath)) {
            return new File(preferredPath);
        }

        SharedPreferences prefs = ctx.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String savedPath = prefs.getString(PREF_GAME_ROOT, null);
        if (matchesKnownRoot(targets, savedPath)) {
            return new File(savedPath);
        }

        for (StorageTarget t : targets) {
            for (OgdEditionInstaller ed : OgdEditionRegistry.all()) {
                File edDir = new File(t.dir, ed.installSubdir());
                if (isBaseInstalled(edDir)) return edDir;
            }
        }
        for (StorageTarget t : targets) {
            if (isBaseInstalled(t.dir)) return t.dir;
        }
        return new File(targets.get(0).dir, OgdEditionRegistry.defaultEnabled().installSubdir());
    }

    static void saveGameRoot(Context ctx, File root) {
        if (root == null) return;
        ctx.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putString(PREF_GAME_ROOT, root.getAbsolutePath())
                .apply();
    }

    private static void saveEditionId(Context ctx, String editionId) {
        if (editionId == null || editionId.isEmpty()) return;
        ctx.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putString(PREF_EDITION, editionId)
                .apply();
    }

    static String formatFreeSpace(File dir) {
        if (dir == null) return "?";
        try {
            StatFs fs = new StatFs(dir.getAbsolutePath());
            double gb = (double) fs.getAvailableBytes() / (1024.0 * 1024.0 * 1024.0);
            return String.format(Locale.ROOT, "%.1f GB free", gb);
        } catch (Exception ignored) {
            return "?";
        }
    }

    private static String formatSizeMB(long bytes) {
        double mb = (double) bytes / (1024.0 * 1024.0);
        if (mb >= 1024.0) {
            return String.format(Locale.ROOT, "%.2f GB", mb / 1024.0);
        }
        return String.format(Locale.ROOT, "%.1f MB", mb);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Intent launch = getIntent();
        if (!isTaskRoot() && launch != null && Intent.ACTION_MAIN.equals(launch.getAction())
                && launch.hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish();
            return;
        }

        boolean forceSetup = launch != null && launch.getBooleanExtra("force_setup", false);
        boolean startWizard = launch != null && launch.getBooleanExtra("start_wizard", false);
        boolean openCrashReport = launch != null && launch.getBooleanExtra("open_crash_report", false);

        storageTargets = getStorageTargets(this);
        String extraRoot = launch != null ? launch.getStringExtra(EXTRA_GAME_ROOT) : null;
        selectedRoot = resolveGameRoot(this, extraRoot);

        if (openCrashReport) {
            Intent cr = new Intent(this, OgdCrashReportActivity.class);
            cr.putExtra(OgdCrashReportActivity.EXTRA_FROM_CRASH,
                    launch.getBooleanExtra(OgdCrashReportActivity.EXTRA_FROM_CRASH, false));
            if (selectedRoot != null) cr.putExtra(EXTRA_GAME_ROOT, selectedRoot.getAbsolutePath());
            startActivity(cr);
            finish();
            return;
        }

        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        boolean needsSchemaUpgrade = prefs.getInt(PREF_INSTALL_SCHEMA, 0) < CURRENT_INSTALL_SCHEMA;

        if (!forceSetup && !needsSchemaUpgrade && isBaseInstalled(selectedRoot)) {
            ApplicationExitInfo crash = OgdCrashReportActivity.findUnseenCrash(this);
            boolean startupCrash = OgdCrashReportActivity.wasStartupCrash(this);
            if (crash != null || startupCrash) {
                if (crash != null) {
                    OgdCrashReportActivity.markCrashSeen(this, crash.getTimestamp());
                }
                Intent cr = new Intent(this, OgdCrashReportActivity.class);
                cr.putExtra(OgdCrashReportActivity.EXTRA_FROM_CRASH, true);
                if (selectedRoot != null) cr.putExtra(EXTRA_GAME_ROOT, selectedRoot.getAbsolutePath());
                startActivity(cr);
                finish();
                return;
            }
        }

        gpuInfo = OgdGpuDetector.detect(launch);
        initStateFromDevice();
        upgradeMigrationRequired = needsSchemaUpgrade;
        wizardMode = false;
        currentPage = (startWizard && !isBaseInstalled(selectedRoot)) ? PAGE_INSTALL : PAGE_HOME;
        updateBadge = OgdUpdateBadge.createHeadless(this);
        OgdUpdateBadge.cleanupStaleApks(this);

        buildShellLayout();
        renderUi();
        mainHandler.postDelayed(updateDotPoll, 700);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (updateBadge != null) {
            updateBadge.maybeResumePendingInstall();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        mainHandler.removeCallbacks(updateDotPoll);
        stopHomeUpdatePulse();
        if (updateBadge != null) updateBadge.destroy();
        executor.shutdownNow();
    }

    @Override
    public void onBackPressed() {
        if (busy) return;
        if (currentPage != PAGE_HOME) {
            currentPage = PAGE_HOME;
            wizardMode = false;
            renderUi();
            return;
        }
        super.onBackPressed();
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BUTTON_B && !busy && currentPage != PAGE_HOME) {
            currentPage = PAGE_HOME;
            wizardMode = false;
            renderUi();
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    private void initStateFromDevice() {
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String savedEd = prefs.getString(PREF_EDITION, "gog");
        OgdEditionInstaller ed = OgdEditionRegistry.byId(savedEd);
        if (ed.isEnabled()) selectedEdition = ed;

        if (selectedRoot != null && storageTargets != null) {
            String abs = selectedRoot.getAbsolutePath();
            for (int i = 0; i < storageTargets.size(); ++i) {
                if (abs.startsWith(storageTargets.get(i).dir.getAbsolutePath())) {
                    selectedStorageIndex = i;
                    break;
                }
            }
        }

        String selDriver = OgdDriverManager.getSelectedDriverId(this);
        if (selDriver != null && !selDriver.isEmpty()) {
            driverMode = DRIVER_EXISTING;
            existingDriverId = selDriver;
        } else {
            driverMode = DRIVER_SYSTEM;
        }

        precompileShaders = readPrecompileSetting(selectedRoot);
        safeVulkanMode = readSafeVulkanSetting(selectedRoot);
        uiScaleChoice = readUiScaleSetting(selectedRoot);
        detectLegacyState();
    }

    private void detectLegacyState() {
        legacyInstallDetected = false;
        legacySaveFileCount = 0;
        if (storageTargets == null) return;
        for (StorageTarget t : storageTargets) {
            if (isBaseInstalled(t.dir)
                    || new File(t.dir, "rebased").isDirectory()
                    || new File(t.dir, "database").isDirectory()) {
                legacyInstallDetected = true;
            }
            legacySaveFileCount += countFiles(new File(t.dir, SAVE_REL_PATH));
            legacySaveFileCount += countFiles(new File(t.dir, LEGACY_SAVES_BACKUP_DIR));
        }
    }

    private static int countFiles(File dir) {
        if (dir == null || !dir.isDirectory()) return 0;
        File[] list = dir.listFiles();
        if (list == null) return 0;
        int n = 0;
        for (File f : list) {
            if (f.isDirectory()) {
                n += countFiles(f);
            } else if (f.isFile() && !f.getName().endsWith(".part")) {
                n++;
            }
        }
        return n;
    }

    private void buildShellLayout() {
        FrameLayout shellFrame = new FrameLayout(this);
        shellFrame.setBackground(OgdDialogs.makeLauncherBackdrop());

        heroBgView = new ImageView(this);
        heroBgView.setScaleType(ImageView.ScaleType.CENTER_CROP);
        int heroId = getResources().getIdentifier("ogd_launcher_hero", "drawable", getPackageName());
        if (heroId != 0) {
            heroBgView.setImageResource(heroId);
        }
        shellFrame.addView(heroBgView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        heroScrimView = new View(this);
        shellFrame.addView(heroScrimView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        rootPanel = new LinearLayout(this);
        rootPanel.setOrientation(LinearLayout.VERTICAL);
        shellFrame.addView(rootPanel, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        headerTitleView = new TextView(this);
        headerSubView = new TextView(this);
        stepContainer = new LinearLayout(this);
        stepContainer.setOrientation(LinearLayout.VERTICAL);
        footerRow = new LinearLayout(this);
        footerRow.setOrientation(LinearLayout.HORIZONTAL);

        setContentView(shellFrame, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private void renderUi() {
        if (stepContainer.getParent() instanceof ViewGroup) {
            ((ViewGroup) stepContainer.getParent()).removeView(stepContainer);
        }
        if (footerRow.getParent() instanceof ViewGroup) {
            ((ViewGroup) footerRow.getParent()).removeView(footerRow);
        }
        if (headerSubView.getParent() instanceof ViewGroup) {
            ((ViewGroup) headerSubView.getParent()).removeView(headerSubView);
        }
        rootPanel.removeAllViews();
        stepContainer.removeAllViews();
        footerRow.removeAllViews();
        wizardProgressBar = null;
        wizardInstallStatusView = null;
        stepStatusView = null;
        manageStatusView = null;
        homeUpdateDot = null;
        stopHomeUpdatePulse();
        homeUpdatePill = null;
        homeSettingsBtn = null;
        homePrimaryBtn = null;

        int padX = OgdDialogs.dp(this, 22);
        int padY = OgdDialogs.dp(this, 14);
        rootPanel.setPadding(padX, padY, padX, padY);

        boolean wide = getResources().getConfiguration().screenWidthDp > getResources().getConfiguration().screenHeightDp;
        heroBgView.setVisibility(View.VISIBLE);
        heroScrimView.setVisibility(View.VISIBLE);
        rootPanel.setBackground(null);
        if (currentPage == PAGE_HOME) {
            GradientDrawable scrim = wide
                    ? new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT,
                            new int[]{0xf20a0e10, 0xd40a0e10, 0x400a0e10, 0x0c0a0e10})
                    : new GradientDrawable(GradientDrawable.Orientation.BOTTOM_TOP,
                            new int[]{0xf50a0e10, 0xcc0a0e10, 0x350a0e10, 0x150a0e10});
            heroScrimView.setBackground(scrim);
            wizardMode = false;
            renderLauncherHome();
        } else {
            heroScrimView.setBackground(new GradientDrawable(
                    GradientDrawable.Orientation.LEFT_RIGHT,
                    new int[]{0xf20a0e10, 0xe60a0e10, 0xd60a0e10}));
            if (currentPage == PAGE_INSTALL) {
                wizardMode = true;
                renderOneScreenInstall();
            } else if (currentPage == PAGE_MODS) {
                wizardMode = false;
                renderModsPage();
            } else if (currentPage == PAGE_SAVES) {
                wizardMode = false;
                renderSavesPage();
            } else {
                wizardMode = false;
                renderSettingsPage();
            }
        }
    }

    private void stopHomeUpdatePulse() {
        if (homeUpdatePulse != null) {
            homeUpdatePulse.cancel();
            homeUpdatePulse = null;
        }
    }

    private void refreshHomeUpdateDot() {
        stopHomeUpdatePulse();
        if (updateBadge == null) return;
        String url = updateBadge.getDownloadUrl();
        boolean hasUpdate = (url != null && !url.isEmpty());
        if (homeUpdateDot != null) {
            homeUpdateDot.setVisibility(hasUpdate ? View.VISIBLE : View.GONE);
        }
        if (homeUpdatePill != null) {
            String status = updateBadge.getStatusText();
            if (hasUpdate) {
                homeUpdatePill.setText("\u25cf Update Available");
                homeUpdatePill.setTextColor(0xfffff4d1);
                homeUpdatePill.setTypeface(Typeface.SERIF, Typeface.BOLD);
                homeUpdatePill.setShadowLayer(OgdDialogs.dp(this, 4f), 0f, 0f, 0xccffd97d);
                homeUpdatePill.setElevation(OgdDialogs.dp(this, 6f));
                GradientDrawable normal = new GradientDrawable();
                normal.setColor(0xee4c2d14);
                normal.setStroke(Math.max(2, OgdDialogs.dp(this, 1.5f)), 0xffffdf8a);
                normal.setCornerRadius(OgdDialogs.dp(this, 14f));
                GradientDrawable focused = new GradientDrawable();
                focused.setColor(0xf5693e1b);
                focused.setStroke(Math.max(2, OgdDialogs.dp(this, 2f)), 0xfffff0b8);
                focused.setCornerRadius(OgdDialogs.dp(this, 14f));
                StateListDrawable bg = new StateListDrawable();
                bg.addState(new int[]{android.R.attr.state_focused}, focused);
                bg.addState(new int[]{android.R.attr.state_pressed}, focused);
                bg.addState(new int[]{}, normal);
                homeUpdatePill.setBackground(bg);
                homeUpdatePill.setClickable(true);
                homeUpdatePill.setFocusable(true);
                homeUpdatePill.setOnClickListener(v -> updateBadge.openDownload());
                homeUpdatePulse = android.animation.ObjectAnimator.ofFloat(homeUpdatePill, "alpha", 1.0f, 0.45f);
                homeUpdatePulse.setDuration(1100);
                homeUpdatePulse.setRepeatMode(android.animation.ValueAnimator.REVERSE);
                homeUpdatePulse.setRepeatCount(android.animation.ValueAnimator.INFINITE);
                homeUpdatePulse.setInterpolator(new android.view.animation.AccelerateDecelerateInterpolator());
                homeUpdatePulse.start();
            } else {
                homeUpdatePill.setAlpha(1.0f);
                homeUpdatePill.setElevation(0f);
                homeUpdatePill.setShadowLayer(0f, 0f, 0f, 0);
                homeUpdatePill.setText((status != null && !status.isEmpty()) ? status : "Checking...");
                homeUpdatePill.setTextColor(0xff9f9786);
                homeUpdatePill.setTypeface(Typeface.DEFAULT, Typeface.NORMAL);
                GradientDrawable bg = new GradientDrawable();
                bg.setColor(0x88151b1d);
                bg.setStroke(Math.max(1, OgdDialogs.dp(this, 1f)), 0x44aa9365);
                bg.setCornerRadius(OgdDialogs.dp(this, 14f));
                homeUpdatePill.setBackground(bg);
                homeUpdatePill.setClickable(false);
                homeUpdatePill.setFocusable(false);
                homeUpdatePill.setOnClickListener(null);
            }
        }
    }

    private String getAppVersionName() {
        try {
            return getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "";
        }
    }

    private File editionRootForCurrentStorage(OgdEditionInstaller ed) {
        if (storageTargets == null || storageTargets.isEmpty()) return selectedRoot;
        int idx = Math.max(0, Math.min(selectedStorageIndex, storageTargets.size() - 1));
        File base = storageTargets.get(idx).dir;
        File sub = new File(base, ed.installSubdir());
        if (isBaseInstalled(sub)) return sub;
        for (int i = 0; i < storageTargets.size(); ++i) {
            File alt = new File(storageTargets.get(i).dir, ed.installSubdir());
            if (isBaseInstalled(alt)) {
                selectedStorageIndex = i;
                return alt;
            }
        }
        return sub;
    }

    private void switchEdition(OgdEditionInstaller ed) {
        if (busy || ed == null) return;
        selectedEdition = ed;
        saveEditionId(this, ed.id());
        File target = editionRootForCurrentStorage(ed);
        selectedRoot = target;
        if (isBaseInstalled(target)) {
            saveGameRoot(this, target);
            precompileShaders = readPrecompileSetting(target);
            safeVulkanMode = readSafeVulkanSetting(target);
            uiScaleChoice = readUiScaleSetting(target);
        }
        renderUi();
    }

    private String buildCompactEditionSummary(File root, OgdEditionInstaller ed) {
        if (!isBaseInstalled(root)) {
            if (upgradeMigrationRequired) {
                return "Fresh setup required after major update. Select your PC Grim Dawn folder.";
            }
            return "Select your 32-bit PC Grim Dawn folder to get started.";
        }
        StringBuilder sb = new StringBuilder();
        sb.append(ed.displayName()).append(" \u00b7 Base");
        boolean sm0 = hasFileCI(root, "mods", "survivalmode", "database", "survivalmode.arz");
        boolean sm1 = hasFileCI(root, "survivalmode1", "database", "survivalmode1.arz");
        boolean sm2 = hasFileCI(root, "survivalmode2", "database", "survivalmode2.arz");
        boolean sm3 = hasFileCI(root, "survivalmode3", "database", "survivalmode3.arz");
        if (sm0 || sm1 || sm2 || sm3) sb.append(" + Crucible");
        if (hasFileCI(root, "gdx1", "database", "GDX1.arz")) sb.append(" + AoM");
        if (hasFileCI(root, "gdx2", "database", "GDX2.arz")) sb.append(" + FG");
        if (hasFileCI(root, "gdx3", "database", "GDX3.arz")) sb.append(" + FoA");
        return sb.toString();
    }

    private void renderLauncherHome() {
        boolean wide = getResources().getConfiguration().screenWidthDp > getResources().getConfiguration().screenHeightDp;
        boolean installed = isBaseInstalled(selectedRoot);

        /* Top bar: crest + version (left), edition pill + Logs (right) */
        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);
        rootPanel.addView(topBar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, OgdDialogs.dp(this, 48)));

        ImageView crest = new ImageView(this);
        GradientDrawable crestBg = new GradientDrawable();
        crestBg.setShape(GradientDrawable.OVAL);
        crestBg.setColor(0xcc111719);
        crestBg.setStroke(Math.max(1, OgdDialogs.dp(this, 1f)), 0x66aa9365);
        crest.setBackground(crestBg);
        crest.setOutlineProvider(android.view.ViewOutlineProvider.BACKGROUND);
        crest.setClipToOutline(true);
        crest.setScaleType(ImageView.ScaleType.CENTER_CROP);
        int fgId = getResources().getIdentifier("ic_launcher_foreground", "mipmap", getPackageName());
        if (fgId != 0) {
            crest.setImageResource(fgId);
        } else {
            crest.setImageDrawable(getApplicationInfo().loadIcon(getPackageManager()));
        }
        topBar.addView(crest, new LinearLayout.LayoutParams(
                OgdDialogs.dp(this, 40), OgdDialogs.dp(this, 40)));

        String ver = getAppVersionName();
        TextView verText = new TextView(this);
        verText.setText(ver.isEmpty() ? "" : "v" + ver);
        verText.setTextSize(13);
        verText.setTextColor(0xffe5c98b);
        verText.setTypeface(Typeface.SERIF);
        verText.setLetterSpacing(0.06f);
        LinearLayout.LayoutParams vlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        vlp.leftMargin = OgdDialogs.dp(this, 8);
        topBar.addView(verText, vlp);

        homeUpdatePill = new TextView(this);
        homeUpdatePill.setTextSize(11.5f);
        homeUpdatePill.setGravity(Gravity.CENTER);
        homeUpdatePill.setSingleLine(true);
        homeUpdatePill.setPadding(OgdDialogs.dp(this, 12), OgdDialogs.dp(this, 5),
                OgdDialogs.dp(this, 12), OgdDialogs.dp(this, 5));
        homeUpdatePill.setFocusableInTouchMode(false);
        LinearLayout.LayoutParams upLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        upLp.leftMargin = OgdDialogs.dp(this, 10);
        topBar.addView(homeUpdatePill, upLp);
        refreshHomeUpdateDot();

        View topSpacer = new View(this);
        topBar.addView(topSpacer, new LinearLayout.LayoutParams(0, 1, 1f));

        /* Segmented GOG | STEAM switcher */
        LinearLayout pill = new LinearLayout(this);
        pill.setOrientation(LinearLayout.HORIZONTAL);
        pill.setGravity(Gravity.CENTER_VERTICAL);
        GradientDrawable pillBg = new GradientDrawable();
        pillBg.setColor(0xaa151b1d);
        pillBg.setStroke(Math.max(1, OgdDialogs.dp(this, 1f)), 0x77aa9365);
        pillBg.setCornerRadius(OgdDialogs.dp(this, 18f));
        pill.setBackground(pillBg);
        int pillPad = OgdDialogs.dp(this, 2);
        pill.setPadding(pillPad, pillPad, pillPad, pillPad);

        for (final OgdEditionInstaller ed : OgdEditionRegistry.all()) {
            if (!ed.isEnabled()) continue;
            boolean sel = selectedEdition.id().equals(ed.id());
            TextView seg = new TextView(this);
            seg.setText(ed.displayName());
            OgdDialogs.styleEditionSegment(seg, sel);
            seg.setOnClickListener(v -> {
                if (!sel) switchEdition(ed);
            });
            pill.addView(seg, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        topBar.addView(pill, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView logsBtn = new TextView(this);
        logsBtn.setText("Logs");
        OgdDialogs.styleTopBarButton(logsBtn);
        logsBtn.setOnClickListener(v -> openCrashReportScreen());
        LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        llp.leftMargin = OgdDialogs.dp(this, 10);
        topBar.addView(logsBtn, llp);

        /* Hero menu body */
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        rootPanel.addView(scroll, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setGravity(wide ? (Gravity.START | Gravity.CENTER_VERTICAL)
                : (Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));
        scroll.addView(body, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        int sw = getResources().getConfiguration().screenWidthDp;
        int panelWidthDp = Math.min(440, Math.round(sw * (wide ? 0.50f : 0.88f)));
        LinearLayout menu = new LinearLayout(this);
        menu.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(
                OgdDialogs.dp(this, panelWidthDp), ViewGroup.LayoutParams.WRAP_CONTENT);
        if (wide) mlp.leftMargin = OgdDialogs.dp(this, 24);
        mlp.bottomMargin = OgdDialogs.dp(this, wide ? 12 : 40);
        body.addView(menu, mlp);

        TextView title = new TextView(this);
        title.setText("OPEN GRIM DAWN");
        title.setTextSize(wide ? 32 : 28);
        title.setTextColor(0xfffae6b6);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setLetterSpacing(0.05f);
        title.setSingleLine(true);
        title.setGravity(wide ? Gravity.START : Gravity.CENTER);
        title.setShadowLayer(OgdDialogs.dp(this, 5f), 0, 2, 0xff000000);
        title.setPadding(OgdDialogs.dp(this, wide ? 16 : 0), 0, 0, 0);
        menu.addView(title);

        TextView sub = new TextView(this);
        sub.setText(buildCompactEditionSummary(selectedRoot, selectedEdition));
        sub.setTextSize(13);
        sub.setTextColor(installed ? 0xffb8af9c : 0xffd7bd7b);
        sub.setGravity(wide ? Gravity.START : Gravity.CENTER);
        sub.setPadding(OgdDialogs.dp(this, wide ? 18 : 0), OgdDialogs.dp(this, 4), 0, OgdDialogs.dp(this, 18));
        menu.addView(sub);

        int rowGap = OgdDialogs.dp(this, 6);

        if (installed) {
            homePrimaryBtn = new Button(this);
            homePrimaryBtn.setText("Play");
            OgdDialogs.styleLauncherMenuRow(homePrimaryBtn, true, wide);
            homePrimaryBtn.setEnabled(!busy);
            homePrimaryBtn.setOnClickListener(v -> launchGame());
            menu.addView(homePrimaryBtn, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            Button modsBtn = new Button(this);
            modsBtn.setText("Mods & Rainbow Filter");
            OgdDialogs.styleLauncherMenuRow(modsBtn, false, wide);
            modsBtn.setOnClickListener(v -> {
                currentPage = PAGE_MODS;
                renderUi();
            });
            LinearLayout.LayoutParams modLp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            modLp.topMargin = rowGap;
            menu.addView(modsBtn, modLp);

            Button savesBtn = new Button(this);
            savesBtn.setText("Saves & DLC");
            OgdDialogs.styleLauncherMenuRow(savesBtn, false, wide);
            savesBtn.setOnClickListener(v -> {
                currentPage = PAGE_SAVES;
                renderUi();
            });
            LinearLayout.LayoutParams savLp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            savLp.topMargin = rowGap;
            menu.addView(savesBtn, savLp);
        } else {
            homePrimaryBtn = new Button(this);
            homePrimaryBtn.setText("+  Add Grim Dawn");
            OgdDialogs.styleLauncherMenuRow(homePrimaryBtn, true, wide);
            homePrimaryBtn.setEnabled(!busy);
            homePrimaryBtn.setOnClickListener(v -> {
                installFinished = false;
                installSucceeded = false;
                installStatusText = "";
                openTreePicker(REQ_WIZARD_PRIMARY_TREE, false);
            });
            menu.addView(homePrimaryBtn, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        FrameLayout settingsBox = new FrameLayout(this);
        Button settingsBtn = new Button(this);
        settingsBtn.setText("Settings");
        OgdDialogs.styleLauncherMenuRow(settingsBtn, false, wide);
        settingsBtn.setOnClickListener(v -> {
            currentPage = PAGE_SETTINGS;
            renderUi();
        });
        settingsBox.addView(settingsBtn, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        homeSettingsBtn = settingsBtn;

        homeUpdateDot = new View(this);
        GradientDrawable dotBg = new GradientDrawable();
        dotBg.setColor(0xffe5c98b);
        dotBg.setCornerRadius(OgdDialogs.dp(this, 6f));
        homeUpdateDot.setBackground(dotBg);
        FrameLayout.LayoutParams dotLp = new FrameLayout.LayoutParams(
                OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 8),
                Gravity.CENTER_VERTICAL | Gravity.END);
        dotLp.rightMargin = OgdDialogs.dp(this, 20);
        settingsBox.addView(homeUpdateDot, dotLp);
        refreshHomeUpdateDot();

        LinearLayout.LayoutParams setLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        setLp.topMargin = rowGap;
        menu.addView(settingsBox, setLp);

        if (homePrimaryBtn != null) {
            final Button focusTarget = homePrimaryBtn;
            focusTarget.post(() -> {
                if (!isFinishing() && !isDestroyed() && focusTarget.isAttachedToWindow()) {
                    focusTarget.requestFocus();
                }
            });
        }
    }

    private void attachSubPageChrome(String titleText, String subtitleText) {
        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);
        rootPanel.addView(topBar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, OgdDialogs.dp(this, 48)));

        TextView backBtn = new TextView(this);
        backBtn.setText("\u2190 Back");
        OgdDialogs.styleTopBarButton(backBtn);
        backBtn.setEnabled(!busy);
        backBtn.setOnClickListener(v -> {
            if (busy) return;
            currentPage = PAGE_HOME;
            wizardMode = false;
            renderUi();
        });
        topBar.addView(backBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView title = new TextView(this);
        title.setText(titleText);
        title.setTextSize(20);
        title.setTextColor(0xffe5d3ad);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setLetterSpacing(0.03f);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tlp.leftMargin = OgdDialogs.dp(this, 14);
        topBar.addView(title, tlp);

        TextView edBadge = new TextView(this);
        edBadge.setText(selectedEdition.displayName());
        edBadge.setTextSize(11.5f);
        edBadge.setTextColor(0xffe5c98b);
        edBadge.setTypeface(Typeface.SERIF, Typeface.BOLD);
        edBadge.setLetterSpacing(0.06f);
        edBadge.setGravity(Gravity.CENTER);
        edBadge.setPadding(OgdDialogs.dp(this, 12), OgdDialogs.dp(this, 4),
                OgdDialogs.dp(this, 12), OgdDialogs.dp(this, 4));
        GradientDrawable badgeBg = new GradientDrawable();
        badgeBg.setColor(0xaa151b1d);
        badgeBg.setStroke(Math.max(1, OgdDialogs.dp(this, 1f)), 0x66aa9365);
        badgeBg.setCornerRadius(OgdDialogs.dp(this, 14f));
        edBadge.setBackground(badgeBg);
        topBar.addView(edBadge, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        if (subtitleText != null && !subtitleText.isEmpty()) {
            headerSubView.setText(subtitleText);
            headerSubView.setTextSize(12.5f);
            headerSubView.setTextColor(0xffb8af9c);
            headerSubView.setGravity(Gravity.START);
            LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            slp.topMargin = OgdDialogs.dp(this, 2);
            rootPanel.addView(headerSubView, slp);
        }

        View divider = new View(this);
        divider.setBackgroundColor(0x33aa9365);
        LinearLayout.LayoutParams divLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, OgdDialogs.dp(this, 1f)));
        divLp.topMargin = OgdDialogs.dp(this, 8);
        rootPanel.addView(divider, divLp);

        ScrollView midScroll = new ScrollView(this);
        midScroll.setFillViewport(true);
        midScroll.addView(stepContainer, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        mlp.topMargin = OgdDialogs.dp(this, 8);
        rootPanel.addView(midScroll, mlp);

        footerRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams flp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        flp.topMargin = OgdDialogs.dp(this, 10);
        rootPanel.addView(footerRow, flp);
    }

    private void renderOneScreenInstall() {
        attachSubPageChrome("Install Grim Dawn",
                "Edition and DLCs are auto-detected from your 32-bit PC Grim Dawn folder.");

        int gap = OgdDialogs.dp(this, 8);
        String summary = (primaryInspection == null)
                ? "Pick your 32-bit PC Grim Dawn folder to inspect Base + DLC files."
                : buildFolderInspectionSummary();
        stepContainer.addView(makeInfoCard(summary));

        if (storageTargets != null && storageTargets.size() > 1) {
            stepContainer.addView(OgdDialogs.sectionLabel(this, "Install Location", 10));
            LinearLayout storRow = new LinearLayout(this);
            storRow.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams srp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            srp.topMargin = OgdDialogs.dp(this, 6);
            stepContainer.addView(storRow, srp);
            for (int i = 0; i < storageTargets.size(); ++i) {
                final int idx = i;
                StorageTarget t = storageTargets.get(i);
                Button b = new Button(this);
                b.setText(t.label + " (" + formatFreeSpace(t.dir) + ")");
                OgdDialogs.styleChoiceButton(b, idx == selectedStorageIndex);
                b.setEnabled(!busy);
                b.setOnClickListener(v -> {
                    selectedStorageIndex = idx;
                    renderUi();
                });
                LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                if (i > 0) blp.leftMargin = gap;
                storRow.addView(b, blp);
            }
        }

        LinearLayout pickRow = new LinearLayout(this);
        pickRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams prp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        prp.topMargin = OgdDialogs.dp(this, 10);
        stepContainer.addView(pickRow, prp);

        Button pickMainBtn = new Button(this);
        pickMainBtn.setText(primaryInspection == null ? "Select Grim Dawn Folder" : "Pick Different Folder");
        OgdDialogs.styleChoiceButton(pickMainBtn, primaryInspection == null);
        pickMainBtn.setEnabled(!busy);
        pickMainBtn.setOnClickListener(v -> openTreePicker(REQ_WIZARD_PRIMARY_TREE, false));
        pickRow.addView(pickMainBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button pickDlcBtn = new Button(this);
        pickDlcBtn.setText(extraDlcInspection == null ? "+ Separate DLC Folder" : "Change Extra DLC Folder");
        OgdDialogs.styleChoiceButton(pickDlcBtn, false);
        pickDlcBtn.setEnabled(!busy);
        pickDlcBtn.setOnClickListener(v -> openTreePicker(REQ_WIZARD_EXTRA_DLC, false));
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        dlp.leftMargin = gap;
        pickRow.addView(pickDlcBtn, dlp);

        String driverNote = (gpuInfo != null && !gpuInfo.isAdreno)
                ? (safeVulkanMode ? "Safe Vulkan" : "Auto-Tuned System Vulkan")
                : describeQueuedDriver();
        TextView defaultsNote = makeInfoCard("Auto defaults: Extra Large UI (0.82x) \u00b7 Shader Precompile On \u00b7 " + driverNote);
        LinearLayout.LayoutParams dnlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dnlp.topMargin = OgdDialogs.dp(this, 8);
        stepContainer.addView(defaultsNote, dnlp);

        wizardProgressBar = createThemedProgressBar();
        wizardProgressBar.setMax(1000);
        wizardProgressBar.setProgress(installProgressPermille);
        LinearLayout.LayoutParams pblp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, OgdDialogs.dp(this, 16));
        pblp.topMargin = OgdDialogs.dp(this, 12);
        stepContainer.addView(wizardProgressBar, pblp);

        wizardInstallStatusView = makeStatusText();
        wizardInstallStatusView.setText(installStatusText.isEmpty()
                ? (primaryInspection != null && primaryInspection.valid ? "Ready to install." : "Select your Grim Dawn folder above.")
                : installStatusText);
        stepContainer.addView(wizardInstallStatusView);
        stepStatusView = wizardInstallStatusView;

        addSpacer(footerRow);
        boolean canInstall = primaryInspection != null && primaryInspection.valid
                && primaryInspection.versionMismatches.isEmpty() && !busy;
        Button installBtn = new Button(this);
        installBtn.setText(busy ? "Installing..." : "Install Grim Dawn");
        OgdDialogs.styleActionButton(installBtn, true);
        installBtn.setEnabled(canInstall);
        installBtn.setOnClickListener(v -> executeWizardInstall());
        footerRow.addView(installBtn);
    }

    private void renderModsPage() {
        attachSubPageChrome("Mods & Rainbow Filter",
                "Import user-supplied .zip mods or .zip/.txt Rainbow Filter files (grimraynbow.com) into " + selectedEdition.displayName() + ".");
        int gap = OgdDialogs.dp(this, 8);

        manageStatusView = makeStatusText();

        OgdModManager.RainbowStatus rbStatus = OgdModManager.inspectRainbow(selectedRoot);
        stepContainer.addView(OgdDialogs.sectionLabel(this, "Rainbow Filter", 0));
        LinearLayout rbRow = new LinearLayout(this);
        rbRow.setOrientation(LinearLayout.HORIZONTAL);
        rbRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams rbRowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rbRowLp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(rbRow, rbRowLp);

        TextView rbLabel = makeInlineBadge("Status: " + rbStatus.summary);
        rbRow.addView(rbLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.25f));

        Button rbInstallBtn = new Button(this);
        rbInstallBtn.setText("Install Rainbow (.zip/.txt)");
        OgdDialogs.styleChoiceButton(rbInstallBtn, false);
        rbInstallBtn.setEnabled(!busy);
        rbInstallBtn.setOnClickListener(v -> openRainbowPicker());
        LinearLayout.LayoutParams rbilp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        rbilp.leftMargin = gap;
        rbRow.addView(rbInstallBtn, rbilp);

        if (rbStatus.installed) {
            Button rbToggleBtn = new Button(this);
            rbToggleBtn.setText(rbStatus.enabled ? "Disable" : "Enable");
            OgdDialogs.styleChoiceButton(rbToggleBtn, rbStatus.enabled);
            rbToggleBtn.setEnabled(!busy);
            rbToggleBtn.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean next = !rbStatus.enabled;
                boolean ok = OgdModManager.setRainbowEnabled(selectedRoot, next);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok
                            ? "Rainbow Filter " + (next ? "enabled." : "disabled.")
                            : "Could not toggle Rainbow Filter.");
                }
            });
            LinearLayout.LayoutParams rbtlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            rbtlp.leftMargin = gap;
            rbRow.addView(rbToggleBtn, rbtlp);

            Button rbRemoveBtn = new Button(this);
            rbRemoveBtn.setText("Remove");
            OgdDialogs.styleChoiceButton(rbRemoveBtn, false);
            rbRemoveBtn.setEnabled(!busy);
            rbRemoveBtn.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean ok = OgdModManager.removeRainbow(selectedRoot);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok ? "Rainbow Filter removed." : "Could not remove Rainbow Filter.");
                }
            });
            LinearLayout.LayoutParams rbrlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            rbrlp.leftMargin = gap;
            rbRow.addView(rbRemoveBtn, rbrlp);
        }

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Custom Mods", 12));
        LinearLayout modHeaderRow = new LinearLayout(this);
        modHeaderRow.setOrientation(LinearLayout.HORIZONTAL);
        modHeaderRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams mhlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mhlp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(modHeaderRow, mhlp);

        List<OgdModManager.ModEntry> installedMods = OgdModManager.listMods(selectedRoot);
        TextView modLabel = makeInlineBadge(installedMods.isEmpty()
                ? "No custom mods installed"
                : installedMods.size() + " installed");
        modHeaderRow.addView(modLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.25f));

        Button modInstallBtn = new Button(this);
        modInstallBtn.setText("Install Mod (.zip)");
        OgdDialogs.styleChoiceButton(modInstallBtn, false);
        modInstallBtn.setEnabled(!busy);
        modInstallBtn.setOnClickListener(v -> openDriverPicker(REQ_INSTALL_MOD_ZIP));
        LinearLayout.LayoutParams milp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        milp.leftMargin = gap;
        modHeaderRow.addView(modInstallBtn, milp);

        for (final OgdModManager.ModEntry mod : installedMods) {
            LinearLayout mRow = new LinearLayout(this);
            mRow.setOrientation(LinearLayout.HORIZONTAL);
            mRow.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams ml = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            ml.topMargin = OgdDialogs.dp(this, 6);
            stepContainer.addView(mRow, ml);

            TextView mName = makeInlineBadge(mod.name + " (" + OgdModManager.formatSize(mod.sizeBytes) + ") ["
                    + (mod.enabled ? "Enabled" : "Disabled") + "]");
            mName.setTextSize(12f);
            mName.setTextColor(mod.enabled ? 0xffece5d3 : 0xff9a9282);
            mRow.addView(mName, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.4f));

            Button mToggle = new Button(this);
            mToggle.setText(mod.enabled ? "Disable" : "Enable");
            OgdDialogs.styleChoiceButton(mToggle, mod.enabled);
            mToggle.setEnabled(!busy);
            mToggle.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean next = !mod.enabled;
                boolean ok = OgdModManager.setModEnabled(selectedRoot, mod.name, next);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok
                            ? mod.name + " " + (next ? "enabled." : "disabled.")
                            : "Could not toggle mod " + mod.name + ".");
                }
            });
            LinearLayout.LayoutParams mtlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            mtlp.leftMargin = gap;
            mRow.addView(mToggle, mtlp);

            Button mRemove = new Button(this);
            mRemove.setText("Remove");
            OgdDialogs.styleChoiceButton(mRemove, false);
            mRemove.setEnabled(!busy);
            mRemove.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean ok = OgdModManager.removeMod(selectedRoot, mod.name, mod.enabled);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok
                            ? "Removed mod " + mod.name + "."
                            : "Could not remove mod " + mod.name + ".");
                }
            });
            LinearLayout.LayoutParams mrlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            mrlp.leftMargin = gap;
            mRow.addView(mRemove, mrlp);
        }

        stepContainer.addView(manageStatusView);
    }

    private void renderSavesPage() {
        attachSubPageChrome("Saves & DLC",
                "Manage characters, stashes, and expansion folders for " + selectedEdition.displayName() + ".");
        int gap = OgdDialogs.dp(this, 8);

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Installed Content", 0));
        manageChecklistView = makeInfoCard(buildInstalledChecklist(selectedRoot, selectedEdition.displayName()));
        LinearLayout.LayoutParams mclLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mclLp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(manageChecklistView, mclLp);

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Save Data", 10));
        LinearLayout saveRow = new LinearLayout(this);
        saveRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams svrLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        svrLp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(saveRow, svrLp);

        Button exportSavesBtn = new Button(this);
        exportSavesBtn.setText("Export Saves");
        OgdDialogs.styleChoiceButton(exportSavesBtn, false);
        exportSavesBtn.setEnabled(!busy);
        exportSavesBtn.setOnClickListener(v -> openTreePicker(REQ_EXPORT_SAVES, true));
        saveRow.addView(exportSavesBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button importSavesBtn = new Button(this);
        importSavesBtn.setText("Import Saves");
        OgdDialogs.styleChoiceButton(importSavesBtn, false);
        importSavesBtn.setEnabled(!busy);
        importSavesBtn.setOnClickListener(v -> openTreePicker(REQ_IMPORT_SAVES, false));
        LinearLayout.LayoutParams islp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        islp.leftMargin = gap;
        saveRow.addView(importSavesBtn, islp);

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Auto-Backup Saves", 10));
        TextView autoBackupInfo = makeInfoCard(OgdSaveBackupManager.getSummary(this));
        LinearLayout.LayoutParams abInfoLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        abInfoLp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(autoBackupInfo, abInfoLp);

        boolean autoBackupOn = OgdSaveBackupManager.isEnabled(this);
        LinearLayout abRow = new LinearLayout(this);
        abRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams abRowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        abRowLp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(abRow, abRowLp);

        Button setBackupBtn = new Button(this);
        setBackupBtn.setText(autoBackupOn ? "Change Folder" : "Set Backup Folder");
        OgdDialogs.styleChoiceButton(setBackupBtn, autoBackupOn);
        setBackupBtn.setEnabled(!busy);
        setBackupBtn.setOnClickListener(v -> openTreePicker(REQ_SET_AUTO_BACKUP_DIR, true));
        abRow.addView(setBackupBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        if (autoBackupOn) {
            Button backupNowBtn = new Button(this);
            backupNowBtn.setText("Backup Now");
            OgdDialogs.styleChoiceButton(backupNowBtn, false);
            backupNowBtn.setEnabled(!busy);
            backupNowBtn.setOnClickListener(v -> {
                if (selectedRoot == null) return;
                if (manageStatusView != null) manageStatusView.setText("Backing up saves...");
                OgdSaveBackupManager.backupAsync(this, selectedRoot, selectedEdition.id(), true, () -> {
                    if (currentPage == PAGE_SAVES) renderUi();
                });
            });
            LinearLayout.LayoutParams bnLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            bnLp.leftMargin = gap;
            abRow.addView(backupNowBtn, bnLp);

            Button disableBackupBtn = new Button(this);
            disableBackupBtn.setText("Disable");
            OgdDialogs.styleChoiceButton(disableBackupBtn, false);
            disableBackupBtn.setEnabled(!busy);
            disableBackupBtn.setOnClickListener(v -> {
                OgdSaveBackupManager.clearBackupTree(this);
                renderUi();
            });
            LinearLayout.LayoutParams dbLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            dbLp.leftMargin = gap;
            abRow.addView(disableBackupBtn, dbLp);
        }

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Expansions & Setup", 10));
        LinearLayout dlcRow = new LinearLayout(this);
        dlcRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams drp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        drp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(dlcRow, drp);

        Button addDlcBtn = new Button(this);
        addDlcBtn.setText("+ Add DLC / Re-import Folder");
        OgdDialogs.styleChoiceButton(addDlcBtn, false);
        addDlcBtn.setEnabled(!busy);
        addDlcBtn.setOnClickListener(v -> openTreePicker(REQ_MANAGE_IMPORT_TREE, false));
        dlcRow.addView(addDlcBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button reinstallBtn = new Button(this);
        reinstallBtn.setText("Re-run 1-Screen Installer");
        OgdDialogs.styleChoiceButton(reinstallBtn, false);
        reinstallBtn.setEnabled(!busy);
        reinstallBtn.setOnClickListener(v -> {
            installFinished = false;
            installSucceeded = false;
            installStatusText = "";
            currentPage = PAGE_INSTALL;
            renderUi();
        });
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        rlp.leftMargin = gap;
        dlcRow.addView(reinstallBtn, rlp);

        manageStatusView = makeStatusText();
        stepContainer.addView(manageStatusView);
    }

    private void renderSettingsPage() {
        attachSubPageChrome("Settings",
                "Graphics driver, UI scale, install storage, updates, and diagnostics.");
        int gap = OgdDialogs.dp(this, 8);

        /* Storage */
        stepContainer.addView(OgdDialogs.sectionLabel(this, "Install Location", 0));
        LinearLayout storageRow = new LinearLayout(this);
        storageRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams srp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        srp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(storageRow, srp);
        String selPath = selectedRoot != null ? selectedRoot.getAbsolutePath() : "";
        boolean hasSd = false;
        for (int i = 0; i < storageTargets.size(); ++i) {
            final StorageTarget target = storageTargets.get(i);
            final int idx = i;
            if (target.isSdCard) hasSd = true;
            File candidateEd = new File(target.dir, selectedEdition.installSubdir());
            final File chooseDir = isBaseInstalled(candidateEd) || !isBaseInstalled(target.dir)
                    ? candidateEd : target.dir;
            boolean isSel = selPath.equals(target.dir.getAbsolutePath())
                    || selPath.equals(candidateEd.getAbsolutePath());
            Button btn = new Button(this);
            btn.setText(target.label + " (" + formatFreeSpace(target.dir) + ")");
            OgdDialogs.styleChoiceButton(btn, isSel);
            btn.setEnabled(!busy);
            btn.setOnClickListener(v -> {
                if (busy) return;
                selectedStorageIndex = idx;
                selectedRoot = isBaseInstalled(target.dir) && !isBaseInstalled(candidateEd) ? target.dir : chooseDir;
                if (isBaseInstalled(selectedRoot)) saveGameRoot(this, selectedRoot);
                renderUi();
            });
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) blp.leftMargin = gap;
            storageRow.addView(btn, blp);
        }
        if (!hasSd) {
            Button noSd = new Button(this);
            noSd.setText("SD Card (Not Inserted)");
            OgdDialogs.styleChoiceButton(noSd, false);
            noSd.setEnabled(false);
            noSd.setAlpha(0.5f);
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (!storageTargets.isEmpty()) blp.leftMargin = gap;
            storageRow.addView(noSd, blp);
        }
        managePathView = new TextView(this);
        managePathView.setTextSize(11);
        managePathView.setTextColor(0xff9a9282);
        managePathView.setText("Folder: " + (selectedRoot != null ? selectedRoot.getAbsolutePath() : "Unavailable"));
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(managePathView, plp);

        /* Driver */
        if (gpuInfo != null && !gpuInfo.isAdreno) {
            stepContainer.addView(OgdDialogs.sectionLabel(this, "GPU Compatibility (Mali / System Vulkan)", 8));
            LinearLayout maliRow = new LinearLayout(this);
            maliRow.setOrientation(LinearLayout.HORIZONTAL);
            maliRow.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            dlp.topMargin = OgdDialogs.dp(this, 4);
            stepContainer.addView(maliRow, dlp);

            manageDriverView = makeInlineBadge("GPU: " + gpuInfo.displaySummary());
            maliRow.addView(manageDriverView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.2f));

            boolean curSafe = readSafeVulkanSetting(selectedRoot);
            Button autoBtn = new Button(this);
            autoBtn.setText("Auto-Tuned");
            OgdDialogs.styleChoiceButton(autoBtn, !curSafe);
            autoBtn.setEnabled(!busy);
            autoBtn.setOnClickListener(v -> applyManageSafeVulkan(false));
            LinearLayout.LayoutParams abl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.7f);
            abl.leftMargin = gap;
            maliRow.addView(autoBtn, abl);

            Button safeBtn = new Button(this);
            safeBtn.setText("Safe Mode (safe_vulkan)");
            OgdDialogs.styleChoiceButton(safeBtn, curSafe);
            safeBtn.setEnabled(!busy);
            safeBtn.setOnClickListener(v -> applyManageSafeVulkan(true));
            LinearLayout.LayoutParams sbl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
            sbl.leftMargin = gap;
            maliRow.addView(safeBtn, sbl);

            stepContainer.addView(OgdDialogs.sectionLabel(this, "Custom Local Vulkan Driver (e.g. RADV Exynos)", 6));
            LinearLayout drvRow = new LinearLayout(this);
            drvRow.setOrientation(LinearLayout.HORIZONTAL);
            drvRow.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams cdlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            cdlp.topMargin = OgdDialogs.dp(this, 4);
            stepContainer.addView(drvRow, cdlp);

            TextView drvNameView = makeInlineBadge("Vulkan Driver: " + OgdDriverManager.getSelectedDriverName(this));
            drvRow.addView(drvNameView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.3f));

            Button selDrvBtn = new Button(this);
            selDrvBtn.setText("Select Driver");
            OgdDialogs.styleChoiceButton(selDrvBtn, false);
            selDrvBtn.setEnabled(!busy);
            selDrvBtn.setOnClickListener(v -> showExistingDriverPicker(OgdDriverManager.listDrivers(this), false));
            LinearLayout.LayoutParams sdl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.7f);
            sdl.leftMargin = gap;
            drvRow.addView(selDrvBtn, sdl);

            Button impDrvBtn = new Button(this);
            impDrvBtn.setText("Import .zip");
            OgdDialogs.styleChoiceButton(impDrvBtn, false);
            impDrvBtn.setEnabled(!busy);
            impDrvBtn.setOnClickListener(v -> openDriverPicker(REQ_IMPORT_DRIVER_NOW));
            LinearLayout.LayoutParams idl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.65f);
            idl.leftMargin = gap;
            drvRow.addView(impDrvBtn, idl);
        } else {
            stepContainer.addView(OgdDialogs.sectionLabel(this, "GPU Driver (Adreno / Turnip)", 8));
            LinearLayout drvRow = new LinearLayout(this);
            drvRow.setOrientation(LinearLayout.HORIZONTAL);
            drvRow.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            dlp.topMargin = OgdDialogs.dp(this, 4);
            stepContainer.addView(drvRow, dlp);

            manageDriverView = makeInlineBadge("Vulkan Driver: " + OgdDriverManager.getSelectedDriverName(this));
            drvRow.addView(manageDriverView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.3f));

            Button selDrvBtn = new Button(this);
            selDrvBtn.setText("Select Driver");
            OgdDialogs.styleChoiceButton(selDrvBtn, false);
            selDrvBtn.setEnabled(!busy);
            selDrvBtn.setOnClickListener(v -> showExistingDriverPicker(OgdDriverManager.listDrivers(this), false));
            LinearLayout.LayoutParams sdl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.7f);
            sdl.leftMargin = gap;
            drvRow.addView(selDrvBtn, sdl);

            Button dlTurnipBtn = new Button(this);
            dlTurnipBtn.setText("Download Turnip");
            OgdDialogs.styleChoiceButton(dlTurnipBtn, false);
            dlTurnipBtn.setEnabled(!busy);
            dlTurnipBtn.setOnClickListener(v -> downloadTurnipNow());
            LinearLayout.LayoutParams dtl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.8f);
            dtl.leftMargin = gap;
            drvRow.addView(dlTurnipBtn, dtl);

            Button impDrvBtn = new Button(this);
            impDrvBtn.setText("Import .zip");
            OgdDialogs.styleChoiceButton(impDrvBtn, false);
            impDrvBtn.setEnabled(!busy);
            impDrvBtn.setOnClickListener(v -> openDriverPicker(REQ_IMPORT_DRIVER_NOW));
            LinearLayout.LayoutParams idl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.65f);
            idl.leftMargin = gap;
            drvRow.addView(impDrvBtn, idl);
        }

        /* UI Scale */
        stepContainer.addView(OgdDialogs.sectionLabel(this, "In-Game UI Scale (1080p Handhelds)", 8));
        String curScale = readUiScaleSetting(selectedRoot);
        addUiScaleButtons(stepContainer, curScale, scale -> {
            try {
                writeUiScaleSetting(selectedRoot, scale);
                uiScaleChoice = scale;
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText("In-game UI Scale set to " + describeUiScale(scale) + ".");
                }
            } catch (IOException ex) {
                if (manageStatusView != null) {
                    manageStatusView.setText("Failed to update options.txt: " + ex.getMessage());
                }
            }
        });

        /* Diagnostics & Updates */
        stepContainer.addView(OgdDialogs.sectionLabel(this, "Diagnostics & Updates", 8));
        LinearLayout diagRow = new LinearLayout(this);
        diagRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams dglp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dglp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(diagRow, dglp);

        Button crashBtn = new Button(this);
        crashBtn.setText("Crash Report / Logs");
        OgdDialogs.styleChoiceButton(crashBtn, false);
        crashBtn.setOnClickListener(v -> openCrashReportScreen());
        diagRow.addView(crashBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button updateBtn = OgdUpdateBadge.createInlineButton(this);
        LinearLayout.LayoutParams ulp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        ulp.leftMargin = gap;
        diagRow.addView(updateBtn, ulp);

        manageStatusView = makeStatusText();
        stepContainer.addView(manageStatusView);
    }

    private void renderWizard() {
        String stepName;
        switch (wizardStep) {
            case STEP_EDITION: stepName = "Step 1 of 6 \u2014 Choose Game Edition"; break;
            case STEP_STORAGE: stepName = "Step 2 of 6 \u2014 Install Location"; break;
            case STEP_FOLDERS: stepName = "Step 3 of 6 \u2014 Select Game & DLC Folders"; break;
            case STEP_DRIVER:
                stepName = (gpuInfo != null && !gpuInfo.isAdreno)
                        ? "Step 4 of 6 \u2014 GPU Compatibility"
                        : "Step 4 of 6 \u2014 Vulkan GPU Driver";
                break;
            case STEP_SHADERS: stepName = "Step 5 of 6 \u2014 UI Scale & Shaders"; break;
            default:           stepName = "Step 6 of 6 \u2014 Review & Install"; break;
        }
        headerTitleView.setText("Open Grim Dawn \u2014 Setup Wizard");
        headerSubView.setText(stepName);

        addStepProgressBar();

        switch (wizardStep) {
            case STEP_EDITION: renderStepEdition(); break;
            case STEP_STORAGE: renderStepStorage(); break;
            case STEP_FOLDERS: renderStepFolders(); break;
            case STEP_DRIVER:  renderStepDriver();  break;
            case STEP_SHADERS: renderStepShaders(); break;
            case STEP_INSTALL: renderStepInstall(); break;
        }
    }

    private void addStepProgressBar() {
        LinearLayout pills = new LinearLayout(this);
        pills.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, OgdDialogs.dp(this, 6));
        lp.bottomMargin = OgdDialogs.dp(this, 10);
        int gap = OgdDialogs.dp(this, 4);
        for (int s = STEP_EDITION; s <= STEP_INSTALL; ++s) {
            View bar = new View(this);
            bar.setBackgroundColor(s <= wizardStep ? 0xffd7bd7b : 0xff283234);
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
            if (s > STEP_EDITION) blp.leftMargin = gap;
            pills.addView(bar, blp);
        }
        stepContainer.addView(pills, lp);
    }

    private File wizardTargetRoot() {
        if (storageTargets == null || storageTargets.isEmpty()) return selectedRoot;
        int idx = Math.max(0, Math.min(selectedStorageIndex, storageTargets.size() - 1));
        return new File(storageTargets.get(idx).dir, selectedEdition.installSubdir());
    }

    private void renderStepEdition() {
        StringBuilder introText = new StringBuilder();
        if (upgradeMigrationRequired) {
            introText.append("Major Update Detected \u2014 Fresh Setup Required\n")
                    .append("This update introduces separate GOG and Steam editions, new shader caches, and updated setup defaults. ")
                    .append("Please complete setup once for the edition you want to play.");
            if (legacySaveFileCount > 0) {
                introText.append("\nExisting saves detected (").append(legacySaveFileCount)
                        .append(" file(s)) \u2014 they will be backed up and restored automatically.");
            }
            if (legacyInstallDetected) {
                introText.append("\nOld pre-update game files will be cleaned up automatically after installation succeeds.");
            }
            introText.append("\n\n");
        }
        introText.append("Select which PC version of Grim Dawn you are installing.\n")
                .append("Each edition installs into its own dedicated app folder so GOG and Steam builds stay cleanly separated.");
        TextView intro = makeInfoCard(introText.toString());
        stepContainer.addView(intro);

        LinearLayout cards = new LinearLayout(this);
        cards.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.topMargin = OgdDialogs.dp(this, 14);
        stepContainer.addView(cards, clp);

        List<OgdEditionInstaller> editions = OgdEditionRegistry.all();
        int gap = OgdDialogs.dp(this, 14);
        for (int i = 0; i < editions.size(); ++i) {
            final OgdEditionInstaller ed = editions.get(i);
            Button btn = new Button(this);
            btn.setText(ed.displayName() + "\n" + ed.subtitle());
            btn.setAllCaps(false);
            btn.setGravity(Gravity.CENTER);
            btn.setPadding(OgdDialogs.dp(this, 16), OgdDialogs.dp(this, 24),
                    OgdDialogs.dp(this, 16), OgdDialogs.dp(this, 24));
            styleEditionCardButton(btn, ed.isEnabled());
            btn.setEnabled(ed.isEnabled());
            if (ed.isEnabled()) {
                btn.setOnClickListener(v -> {
                    if (selectedEdition != ed) {
                        selectedEdition = ed;
                        primaryInspection = null;
                        extraDlcInspection = null;
                    }
                    saveEditionId(this, ed.id());
                    wizardStep = STEP_STORAGE;
                    renderUi();
                });
            }
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) blp.leftMargin = gap;
            cards.addView(btn, blp);
        }

        if (!upgradeMigrationRequired && isBaseInstalled(selectedRoot)) {
            Button backManage = new Button(this);
            backManage.setText("\u2190 Manage Existing Install");
            OgdDialogs.styleChoiceButton(backManage, false);
            backManage.setOnClickListener(v -> {
                wizardMode = false;
                renderUi();
            });
            footerRow.addView(backManage);
        }

        addSpacer(footerRow);

        Button crashBtn = new Button(this);
        crashBtn.setText("Crash Report / Logs");
        OgdDialogs.styleChoiceButton(crashBtn, false);
        crashBtn.setOnClickListener(v -> openCrashReportScreen());
        footerRow.addView(crashBtn);
    }

    private void renderStepStorage() {
        TextView info = makeInfoCard(
                "Edition: " + selectedEdition.displayName() + " \u2014 " + selectedEdition.subtitle() + "\n"
                        + selectedEdition.requiredVersionSummary());
        stepContainer.addView(info);

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Choose Storage Location", 12));

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(row, rlp);

        int gap = OgdDialogs.dp(this, 8);
        boolean hasSd = false;
        for (int i = 0; i < storageTargets.size(); ++i) {
            final int idx = i;
            StorageTarget t = storageTargets.get(i);
            if (t.isSdCard) hasSd = true;
            File candidateRoot = new File(t.dir, selectedEdition.installSubdir());
            boolean hasExisting = isBaseInstalled(candidateRoot);
            Button btn = new Button(this);
            btn.setText(t.label + " (" + formatFreeSpace(t.dir) + ")" + (hasExisting ? " [Installed]" : ""));
            OgdDialogs.styleChoiceButton(btn, idx == selectedStorageIndex);
            btn.setOnClickListener(v -> {
                selectedStorageIndex = idx;
                renderUi();
            });
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) blp.leftMargin = gap;
            row.addView(btn, blp);
        }
        if (!hasSd) {
            Button noSd = new Button(this);
            noSd.setText("SD Card (Not Inserted)");
            OgdDialogs.styleChoiceButton(noSd, false);
            noSd.setEnabled(false);
            noSd.setAlpha(0.5f);
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (!storageTargets.isEmpty()) blp.leftMargin = gap;
            row.addView(noSd, blp);
        }

        File targetRoot = wizardTargetRoot();
        boolean legacyParentInstalled = !storageTargets.isEmpty()
                && isBaseInstalled(storageTargets.get(Math.min(selectedStorageIndex, storageTargets.size() - 1)).dir);
        StringBuilder pathNote = new StringBuilder();
        pathNote.append("Install Folder: ").append(targetRoot != null ? targetRoot.getAbsolutePath() : "Unavailable")
                .append("\nAll game files, saves, and shader caches for this edition stay isolated inside /")
                .append(selectedEdition.installSubdir()).append("/, separate from other editions.");
        if (targetRoot != null && isBaseInstalled(targetRoot)) {
            pathNote.append("\n[Existing ").append(selectedEdition.displayName()).append(" install found here]");
        } else if (legacyParentInstalled) {
            pathNote.append("\n[Note: a legacy install exists in the parent folder; fresh wizard installs use the isolated /")
                    .append(selectedEdition.installSubdir()).append(" folder]");
        }
        TextView pathCard = makeInfoCard(pathNote.toString());
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.topMargin = OgdDialogs.dp(this, 10);
        stepContainer.addView(pathCard, plp);

        addWizardBackNextFooter(true);
    }

    private void renderStepFolders() {
        TextView guide = makeInfoCard(
                "\u2022 " + selectedEdition.sourceFolderPrompt()
                        + " (Required): Pick your 32-bit PC Grim Dawn root folder. Any DLCs already inside it (Crucible, AoM, FG, FoA) are detected automatically \u2014 nothing copies until Step 6.\n"
                        + "\u2022 + Separate DLC Folder (Optional): Only needed if a DLC/expansion is stored outside your main "
                        + selectedEdition.displayName() + " folder. Queued DLCs merge into /"
                        + selectedEdition.installSubdir() + "/ at Step 6.\n"
                        + "\u2022 Restore Save Backup (Optional): Pick a PC Grim Dawn save/ folder or exported OpenGrimDawn-Saves/ backup to copy your characters & stash into /"
                        + selectedEdition.installSubdir() + "/ at Step 6. Skip for a fresh start.");
        stepContainer.addView(guide);

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        alp.topMargin = OgdDialogs.dp(this, 8);
        int gap = OgdDialogs.dp(this, 8);

        Button pickMainBtn = new Button(this);
        pickMainBtn.setText(selectedEdition.sourceFolderPrompt());
        OgdDialogs.styleActionButton(pickMainBtn, true);
        pickMainBtn.setEnabled(!busy);
        pickMainBtn.setOnClickListener(v -> openTreePicker(REQ_WIZARD_PRIMARY_TREE, false));
        actions.addView(pickMainBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.3f));

        Button pickDlcBtn = new Button(this);
        pickDlcBtn.setText("+ Separate DLC Folder");
        OgdDialogs.styleChoiceButton(pickDlcBtn, extraDlcInspection != null && extraDlcInspection.valid);
        pickDlcBtn.setEnabled(!busy);
        pickDlcBtn.setOnClickListener(v -> openTreePicker(REQ_WIZARD_EXTRA_DLC, false));
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        dlp.leftMargin = gap;
        actions.addView(pickDlcBtn, dlp);

        Button pickSaveBtn = new Button(this);
        pickSaveBtn.setText("Restore Save Backup");
        OgdDialogs.styleChoiceButton(pickSaveBtn, queuedSaveTreeUri != null);
        pickSaveBtn.setEnabled(!busy);
        pickSaveBtn.setOnClickListener(v -> openTreePicker(REQ_WIZARD_SAVE_RESTORE, false));
        LinearLayout.LayoutParams svlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        svlp.leftMargin = gap;
        actions.addView(pickSaveBtn, svlp);

        stepContainer.addView(actions, alp);

        TextView card = makeInfoCard(buildFolderInspectionSummary());
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.topMargin = OgdDialogs.dp(this, 10);
        stepContainer.addView(card, clp);

        stepStatusView = makeStatusText();
        stepContainer.addView(stepStatusView);
        if (busy) stepStatusView.setText("Inspecting selected folder (no files copied yet)...");

        boolean targetAlreadyInstalled = isBaseInstalled(wizardTargetRoot());
        boolean steamMismatch = "steam".equals(selectedEdition.id())
                && primaryInspection != null && !primaryInspection.versionMismatches.isEmpty();
        boolean canContinue = !busy && ((primaryInspection != null && primaryInspection.valid && !steamMismatch)
                || (primaryInspection == null && targetAlreadyInstalled));
        addWizardBackNextFooter(canContinue);
    }

    private String buildFolderInspectionSummary() {
        File targetRoot = wizardTargetRoot();
        boolean targetInstalled = isBaseInstalled(targetRoot);
        if (primaryInspection == null) {
            if (targetInstalled) {
                return buildInstalledChecklist(targetRoot, selectedEdition.displayName() + " (Already Installed)")
                        + "\n\nNo new folder selected \u2014 you can still add a separate DLC folder, queue a save restore, or tap Next.";
            }
            return "Nothing selected yet.\n"
                    + "Tap \"" + selectedEdition.sourceFolderPrompt() + "\" to validate your 32-bit PC binaries and scan for DLCs upfront before anything is copied.";
        }
        if (!primaryInspection.valid) {
            return "[Error] " + (primaryInspection.errorMessage != null ? primaryInspection.errorMessage : "Invalid folder.");
        }

        StringBuilder sb = new StringBuilder();
        sb.append("Detected Source: ").append(primaryInspection.editionLabel).append('\n');
        sb.append(primaryInspection.hasBase ? "[OK] Base Game + 32-bit Binaries\n" : "[Optional] Standalone DLC / Bundle\n");
        for (String b : primaryInspection.binaryDetails) {
            sb.append("     ").append(b).append('\n');
        }
        sb.append(primaryInspection.hasCrucible
                ? "[OK] Crucible DLC (" + primaryInspection.crucibleDetail + ")\n"
                : "[Optional] Crucible DLC (not in folder)\n");
        sb.append(primaryInspection.hasGdx1 ? "[OK] " : "[Optional] ").append("Ashes of Malmouth (gdx1/)\n");
        sb.append(primaryInspection.hasGdx2 ? "[OK] " : "[Optional] ").append("Forgotten Gods (gdx2/)\n");
        sb.append(primaryInspection.hasGdx3 ? "[OK] " : "[Optional] ").append("Fangs of Asterkarn (gdx3/)\n");
        sb.append("Queued Copy: ").append(primaryInspection.copyPlan.size()).append(" files (")
                .append(formatSizeMB(primaryInspection.totalBytes)).append(")");

        if (!primaryInspection.versionMismatches.isEmpty()) {
            sb.append("\n[WARNING] Binary version mismatch against ").append(selectedEdition.displayName())
                    .append(" v1.3.1.2 (2026-11-13):");
            for (String mismatch : primaryInspection.versionMismatches) {
                sb.append("\n     ").append(mismatch);
            }
        }
        if (extraDlcInspection != null && extraDlcInspection.valid) {
            sb.append("\n[+DLC] Additional DLC folder queued: ").append(extraDlcInspection.copyPlan.size())
                    .append(" files (").append(formatSizeMB(extraDlcInspection.totalBytes)).append(")");
        }
        if (queuedSaveTreeUri != null) {
            sb.append("\n[+Saves] ").append(queuedSaveSummary);
        }
        return sb.toString();
    }

    private void renderStepDriver() {
        String gpuSummary = gpuInfo != null ? gpuInfo.displaySummary() : "Unknown GPU";
        List<OgdDriverManager.DriverInfo> installedDrivers = OgdDriverManager.listDrivers(this);
        int gap = OgdDialogs.dp(this, 8);
        LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mlp.topMargin = gap;

        if (gpuInfo != null && !gpuInfo.isAdreno) {
            TextView intro = makeInfoCard(
                    "Detected GPU: " + gpuSummary + "\n"
                            + "Qualcomm Turnip auto-download is Adreno-only. Use your device's system Vulkan driver, or import a local custom Vulkan driver (.zip) such as RADV Exynos below.");
            stepContainer.addView(intro);

            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            rlp.topMargin = OgdDialogs.dp(this, 10);
            stepContainer.addView(row, rlp);

            Button autoBtn = new Button(this);
            autoBtn.setText("Auto-Tuned System Vulkan (Recommended)");
            OgdDialogs.styleChoiceButton(autoBtn, !safeVulkanMode);
            autoBtn.setOnClickListener(v -> {
                safeVulkanMode = false;
                renderUi();
            });
            row.addView(autoBtn, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            Button safeBtn = new Button(this);
            safeBtn.setText("Safe Mode (Extra Compatibility)");
            OgdDialogs.styleChoiceButton(safeBtn, safeVulkanMode);
            safeBtn.setOnClickListener(v -> {
                safeVulkanMode = true;
                renderUi();
            });
            row.addView(safeBtn, mlp);

            TextView modeNote = makeInfoCard(safeVulkanMode
                    ? "Writes safe_vulkan = 1 to scaling.ini: enables strict compatibility fallbacks for older or stricter non-Adreno drivers if you hit visual glitches or crashes."
                    : "Writes safe_vulkan = 0 to scaling.ini: uses automatic GPU detection, BC texture fallbacks, and conservative presets while keeping upfront shader compilation active.");
            LinearLayout.LayoutParams nlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            nlp.topMargin = OgdDialogs.dp(this, 10);
            stepContainer.addView(modeNote, nlp);

            stepContainer.addView(OgdDialogs.sectionLabel(this, "Custom Local Vulkan Driver (Optional)", 10));
            LinearLayout drvRow = new LinearLayout(this);
            drvRow.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams drlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            drlp.topMargin = OgdDialogs.dp(this, 6);
            stepContainer.addView(drvRow, drlp);

            Button sysBtn = new Button(this);
            sysBtn.setText("System Default (Device Vulkan)");
            OgdDialogs.styleChoiceButton(sysBtn, driverMode == DRIVER_SYSTEM || driverMode == DRIVER_DOWNLOAD_TURNIP);
            sysBtn.setOnClickListener(v -> {
                driverMode = DRIVER_SYSTEM;
                renderUi();
            });
            drvRow.addView(sysBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            Button zipBtn = new Button(this);
            String zipLabel = (driverMode == DRIVER_IMPORT_ZIP && !queuedDriverZipName.isEmpty())
                    ? "Import Custom Driver (.zip): " + queuedDriverZipName
                    : "Import Custom Driver (.zip)...";
            zipBtn.setText(zipLabel);
            OgdDialogs.styleChoiceButton(zipBtn, driverMode == DRIVER_IMPORT_ZIP);
            zipBtn.setOnClickListener(v -> openDriverPicker(REQ_WIZARD_DRIVER_ZIP));
            drvRow.addView(zipBtn, mlp);

            if (!installedDrivers.isEmpty()) {
                String currentLabel = OgdDriverManager.getSelectedDriverName(this);
                for (OgdDriverManager.DriverInfo d : installedDrivers) {
                    if (d.id.equals(existingDriverId)) {
                        currentLabel = d.displayName();
                        break;
                    }
                }
                Button existingBtn = new Button(this);
                existingBtn.setText("Use Already-Installed Driver: " + currentLabel);
                OgdDialogs.styleChoiceButton(existingBtn, driverMode == DRIVER_EXISTING);
                existingBtn.setOnClickListener(v -> showExistingDriverPicker(installedDrivers, true));
                drvRow.addView(existingBtn, mlp);
            }

            addWizardBackNextFooter(true);
            return;
        }

        TextView intro = makeInfoCard(
                "Detected GPU: " + gpuSummary + "\n"
                        + "System Default (Qualcomm) works out-of-the-box; Mainline Turnip is downloaded or imported during the final Install step.");
        stepContainer.addView(intro);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = OgdDialogs.dp(this, 10);
        stepContainer.addView(row, rlp);

        Button sysBtn = new Button(this);
        sysBtn.setText("System Default (Qualcomm / Device Vulkan)");
        OgdDialogs.styleChoiceButton(sysBtn, driverMode == DRIVER_SYSTEM);
        sysBtn.setOnClickListener(v -> {
            driverMode = DRIVER_SYSTEM;
            renderUi();
        });
        row.addView(sysBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        Button dlBtn = new Button(this);
        dlBtn.setText("Download Latest Mainline Turnip (during Install step)");
        OgdDialogs.styleChoiceButton(dlBtn, driverMode == DRIVER_DOWNLOAD_TURNIP);
        dlBtn.setOnClickListener(v -> {
            driverMode = DRIVER_DOWNLOAD_TURNIP;
            renderUi();
        });
        row.addView(dlBtn, mlp);

        Button zipBtn = new Button(this);
        String zipLabel = (driverMode == DRIVER_IMPORT_ZIP && !queuedDriverZipName.isEmpty())
                ? "Import Custom Driver (.zip): " + queuedDriverZipName
                : "Import Custom Driver (.zip)...";
        zipBtn.setText(zipLabel);
        OgdDialogs.styleChoiceButton(zipBtn, driverMode == DRIVER_IMPORT_ZIP);
        zipBtn.setOnClickListener(v -> openDriverPicker(REQ_WIZARD_DRIVER_ZIP));
        row.addView(zipBtn, mlp);

        if (!installedDrivers.isEmpty()) {
            String currentLabel = OgdDriverManager.getSelectedDriverName(this);
            for (OgdDriverManager.DriverInfo d : installedDrivers) {
                if (d.id.equals(existingDriverId)) {
                    currentLabel = d.displayName();
                    break;
                }
            }
            Button existingBtn = new Button(this);
            existingBtn.setText("Use Already-Installed Driver: " + currentLabel);
            OgdDialogs.styleChoiceButton(existingBtn, driverMode == DRIVER_EXISTING);
            existingBtn.setOnClickListener(v -> showExistingDriverPicker(installedDrivers, true));
            row.addView(existingBtn, mlp);
        }

        addWizardBackNextFooter(true);
    }

    private void renderStepShaders() {
        stepContainer.addView(OgdDialogs.sectionLabel(this, "In-Game UI Scale (1080p Handhelds)", 2));
        addUiScaleButtons(stepContainer, uiScaleChoice, scale -> {
            uiScaleChoice = scale;
            renderUi();
        });
        TextView uiNote = makeInfoCard(
                "Sets Grim Dawn's in-game HUD/text scale from first launch (" + describeUiScale(uiScaleChoice)
                        + "). Adjustable anytime in Grim Dawn Options \u2192 UI.");
        LinearLayout.LayoutParams uilp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        uilp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(uiNote, uilp);

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Shader Precompilation", 10));
        Button toggleBtn = new Button(this);
        toggleBtn.setText((precompileShaders ? "[\u2713] " : "[  ] ")
                + "Precompile all game shaders on first launch (Recommended)");
        OgdDialogs.styleChoiceButton(toggleBtn, precompileShaders);
        toggleBtn.setOnClickListener(v -> {
            precompileShaders = !precompileShaders;
            renderUi();
        });
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tlp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(toggleBtn, tlp);

        TextView note = makeInfoCard(precompileShaders
                ? "Compiles all 2,310 shaders upfront on first boot (~15s Turnip / ~41s Qualcomm) so gameplay stays stutter-free."
                : "Writes precompile_shaders = 0 to scaling.ini. You can compile all shaders manually anytime in L3+R3 \u2192 Driver.");
        LinearLayout.LayoutParams nlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        nlp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(note, nlp);

        addWizardBackNextFooter(true);
    }

    private void renderStepInstall() {
        File targetRoot = wizardTargetRoot();
        StringBuilder sum = new StringBuilder();
        sum.append("Edition: ").append(selectedEdition.displayName()).append('\n');
        sum.append("Install Location: ").append(targetRoot != null ? targetRoot.getAbsolutePath() : "?").append('\n');

        int totalFiles = 0;
        long totalBytes = 0;
        if (primaryInspection != null && primaryInspection.valid) {
            totalFiles += primaryInspection.copyPlan.size();
            totalBytes += primaryInspection.totalBytes;
        }
        if (extraDlcInspection != null && extraDlcInspection.valid) {
            totalFiles += extraDlcInspection.copyPlan.size();
            totalBytes += extraDlcInspection.totalBytes;
        }
        sum.append("Game & DLC Files: ");
        if (totalFiles > 0) {
            sum.append(totalFiles).append(" files (").append(formatSizeMB(totalBytes)).append(")");
        } else {
            sum.append("Use existing installation in target folder");
        }
        sum.append('\n');
        if (gpuInfo != null && !gpuInfo.isAdreno) {
            sum.append("GPU Compatibility: ")
                    .append(safeVulkanMode ? "Safe Mode (safe_vulkan = 1)" : "Auto-Tuned System Vulkan")
                    .append('\n');
        }
        sum.append("Vulkan Driver: ").append(describeQueuedDriver()).append('\n');
        sum.append("In-Game UI Scale: ").append(describeUiScale(uiScaleChoice)).append('\n');
        sum.append("Shader Precompilation: ").append(precompileShaders ? "On (first launch)" : "Off (manual in-game)");
        if (queuedSaveTreeUri != null) {
            sum.append('\n').append("Save Restore: ").append(queuedSaveSummary);
        } else if (legacySaveFileCount > 0) {
            sum.append('\n').append("Legacy Saves: ").append(legacySaveFileCount)
                    .append(" file(s) will be backed up & restored automatically");
        }
        if (legacyInstallDetected) {
            sum.append('\n').append("Legacy Cleanup: Old pre-update game files will be removed after install completes");
        }

        stepContainer.addView(makeInfoCard(sum.toString()));

        wizardProgressBar = createThemedProgressBar();
        wizardProgressBar.setMax(1000);
        wizardProgressBar.setProgress(installProgressPermille);
        LinearLayout.LayoutParams pblp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, OgdDialogs.dp(this, 18));
        pblp.topMargin = OgdDialogs.dp(this, 14);
        stepContainer.addView(wizardProgressBar, pblp);

        wizardInstallStatusView = makeStatusText();
        if (!installStatusText.isEmpty()) {
            wizardInstallStatusView.setText(installStatusText);
        } else {
            wizardInstallStatusView.setText("Review settings above and tap Start Install.");
        }
        stepContainer.addView(wizardInstallStatusView);

        if (busy) {
            Button workingBtn = new Button(this);
            workingBtn.setText("Installing...");
            OgdDialogs.styleActionButton(workingBtn, false);
            workingBtn.setEnabled(false);
            addSpacer(footerRow);
            footerRow.addView(workingBtn);
        } else if (installFinished && installSucceeded) {
            Button manageBtn = new Button(this);
            manageBtn.setText("Manage Install");
            OgdDialogs.styleChoiceButton(manageBtn, false);
            manageBtn.setOnClickListener(v -> {
                wizardMode = false;
                renderUi();
            });
            footerRow.addView(manageBtn);

            addSpacer(footerRow);

            Button playBtn = new Button(this);
            playBtn.setText("Play Grim Dawn");
            OgdDialogs.styleActionButton(playBtn, true);
            playBtn.setOnClickListener(v -> launchGame());
            footerRow.addView(playBtn);
        } else {
            Button backBtn = new Button(this);
            backBtn.setText("\u2190 Back");
            OgdDialogs.styleChoiceButton(backBtn, false);
            backBtn.setOnClickListener(v -> {
                wizardStep = STEP_SHADERS;
                renderUi();
            });
            footerRow.addView(backBtn);

            addSpacer(footerRow);

            Button startBtn = new Button(this);
            startBtn.setText(installFinished ? "Retry Install" : "Start Install");
            OgdDialogs.styleActionButton(startBtn, true);
            startBtn.setOnClickListener(v -> executeWizardInstall());
            footerRow.addView(startBtn);
        }
    }

    private String describeQueuedDriver() {
        switch (driverMode) {
            case DRIVER_DOWNLOAD_TURNIP:
                return "Download Latest Mainline Turnip";
            case DRIVER_IMPORT_ZIP:
                return queuedDriverZipName.isEmpty() ? "Import Custom Driver (.zip)" : "Import " + queuedDriverZipName;
            case DRIVER_EXISTING:
                for (OgdDriverManager.DriverInfo d : OgdDriverManager.listDrivers(this)) {
                    if (d.id.equals(existingDriverId)) return d.displayName();
                }
                return OgdDriverManager.getSelectedDriverName(this);
            default:
                return "System Default (Qualcomm / Device Vulkan)";
        }
    }

    private void addWizardBackNextFooter(boolean canNext) {
        Button backBtn = new Button(this);
        backBtn.setText("\u2190 Back");
        OgdDialogs.styleChoiceButton(backBtn, false);
        backBtn.setEnabled(!busy);
        backBtn.setOnClickListener(v -> {
            if (wizardStep > STEP_EDITION) {
                wizardStep--;
                renderUi();
            }
        });
        footerRow.addView(backBtn);

        addSpacer(footerRow);

        Button nextBtn = new Button(this);
        nextBtn.setText("Next \u2192");
        OgdDialogs.styleActionButton(nextBtn, true);
        nextBtn.setEnabled(canNext && !busy);
        nextBtn.setOnClickListener(v -> {
            if (wizardStep < STEP_INSTALL) {
                wizardStep++;
                renderUi();
            }
        });
        footerRow.addView(nextBtn);
    }

    private void renderManageExisting() {
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        OgdEditionInstaller activeEd = OgdEditionRegistry.byId(prefs.getString(PREF_EDITION, "gog"));
        headerTitleView.setText("Open Grim Dawn \u2014 Manage Install (" + activeEd.displayName() + ")");
        headerSubView.setText("Base game is ready. Launch directly, add DLCs/saves, switch Vulkan driver, or re-run Setup Wizard.");

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Install Location", 4));
        LinearLayout storageRow = new LinearLayout(this);
        storageRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams srp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        srp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(storageRow, srp);

        int gap = OgdDialogs.dp(this, 8);
        boolean hasSd = false;
        String selPath = selectedRoot != null ? selectedRoot.getAbsolutePath() : "";
        for (int i = 0; i < storageTargets.size(); ++i) {
            final StorageTarget target = storageTargets.get(i);
            if (target.isSdCard) hasSd = true;
            File candidateEd = new File(target.dir, activeEd.installSubdir());
            final File chooseDir = isBaseInstalled(candidateEd) || !isBaseInstalled(target.dir)
                    ? candidateEd : target.dir;
            boolean isSel = selPath.equals(target.dir.getAbsolutePath())
                    || selPath.equals(candidateEd.getAbsolutePath());
            Button btn = new Button(this);
            btn.setText(target.label + " (" + formatFreeSpace(target.dir) + ")");
            OgdDialogs.styleChoiceButton(btn, isSel);
            btn.setEnabled(!busy);
            btn.setOnClickListener(v -> {
                if (busy) return;
                selectedRoot = isBaseInstalled(target.dir) && !isBaseInstalled(candidateEd) ? target.dir : chooseDir;
                saveGameRoot(this, selectedRoot);
                renderUi();
            });
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) blp.leftMargin = gap;
            storageRow.addView(btn, blp);
        }
        if (!hasSd) {
            Button noSd = new Button(this);
            noSd.setText("SD Card (Not Inserted)");
            OgdDialogs.styleChoiceButton(noSd, false);
            noSd.setEnabled(false);
            noSd.setAlpha(0.5f);
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (!storageTargets.isEmpty()) blp.leftMargin = gap;
            storageRow.addView(noSd, blp);
        }

        managePathView = new TextView(this);
        managePathView.setTextSize(11);
        managePathView.setTextColor(0xff9a9282);
        managePathView.setText("Folder: " + (selectedRoot != null ? selectedRoot.getAbsolutePath() : "Unavailable"));
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.topMargin = OgdDialogs.dp(this, 4);
        stepContainer.addView(managePathView, plp);

        manageChecklistView = makeInfoCard(buildInstalledChecklist(selectedRoot, activeEd.displayName()));
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.topMargin = OgdDialogs.dp(this, 8);
        stepContainer.addView(manageChecklistView, clp);

        manageStatusView = makeStatusText();
        stepContainer.addView(manageStatusView);

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        alp.topMargin = OgdDialogs.dp(this, 8);
        stepContainer.addView(actions, alp);

        Button addFolderBtn = new Button(this);
        addFolderBtn.setText("Add / Re-import PC Folder or DLC");
        OgdDialogs.styleChoiceButton(addFolderBtn, false);
        addFolderBtn.setEnabled(!busy);
        addFolderBtn.setOnClickListener(v -> openTreePicker(REQ_MANAGE_IMPORT_TREE, false));
        actions.addView(addFolderBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.15f));

        Button wizardBtn = new Button(this);
        wizardBtn.setText("Run Setup Wizard");
        OgdDialogs.styleChoiceButton(wizardBtn, false);
        wizardBtn.setEnabled(!busy);
        wizardBtn.setOnClickListener(v -> {
            wizardMode = true;
            wizardStep = STEP_EDITION;
            installFinished = false;
            installSucceeded = false;
            renderUi();
        });
        LinearLayout.LayoutParams wlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.85f);
        wlp.leftMargin = gap;
        actions.addView(wizardBtn, wlp);

        LinearLayout saveRow = new LinearLayout(this);
        saveRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams svrLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        svrLp.topMargin = gap;
        stepContainer.addView(saveRow, svrLp);

        Button exportSavesBtn = new Button(this);
        exportSavesBtn.setText("Export Saves");
        OgdDialogs.styleChoiceButton(exportSavesBtn, false);
        exportSavesBtn.setEnabled(!busy);
        exportSavesBtn.setOnClickListener(v -> openTreePicker(REQ_EXPORT_SAVES, true));
        saveRow.addView(exportSavesBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button importSavesBtn = new Button(this);
        importSavesBtn.setText("Import Saves");
        OgdDialogs.styleChoiceButton(importSavesBtn, false);
        importSavesBtn.setEnabled(!busy);
        importSavesBtn.setOnClickListener(v -> openTreePicker(REQ_IMPORT_SAVES, false));
        LinearLayout.LayoutParams islp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        islp.leftMargin = gap;
        saveRow.addView(importSavesBtn, islp);

        Button crashBtn = new Button(this);
        crashBtn.setText("Crash Report / Logs");
        OgdDialogs.styleChoiceButton(crashBtn, false);
        crashBtn.setEnabled(!busy);
        crashBtn.setOnClickListener(v -> openCrashReportScreen());
        LinearLayout.LayoutParams crlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        crlp.leftMargin = gap;
        saveRow.addView(crashBtn, crlp);

        stepContainer.addView(OgdDialogs.sectionLabel(this, "Rainbow Filter & Mods", 10));
        OgdModManager.RainbowStatus rbStatus = OgdModManager.inspectRainbow(selectedRoot);
        LinearLayout rbRow = new LinearLayout(this);
        rbRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rblp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rblp.topMargin = OgdDialogs.dp(this, 6);
        stepContainer.addView(rbRow, rblp);

        TextView rbLabel = new TextView(this);
        rbLabel.setTextSize(12.5f);
        rbLabel.setTextColor(0xffece5d3);
        rbLabel.setBackgroundColor(0xff161e20);
        rbLabel.setPadding(OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6),
                OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6));
        rbLabel.setText("Rainbow Filter: " + rbStatus.summary);
        rbRow.addView(rbLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.25f));

        Button rbInstallBtn = new Button(this);
        rbInstallBtn.setText("Install Rainbow (.zip/.txt)");
        OgdDialogs.styleChoiceButton(rbInstallBtn, false);
        rbInstallBtn.setEnabled(!busy);
        rbInstallBtn.setOnClickListener(v -> openRainbowPicker());
        LinearLayout.LayoutParams rbilp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        rbilp.leftMargin = gap;
        rbRow.addView(rbInstallBtn, rbilp);

        if (rbStatus.installed) {
            Button rbToggleBtn = new Button(this);
            rbToggleBtn.setText(rbStatus.enabled ? "Disable" : "Enable");
            OgdDialogs.styleChoiceButton(rbToggleBtn, rbStatus.enabled);
            rbToggleBtn.setEnabled(!busy);
            rbToggleBtn.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean next = !rbStatus.enabled;
                boolean ok = OgdModManager.setRainbowEnabled(selectedRoot, next);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok
                            ? "Rainbow Filter " + (next ? "enabled." : "disabled.")
                            : "Could not toggle Rainbow Filter.");
                }
            });
            LinearLayout.LayoutParams rbtlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            rbtlp.leftMargin = gap;
            rbRow.addView(rbToggleBtn, rbtlp);

            Button rbRemoveBtn = new Button(this);
            rbRemoveBtn.setText("Remove");
            OgdDialogs.styleChoiceButton(rbRemoveBtn, false);
            rbRemoveBtn.setEnabled(!busy);
            rbRemoveBtn.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean ok = OgdModManager.removeRainbow(selectedRoot);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok ? "Rainbow Filter removed." : "Could not remove Rainbow Filter.");
                }
            });
            LinearLayout.LayoutParams rbrlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            rbrlp.leftMargin = gap;
            rbRow.addView(rbRemoveBtn, rbrlp);
        }

        LinearLayout modHeaderRow = new LinearLayout(this);
        modHeaderRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams mhlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mhlp.topMargin = gap;
        stepContainer.addView(modHeaderRow, mhlp);

        List<OgdModManager.ModEntry> installedMods = OgdModManager.listMods(selectedRoot);
        TextView modLabel = new TextView(this);
        modLabel.setTextSize(12.5f);
        modLabel.setTextColor(0xffece5d3);
        modLabel.setBackgroundColor(0xff161e20);
        modLabel.setPadding(OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6),
                OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6));
        modLabel.setText(installedMods.isEmpty()
                ? "Custom Mods: None installed"
                : "Custom Mods: " + installedMods.size() + " installed");
        modHeaderRow.addView(modLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.25f));

        Button modInstallBtn = new Button(this);
        modInstallBtn.setText("Install Mod (.zip)");
        OgdDialogs.styleChoiceButton(modInstallBtn, false);
        modInstallBtn.setEnabled(!busy);
        modInstallBtn.setOnClickListener(v -> openDriverPicker(REQ_INSTALL_MOD_ZIP));
        LinearLayout.LayoutParams milp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        milp.leftMargin = gap;
        modHeaderRow.addView(modInstallBtn, milp);

        for (final OgdModManager.ModEntry mod : installedMods) {
            LinearLayout mRow = new LinearLayout(this);
            mRow.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams ml = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            ml.topMargin = OgdDialogs.dp(this, 4);
            stepContainer.addView(mRow, ml);

            TextView mName = new TextView(this);
            mName.setTextSize(11.5f);
            mName.setTextColor(mod.enabled ? 0xffece5d3 : 0xff9a9282);
            mName.setText(mod.name + " (" + OgdModManager.formatSize(mod.sizeBytes) + ") ["
                    + (mod.enabled ? "Enabled" : "Disabled") + "]");
            mName.setPadding(OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 4),
                    OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 4));
            mRow.addView(mName, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.4f));

            Button mToggle = new Button(this);
            mToggle.setText(mod.enabled ? "Disable" : "Enable");
            OgdDialogs.styleChoiceButton(mToggle, mod.enabled);
            mToggle.setEnabled(!busy);
            mToggle.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean next = !mod.enabled;
                boolean ok = OgdModManager.setModEnabled(selectedRoot, mod.name, next);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok
                            ? mod.name + " " + (next ? "enabled." : "disabled.")
                            : "Could not toggle mod " + mod.name + ".");
                }
            });
            LinearLayout.LayoutParams mtlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            mtlp.leftMargin = gap;
            mRow.addView(mToggle, mtlp);

            Button mRemove = new Button(this);
            mRemove.setText("Remove");
            OgdDialogs.styleChoiceButton(mRemove, false);
            mRemove.setEnabled(!busy);
            mRemove.setOnClickListener(v -> {
                if (busy || selectedRoot == null) return;
                boolean ok = OgdModManager.removeMod(selectedRoot, mod.name, mod.enabled);
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText(ok
                            ? "Removed mod " + mod.name + "."
                            : "Could not remove mod " + mod.name + ".");
                }
            });
            LinearLayout.LayoutParams mrlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.55f);
            mrlp.leftMargin = gap;
            mRow.addView(mRemove, mrlp);
        }

        if (gpuInfo != null && !gpuInfo.isAdreno) {
            stepContainer.addView(OgdDialogs.sectionLabel(this, "GPU Compatibility (Mali / System Vulkan)", 10));
            LinearLayout maliRow = new LinearLayout(this);
            maliRow.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            dlp.topMargin = OgdDialogs.dp(this, 6);
            stepContainer.addView(maliRow, dlp);

            manageDriverView = new TextView(this);
            manageDriverView.setTextSize(12.5f);
            manageDriverView.setTextColor(0xffece5d3);
            manageDriverView.setBackgroundColor(0xff161e20);
            manageDriverView.setPadding(OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6),
                    OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6));
            manageDriverView.setText("GPU: " + gpuInfo.displaySummary());
            maliRow.addView(manageDriverView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.2f));

            boolean curSafe = readSafeVulkanSetting(selectedRoot);
            Button autoBtn = new Button(this);
            autoBtn.setText("Auto-Tuned");
            OgdDialogs.styleChoiceButton(autoBtn, !curSafe);
            autoBtn.setEnabled(!busy);
            autoBtn.setOnClickListener(v -> applyManageSafeVulkan(false));
            LinearLayout.LayoutParams abl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.7f);
            abl.leftMargin = gap;
            maliRow.addView(autoBtn, abl);

            Button safeBtn = new Button(this);
            safeBtn.setText("Safe Mode (safe_vulkan)");
            OgdDialogs.styleChoiceButton(safeBtn, curSafe);
            safeBtn.setEnabled(!busy);
            safeBtn.setOnClickListener(v -> applyManageSafeVulkan(true));
            LinearLayout.LayoutParams sbl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
            sbl.leftMargin = gap;
            maliRow.addView(safeBtn, sbl);

            stepContainer.addView(OgdDialogs.sectionLabel(this, "Custom Local Vulkan Driver (e.g. RADV Exynos)", 6));
            LinearLayout drvRow = new LinearLayout(this);
            drvRow.setOrientation(LinearLayout.HORIZONTAL);
            drvRow.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams cdlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            cdlp.topMargin = OgdDialogs.dp(this, 4);
            stepContainer.addView(drvRow, cdlp);

            TextView drvNameView = makeInlineBadge("Vulkan Driver: " + OgdDriverManager.getSelectedDriverName(this));
            drvRow.addView(drvNameView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.3f));

            Button selDrvBtn = new Button(this);
            selDrvBtn.setText("Select Driver");
            OgdDialogs.styleChoiceButton(selDrvBtn, false);
            selDrvBtn.setEnabled(!busy);
            selDrvBtn.setOnClickListener(v -> showExistingDriverPicker(OgdDriverManager.listDrivers(this), false));
            LinearLayout.LayoutParams sdl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.7f);
            sdl.leftMargin = gap;
            drvRow.addView(selDrvBtn, sdl);

            Button impDrvBtn = new Button(this);
            impDrvBtn.setText("Import .zip");
            OgdDialogs.styleChoiceButton(impDrvBtn, false);
            impDrvBtn.setEnabled(!busy);
            impDrvBtn.setOnClickListener(v -> openDriverPicker(REQ_IMPORT_DRIVER_NOW));
            LinearLayout.LayoutParams idl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.65f);
            idl.leftMargin = gap;
            drvRow.addView(impDrvBtn, idl);
        } else {
            stepContainer.addView(OgdDialogs.sectionLabel(this, "GPU Driver (Adreno / Turnip)", 10));
            LinearLayout drvRow = new LinearLayout(this);
            drvRow.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            dlp.topMargin = OgdDialogs.dp(this, 6);
            stepContainer.addView(drvRow, dlp);

            manageDriverView = new TextView(this);
            manageDriverView.setTextSize(12.5f);
            manageDriverView.setTextColor(0xffece5d3);
            manageDriverView.setBackgroundColor(0xff161e20);
            manageDriverView.setPadding(OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6),
                    OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6));
            manageDriverView.setText("Vulkan Driver: " + OgdDriverManager.getSelectedDriverName(this));
            drvRow.addView(manageDriverView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.3f));

            Button selDrvBtn = new Button(this);
            selDrvBtn.setText("Select Driver");
            OgdDialogs.styleChoiceButton(selDrvBtn, false);
            selDrvBtn.setEnabled(!busy);
            selDrvBtn.setOnClickListener(v -> showExistingDriverPicker(OgdDriverManager.listDrivers(this), false));
            LinearLayout.LayoutParams sdl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.7f);
            sdl.leftMargin = gap;
            drvRow.addView(selDrvBtn, sdl);

            Button dlTurnipBtn = new Button(this);
            dlTurnipBtn.setText("Download Turnip");
            OgdDialogs.styleChoiceButton(dlTurnipBtn, false);
            dlTurnipBtn.setEnabled(!busy);
            dlTurnipBtn.setOnClickListener(v -> downloadTurnipNow());
            LinearLayout.LayoutParams dtl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.8f);
            dtl.leftMargin = gap;
            drvRow.addView(dlTurnipBtn, dtl);

            Button impDrvBtn = new Button(this);
            impDrvBtn.setText("Import .zip");
            OgdDialogs.styleChoiceButton(impDrvBtn, false);
            impDrvBtn.setEnabled(!busy);
            impDrvBtn.setOnClickListener(v -> openDriverPicker(REQ_IMPORT_DRIVER_NOW));
            LinearLayout.LayoutParams idl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.65f);
            idl.leftMargin = gap;
            drvRow.addView(impDrvBtn, idl);
        }

        stepContainer.addView(OgdDialogs.sectionLabel(this, "In-Game UI Scale (1080p Handhelds)", 10));
        String curScale = readUiScaleSetting(selectedRoot);
        addUiScaleButtons(stepContainer, curScale, scale -> {
            try {
                writeUiScaleSetting(selectedRoot, scale);
                uiScaleChoice = scale;
                renderUi();
                if (manageStatusView != null) {
                    manageStatusView.setText("In-game UI Scale set to " + describeUiScale(scale) + ".");
                }
            } catch (IOException ex) {
                if (manageStatusView != null) {
                    manageStatusView.setText("Failed to update options.txt: " + ex.getMessage());
                }
            }
        });

        addSpacer(footerRow);
        Button playBtn = new Button(this);
        playBtn.setText("Play Grim Dawn");
        OgdDialogs.styleActionButton(playBtn, true);
        playBtn.setEnabled(isBaseInstalled(selectedRoot) && !busy);
        playBtn.setOnClickListener(v -> launchGame());
        footerRow.addView(playBtn);
    }

    private String buildInstalledChecklist(File root, String editionName) {
        boolean baseOk = isBaseInstalled(root);
        boolean sm0 = hasFileCI(root, "mods", "survivalmode", "database", "survivalmode.arz");
        boolean sm1 = hasFileCI(root, "survivalmode1", "database", "survivalmode1.arz");
        boolean sm2 = hasFileCI(root, "survivalmode2", "database", "survivalmode2.arz");
        boolean sm3 = hasFileCI(root, "survivalmode3", "database", "survivalmode3.arz");
        boolean crucibleOk = sm0 || sm1 || sm2 || sm3;
        boolean gdx1Ok = hasFileCI(root, "gdx1", "database", "GDX1.arz");
        boolean gdx2Ok = hasFileCI(root, "gdx2", "database", "GDX2.arz");
        boolean gdx3Ok = hasFileCI(root, "gdx3", "database", "GDX3.arz");

        StringBuilder smDetail = new StringBuilder();
        if (sm0) smDetail.append("Base");
        if (sm1) { if (smDetail.length() > 0) smDetail.append(" + "); smDetail.append("AoM"); }
        if (sm2) { if (smDetail.length() > 0) smDetail.append(" + "); smDetail.append("FG"); }
        if (sm3) { if (smDetail.length() > 0) smDetail.append(" + "); smDetail.append("FoA"); }

        StringBuilder sb = new StringBuilder();
        sb.append("Edition: ").append(editionName).append('\n');
        sb.append(baseOk ? "[OK] " : "[Missing] ").append("Base Game + 32-bit Engine Binaries\n");
        sb.append(crucibleOk
                ? "[OK] Crucible DLC (" + smDetail + ")\n"
                : "[Optional] Crucible DLC (mods/survivalmode + survivalmode1\u20133)\n");
        sb.append(gdx1Ok ? "[OK] " : "[Optional] ").append("Ashes of Malmouth (gdx1/)\n");
        sb.append(gdx2Ok ? "[OK] " : "[Optional] ").append("Forgotten Gods (gdx2/)\n");
        sb.append(gdx3Ok ? "[OK] " : "[Optional] ").append("Fangs of Asterkarn (gdx3/)");
        return sb.toString();
    }

    private void openTreePicker(int reqCode, boolean writeAccess) {
        if (busy) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        int flags = Intent.FLAG_GRANT_READ_URI_PERMISSION;
        if (writeAccess) flags |= Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
        if (reqCode == REQ_SET_AUTO_BACKUP_DIR) {
            flags |= Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION;
        }
        intent.addFlags(flags);
        startActivityForResult(intent, reqCode);
    }

    private void openRainbowPicker() {
        if (busy) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{
                "application/zip", "application/x-zip-compressed", "text/plain", "application/octet-stream", "*/*"
        });
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivityForResult(intent, REQ_INSTALL_RAINBOW_ZIP);
    }

    private void openDriverPicker(int reqCode) {
        if (busy) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{
                "application/zip", "application/x-zip-compressed", "application/octet-stream", "*/*"
        });
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivityForResult(intent, reqCode);
    }

    private void openCrashReportScreen() {
        Intent cr = new Intent(this, OgdCrashReportActivity.class);
        File root = wizardMode ? wizardTargetRoot() : selectedRoot;
        if (root != null) cr.putExtra(EXTRA_GAME_ROOT, root.getAbsolutePath());
        startActivity(cr);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null) return;
        if (requestCode == REQ_INSTALL_RAINBOW_ZIP) {
            List<Uri> uris = new ArrayList<>();
            if (data.getClipData() != null) {
                int count = data.getClipData().getItemCount();
                for (int i = 0; i < count; i++) {
                    Uri u = data.getClipData().getItemAt(i).getUri();
                    if (u != null) uris.add(u);
                }
            } else if (data.getData() != null) {
                uris.add(data.getData());
            }
            if (!uris.isEmpty()) startInstallRainbowFiles(uris);
            return;
        }
        if (data.getData() == null) return;
        Uri uri = data.getData();
        if (requestCode == REQ_WIZARD_PRIMARY_TREE) {
            inspectFolderAsync(uri, false);
        } else if (requestCode == REQ_WIZARD_EXTRA_DLC) {
            inspectFolderAsync(uri, true);
        } else if (requestCode == REQ_WIZARD_SAVE_RESTORE) {
            inspectSaveFolderAsync(uri);
        } else if (requestCode == REQ_WIZARD_DRIVER_ZIP) {
            driverMode = DRIVER_IMPORT_ZIP;
            queuedDriverZipUri = uri;
            queuedDriverZipName = OgdDriverManager.queryDisplayName(this, uri);
            renderUi();
        } else if (requestCode == REQ_MANAGE_IMPORT_TREE) {
            startImmediateFolderImport(uri);
        } else if (requestCode == REQ_EXPORT_SAVES) {
            startExportSaves(uri);
        } else if (requestCode == REQ_IMPORT_SAVES) {
            startImportSaves(uri);
        } else if (requestCode == REQ_IMPORT_DRIVER_NOW) {
            startImportDriverNow(uri);
        } else if (requestCode == REQ_INSTALL_RAINBOW_ZIP) {
            startInstallRainbowZip(uri);
        } else if (requestCode == REQ_INSTALL_MOD_ZIP) {
            startInstallModZip(uri);
        } else if (requestCode == REQ_SET_AUTO_BACKUP_DIR) {
            OgdSaveBackupManager.setBackupTree(this, uri);
            if (selectedRoot != null) {
                OgdSaveBackupManager.backupAsync(this, selectedRoot, selectedEdition.id(), true, () -> {
                    if (currentPage == PAGE_SAVES) renderUi();
                });
            }
            renderUi();
        }
    }

    private void inspectFolderAsync(Uri treeUri, boolean extraDlcOnly) {
        busy = true;
        if (!extraDlcOnly) {
            currentPage = PAGE_INSTALL;
            installStatusText = "Inspecting selected folder...";
            installFinished = false;
            installSucceeded = false;
        }
        renderUi();
        executor.execute(() -> {
            FolderInspection res = inspectTree(treeUri, selectedEdition, extraDlcOnly);
            OgdEditionInstaller detected = selectedEdition;
            if (!extraDlcOnly && (!res.valid || !res.versionMismatches.isEmpty())) {
                for (OgdEditionInstaller cand : OgdEditionRegistry.all()) {
                    if (!cand.isEnabled() || cand.id().equals(selectedEdition.id())) continue;
                    FolderInspection alt = inspectTree(treeUri, cand, false);
                    if (alt.valid && alt.versionMismatches.isEmpty()) {
                        res = alt;
                        detected = cand;
                        break;
                    }
                }
            }
            final FolderInspection finalRes = res;
            final OgdEditionInstaller finalEd = detected;
            mainHandler.post(() -> {
                busy = false;
                if (extraDlcOnly) {
                    if (finalRes.valid) {
                        extraDlcInspection = finalRes;
                    } else if (stepStatusView != null) {
                        stepStatusView.setText("Extra DLC folder error: " + finalRes.errorMessage);
                        return;
                    }
                } else {
                    selectedEdition = finalEd;
                    primaryInspection = finalRes;
                    installStatusText = finalRes.valid && finalRes.versionMismatches.isEmpty()
                            ? "Detected " + finalEd.displayName() + " \u2014 ready to install."
                            : (finalRes.errorMessage != null ? finalRes.errorMessage : "Check folder warnings above.");
                    currentPage = PAGE_INSTALL;
                }
                renderUi();
            });
        });
    }

    private void inspectSaveFolderAsync(Uri treeUri) {
        busy = true;
        renderUi();
        executor.execute(() -> {
            ContentResolver cr = getContentResolver();
            String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
            List<DocEntry> top = listChildren(cr, treeUri, rootDocId);
            String srcDocId = rootDocId;
            boolean hasTopSaveRoot = findChildCI(top, "main", true) != null
                    || findChildCI(top, "user", true) != null;
            if (!hasTopSaveRoot) {
                DocEntry nested = findChildCI(top, "OpenGrimDawn-Saves", true);
                if (nested == null) nested = findChildCI(top, "save", true);
                if (nested != null) srcDocId = nested.id;
            }
            List<String[]> plan = new ArrayList<>();
            collectFiles(cr, treeUri, srcDocId, "", plan);
            mainHandler.post(() -> {
                busy = false;
                if (plan.isEmpty()) {
                    renderUi();
                    if (stepStatusView != null) {
                        stepStatusView.setText("No save files found in selected backup folder.");
                    }
                    return;
                }
                queuedSaveTreeUri = treeUri;
                queuedSavePlan = plan;
                queuedSaveSummary = plan.size() + " save file(s) queued for restore";
                renderUi();
            });
        });
    }

    private FolderInspection inspectTree(Uri treeUri, OgdEditionInstaller edition, boolean extraDlcOnly) {
        FolderInspection info = new FolderInspection();
        info.treeUri = treeUri;
        ContentResolver cr = getContentResolver();
        String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
        List<DocEntry> top = listChildren(cr, treeUri, rootDocId);

        if (findChildCI(top, "database", true) == null) {
            for (DocEntry e : top) {
                if (e.isDir && e.name.toLowerCase(Locale.ROOT).startsWith("grim dawn")) {
                    List<DocEntry> nested = listChildren(cr, treeUri, e.id);
                    if (findChildCI(nested, "database", true) != null) {
                        top = nested;
                        break;
                    }
                }
            }
        }

        DocEntry dbDir = findChildCI(top, "database", true);
        List<DocEntry> dbFiles = dbDir != null ? listChildren(cr, treeUri, dbDir.id) : new ArrayList<>();
        info.hasBase = findChildCI(dbFiles, "database.arz", false) != null;

        if (!info.hasBase) {
            for (String g : new String[]{"gdx1", "gdx2", "gdx3",
                    "survivalmode1", "survivalmode2", "survivalmode3"}) {
                if (findChildCI(dbFiles, g + ".arz", false) != null) {
                    info.standaloneDlc = g;
                    break;
                }
            }
            if (info.standaloneDlc == null && findChildCI(dbFiles, "survivalmode.arz", false) != null) {
                info.standaloneDlc = "mods/survivalmode";
            }
        }

        if (!info.hasBase && info.standaloneDlc == null) {
            for (DocEntry e : top) {
                String low = e.name.toLowerCase(Locale.ROOT);
                if ((e.isDir && DLC_BUNDLE_SUBDIRS.contains(low)) || (!e.isDir && low.endsWith(".dlc"))) {
                    info.dlcBundle = true;
                    break;
                }
            }
            if (!info.dlcBundle) {
                DocEntry crucDir = findChildCI(top, "crucible", true);
                if (crucDir != null) {
                    List<DocEntry> nested = listChildren(cr, treeUri, crucDir.id);
                    for (DocEntry e : nested) {
                        String low = e.name.toLowerCase(Locale.ROOT);
                        if ((e.isDir && DLC_BUNDLE_SUBDIRS.contains(low)) || (!e.isDir && low.endsWith(".dlc"))) {
                            top = nested;
                            info.dlcBundle = true;
                            break;
                        }
                    }
                }
            }
        }

        if (!info.hasBase && info.standaloneDlc == null && !info.dlcBundle) {
            info.errorMessage = "Selected folder does not contain Grim Dawn base files, Crucible/DLC bundle, or gdx1/2/3.";
            return info;
        }
        if (!extraDlcOnly && !info.hasBase && !isBaseInstalled(wizardTargetRoot())) {
            info.errorMessage = "Base game files (database/database.arz) not found. Select your root "
                    + edition.displayName() + " Grim Dawn folder first.";
            return info;
        }

        if (info.hasBase) {
            String[] mods = edition.requiredModules();
            info.peDocs = new DocEntry[mods.length];
            for (int m = 0; m < mods.length; ++m) {
                DocEntry pe = findChildCI(top, mods[m], false);
                if (pe == null) {
                    info.errorMessage = "Missing 32-bit PC binary '" + mods[m]
                            + "'. Select the root Grim Dawn folder (not x64/).";
                    return info;
                }
                info.peDocs[m] = pe;
                boolean showDetail = "Engine.dll".equalsIgnoreCase(mods[m]) || "Game.dll".equalsIgnoreCase(mods[m]);
                boolean verifyAll = "steam".equals(edition.id());
                if (showDetail || verifyAll) {
                    try {
                        byte[] raw = readDocBytes(cr, treeUri, pe.id);
                        String desc = OgdPeRebaser.describePeHeader(raw);
                        String mismatch = edition.verifyModule(mods[m], raw);
                        if (showDetail || mismatch != null) {
                            info.binaryDetails.add(mods[m] + ": " + desc + (mismatch == null ? " [OK]" : " [MISMATCH]"));
                        }
                        if (mismatch != null) info.versionMismatches.add(mismatch);
                    } catch (IOException ex) {
                        if (showDetail || verifyAll) {
                            info.binaryDetails.add(mods[m] + ": read failed");
                        }
                    }
                }
            }
        }

        info.editionLabel = detectEdition(top, info.standaloneDlc, info.dlcBundle);
        if (info.standaloneDlc != null) {
            for (DocEntry e : top) {
                if (e.isDir && (e.name.equalsIgnoreCase("database") || e.name.equalsIgnoreCase("resources"))) {
                    collectFiles(cr, treeUri, e.id, info.standaloneDlc + "/" + e.name.toLowerCase(Locale.ROOT), info.copyPlan);
                }
            }
        } else {
            Set<String> allowed = info.hasBase ? GAME_SUBDIRS : DLC_BUNDLE_SUBDIRS;
            for (DocEntry e : top) {
                String low = e.name.toLowerCase(Locale.ROOT);
                if (e.isDir && allowed.contains(low)) {
                    collectFiles(cr, treeUri, e.id, low, info.copyPlan);
                } else if (!e.isDir && low.endsWith(".dlc")) {
                    info.copyPlan.add(new String[]{e.id, e.name, Long.toString(e.size)});
                }
            }
        }

        long bytes = 0;
        for (String[] item : info.copyPlan) {
            long sz = Long.parseLong(item[2]);
            if (sz > 0) bytes += sz;
            String p = item[1].toLowerCase(Locale.ROOT);
            if (p.startsWith("gdx1/")) info.hasGdx1 = true;
            else if (p.startsWith("gdx2/")) info.hasGdx2 = true;
            else if (p.startsWith("gdx3/")) info.hasGdx3 = true;
            else if (p.startsWith("mods/survivalmode") || p.startsWith("survivalmode1/")
                    || p.startsWith("survivalmode2/") || p.startsWith("survivalmode3/")) {
                info.hasCrucible = true;
            }
        }
        info.totalBytes = bytes;
        if (info.hasCrucible) info.crucibleDetail = "Detected";
        info.valid = true;
        return info;
    }

    private void executeWizardInstall() {
        final File targetRoot = wizardTargetRoot();
        if (targetRoot == null) return;
        busy = true;
        installFinished = false;
        installSucceeded = false;
        installProgressPermille = 0;
        installStatusText = "Preparing installation...";
        renderUi();

        executor.execute(() -> {
            try {
                /* Phase 1: Vulkan driver */
                updateInstallProgress(20, "Configuring Vulkan GPU driver...");
                if (driverMode == DRIVER_SYSTEM) {
                    OgdDriverManager.setSelectedDriverId(this, "");
                } else if (driverMode == DRIVER_DOWNLOAD_TURNIP) {
                    OgdDriverManager.downloadLatestTurnip(this, status ->
                            updateInstallProgress(80, status));
                } else if (driverMode == DRIVER_IMPORT_ZIP && queuedDriverZipUri != null) {
                    updateInstallProgress(80, "Importing driver: " + queuedDriverZipName);
                    OgdDriverManager.importZip(this, queuedDriverZipUri);
                } else if (driverMode == DRIVER_EXISTING) {
                    OgdDriverManager.setSelectedDriverId(this, existingDriverId);
                }

                /* Phase 2: Rebase 32-bit binaries + copy files */
                List<FolderInspection> jobs = new ArrayList<>();
                if (primaryInspection != null && primaryInspection.valid) jobs.add(primaryInspection);
                if (extraDlcInspection != null && extraDlcInspection.valid) jobs.add(extraDlcInspection);

                int totalFiles = 0;
                for (FolderInspection job : jobs) totalFiles += job.copyPlan.size();
                int doneFiles = 0;
                byte[] buf = new byte[256 * 1024];

                for (FolderInspection job : jobs) {
                    if (job.hasBase && job.peDocs != null) {
                        rebaseModules(getContentResolver(), job, selectedEdition, targetRoot, 150, 220);
                    }
                    int count = job.copyPlan.size();
                    for (int i = 0; i < count; ++i) {
                        String[] item = job.copyPlan.get(i);
                        String docId = item[0];
                        String relPath = item[1];
                        long expectedSize = Long.parseLong(item[2]);
                        File outFile = new File(targetRoot, relPath);
                        doneFiles++;
                        int pct = totalFiles > 0 ? (220 + (doneFiles * 700) / totalFiles) : 920;
                        if (outFile.isFile() && expectedSize >= 0 && outFile.length() == expectedSize) {
                            if (doneFiles % 25 == 0 || doneFiles == totalFiles) {
                                updateInstallProgress(pct, String.format(Locale.ROOT,
                                        "Checking existing files (%d/%d): %s", doneFiles, totalFiles, relPath));
                            }
                            continue;
                        }
                        updateInstallProgress(pct, String.format(Locale.ROOT,
                                "Copying %d/%d: %s", doneFiles, totalFiles, relPath));
                        copyDocFile(getContentResolver(), job.treeUri, docId, outFile, buf);
                    }
                }
                if ("steam".equals(selectedEdition.id())) {
                    File importing = new File(targetRoot, ".importing");
                    if (importing.exists()) {
                        if (!hasFileCI(targetRoot, "database", "database.arz")
                                || findDirCI(targetRoot, "resources") == null) {
                            throw new IOException("Missing Steam database or resources");
                        }
                        if (!importing.delete()) {
                            throw new IOException("Incomplete Steam install");
                        }
                    }
                }

                /* Phase 3: Save restore + legacy save preservation */
                if (queuedSaveTreeUri != null && !queuedSavePlan.isEmpty()) {
                    File saveDir = new File(targetRoot, SAVE_REL_PATH);
                    int st = queuedSavePlan.size();
                    for (int i = 0; i < st; ++i) {
                        String[] item = queuedSavePlan.get(i);
                        String rel = item[1].startsWith("/") ? item[1].substring(1) : item[1];
                        int pct = 920 + ((i + 1) * 50) / st;
                        updateInstallProgress(pct, String.format(Locale.ROOT,
                                "Restoring saves %d/%d: %s", i + 1, st, rel));
                        copyDocFile(getContentResolver(), queuedSaveTreeUri, item[0], new File(saveDir, rel), buf);
                    }
                }
                updateInstallProgress(975, "Preserving & restoring existing saves...");
                rescueAndRestoreLegacySaves(targetRoot, buf);

                /* Phase 4: Persist config, paths, schema, and clean up old pre-update files */
                updateInstallProgress(985, "Saving configuration...");
                writeScalingSettings(targetRoot, precompileShaders, safeVulkanMode);
                writeUiScaleSetting(targetRoot, uiScaleChoice);
                selectedRoot = targetRoot;
                saveGameRoot(this, targetRoot);
                saveEditionId(this, selectedEdition.id());
                if (isBaseInstalled(targetRoot)) {
                    if (legacyInstallDetected) {
                        updateInstallProgress(995, "Cleaning up old pre-update files...");
                        cleanupLegacyRootFiles(targetRoot);
                    }
                    getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                            .edit()
                            .putInt(PREF_INSTALL_SCHEMA, CURRENT_INSTALL_SCHEMA)
                            .apply();
                }

                updateInstallProgress(1000, "Installation complete!");
                mainHandler.post(() -> {
                    busy = false;
                    installFinished = true;
                    installSucceeded = true;
                    upgradeMigrationRequired = false;
                    legacyInstallDetected = false;
                    currentPage = PAGE_HOME;
                    wizardMode = false;
                    renderUi();
                });
            } catch (Exception ex) {
                final String msg = "Install failed: " + (ex.getMessage() != null ? ex.getMessage() : ex.getClass().getSimpleName());
                mainHandler.post(() -> {
                    busy = false;
                    installFinished = true;
                    installSucceeded = false;
                    installStatusText = msg;
                    renderUi();
                });
            }
        });
    }

    private void rebaseModules(ContentResolver cr, FolderInspection job, OgdEditionInstaller edition,
                               File destRoot, int startPct, int endPct) throws IOException {
        String[] mods = edition.requiredModules();
        int[] bases = edition.targetBases();
        File rebasedDir = new File(destRoot, "rebased");
        StringBuilder installInfo = new StringBuilder();
        installInfo.append("edition=").append(edition.displayName()).append(" (").append(job.editionLabel).append(')');
        boolean isSteam = "steam".equals(edition.id());
        byte[][] prepared = new byte[mods.length][];
        for (int m = 0; m < mods.length; ++m) {
            String modName = mods[m];
            int pct = startPct + ((m + 1) * (endPct - startPct)) / mods.length;
            updateInstallProgress(pct, String.format(Locale.ROOT,
                    "[%s] Rebasing 32-bit binary %d/%d: %s", edition.displayName(), m + 1, mods.length, modName));
            byte[] raw = readDocBytes(cr, job.treeUri, job.peDocs[m].id);
            if (isSteam) {
                String mismatch = edition.verifyModule(modName, raw);
                if (mismatch != null) throw new IOException(mismatch);
            }
            if ("Engine.dll".equalsIgnoreCase(modName) || "Game.dll".equalsIgnoreCase(modName)) {
                installInfo.append(" | ").append(modName).append('=').append(OgdPeRebaser.describePeHeader(raw));
            }
            byte[] rebased = OgdPeRebaser.rebasePe32(raw, bases[m]);
            if (isSteam) {
                OgdSteamInstaller.verifyPrepared(m, rebased);
            }
            prepared[m] = rebased;
        }
        if (isSteam) {
            if (!"steam".equals(destRoot.getName())) throw new IOException("Steam folder required");
            writeBytesAtomic(new File(destRoot, ".importing"), new byte[]{1});
        }
        for (int m = 0; m < mods.length; ++m) {
            writeBytesAtomic(new File(rebasedDir, mods[m]), prepared[m]);
        }
        writeBytesAtomic(new File(destRoot, "install_info.txt"),
                (installInfo.toString() + "\n").getBytes(StandardCharsets.UTF_8));
    }

    private void updateInstallProgress(int permille, String msg) {
        installProgressPermille = Math.max(0, Math.min(1000, permille));
        installStatusText = msg;
        mainHandler.post(() -> {
            if (wizardProgressBar != null) wizardProgressBar.setProgress(installProgressPermille);
            if (wizardInstallStatusView != null) wizardInstallStatusView.setText(installStatusText);
        });
    }

    private void startImmediateFolderImport(Uri treeUri) {
        final File destRoot = selectedRoot;
        if (destRoot == null) return;
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        OgdEditionInstaller ed = OgdEditionRegistry.byId(prefs.getString(PREF_EDITION, "gog"));
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Inspecting selected folder...");

        executor.execute(() -> {
            FolderInspection job = inspectTree(treeUri, ed, true);
            if (!job.valid) {
                finishManageTask(job.errorMessage);
                return;
            }
            try {
                if (job.hasBase && job.peDocs != null) {
                    rebaseModules(getContentResolver(), job, ed, destRoot, 10, 20);
                }
                int total = job.copyPlan.size();
                int copied = 0, skipped = 0;
                byte[] buf = new byte[256 * 1024];
                for (int i = 0; i < total; ++i) {
                    String[] item = job.copyPlan.get(i);
                    long expectedSize = Long.parseLong(item[2]);
                    File outFile = new File(destRoot, item[1]);
                    if (outFile.isFile() && expectedSize >= 0 && outFile.length() == expectedSize) {
                        skipped++;
                        continue;
                    }
                    final int idx = i + 1;
                    mainHandler.post(() -> {
                        if (manageStatusView != null) {
                            manageStatusView.setText(String.format(Locale.ROOT,
                                    "[%s] Copying %d/%d: %s", job.editionLabel, idx, total, item[1]));
                        }
                    });
                    copyDocFile(getContentResolver(), treeUri, item[0], outFile, buf);
                    copied++;
                }
                finishManageTask(String.format(Locale.ROOT,
                        "[%s] Import complete (%d copied, %d unchanged).", job.editionLabel, copied, skipped));
            } catch (IOException ex) {
                finishManageTask("Import failed: " + ex.getMessage());
            }
        });
    }

    private void showExistingDriverPicker(List<OgdDriverManager.DriverInfo> drivers, boolean inWizard) {
        if (busy) return;
        String selectedId = inWizard ? existingDriverId : OgdDriverManager.getSelectedDriverId(this);
        String[] labels = new String[drivers.size() + 1];
        labels[0] = (selectedId.isEmpty() ? "[Active] " : "") + "System Default (Qualcomm / Device Vulkan)";
        for (int i = 0; i < drivers.size(); i++) {
            OgdDriverManager.DriverInfo d = drivers.get(i);
            labels[i + 1] = (d.id.equals(selectedId) ? "[Active] " : "") + d.displayName();
        }
        AlertDialog.Builder b = new AlertDialog.Builder(this)
                .setTitle("Select Vulkan Driver")
                .setItems(labels, (dlg, which) -> {
                    if (which == 0) {
                        if (inWizard) {
                            driverMode = DRIVER_SYSTEM;
                            existingDriverId = "";
                        } else {
                            OgdDriverManager.setSelectedDriverId(this, "");
                        }
                    } else if (which - 1 < drivers.size()) {
                        OgdDriverManager.DriverInfo d = drivers.get(which - 1);
                        if (inWizard) {
                            driverMode = DRIVER_EXISTING;
                            existingDriverId = d.id;
                        } else {
                            OgdDriverManager.setSelectedDriverId(this, d.id);
                        }
                    }
                    renderUi();
                })
                .setNegativeButton("Close", null);
        if (!drivers.isEmpty()) {
            b.setNeutralButton("Delete Driver...", (dlg, which) -> showDeleteDriverChooser(drivers));
        }
        OgdDialogs.show(b, null);
    }

    private void showDeleteDriverChooser(List<OgdDriverManager.DriverInfo> drivers) {
        String[] labels = new String[drivers.size()];
        for (int i = 0; i < drivers.size(); i++) labels[i] = drivers.get(i).displayName();
        OgdDialogs.show(new AlertDialog.Builder(this)
                .setTitle("Delete Imported Driver")
                .setItems(labels, (dlg, which) -> {
                    if (which >= 0 && which < drivers.size()) {
                        OgdDriverManager.DriverInfo d = drivers.get(which);
                        OgdDriverManager.deleteDriver(this, d.id);
                        if (d.id.equals(existingDriverId)) {
                            existingDriverId = "";
                            driverMode = DRIVER_SYSTEM;
                        }
                        renderUi();
                    }
                })
                .setNegativeButton("Cancel", null), null);
    }

    private void downloadTurnipNow() {
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Checking GitHub for latest Turnip...");
        executor.execute(() -> {
            try {
                OgdDriverManager.DriverInfo info = OgdDriverManager.downloadLatestTurnip(this, status ->
                        mainHandler.post(() -> { if (manageStatusView != null) manageStatusView.setText(status); }));
                finishManageTask("Downloaded & selected driver: " + info.displayName());
            } catch (Exception ex) {
                finishManageTask("Turnip download failed: " + ex.getMessage());
            }
        });
    }

    private void startImportDriverNow(Uri zipUri) {
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Importing Vulkan driver (.zip)...");
        executor.execute(() -> {
            try {
                OgdDriverManager.DriverInfo info = OgdDriverManager.importZip(this, zipUri);
                finishManageTask("Imported & selected driver: " + info.displayName());
            } catch (Exception ex) {
                finishManageTask("Driver import failed: " + ex.getMessage());
            }
        });
    }

    private void startInstallRainbowFiles(List<Uri> uris) {
        if (selectedRoot == null) return;
        final File root = selectedRoot;
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Installing Rainbow Filter...");
        executor.execute(() -> {
            try {
                String msg = OgdModManager.installRainbowFiles(this, uris, root);
                finishManageTask(msg);
            } catch (Exception ex) {
                finishManageTask("Rainbow Filter install failed: " + ex.getMessage());
            }
        });
    }

    private void startInstallRainbowZip(Uri zipUri) {
        if (selectedRoot == null) return;
        final File root = selectedRoot;
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Installing Rainbow Filter (.zip)...");
        executor.execute(() -> {
            try {
                String msg = OgdModManager.installRainbowZip(this, zipUri, root);
                finishManageTask(msg);
            } catch (Exception ex) {
                finishManageTask("Rainbow Filter install failed: " + ex.getMessage());
            }
        });
    }

    private void startInstallModZip(Uri zipUri) {
        if (selectedRoot == null) return;
        final File root = selectedRoot;
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Installing mod (.zip)...");
        executor.execute(() -> {
            try {
                String msg = OgdModManager.installModZip(this, zipUri, root);
                finishManageTask(msg);
            } catch (Exception ex) {
                finishManageTask("Mod install failed: " + ex.getMessage());
            }
        });
    }

    private void startExportSaves(Uri treeUri) {
        if (selectedRoot == null) return;
        File saveDir = new File(selectedRoot, SAVE_REL_PATH);
        List<File> files = new ArrayList<>();
        List<String> relPaths = new ArrayList<>();
        if (saveDir.isDirectory()) collectLocalFiles(saveDir, "", files, relPaths);
        if (files.isEmpty()) {
            if (manageStatusView != null) manageStatusView.setText("No character saves found in current install.");
            return;
        }
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Exporting saves to OpenGrimDawn-Saves/...");
        executor.execute(() -> {
            ContentResolver cr = getContentResolver();
            String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
            try {
                String backupRootId = ensureDocSubdir(cr, treeUri, rootDocId, "OpenGrimDawn-Saves");
                byte[] buf = new byte[128 * 1024];
                int total = files.size();
                for (int i = 0; i < total; ++i) {
                    File src = files.get(i);
                    String rel = relPaths.get(i);
                    final int idx = i + 1;
                    mainHandler.post(() -> {
                        if (manageStatusView != null) {
                            manageStatusView.setText(String.format(Locale.ROOT,
                                    "[Saves] Exporting %d/%d: %s", idx, total, rel));
                        }
                    });
                    String[] parts = rel.split("/");
                    String curDirId = backupRootId;
                    for (int p = 0; p < parts.length - 1; ++p) {
                        curDirId = ensureDocSubdir(cr, treeUri, curDirId, parts[p]);
                    }
                    String fileName = parts[parts.length - 1];
                    DocEntry old = findChildCI(listChildren(cr, treeUri, curDirId), fileName, false);
                    if (old != null) {
                        DocumentsContract.deleteDocument(cr,
                                DocumentsContract.buildDocumentUriUsingTree(treeUri, old.id));
                    }
                    Uri parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, curDirId);
                    Uri docUri = DocumentsContract.createDocument(cr, parentUri, "application/octet-stream", fileName);
                    if (docUri == null) throw new IOException("Cannot create " + rel);
                    try (InputStream in = new FileInputStream(src);
                         OutputStream out = cr.openOutputStream(docUri, "wt")) {
                        if (out == null) throw new IOException("Cannot open output stream for " + rel);
                        int n;
                        while ((n = in.read(buf)) >= 0) {
                            if (n > 0) out.write(buf, 0, n);
                        }
                    }
                }
                finishManageTask(String.format(Locale.ROOT, "[Saves] Exported %d file(s) to OpenGrimDawn-Saves/.", total));
            } catch (Exception ex) {
                finishManageTask("Save export failed: " + ex.getMessage());
            }
        });
    }

    private void startImportSaves(Uri treeUri) {
        if (selectedRoot == null) return;
        File saveDir = new File(selectedRoot, SAVE_REL_PATH);
        busy = true;
        renderUi();
        if (manageStatusView != null) manageStatusView.setText("Inspecting backup save folder...");
        executor.execute(() -> {
            ContentResolver cr = getContentResolver();
            String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
            List<DocEntry> top = listChildren(cr, treeUri, rootDocId);
            String srcDocId = rootDocId;
            boolean hasTopSaveRoot = findChildCI(top, "main", true) != null
                    || findChildCI(top, "user", true) != null;
            if (!hasTopSaveRoot) {
                DocEntry nested = findChildCI(top, "OpenGrimDawn-Saves", true);
                if (nested == null) nested = findChildCI(top, "save", true);
                if (nested != null) srcDocId = nested.id;
            }
            List<String[]> plan = new ArrayList<>();
            collectFiles(cr, treeUri, srcDocId, "", plan);
            if (plan.isEmpty()) {
                finishManageTask("No save files found in selected backup folder.");
                return;
            }
            byte[] buf = new byte[128 * 1024];
            int total = plan.size();
            try {
                for (int i = 0; i < total; ++i) {
                    String[] item = plan.get(i);
                    String rel = item[1].startsWith("/") ? item[1].substring(1) : item[1];
                    final int idx = i + 1;
                    mainHandler.post(() -> {
                        if (manageStatusView != null) {
                            manageStatusView.setText(String.format(Locale.ROOT,
                                    "[Saves] Restoring %d/%d: %s", idx, total, rel));
                        }
                    });
                    copyDocFile(cr, treeUri, item[0], new File(saveDir, rel), buf);
                }
                finishManageTask(String.format(Locale.ROOT, "[Saves] Restored %d file(s) to current install.", total));
            } catch (IOException ex) {
                finishManageTask("Save restore failed: " + ex.getMessage());
            }
        });
    }

    private void finishManageTask(String message) {
        mainHandler.post(() -> {
            busy = false;
            renderUi();
            if (manageStatusView != null) manageStatusView.setText(message);
        });
    }

    private void applyManageSafeVulkan(boolean safe) {
        try {
            updateIniKeys(new File(selectedRoot, "scaling.ini"),
                    new String[]{"safe_vulkan"},
                    new String[]{safe ? "1" : "0"});
            safeVulkanMode = safe;
            renderUi();
            if (manageStatusView != null) {
                manageStatusView.setText(safe
                        ? "Mali Safe Mode enabled (safe_vulkan = 1)."
                        : "Mali Auto-Tuned mode enabled (safe_vulkan = 0).");
            }
        } catch (IOException ex) {
            if (manageStatusView != null) {
                manageStatusView.setText("Failed to update scaling.ini: " + ex.getMessage());
            }
        }
    }

    private static boolean readIniBool(File root, String key, boolean defaultVal) {
        if (root == null) return defaultVal;
        File ini = new File(root, "scaling.ini");
        if (!ini.isFile()) return defaultVal;
        try {
            String raw = readTextFile(ini);
            for (String line : raw.split("\r?\n")) {
                int eq = line.indexOf('=');
                if (eq <= 0) continue;
                String k = line.substring(0, eq).trim();
                String v = line.substring(eq + 1).trim();
                if (key.equalsIgnoreCase(k)) {
                    return !("0".equals(v) || "false".equalsIgnoreCase(v) || "off".equalsIgnoreCase(v));
                }
            }
        } catch (IOException ignored) {
        }
        return defaultVal;
    }

    private static boolean readPrecompileSetting(File root) {
        return readIniBool(root, "precompile_shaders", true);
    }

    private static boolean readSafeVulkanSetting(File root) {
        return readIniBool(root, "safe_vulkan", false);
    }

    private static void writeScalingSettings(File root, boolean precompile, boolean safeVulkan) throws IOException {
        if (root == null) return;
        if (!root.exists()) root.mkdirs();
        updateIniKeys(new File(root, "scaling.ini"),
                new String[]{"precompile_shaders", "safe_vulkan"},
                new String[]{precompile ? "1" : "0", safeVulkan ? "1" : "0"});
    }

    private interface UiScaleListener {
        void onSelected(String scale);
    }

    private void addUiScaleButtons(LinearLayout parent, String currentScale, UiScaleListener listener) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = OgdDialogs.dp(this, 6);
        parent.addView(row, rlp);

        String[] scales = {"0.5", "0.70", "0.82"};
        String[] labels = {"Standard (PC)", "Large", "Extra Large (Recommended)"};
        int gap = OgdDialogs.dp(this, 8);
        for (int i = 0; i < scales.length; ++i) {
            final String sc = scales[i];
            Button btn = new Button(this);
            btn.setText(labels[i]);
            OgdDialogs.styleChoiceButton(btn, sc.equals(currentScale));
            btn.setEnabled(!busy);
            btn.setOnClickListener(v -> listener.onSelected(sc));
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, i == 2 ? 1.15f : 0.92f);
            if (i > 0) blp.leftMargin = gap;
            row.addView(btn, blp);
        }
    }

    private static String describeUiScale(String scale) {
        if ("0.5".equals(scale)) return "Standard (0.5x)";
        if ("0.70".equals(scale)) return "Large (0.70x)";
        return "Extra Large (0.82x Recommended)";
    }

    private static String normalizeUiScale(String val) {
        try {
            double d = Double.parseDouble(val.trim());
            if (d <= 0.60) return "0.5";
            if (d <= 0.76) return "0.70";
            return "0.82";
        } catch (Exception ignored) {
            return "0.82";
        }
    }

    private static String readUiScaleSetting(File root) {
        if (root == null) return "0.82";
        File ini = new File(root, OPTIONS_REL_PATH);
        if (!ini.isFile()) return "0.82";
        String foundScale = null;
        boolean setupComplete = true;
        try {
            String raw = readTextFile(ini);
            for (String line : raw.split("\r?\n")) {
                int eq = line.indexOf('=');
                if (eq <= 0) continue;
                String k = line.substring(0, eq).trim();
                String v = line.substring(eq + 1).trim();
                if ("uiScale".equalsIgnoreCase(k)) {
                    foundScale = v;
                } else if ("setupComplete".equalsIgnoreCase(k) && "false".equalsIgnoreCase(v)) {
                    setupComplete = false;
                }
            }
        } catch (IOException ignored) {
        }
        if (!setupComplete || foundScale == null) return "0.82";
        return normalizeUiScale(foundScale);
    }

    private static void writeUiScaleSetting(File root, String uiScale) throws IOException {
        if (root == null) return;
        updateIniKeys(new File(root, OPTIONS_REL_PATH),
                new String[]{
                        "uiScale", "setupComplete", "cloudSaving", "gamepadSupport",
                        "maxResourceThreads", "v1200FirstRun", "v1300FirstRun", "gdx3FirstRun"
                },
                new String[]{uiScale, "true", "false", "true", "4", "false", "false", "false"});
    }

    private static void updateIniKeys(File ini, String[] keys, String[] values) throws IOException {
        File parent = ini.getParentFile();
        if (parent != null && !parent.exists()) parent.mkdirs();
        boolean[] seen = new boolean[keys.length];
        List<String> outLines = new ArrayList<>();
        if (ini.isFile()) {
            String raw = readTextFile(ini);
            for (String line : raw.split("\r?\n")) {
                if (line.trim().isEmpty()) continue;
                int eq = line.indexOf('=');
                int matched = -1;
                if (eq > 0) {
                    String k = line.substring(0, eq).trim();
                    for (int i = 0; i < keys.length; ++i) {
                        if (keys[i].equalsIgnoreCase(k)) {
                            matched = i;
                            break;
                        }
                    }
                }
                if (matched >= 0) {
                    if (!seen[matched]) {
                        outLines.add(keys[matched] + " = " + values[matched]);
                        seen[matched] = true;
                    }
                } else {
                    outLines.add(line);
                }
            }
        }
        for (int i = 0; i < keys.length; ++i) {
            if (!seen[i]) outLines.add(keys[i] + " = " + values[i]);
        }
        StringBuilder sb = new StringBuilder();
        for (String l : outLines) sb.append(l).append('\n');
        writeBytesAtomic(ini, sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    private static String readTextFile(File f) throws IOException {
        try (FileInputStream in = new FileInputStream(f);
             ByteArrayOutputStream out = new ByteArrayOutputStream()) {
            byte[] b = new byte[4096];
            int n;
            while ((n = in.read(b)) > 0) out.write(b, 0, n);
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        }
    }

    private TextView makeInfoCard(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(12.5f);
        tv.setTextColor(0xffece5d3);
        int pad = OgdDialogs.dp(this, 10);
        tv.setPadding(pad, pad, pad, pad);
        tv.setBackground(OgdDialogs.makePanelCardBg(this));
        return tv;
    }

    private TextView makeInlineBadge(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(12.5f);
        tv.setTextColor(0xffece5d3);
        tv.setGravity(Gravity.CENTER_VERTICAL);
        tv.setMinHeight(OgdDialogs.dp(this, 42));
        tv.setPadding(OgdDialogs.dp(this, 12), OgdDialogs.dp(this, 6),
                OgdDialogs.dp(this, 12), OgdDialogs.dp(this, 6));
        tv.setBackground(OgdDialogs.makePanelCardBg(this));
        return tv;
    }

    private TextView makeStatusText() {
        TextView tv = new TextView(this);
        tv.setTextSize(13);
        tv.setTextColor(0xffd7bd7b);
        tv.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = OgdDialogs.dp(this, 10);
        tv.setLayoutParams(lp);
        return tv;
    }

    private ProgressBar createThemedProgressBar() {
        ProgressBar bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        GradientDrawable track = new GradientDrawable();
        track.setColor(0xff1e2729);
        track.setStroke(1, 0xff635a44);
        track.setCornerRadius(OgdDialogs.dp(this, 4f));

        GradientDrawable fill = new GradientDrawable();
        fill.setColor(0xffd7bd7b);
        fill.setCornerRadius(OgdDialogs.dp(this, 4f));
        ClipDrawable clip = new ClipDrawable(fill, Gravity.LEFT, ClipDrawable.HORIZONTAL);

        LayerDrawable layer = new LayerDrawable(new android.graphics.drawable.Drawable[]{track, clip});
        layer.setId(0, android.R.id.background);
        layer.setId(1, android.R.id.progress);
        bar.setProgressDrawable(layer);
        return bar;
    }

    private void styleEditionCardButton(Button btn, boolean enabled) {
        int r = OgdDialogs.dp(this, 6f);
        GradientDrawable normal = new GradientDrawable();
        normal.setColor(enabled ? 0xff2b2214 : 0xff15191a);
        normal.setStroke(Math.max(1, OgdDialogs.dp(this, enabled ? 1.5f : 1f)),
                enabled ? 0xffd7bd7b : 0xff3b3a34);
        normal.setCornerRadius(r);

        GradientDrawable focused = new GradientDrawable();
        focused.setColor(enabled ? 0xff46361c : 0xff15191a);
        focused.setStroke(Math.max(2, OgdDialogs.dp(this, 2f)), 0xffffe09a);
        focused.setCornerRadius(r);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, focused);
        bg.addState(new int[]{android.R.attr.state_pressed}, focused);
        bg.addState(new int[]{}, normal);

        btn.setBackground(bg);
        btn.setTextColor(enabled ? 0xfffff0cc : 0xff67645c);
        btn.setTextSize(15);
        btn.setFocusable(enabled);
        btn.setFocusableInTouchMode(false);
    }

    private void addSpacer(LinearLayout row) {
        View spacer = new View(this);
        row.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));
    }

    private List<DocEntry> listChildren(ContentResolver cr, Uri treeUri, String parentDocId) {
        List<DocEntry> out = new ArrayList<>();
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId);
        String[] cols = new String[]{
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE
        };
        try (Cursor c = cr.query(childrenUri, cols, null, null, null)) {
            if (c == null) return out;
            while (c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                long size = c.isNull(3) ? -1L : c.getLong(3);
                if (id != null && name != null) {
                    out.add(new DocEntry(id, name, DIR_MIME.equals(mime), size));
                }
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    private static DocEntry findChildCI(List<DocEntry> entries, String name, boolean wantDir) {
        for (DocEntry e : entries) {
            if (e.isDir == wantDir && e.name.equalsIgnoreCase(name)) return e;
        }
        return null;
    }

    private static void collectLocalFiles(File dir, String relPrefix, List<File> filesOut, List<String> relOut) {
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File f : children) {
            String rel = relPrefix.isEmpty() ? f.getName() : (relPrefix + "/" + f.getName());
            if (f.isDirectory()) {
                collectLocalFiles(f, rel, filesOut, relOut);
            } else if (f.isFile()) {
                filesOut.add(f);
                relOut.add(rel);
            }
        }
    }

    private String ensureDocSubdir(ContentResolver cr, Uri treeUri, String parentDocId, String name)
            throws IOException {
        DocEntry existing = findChildCI(listChildren(cr, treeUri, parentDocId), name, true);
        if (existing != null) return existing.id;
        Uri parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, parentDocId);
        try {
            Uri created = DocumentsContract.createDocument(cr, parentUri, DIR_MIME, name);
            if (created != null) return DocumentsContract.getDocumentId(created);
        } catch (Exception e) {
            throw new IOException("Cannot create folder " + name + ": " + e.getMessage());
        }
        throw new IOException("Cannot create folder " + name);
    }

    private static String detectEdition(List<DocEntry> top, String standaloneDlc, boolean dlcBundle) {
        if (standaloneDlc != null) return "Standalone " + standaloneDlc.toUpperCase(Locale.ROOT);
        if (dlcBundle) return "DLC Bundle";
        for (DocEntry e : top) {
            if (e.isDir) continue;
            String low = e.name.toLowerCase(Locale.ROOT);
            if (low.startsWith("goggame-") || low.startsWith("galaxy")) return "GOG Edition";
        }
        for (DocEntry e : top) {
            if (!e.isDir && e.name.toLowerCase(Locale.ROOT).startsWith("steam_api")) return "Steam Edition";
        }
        return "PC Edition";
    }

    private void collectFiles(ContentResolver cr, Uri treeUri, String dirId, String relPrefix, List<String[]> out) {
        for (DocEntry e : listChildren(cr, treeUri, dirId)) {
            String rel = relPrefix + "/" + e.name;
            if (e.isDir) {
                collectFiles(cr, treeUri, e.id, rel, out);
            } else {
                out.add(new String[]{e.id, rel, Long.toString(e.size)});
            }
        }
    }

    private static void copyDocFile(ContentResolver cr, Uri treeUri, String docId, File outFile, byte[] buf)
            throws IOException {
        File parent = outFile.getParentFile();
        if (parent != null && !parent.exists() && !parent.mkdirs()) {
            throw new IOException("Cannot create directory " + parent);
        }
        Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
        File tmp = new File(parent, outFile.getName() + ".part");
        try (InputStream in = cr.openInputStream(docUri); FileOutputStream out = new FileOutputStream(tmp)) {
            if (in == null) throw new IOException("Cannot open input stream");
            int n;
            while ((n = in.read(buf)) >= 0) {
                if (n > 0) out.write(buf, 0, n);
            }
        }
        if (outFile.exists() && !outFile.delete()) {
            throw new IOException("Cannot replace " + outFile);
        }
        if (!tmp.renameTo(outFile)) {
            throw new IOException("Cannot rename temp file to " + outFile);
        }
    }

    private static byte[] readDocBytes(ContentResolver cr, Uri treeUri, String docId) throws IOException {
        Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
        try (InputStream in = cr.openInputStream(docUri);
             ByteArrayOutputStream bos = new ByteArrayOutputStream()) {
            if (in == null) throw new IOException("Cannot open input stream");
            byte[] buf = new byte[128 * 1024];
            int n;
            while ((n = in.read(buf)) >= 0) {
                if (n > 0) bos.write(buf, 0, n);
            }
            return bos.toByteArray();
        }
    }

    private void rescueAndRestoreLegacySaves(File targetRoot, byte[] buf) throws IOException {
        if (storageTargets == null || targetRoot == null) return;
        for (StorageTarget t : storageTargets) {
            File legacySaves = new File(t.dir, SAVE_REL_PATH);
            File backupDir = new File(t.dir, LEGACY_SAVES_BACKUP_DIR);
            if (legacySaves.isDirectory() && countFiles(legacySaves) > 0) {
                copyDirVerify(legacySaves, backupDir, false, buf);
            }
            if (queuedSaveTreeUri == null && backupDir.isDirectory() && countFiles(backupDir) > 0) {
                copyDirVerify(backupDir, new File(targetRoot, SAVE_REL_PATH), false, buf);
            }
        }
    }

    private void cleanupLegacyRootFiles(File targetRoot) {
        if (storageTargets == null || !isBaseInstalled(targetRoot)) return;
        String[] legacyDirs = {
                "rebased", "database", "resources", "video", "mods", "dlc",
                "survivalmode1", "survivalmode2", "survivalmode3",
                "gdx1", "gdx2", "gdx3", "localization"
        };
        String[] legacyFiles = {
                "install_info.txt", "scaling.ini", "pc-runtime.log", "ogd_vulkan.log",
                "dxbc-spirv-cache-v1.bin", "dxbc-spirv-cache-v2.bin", "shader-recipes-v1.bin"
        };
        for (StorageTarget t : storageTargets) {
            for (String d : legacyDirs) {
                File dir = new File(t.dir, d);
                if (dir.isDirectory()) deleteRecursive(dir);
            }
            File legacyUsers = new File(t.dir, "Users");
            if (legacyUsers.isDirectory()) {
                File legacySaves = new File(t.dir, SAVE_REL_PATH);
                File backupDir = new File(t.dir, LEGACY_SAVES_BACKUP_DIR);
                if (!legacySaves.isDirectory() || countFiles(legacySaves) == 0 || countFiles(backupDir) > 0) {
                    deleteRecursive(legacyUsers);
                }
            }
            for (String f : legacyFiles) {
                File file = new File(t.dir, f);
                if (file.isFile()) file.delete();
            }
            File[] rootEntries = t.dir.listFiles();
            if (rootEntries != null) {
                for (File entry : rootEntries) {
                    if (!entry.isFile()) continue;
                    String low = entry.getName().toLowerCase(Locale.ROOT);
                    if (low.endsWith(".dlc")
                            || (low.startsWith("vulkan-pipeline-cache-") && low.endsWith(".bin"))) {
                        entry.delete();
                    }
                }
            }
        }
    }

    private static int copyDirVerify(File srcDir, File dstDir, boolean overwrite, byte[] buf) throws IOException {
        if (srcDir == null || !srcDir.isDirectory()) return 0;
        File[] list = srcDir.listFiles();
        if (list == null) return 0;
        int copied = 0;
        for (File f : list) {
            File target = new File(dstDir, f.getName());
            if (f.isDirectory()) {
                copied += copyDirVerify(f, target, overwrite, buf);
            } else if (f.isFile() && !f.getName().endsWith(".part")) {
                if (!overwrite && target.isFile() && target.length() == f.length()) {
                    copied++;
                    continue;
                }
                if (target.getParentFile() != null && !target.getParentFile().exists()
                        && !target.getParentFile().mkdirs()) {
                    throw new IOException("Cannot create save folder " + target.getParentFile());
                }
                File tmp = new File(target.getParentFile(), target.getName() + ".part");
                try (FileInputStream in = new FileInputStream(f);
                     FileOutputStream out = new FileOutputStream(tmp)) {
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                }
                if (tmp.length() != f.length()) {
                    tmp.delete();
                    throw new IOException("Save backup size mismatch for " + f.getName());
                }
                if (target.exists() && !target.delete()) {
                    throw new IOException("Cannot replace save file " + target);
                }
                if (!tmp.renameTo(target)) {
                    throw new IOException("Cannot finalize save file " + target);
                }
                copied++;
            }
        }
        return copied;
    }

    private static boolean deleteRecursive(File f) {
        if (f == null || !f.exists()) return true;
        if (f.isDirectory()) {
            File[] list = f.listFiles();
            if (list != null) {
                for (File c : list) deleteRecursive(c);
            }
        }
        return f.delete();
    }

    private static void writeBytesAtomic(File outFile, byte[] data) throws IOException {
        File parent = outFile.getParentFile();
        if (parent != null && !parent.exists() && !parent.mkdirs()) {
            throw new IOException("Cannot create directory " + parent);
        }
        File tmp = new File(parent, outFile.getName() + ".part");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(data);
        }
        if (outFile.exists() && !outFile.delete()) {
            throw new IOException("Cannot replace " + outFile);
        }
        if (!tmp.renameTo(outFile)) {
            throw new IOException("Cannot rename temp file to " + outFile);
        }
    }

    static boolean isBaseInstalled(File root) {
        if (root == null || new File(root, ".importing").exists()) return false;
        if (!hasFileCI(root, "database", "database.arz")) return false;
        for (String mod : OgdPeRebaser.REQUIRED_MODULES) {
            if (!hasFileCI(root, "rebased", mod)) return false;
        }
        File res = findDirCI(root, "resources");
        if (res == null) return false;
        File[] files = res.listFiles();
        if (files == null) return false;
        for (File f : files) {
            if (f.isFile() && f.getName().toLowerCase(Locale.ROOT).endsWith(".arc")) return true;
        }
        return false;
    }

    private static File findDirCI(File dir, String name) {
        if (dir == null || !dir.isDirectory()) return null;
        File exact = new File(dir, name);
        if (exact.isDirectory()) return exact;
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.isDirectory() && f.getName().equalsIgnoreCase(name)) return f;
        }
        return null;
    }

    private static boolean hasFileCI(File root, String... parts) {
        File cur = root;
        for (int i = 0; cur != null && i < parts.length; ++i) {
            boolean last = (i == parts.length - 1);
            String target = parts[i];
            File exact = new File(cur, target);
            if (last ? exact.isFile() : exact.isDirectory()) {
                cur = exact;
                continue;
            }
            File[] list = cur.listFiles();
            cur = null;
            if (list != null) {
                for (File f : list) {
                    if ((last ? f.isFile() : f.isDirectory()) && f.getName().equalsIgnoreCase(target)) {
                        cur = f;
                        break;
                    }
                }
            }
        }
        return cur != null;
    }

    private boolean checkingSteam;

    private void launchGame() {
        if (selectedRoot != null && "steam".equalsIgnoreCase(selectedRoot.getName())) {
            if (checkingSteam) return;
            checkingSteam = true;
            final File root = selectedRoot;
            executor.execute(() -> {
                try {
                    OgdSteamInstaller.checkInstalled(root);
                    mainHandler.post(() -> {
                        checkingSteam = false;
                        if (!isFinishing() && !isDestroyed() && root.equals(selectedRoot)) {
                            launchVerifiedGame();
                        }
                    });
                } catch (IOException e) {
                    mainHandler.post(() -> {
                        checkingSteam = false;
                        if (isFinishing() || isDestroyed()) return;
                        new AlertDialog.Builder(this)
                                .setTitle("Check the Steam installation")
                                .setMessage(e.getMessage())
                                .setPositiveButton("Open setup", (d, w) -> {
                                    startActivity(new Intent(this, OgdSetupActivity.class)
                                            .putExtra("force_setup", true)
                                            .putExtra("start_wizard", true));
                                    finish();
                                })
                                .setNegativeButton("Close", (d, w) -> finish())
                                .show();
                    });
                }
            });
            return;
        }
        launchVerifiedGame();
    }

    private void launchVerifiedGame() {
        saveGameRoot(this, selectedRoot);
        OgdCrashReportActivity.markLaunchStarted(this);
        Intent intent = new Intent(this, OgdActivity.activityClassForRoot(selectedRoot));
        if (selectedRoot != null) {
            intent.putExtra(EXTRA_GAME_ROOT, selectedRoot.getAbsolutePath());
        }
        startActivity(intent);
        finish();
    }
}
