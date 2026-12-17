package org.opengrimdawn.android.installer.gog;

import org.opengrimdawn.android.OgdPeRebaser;
import org.opengrimdawn.android.installer.OgdEditionInstaller;

/**
 * GOG.com edition installer (Grim Dawn v1.3.1.1+ DRM-free 32-bit PC build).
 */
public final class OgdGogInstaller implements OgdEditionInstaller {
    @Override
    public String id() {
        return "gog";
    }

    @Override
    public String displayName() {
        return "GOG";
    }

    @Override
    public String subtitle() {
        return "GOG.com Edition (v1.3.1.1+ DRM-Free)";
    }

    @Override
    public String installSubdir() {
        return "gog";
    }

    @Override
    public boolean isEnabled() {
        return true;
    }

    @Override
    public String requiredVersionSummary() {
        return "Requires GOG Grim Dawn patched to v1.3.1.1 (2026-11-13) 32-bit PC root folder. Base game is required; Crucible and expansions (gdx1\u2013gdx3) are optional.";
    }

    @Override
    public String sourceFolderPrompt() {
        return "Select GOG Grim Dawn Folder";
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
        return OgdPeRebaser.verifyV13Module(modName, data);
    }
}
