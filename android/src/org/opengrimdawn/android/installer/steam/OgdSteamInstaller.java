package org.opengrimdawn.android.installer.steam;

import org.opengrimdawn.android.installer.OgdEditionInstaller;

/**
 * Placeholder Steam edition installer, kept disabled until the Steam runtime port is ready.
 */
public final class OgdSteamInstaller implements OgdEditionInstaller {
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
        return "Coming Soon";
    }

    @Override
    public String installSubdir() {
        return "steam";
    }

    @Override
    public boolean isEnabled() {
        return false;
    }

    @Override
    public String requiredVersionSummary() {
        return "Steam Edition support is coming soon in a separate runtime build.";
    }

    @Override
    public String sourceFolderPrompt() {
        return "Select Steam Grim Dawn Folder";
    }

    @Override
    public String[] requiredModules() {
        return new String[0];
    }

    @Override
    public int[] targetBases() {
        return new int[0];
    }

    @Override
    public String verifyModule(String modName, byte[] data) {
        return "Steam Edition installer is not yet enabled.";
    }
}
