package org.opengrimdawn.android.installer;

/**
 * Contract for edition-specific Grim Dawn installers (e.g. GOG vs Steam),
 * isolating binary checks, folder metadata, and target install subdirectories.
 */
public interface OgdEditionInstaller {
    String id();

    String displayName();

    String subtitle();

    String installSubdir();

    boolean isEnabled();

    String requiredVersionSummary();

    String sourceFolderPrompt();

    String[] requiredModules();

    int[] targetBases();

    String verifyModule(String modName, byte[] data);
}
