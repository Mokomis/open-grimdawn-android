package org.opengrimdawn.android.installer.steam;

import org.opengrimdawn.android.OgdPeRebaser;
import org.opengrimdawn.android.installer.OgdEditionInstaller;

import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;

/**
 * Isolated Steam edition installer (Grim Dawn v1.3.1.2 32-bit PC build).
 */
public final class OgdSteamInstaller implements OgdEditionInstaller {
    private static final String[] STEAM_SHA256 = {
            "5e23f6f2864f22a990e73bb0b8f50d2a25d196b5418ceb7bf6a3abd9a08f22f2", /* Grim Dawn.exe */
            "2799af24ea4635ff37adfd49ab6833fae50e9b3e4d042c70801a85e283966621", /* Engine.dll */
            "3a7cdac4f3691b0284192c20b02eba01596b8833f98ca7d060cbf72575f18a83", /* Game.dll */
            "a0e311d5b3071de31fc2a764c110cce2668a32f21ee24ecc1a811f3792b64eeb", /* Direct3D11.dll */
            "1956a08a6d170a240bb40b0a4427e321892271aff497953c24079dc8f020b4ba", /* DirectInput.dll */
            "b5def23ffd8bed1ac71a13213f751eb1052714e60959128f0d60650aba476f0e", /* DS8Sound.dll */
    };

    @Override
    public String id() {
        return "steam";
    }

    @Override
    public String displayName() {
        return "STEAM";
    }

    @Override
    public String subtitle() {
        return "Steam Edition (v1.3.1.2 32-bit PC)";
    }

    @Override
    public String installSubdir() {
        return "steam";
    }

    @Override
    public boolean isEnabled() {
        return true;
    }

    @Override
    public String requiredVersionSummary() {
        return "Requires Steam Grim Dawn v1.3.1.2 (2026-11-13) 32-bit PC root folder "
                + "(Grim Dawn.exe + 5 DLLs + database/ + resources/). "
                + "Base game is required; Crucible and expansions (gdx1\u2013gdx3) are optional. "
                + "Uses an isolated /steam/ folder.";
    }

    @Override
    public String sourceFolderPrompt() {
        return "Select Steam Grim Dawn Folder";
    }

    @Override
    public String[] requiredModules() {
        return OgdPeRebaser.REQUIRED_MODULES;
    }

    @Override
    public int[] targetBases() {
        return OgdPeRebaser.TARGET_BASES;
    }

    @Override
    public String verifyModule(String modName, byte[] data) {
        if (modName == null || data == null || data.length < 0x100) {
            return modName + " is missing or truncated.";
        }
        int idx = -1;
        String[] mods = OgdPeRebaser.REQUIRED_MODULES;
        for (int i = 0; i < mods.length; ++i) {
            if (mods[i].equalsIgnoreCase(modName)) {
                idx = i;
                break;
            }
        }
        if (idx < 0) return "Unexpected Steam module " + modName;
        String hash = sha256Hex(data);
        if (hash.equals(STEAM_SHA256[idx])) {
            return null;
        }
        return "Unsupported " + mods[idx] + " (" + OgdPeRebaser.describePeHeader(data)
                + ") \u2014 requires original Steam v1.3.1.2 32-bit PC files.";
    }

    private static final String[] INSTALLED = {
        "5e23f6f2864f22a990e73bb0b8f50d2a25d196b5418ceb7bf6a3abd9a08f22f2",
        "2799af24ea4635ff37adfd49ab6833fae50e9b3e4d042c70801a85e283966621",
        "89e972b42490d3e9823bb4fcf36a7228de42e8f05b4e22962a142dbc8ab9dad0",
        "2010906346975c941548372bd94682cffba63a4c449ae6dc500604bd1e22152c",
        "70e39a1b54c084fec0fbbd158abc54a89a6c751ad0528ed5470680a816b5841a",
        "c012fd0bca394d19a949070f90840573cb642af773031ab21cac7884c651a6c5"
    };

    public static void verifyPrepared(int index, byte[] image) throws java.io.IOException {
        if (!INSTALLED[index].equals(sha256Hex(image)))
            throw new java.io.IOException("Wrong Steam image for " + OgdPeRebaser.REQUIRED_MODULES[index]);
    }

    public static void checkInstalled(java.io.File root) throws java.io.IOException {
        if (root == null || !"steam".equals(root.getName()) || new java.io.File(root, ".importing").exists())
            throw new java.io.IOException("Choose a completed Steam install.");
        for (int i = 0; i < INSTALLED.length; ++i) {
            java.io.File f = new java.io.File(new java.io.File(root, "rebased"), OgdPeRebaser.REQUIRED_MODULES[i]);
            long length = f.length();
            if (length < 256 || length > 16 * 1024 * 1024) throw new java.io.IOException("Check " + f.getName());
            byte[] image = new byte[(int)length];
            try (java.io.DataInputStream in = new java.io.DataInputStream(new java.io.FileInputStream(f))) {
                in.readFully(image);
                if (in.read() != -1) throw new java.io.IOException("Changed during verification " + f.getName());
            }
            verifyPrepared(i, image);
        }
    }

    private static String sha256Hex(byte[] data) {
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(data);
            StringBuilder sb = new StringBuilder(digest.length * 2);
            for (byte b : digest) {
                sb.append(String.format(Locale.ROOT, "%02x", b & 0xff));
            }
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
    }
}
