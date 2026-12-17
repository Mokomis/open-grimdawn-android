#include "ogd_vk_driver.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <android/log.h>
#include <adrenotools/driver.h>
#endif

static void *g_vk_handle = NULL;
static char g_driver_label[256] = "System Default";
static char g_driver_status[512] = "uninitialized";
static char g_driver_reported[512] = "";

static int contains_ci(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return 1;
    }
    return 0;
}

extern "C" void *ogd_open_vulkan_library(void)
{
    if (g_vk_handle) {
        return g_vk_handle;
    }

#ifdef __ANDROID__
    const char *dir = getenv("OGD_VK_DRIVER_DIR");
    const char *lib = getenv("OGD_VK_DRIVER_LIB");
    const char *name = getenv("OGD_VK_DRIVER_NAME");
    const char *hook_dir = getenv("OGD_NATIVE_LIB_DIR");
    const char *tmp_dir = getenv("OGD_TMP_LIB_DIR");
    const char *game_root = getenv("OGD_GAME_ROOT");
    char tu_debug[128] = "";
    char ir3_debug[128] = "";

    if (game_root && *game_root) {
        char ini_path[1024];
        snprintf(ini_path, sizeof(ini_path), "%s/scaling.ini", game_root);
        FILE *ini = fopen(ini_path, "r");
        if (ini) {
            char line[256];
            while (fgets(line, sizeof(line), ini)) {
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = '\0';
                char *k = line;
                while (*k == ' ' || *k == '\t') k++;
                char *ke = eq;
                while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                *ke = '\0';
                int is_tu = (strcasecmp(k, "tu_debug") == 0);
                int is_ir3 = (strcasecmp(k, "ir3_debug") == 0);
                if (!is_tu && !is_ir3) continue;
                char *v = eq + 1;
                while (*v == ' ' || *v == '\t') v++;
                char *ve = v + strlen(v);
                while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r' || ve[-1] == '\n')) ve--;
                *ve = '\0';
                if (*v) {
                    if (is_tu) snprintf(tu_debug, sizeof(tu_debug), "%s", v);
                    else snprintf(ir3_debug, sizeof(ir3_debug), "%s", v);
                }
            }
            fclose(ini);
        }
    }
    if (tu_debug[0]) {
        setenv("TU_DEBUG", tu_debug, 1);
        __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn", "VK_DRIVER_LOADER: TU_DEBUG=\"%s\"", tu_debug);
    }

    if (name && *name) {
        snprintf(g_driver_label, sizeof(g_driver_label), "%s", name);
    } else {
        snprintf(g_driver_label, sizeof(g_driver_label), "System Default");
    }

    if (dir && *dir && lib && *lib && hook_dir && *hook_dir) {
        int is_turnip = contains_ci(lib, "freedreno") || contains_ci(lib, "turnip") || contains_ci(name, "turnip");
        if (strcasecmp(ir3_debug, "none") == 0 || strcasecmp(ir3_debug, "off") == 0) {
            ir3_debug[0] = '\0';
        } else if (!ir3_debug[0] && is_turnip) {
            /* Turnip Adreno 8xx (a8xx) IR3 preamble/UBO opts cause animated sub-meshes to flash/drop frames. */
            snprintf(ir3_debug, sizeof(ir3_debug), "nopreamble,nouboopt");
        }
        if (ir3_debug[0]) {
            setenv("IR3_SHADER_DEBUG", ir3_debug, 1);
            __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn", "VK_DRIVER_LOADER: IR3_SHADER_DEBUG=\"%s\"", ir3_debug);
        }
        char dir_slash[1024];
        size_t dlen = strlen(dir);
        if (dlen > 0 && dlen + 2 < sizeof(dir_slash)) {
            if (dir[dlen - 1] == '/') {
                snprintf(dir_slash, sizeof(dir_slash), "%s", dir);
            } else {
                snprintf(dir_slash, sizeof(dir_slash), "%s/", dir);
            }
            __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn",
                                "VK_DRIVER_LOADER: trying custom name=\"%s\" dir=\"%s\" lib=\"%s\" hooks=\"%s\"",
                                g_driver_label, dir_slash, lib, hook_dir);
            void *h = adrenotools_open_libvulkan(
                RTLD_NOW | RTLD_LOCAL,
                ADRENOTOOLS_DRIVER_CUSTOM,
                (tmp_dir && *tmp_dir) ? tmp_dir : NULL,
                hook_dir,
                dir_slash,
                lib,
                NULL,
                NULL
            );
            if (h && dlsym(h, "vkGetInstanceProcAddr") != NULL) {
                g_vk_handle = h;
                if (tu_debug[0] && ir3_debug[0]) {
                    snprintf(g_driver_status, sizeof(g_driver_status),
                             "custom name=\"%s\" lib=\"%s\" status=ok tu_debug=\"%s\" ir3_debug=\"%s\"",
                             g_driver_label, lib, tu_debug, ir3_debug);
                } else if (tu_debug[0]) {
                    snprintf(g_driver_status, sizeof(g_driver_status),
                             "custom name=\"%s\" lib=\"%s\" status=ok tu_debug=\"%s\"", g_driver_label, lib, tu_debug);
                } else if (ir3_debug[0]) {
                    snprintf(g_driver_status, sizeof(g_driver_status),
                             "custom name=\"%s\" lib=\"%s\" status=ok ir3_debug=\"%s\"", g_driver_label, lib, ir3_debug);
                } else {
                    snprintf(g_driver_status, sizeof(g_driver_status),
                             "custom name=\"%s\" lib=\"%s\" status=ok", g_driver_label, lib);
                }
                __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn", "VK_DRIVER_LOADER: %s", g_driver_status);
                return g_vk_handle;
            }
            if (h) {
                dlclose(h);
            }
            snprintf(g_driver_status, sizeof(g_driver_status),
                     "custom name=\"%s\" lib=\"%s\" failed; fallback=system", g_driver_label, lib);
            __android_log_print(ANDROID_LOG_WARN, "OpenGrimDawn", "VK_DRIVER_LOADER: %s", g_driver_status);
            snprintf(g_driver_label, sizeof(g_driver_label), "System Default (fallback)");
        }
    } else {
        snprintf(g_driver_status, sizeof(g_driver_status), "system name=\"%s\"", g_driver_label);
        __android_log_print(ANDROID_LOG_INFO, "OpenGrimDawn", "VK_DRIVER_LOADER: %s", g_driver_status);
    }

    g_vk_handle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return g_vk_handle;
#else
    snprintf(g_driver_status, sizeof(g_driver_status), "non-android");
    g_vk_handle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return g_vk_handle;
#endif
}

extern "C" const char *ogd_vk_driver_label(void)
{
    return g_driver_label;
}

extern "C" const char *ogd_vk_driver_status(void)
{
    return g_driver_status;
}

extern "C" void ogd_vk_driver_set_reported(const char *driver_name, const char *driver_info)
{
    if (driver_name && *driver_name) {
        if (driver_info && *driver_info) {
            snprintf(g_driver_reported, sizeof(g_driver_reported), "%s (%s)", driver_name, driver_info);
        } else {
            snprintf(g_driver_reported, sizeof(g_driver_reported), "%s", driver_name);
        }
    } else {
        g_driver_reported[0] = '\0';
    }
}

extern "C" const char *ogd_vk_driver_reported(void)
{
    return g_driver_reported;
}
