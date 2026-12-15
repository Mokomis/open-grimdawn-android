/*
 * Milestone 1: Full Multi-PE Grim Dawn WinMain Boot Probe on ARM64.
 *
 * Loads all 7 statically lifted PE32 modules at their rebased addresses:
 *   lua51.dll      (0x12300000)
 *   Direct3D11.dll (0x12000000)
 *   DirectInput.dll(0x12100000)
 *   DS8Sound.dll   (0x12200000)
 *   Engine.dll     (0x10000000)
 *   Game.dll       (0x11000000)
 *   Grim Dawn.exe  (0x00400000)
 *
 * Registers HLE shims, resolves imports, executes DllMain dependency tree,
 * and invokes Grim Dawn.exe's entry point (WinMain CRT startup).
 */
#include "rt.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

extern const X86FnEntry x86_fns_grimdawn[];
extern const uint32_t x86_fns_grimdawn_count;
extern const X86FnEntry x86_fns_engine[];
extern const uint32_t x86_fns_engine_count;
extern const X86FnEntry x86_fns_game[];
extern const uint32_t x86_fns_game_count;
extern const X86FnEntry x86_fns_direct3d11[];
extern const uint32_t x86_fns_direct3d11_count;
extern const X86FnEntry x86_fns_directinput[];
extern const uint32_t x86_fns_directinput_count;
extern const X86FnEntry x86_fns_ds8sound[];
extern const uint32_t x86_fns_ds8sound_count;
extern const X86FnEntry x86_fns_lua51[];
extern const uint32_t x86_fns_lua51_count;

void rt_kernel32_register(void);
void rt_sync_register(void);
void rt_dinput_register(void);
void ogd_ucrt_register(void);
void ogd_win32_register(void);
void ogd_dsound_register(void);
void ogd_register_pe_tls(uint32_t base);
void oa_initialize_new_thread_tls(RtThread *t);
void host_install_fault_handler(void);

int rt_stub_for(const char *dll, const char *name, HleFn *fn, uint8_t *nargs, int *is_data)
{
    (void)fn;
    (void)nargs;
    if (!strcasecmp(dll, "msvcp140.dll") &&
        (strstr(name, "@@2") != NULL || strstr(name, "@@3") != NULL)) {
        *is_data = 1;
        return 1;
    }
    return 0;
}

int main(void)
{
    setenv("ME_PC_LOG_MISSING", "1", 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    rt_mem_init();
    host_install_fault_handler();
    rt_kernel32_register();
    rt_sync_register();
    rt_dinput_register();
    ogd_ucrt_register();
    ogd_win32_register();
    ogd_dsound_register();

    RtThread *main_th = rt_thread_create_main(1u << 20);
    X86Ctx *ctx = &main_th->ctx;

    RtModule *mods[7];
    mods[0] = rt_load_module("build/rebased/lua51.dll", "lua51.dll",
                             x86_fns_lua51, x86_fns_lua51_count);
    mods[1] = rt_load_module("build/rebased/Direct3D11.dll", "Direct3D11.dll",
                             x86_fns_direct3d11, x86_fns_direct3d11_count);
    mods[2] = rt_load_module("build/rebased/DirectInput.dll", "DirectInput.dll",
                             x86_fns_directinput, x86_fns_directinput_count);
    mods[3] = rt_load_module("build/rebased/DS8Sound.dll", "DS8Sound.dll",
                             x86_fns_ds8sound, x86_fns_ds8sound_count);
    mods[4] = rt_load_module("build/rebased/Engine.dll", "Engine.dll",
                             x86_fns_engine, x86_fns_engine_count);
    mods[5] = rt_load_module("build/rebased/Game.dll", "Game.dll",
                             x86_fns_game, x86_fns_game_count);
    mods[6] = rt_load_module("build/rebased/Grim Dawn.exe", "Grim Dawn.exe",
                             x86_fns_grimdawn, x86_fns_grimdawn_count);

    for (int i = 0; i < 7; i++) {
        if (!mods[i]) {
            fprintf(stderr, "Failed to load module index %d\n", i);
            return 1;
        }
        ogd_register_pe_tls(mods[i]->base);
    }
    oa_initialize_new_thread_tls(main_th);

    for (int i = 0; i < 7; i++)
        rt_resolve_imports(mods[i]);

    RtModule *exe = mods[6];
    rt_log("winmain_boot_probe: running rt_module_init_tree (DllMains)...");
    rt_module_init_tree(exe, ctx);
    rt_log("winmain_boot_probe: DllMains finished, calling Grim Dawn.exe entry %#x...", exe->entry);

    uint32_t rc = rt_call(ctx, exe->entry, 0, NULL);
    rt_log("winmain_boot_probe: Grim Dawn.exe entry returned %u (%#x)", rc, rc);
    return 0;
}
