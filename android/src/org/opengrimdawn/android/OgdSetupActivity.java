package org.opengrimdawn.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Steam & GOG compatible game/DLC installer and launcher activity.
 * Auto-launches OgdActivity when base game files are already present unless force_setup=true.
 */
public final class OgdSetupActivity extends Activity {
    private static final int REQ_TREE = 101;
    private static final int REQ_EXPORT_SAVES = 102;
    private static final int REQ_IMPORT_SAVES = 103;
    private static final int REQ_IMPORT_DRIVER = 104;
    private static final String DIR_MIME = DocumentsContract.Document.MIME_TYPE_DIR;
    private static final String SAVE_REL_PATH = "Users/GrimDawn/Documents/My Games/Grim Dawn/save";
    static final String PREFS_NAME = "ogd_prefs";
    static final String PREF_GAME_ROOT = "game_root";
    static final String EXTRA_GAME_ROOT = "game_root";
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

    private List<StorageTarget> storageTargets;
    private File selectedRoot;
    private LinearLayout storageRow;
    private TextView pathView;
    private final List<Button> storageButtons = new ArrayList<>();
    private TextView checklistView;
    private TextView statusView;
    private Button importBtn;
    private Button playBtn;
    private Button exportSavesBtn;
    private Button importSavesBtn;
    private TextView driverValueView;
    private Button selectDriverBtn;
    private Button importDriverBtn;
    private boolean importing;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService executor = Executors.newSingleThreadExecutor();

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

    static File resolveGameRoot(Context ctx, String preferredPath) {
        List<StorageTarget> targets = getStorageTargets(ctx);
        if (targets.isEmpty()) return ctx.getExternalFilesDir(null);

        if (preferredPath != null && !preferredPath.isEmpty()) {
            for (StorageTarget t : targets) {
                if (preferredPath.equals(t.dir.getAbsolutePath())) return t.dir;
            }
        }

        SharedPreferences prefs = ctx.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String savedPath = prefs.getString(PREF_GAME_ROOT, null);
        if (savedPath != null && !savedPath.isEmpty()) {
            for (StorageTarget t : targets) {
                if (savedPath.equals(t.dir.getAbsolutePath())) return t.dir;
            }
        }

        for (StorageTarget t : targets) {
            if (isBaseInstalled(t.dir)) return t.dir;
        }
        return targets.get(0).dir;
    }

    static void saveGameRoot(Context ctx, File root) {
        if (root == null) return;
        ctx.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putString(PREF_GAME_ROOT, root.getAbsolutePath())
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
        if (!forceSetup && isBaseInstalled(selectedRoot)) {
            saveGameRoot(this, selectedRoot);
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
            launchGame();
            return;
        }

        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setGravity(Gravity.CENTER_HORIZONTAL);
        panel.setBackgroundColor(0xff101516);
        int pad = OgdDialogs.dp(this, 24);
        panel.setPadding(pad, OgdDialogs.dp(this, 16), pad, OgdDialogs.dp(this, 16));

        TextView title = new TextView(this);
        title.setText("Open Grim Dawn \u2014 Setup & DLC Installer");
        title.setTextSize(22);
        title.setTextColor(0xffe5d3ad);
        title.setGravity(Gravity.CENTER);
        panel.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Requires Grim Dawn patched to the latest v1.3 PC version (Steam or GOG, 32-bit root folder). Base game only is required \u2014 Crucible, expansions (gdx1\u2013gdx3), and other DLCs are optional.");
        subtitle.setTextSize(13);
        subtitle.setTextColor(0xffc9c0ae);
        subtitle.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        subLp.topMargin = OgdDialogs.dp(this, 8);
        panel.addView(subtitle, subLp);

        panel.addView(OgdDialogs.sectionLabel(this, "Install Location (all files stay in one app folder)", 10));

        storageRow = new LinearLayout(this);
        storageRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rowLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        rowLp.topMargin = OgdDialogs.dp(this, 6);
        panel.addView(storageRow, rowLp);

        storageButtons.clear();
        boolean hasSdCard = false;
        int gap = OgdDialogs.dp(this, 8);
        for (int i = 0; i < storageTargets.size(); ++i) {
            final StorageTarget target = storageTargets.get(i);
            if (target.isSdCard) hasSdCard = true;
            Button btn = new Button(this);
            LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) bLp.leftMargin = gap;
            btn.setOnClickListener(v -> {
                if (importing) return;
                selectedRoot = target.dir;
                saveGameRoot(this, selectedRoot);
                statusView.setText("");
                updateStorageButtons();
                refreshStatus();
            });
            storageButtons.add(btn);
            storageRow.addView(btn, bLp);
        }
        if (!hasSdCard) {
            Button noSdBtn = new Button(this);
            noSdBtn.setText("SD Card (Not Inserted)");
            OgdDialogs.styleChoiceButton(noSdBtn, false);
            noSdBtn.setEnabled(false);
            noSdBtn.setAlpha(0.5f);
            LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (!storageTargets.isEmpty()) bLp.leftMargin = gap;
            storageRow.addView(noSdBtn, bLp);
        }

        pathView = new TextView(this);
        pathView.setTextSize(11);
        pathView.setTextColor(0xff9a9282);
        LinearLayout.LayoutParams pathLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        pathLp.topMargin = OgdDialogs.dp(this, 4);
        panel.addView(pathView, pathLp);

        checklistView = new TextView(this);
        checklistView.setTextSize(13);
        checklistView.setTextColor(0xffece5d3);
        checklistView.setPadding(pad / 2, OgdDialogs.dp(this, 10), pad / 2, OgdDialogs.dp(this, 10));
        checklistView.setBackgroundColor(0xff161e20);
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        clp.topMargin = OgdDialogs.dp(this, 12);
        panel.addView(checklistView, clp);

        statusView = new TextView(this);
        statusView.setTextSize(13);
        statusView.setTextColor(0xffd7bd7b);
        statusView.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        slp.topMargin = OgdDialogs.dp(this, 12);
        panel.addView(statusView, slp);

        LinearLayout buttons = new LinearLayout(this);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        blp.topMargin = OgdDialogs.dp(this, 14);
        panel.addView(buttons, blp);

        importBtn = new Button(this);
        importBtn.setText("Import PC Folder (Steam / GOG / DLC)");
        OgdDialogs.styleActionButton(importBtn, false);
        importBtn.setOnClickListener(v -> openFolderPicker());
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.2f);
        buttons.addView(importBtn, ilp);

        playBtn = new Button(this);
        playBtn.setText("Play Grim Dawn");
        OgdDialogs.styleActionButton(playBtn, true);
        playBtn.setOnClickListener(v -> launchGame());
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.8f);
        plp.leftMargin = OgdDialogs.dp(this, 10);
        buttons.addView(playBtn, plp);

        LinearLayout saveRow = new LinearLayout(this);
        saveRow.setOrientation(LinearLayout.HORIZONTAL);
        saveRow.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams srp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        srp.topMargin = OgdDialogs.dp(this, 8);
        panel.addView(saveRow, srp);

        exportSavesBtn = new Button(this);
        exportSavesBtn.setText("Export Saves (Backup)");
        OgdDialogs.styleChoiceButton(exportSavesBtn, false);
        exportSavesBtn.setOnClickListener(v -> openSaveTreePicker(REQ_EXPORT_SAVES, true));
        LinearLayout.LayoutParams eslp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        saveRow.addView(exportSavesBtn, eslp);

        importSavesBtn = new Button(this);
        importSavesBtn.setText("Import Saves (Restore)");
        OgdDialogs.styleChoiceButton(importSavesBtn, false);
        importSavesBtn.setOnClickListener(v -> openSaveTreePicker(REQ_IMPORT_SAVES, false));
        LinearLayout.LayoutParams islp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        islp.leftMargin = OgdDialogs.dp(this, 10);
        saveRow.addView(importSavesBtn, islp);

        Button crashBtn = new Button(this);
        crashBtn.setText("Crash Report / Logs");
        OgdDialogs.styleChoiceButton(crashBtn, false);
        crashBtn.setOnClickListener(v -> {
            Intent cr = new Intent(this, OgdCrashReportActivity.class);
            if (selectedRoot != null) cr.putExtra(EXTRA_GAME_ROOT, selectedRoot.getAbsolutePath());
            startActivity(cr);
        });
        LinearLayout.LayoutParams crlp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        crlp.leftMargin = OgdDialogs.dp(this, 10);
        saveRow.addView(crashBtn, crlp);

        panel.addView(OgdDialogs.sectionLabel(this, "GPU Driver (Adreno / Turnip)", 10));
        LinearLayout driverRow = new LinearLayout(this);
        driverRow.setOrientation(LinearLayout.HORIZONTAL);
        driverRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams drp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        drp.topMargin = OgdDialogs.dp(this, 6);
        panel.addView(driverRow, drp);

        driverValueView = new TextView(this);
        driverValueView.setTextSize(13);
        driverValueView.setTextColor(0xffece5d3);
        driverValueView.setPadding(OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6), OgdDialogs.dp(this, 8), OgdDialogs.dp(this, 6));
        driverValueView.setBackgroundColor(0xff161e20);
        LinearLayout.LayoutParams dvlp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.3f);
        driverRow.addView(driverValueView, dvlp);

        selectDriverBtn = new Button(this);
        selectDriverBtn.setText("Select Driver");
        OgdDialogs.styleChoiceButton(selectDriverBtn, false);
        selectDriverBtn.setOnClickListener(v -> showDriverChooser());
        LinearLayout.LayoutParams sdlp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.85f);
        sdlp.leftMargin = OgdDialogs.dp(this, 8);
        driverRow.addView(selectDriverBtn, sdlp);

        importDriverBtn = new Button(this);
        importDriverBtn.setText("Import Driver (.zip)");
        OgdDialogs.styleChoiceButton(importDriverBtn, false);
        importDriverBtn.setOnClickListener(v -> openDriverPicker());
        LinearLayout.LayoutParams idlp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.95f);
        idlp.leftMargin = OgdDialogs.dp(this, 8);
        driverRow.addView(importDriverBtn, idlp);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(0xff101516);
        scroll.addView(panel);
        setContentView(scroll);

        refreshStatus();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
    }

    private void updateStorageButtons() {
        if (storageTargets == null) return;
        String selPath = selectedRoot != null ? selectedRoot.getAbsolutePath() : "";
        for (int i = 0; i < storageTargets.size() && i < storageButtons.size(); ++i) {
            StorageTarget target = storageTargets.get(i);
            Button btn = storageButtons.get(i);
            boolean isSelected = selPath.equals(target.dir.getAbsolutePath());
            btn.setText(target.label + " (" + formatFreeSpace(target.dir) + ")");
            OgdDialogs.styleChoiceButton(btn, isSelected);
            btn.setEnabled(!importing);
        }
        if (pathView != null) {
            pathView.setText("Folder: " + (selectedRoot != null ? selectedRoot.getAbsolutePath() : "Unavailable"));
        }
    }

    private void refreshStatus() {
        updateStorageButtons();
        File root = selectedRoot;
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
        if (sm1) {
            if (smDetail.length() > 0) smDetail.append(" + ");
            smDetail.append("AoM");
        }
        if (sm2) {
            if (smDetail.length() > 0) smDetail.append(" + ");
            smDetail.append("FG");
        }
        if (sm3) {
            if (smDetail.length() > 0) smDetail.append(" + ");
            smDetail.append("FoA");
        }

        StringBuilder sb = new StringBuilder();
        sb.append(baseOk ? "[OK] " : "[Missing] ").append("Base Game + 32-bit Engine Binaries (v1.3 patched)\n");
        if (crucibleOk) {
            sb.append("[OK] Crucible DLC (").append(smDetail).append(")\n");
        } else {
            sb.append("[Optional] Crucible DLC (mods/survivalmode + survivalmode1\u20133)\n");
        }
        sb.append(gdx1Ok ? "[OK] " : "[Optional] ").append("Ashes of Malmouth (gdx1/)\n");
        sb.append(gdx2Ok ? "[OK] " : "[Optional] ").append("Forgotten Gods (gdx2/)\n");
        sb.append(gdx3Ok ? "[OK] " : "[Optional] ").append("Fangs of Asterkarn (gdx3/)");
        checklistView.setText(sb.toString());

        playBtn.setEnabled(baseOk && !importing);
        if (exportSavesBtn != null) exportSavesBtn.setEnabled(!importing);
        if (importSavesBtn != null) importSavesBtn.setEnabled(!importing);
        if (selectDriverBtn != null) selectDriverBtn.setEnabled(!importing);
        if (importDriverBtn != null) importDriverBtn.setEnabled(!importing);
        if (driverValueView != null) {
            driverValueView.setText("Vulkan Driver: " + OgdDriverManager.getSelectedDriverName(this));
        }
        if (!importing && statusView.getText().length() == 0) {
            statusView.setText(baseOk
                    ? "Ready to play, or import a Steam/GOG folder or DLC directory to add expansions."
                    : "Select your latest v1.3 Steam or GOG Grim Dawn folder (automatically copied and rebased into app storage).");
        }
    }

    private void openFolderPicker() {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivityForResult(intent, REQ_TREE);
    }

    private void openSaveTreePicker(int reqCode, boolean writeAccess) {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        int flags = Intent.FLAG_GRANT_READ_URI_PERMISSION;
        if (writeAccess) flags |= Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
        intent.addFlags(flags);
        startActivityForResult(intent, reqCode);
    }

    private void openDriverPicker() {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{"application/zip", "application/x-zip-compressed", "application/octet-stream", "*/*"});
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivityForResult(intent, REQ_IMPORT_DRIVER);
    }

    private void showDriverChooser() {
        if (importing) return;
        List<OgdDriverManager.DriverInfo> drivers = OgdDriverManager.listDrivers(this);
        String selectedId = OgdDriverManager.getSelectedDriverId(this);
        String[] labels = new String[drivers.size() + 1];
        labels[0] = (selectedId.isEmpty() ? "[Active] " : "") + "System Default (Qualcomm / Device Vulkan)";
        for (int i = 0; i < drivers.size(); i++) {
            OgdDriverManager.DriverInfo d = drivers.get(i);
            boolean active = d.id.equals(selectedId);
            labels[i + 1] = (active ? "[Active] " : "") + d.displayName();
        }
        AlertDialog.Builder b = new AlertDialog.Builder(this)
                .setTitle("Select Vulkan Driver")
                .setItems(labels, (dlg, which) -> {
                    if (which == 0) {
                        OgdDriverManager.setSelectedDriverId(this, "");
                        statusView.setText("Vulkan driver set to System Default.");
                    } else if (which - 1 < drivers.size()) {
                        OgdDriverManager.DriverInfo d = drivers.get(which - 1);
                        OgdDriverManager.setSelectedDriverId(this, d.id);
                        statusView.setText("Vulkan driver set to: " + d.displayName());
                    }
                    refreshStatus();
                })
                .setNegativeButton("Close", null);
        if (!drivers.isEmpty()) {
            b.setNeutralButton("Delete Driver...", (dlg, which) -> showDeleteDriverChooser(drivers));
        }
        OgdDialogs.show(b, null);
    }

    private void showDeleteDriverChooser(List<OgdDriverManager.DriverInfo> drivers) {
        String[] labels = new String[drivers.size()];
        for (int i = 0; i < drivers.size(); i++) {
            labels[i] = drivers.get(i).displayName();
        }
        OgdDialogs.show(new AlertDialog.Builder(this)
                .setTitle("Delete Imported Driver")
                .setItems(labels, (dlg, which) -> {
                    if (which >= 0 && which < drivers.size()) {
                        OgdDriverManager.DriverInfo d = drivers.get(which);
                        OgdDriverManager.deleteDriver(this, d.id);
                        statusView.setText("Deleted driver: " + d.displayName());
                        refreshStatus();
                    }
                })
                .setNegativeButton("Cancel", null), null);
    }

    private void startImportDriver(Uri zipUri) {
        beginTransfer("Importing Vulkan driver (.zip)...");
        executor.execute(() -> {
            try {
                OgdDriverManager.DriverInfo info = OgdDriverManager.importZip(this, zipUri);
                finishImport(true, "Imported & selected driver: " + info.displayName());
            } catch (Exception e) {
                finishImport(false, "Driver import failed: " + e.getMessage());
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (requestCode == REQ_TREE) {
            startImport(uri);
        } else if (requestCode == REQ_EXPORT_SAVES) {
            startExportSaves(uri);
        } else if (requestCode == REQ_IMPORT_SAVES) {
            startImportSaves(uri);
        } else if (requestCode == REQ_IMPORT_DRIVER) {
            startImportDriver(uri);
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

    private void beginTransfer(String message) {
        importing = true;
        updateStorageButtons();
        importBtn.setEnabled(false);
        playBtn.setEnabled(false);
        if (exportSavesBtn != null) exportSavesBtn.setEnabled(false);
        if (importSavesBtn != null) importSavesBtn.setEnabled(false);
        statusView.setText(message);
    }

    private void startImport(Uri treeUri) {
        File destRoot = selectedRoot;
        if (destRoot == null) return;
        saveGameRoot(this, destRoot);
        beginTransfer("Inspecting selected folder...");

        executor.execute(() -> {
            ContentResolver cr = getContentResolver();
            String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
            List<DocEntry> top = listChildren(cr, treeUri, rootDocId);

            // Descend one level if the user selected a parent folder containing "Grim Dawn".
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
            boolean hasBase = findChildCI(dbFiles, "database.arz", false) != null;
            String standaloneDlc = null;
            if (!hasBase) {
                for (String g : new String[]{"gdx1", "gdx2", "gdx3",
                        "survivalmode1", "survivalmode2", "survivalmode3"}) {
                    if (findChildCI(dbFiles, g + ".arz", false) != null) {
                        standaloneDlc = g;
                        break;
                    }
                }
                if (standaloneDlc == null && findChildCI(dbFiles, "survivalmode.arz", false) != null) {
                    standaloneDlc = "mods/survivalmode";
                }
            }

            boolean dlcBundle = false;
            if (!hasBase && standaloneDlc == null) {
                for (DocEntry e : top) {
                    String low = e.name.toLowerCase(Locale.ROOT);
                    if ((e.isDir && DLC_BUNDLE_SUBDIRS.contains(low)) || (!e.isDir && low.endsWith(".dlc"))) {
                        dlcBundle = true;
                        break;
                    }
                }
                if (!dlcBundle) {
                    DocEntry crucDir = findChildCI(top, "crucible", true);
                    if (crucDir != null) {
                        List<DocEntry> nested = listChildren(cr, treeUri, crucDir.id);
                        for (DocEntry e : nested) {
                            String low = e.name.toLowerCase(Locale.ROOT);
                            if ((e.isDir && DLC_BUNDLE_SUBDIRS.contains(low)) || (!e.isDir && low.endsWith(".dlc"))) {
                                top = nested;
                                dlcBundle = true;
                                break;
                            }
                        }
                    }
                }
            }

            if (!hasBase && standaloneDlc == null && !dlcBundle) {
                finishImport(false, "Selected folder does not contain Grim Dawn base files, Crucible/DLC bundle, or gdx1/2/3.");
                return;
            }

            DocEntry[] peDocs = null;
            if (hasBase) {
                peDocs = new DocEntry[OgdPeRebaser.REQUIRED_MODULES.length];
                for (int m = 0; m < OgdPeRebaser.REQUIRED_MODULES.length; ++m) {
                    String modName = OgdPeRebaser.REQUIRED_MODULES[m];
                    DocEntry pe = findChildCI(top, modName, false);
                    if (pe == null) {
                        finishImport(false, "Missing 32-bit PC binary '" + modName
                                + "'. Select the root v1.3 Grim Dawn folder (not x64/).");
                        return;
                    }
                    peDocs[m] = pe;
                }
            }

            String edition = detectEdition(top, standaloneDlc, dlcBundle);
            List<String[]> copyPlan = new ArrayList<>(); // {docId, relPath, sizeStr}
            if (standaloneDlc != null) {
                for (DocEntry e : top) {
                    if (e.isDir && (e.name.equalsIgnoreCase("database") || e.name.equalsIgnoreCase("resources"))) {
                        collectFiles(cr, treeUri, e.id, standaloneDlc + "/" + e.name.toLowerCase(Locale.ROOT), copyPlan);
                    }
                }
            } else {
                Set<String> allowed = hasBase ? GAME_SUBDIRS : DLC_BUNDLE_SUBDIRS;
                for (DocEntry e : top) {
                    String low = e.name.toLowerCase(Locale.ROOT);
                    if (e.isDir && allowed.contains(low)) {
                        collectFiles(cr, treeUri, e.id, low, copyPlan);
                    } else if (!e.isDir && low.endsWith(".dlc")) {
                        copyPlan.add(new String[]{e.id, e.name, Long.toString(e.size)});
                    }
                }
            }

            StringBuilder installInfo = new StringBuilder();
            installInfo.append("edition=").append(edition);
            List<String> versionMismatches = new ArrayList<>();
            if (peDocs != null) {
                File rebasedDir = new File(destRoot, "rebased");
                for (int m = 0; m < peDocs.length; ++m) {
                    String modName = OgdPeRebaser.REQUIRED_MODULES[m];
                    int targetBase = OgdPeRebaser.TARGET_BASES[m];
                    final int idx = m + 1;
                    final int modTotal = peDocs.length;
                    mainHandler.post(() -> statusView.setText(
                            String.format(Locale.ROOT, "[%s] Rebasing 32-bit binary %d/%d: %s",
                                    edition, idx, modTotal, modName)));
                    try {
                        byte[] raw = readDocBytes(cr, treeUri, peDocs[m].id);
                        if ("Engine.dll".equalsIgnoreCase(modName) || "Game.dll".equalsIgnoreCase(modName)) {
                            installInfo.append(" | ").append(modName).append('=')
                                    .append(OgdPeRebaser.describePeHeader(raw));
                        }
                        String mismatch = OgdPeRebaser.verifyV13Module(modName, raw);
                        if (mismatch != null) versionMismatches.add(mismatch);
                        byte[] rebased = OgdPeRebaser.rebasePe32(raw, targetBase);
                        writeBytesAtomic(new File(rebasedDir, modName), rebased);
                    } catch (IOException ex) {
                        finishImport(false, "Failed to rebase " + modName + ": " + ex.getMessage());
                        return;
                    }
                }
                try {
                    writeBytesAtomic(new File(destRoot, "install_info.txt"),
                            (installInfo.toString() + "\n").getBytes("UTF-8"));
                } catch (IOException ignored) {
                }
            }

            int total = copyPlan.size();
            int copied = 0;
            int skipped = 0;
            byte[] buf = new byte[256 * 1024];
            for (int i = 0; i < total; ++i) {
                String[] item = copyPlan.get(i);
                String docId = item[0];
                String relPath = item[1];
                long expectedSize = Long.parseLong(item[2]);
                File outFile = new File(destRoot, relPath);
                if (outFile.isFile() && expectedSize >= 0 && outFile.length() == expectedSize) {
                    skipped++;
                    continue;
                }
                final int idx = i + 1;
                mainHandler.post(() -> statusView.setText(
                        String.format(Locale.ROOT, "[%s] Copying %d/%d: %s", edition, idx, total, relPath)));
                try {
                    copyDocFile(cr, treeUri, docId, outFile, buf);
                    copied++;
                } catch (IOException ex) {
                    finishImport(false, "Copy failed on " + relPath + ": " + ex.getMessage());
                    return;
                }
            }
            if (!versionMismatches.isEmpty()) {
                StringBuilder warn = new StringBuilder();
                warn.append("Files imported, but the 32-bit binaries do not match Grim Dawn v1.3.1.1 (GOG 2026-11-13) and will likely crash on Play:\n\n");
                for (String m : versionMismatches) {
                    warn.append("• ").append(m).append('\n');
                }
                warn.append("\nDetected source: ").append(edition)
                        .append("\nExpected: GOG v1.3.1.1 (2026-11-13) 32-bit root binaries.");
                String warnText = warn.toString();
                finishImport(true, String.format(Locale.ROOT,
                        "[%s] WARNING: Binary version mismatch (%d copied). See popup.", edition, copied));
                mainHandler.post(() -> new AlertDialog.Builder(OgdSetupActivity.this)
                        .setTitle("Incompatible Grim Dawn Version")
                        .setMessage(warnText)
                        .setPositiveButton("OK", null)
                        .show());
            } else {
                finishImport(true, String.format(Locale.ROOT,
                        "[%s] Import complete (%d copied, %d unchanged).", edition, copied, skipped));
            }
        });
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

    private void startExportSaves(Uri treeUri) {
        if (selectedRoot == null) return;
        File saveDir = new File(selectedRoot, SAVE_REL_PATH);
        List<File> files = new ArrayList<>();
        List<String> relPaths = new ArrayList<>();
        if (saveDir.isDirectory()) {
            collectLocalFiles(saveDir, "", files, relPaths);
        }
        if (files.isEmpty()) {
            statusView.setText("No character saves found in current install.");
            return;
        }
        beginTransfer("Exporting saves to OpenGrimDawn-Saves/...");
        executor.execute(() -> {
            ContentResolver cr = getContentResolver();
            String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
            String backupRootId;
            try {
                backupRootId = ensureDocSubdir(cr, treeUri, rootDocId, "OpenGrimDawn-Saves");
            } catch (IOException ex) {
                finishImport(false, ex.getMessage());
                return;
            }
            byte[] buf = new byte[128 * 1024];
            int total = files.size();
            for (int i = 0; i < total; ++i) {
                File src = files.get(i);
                String rel = relPaths.get(i);
                final int idx = i + 1;
                mainHandler.post(() -> statusView.setText(
                        String.format(Locale.ROOT, "[Saves] Exporting %d/%d: %s", idx, total, rel)));
                try {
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
                    Uri docUri = DocumentsContract.createDocument(
                            cr, parentUri, "application/octet-stream", fileName);
                    if (docUri == null) throw new IOException("Cannot create " + rel);
                    try (InputStream in = new FileInputStream(src);
                         OutputStream out = cr.openOutputStream(docUri, "wt")) {
                        if (out == null) throw new IOException("Cannot open output stream for " + rel);
                        int n;
                        while ((n = in.read(buf)) >= 0) {
                            if (n > 0) out.write(buf, 0, n);
                        }
                    }
                } catch (Exception ex) {
                    finishImport(false, "Save export failed on " + rel + ": " + ex.getMessage());
                    return;
                }
            }
            finishImport(true, String.format(Locale.ROOT,
                    "[Saves] Exported %d file(s) to OpenGrimDawn-Saves/.", total));
        });
    }

    private void startImportSaves(Uri treeUri) {
        if (selectedRoot == null) return;
        File saveDir = new File(selectedRoot, SAVE_REL_PATH);
        beginTransfer("Inspecting backup save folder...");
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
                finishImport(false, "No save files found in selected backup folder.");
                return;
            }
            byte[] buf = new byte[128 * 1024];
            int total = plan.size();
            for (int i = 0; i < total; ++i) {
                String[] item = plan.get(i);
                String docId = item[0];
                String rel = item[1].startsWith("/") ? item[1].substring(1) : item[1];
                File outFile = new File(saveDir, rel);
                final int idx = i + 1;
                mainHandler.post(() -> statusView.setText(
                        String.format(Locale.ROOT, "[Saves] Restoring %d/%d: %s", idx, total, rel)));
                try {
                    copyDocFile(cr, treeUri, docId, outFile, buf);
                } catch (IOException ex) {
                    finishImport(false, "Save restore failed on " + rel + ": " + ex.getMessage());
                    return;
                }
            }
            finishImport(true, String.format(Locale.ROOT,
                    "[Saves] Restored %d file(s) to current install.", total));
        });
    }

    private void finishImport(boolean ok, String message) {
        mainHandler.post(() -> {
            importing = false;
            importBtn.setEnabled(true);
            if (exportSavesBtn != null) exportSavesBtn.setEnabled(true);
            if (importSavesBtn != null) importSavesBtn.setEnabled(true);
            statusView.setText(message);
            refreshStatus();
        });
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

    private void launchGame() {
        saveGameRoot(this, selectedRoot);
        OgdCrashReportActivity.markLaunchStarted(this);
        Intent intent = new Intent(this, OgdActivity.class);
        if (selectedRoot != null) {
            intent.putExtra(EXTRA_GAME_ROOT, selectedRoot.getAbsolutePath());
        }
        startActivity(intent);
        finish();
    }
}
