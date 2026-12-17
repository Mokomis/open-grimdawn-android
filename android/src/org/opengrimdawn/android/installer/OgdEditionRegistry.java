package org.opengrimdawn.android.installer;

import org.opengrimdawn.android.installer.gog.OgdGogInstaller;
import org.opengrimdawn.android.installer.steam.OgdSteamInstaller;

import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * Registry of edition-specific installers (GOG active, Steam coming soon).
 */
public final class OgdEditionRegistry {
    private static final OgdGogInstaller GOG = new OgdGogInstaller();
    private static final OgdSteamInstaller STEAM = new OgdSteamInstaller();
    private static final List<OgdEditionInstaller> ALL = Collections.unmodifiableList(
            Arrays.asList((OgdEditionInstaller) GOG, STEAM));

    private OgdEditionRegistry() {}

    public static List<OgdEditionInstaller> all() {
        return ALL;
    }

    public static OgdEditionInstaller byId(String id) {
        if (id != null) {
            for (OgdEditionInstaller inst : ALL) {
                if (inst.id().equalsIgnoreCase(id.trim())) {
                    return inst;
                }
            }
        }
        return GOG;
    }

    public static OgdEditionInstaller defaultEnabled() {
        return GOG;
    }
}
