/*
 * On-device Android 15 (ARM64 + Adreno Vulkan + AAudio) verification probe
 * exercising build/android/libgrimdawn.so directly via dlopen/dlsym and native calls.
 */
#include "oa_dxbc.h"
#include "ogd_internal_dxbc.h"
#include "rt.h"

#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void rt_kernel32_register(void);
extern void rt_sync_register(void);
extern void rt_dinput_register(void);
extern void ogd_ucrt_register(void);
extern void ogd_win32_register(void);
extern void ogd_dsound_register(void);
extern void ogd_d3dcompile_register(void);
extern void oa_graphics_register(void);
extern void oa_vk_android_initialize_log(const char *path);
extern void ogd_dsound_mix(int16_t *out, uint32_t frames);

/* Native COM declarations matching oa_vk_com.inc / Windows D3D11 ABI */
typedef struct { void **lpVtbl; } ComObj;
typedef int32_t (*CreateShaderFn)(void *dev, const void *bytecode, size_t len, void *linkage, void **out);
typedef uint32_t (*ReleaseFn)(void *obj);
typedef int32_t (*CreateDXGIFactory1Fn)(const void *riid, void **ppFactory);
typedef int32_t (*D3D11CreateDeviceFn)(
    void *adapter, int driver_type, void *sw, uint32_t flags,
    const uint32_t *levels, uint32_t nlevels, uint32_t sdk_ver,
    void **ppDevice, uint32_t *pFeatureLevel, void **ppContext);

static int run_boot_pe(void *lib, const char *rebased_dir)
{
    printf("=== Open Grim Dawn Android 7-Module WinMain Boot Probe ===\n");
    printf("rebased_dir = %s\n", rebased_dir);

    setenv("ME_PC_LOG_FIRST", "1", 0);
    setenv("ME_PC_LOG_PATH", "/data/local/tmp/ogd_probe/pc-runtime.log", 0);

    void (*init_log)(const char *) = (void (*)(const char *))dlsym(lib, "oa_vk_android_initialize_log");
    void (*fn_mem_init)(void) = (void (*)(void))dlsym(lib, "rt_mem_init");
    void (*fn_fault)(void) = (void (*)(void))dlsym(lib, "host_install_fault_handler");
    void (*fn_k32)(void) = (void (*)(void))dlsym(lib, "rt_kernel32_register");
    void (*fn_sync)(void) = (void (*)(void))dlsym(lib, "rt_sync_register");
    void (*fn_di)(void) = (void (*)(void))dlsym(lib, "rt_dinput_register");
    void (*fn_ucrt)(void) = (void (*)(void))dlsym(lib, "ogd_ucrt_register");
    void (*fn_w32)(void) = (void (*)(void))dlsym(lib, "ogd_win32_register");
    void (*fn_ds)(void) = (void (*)(void))dlsym(lib, "ogd_dsound_register");
    void (*fn_gfx)(void) = (void (*)(void))dlsym(lib, "oa_graphics_register");
    void (*fn_dc)(void) = (void (*)(void))dlsym(lib, "ogd_d3dcompile_register");
    RtThread *(*fn_main_th)(uint32_t) = (RtThread *(*)(uint32_t))dlsym(lib, "rt_thread_create_main");
    RtModule *(*fn_load)(const char *, const char *, const X86FnEntry *, uint32_t) =
        (RtModule *(*)(const char *, const char *, const X86FnEntry *, uint32_t))dlsym(lib, "rt_load_module");
    void (*fn_tls_reg)(uint32_t) = (void (*)(uint32_t))dlsym(lib, "ogd_register_pe_tls");
    void (*fn_tls_th)(RtThread *) = (void (*)(RtThread *))dlsym(lib, "oa_initialize_new_thread_tls");
    void (*fn_resolve)(RtModule *) = (void (*)(RtModule *))dlsym(lib, "rt_resolve_imports");
    void (*fn_init_tree)(RtModule *, X86Ctx *) = (void (*)(RtModule *, X86Ctx *))dlsym(lib, "rt_module_init_tree");
    uint32_t (*fn_call)(X86Ctx *, uint32_t, int, const uint32_t *) =
        (uint32_t (*)(X86Ctx *, uint32_t, int, const uint32_t *))dlsym(lib, "rt_call");

    const X86FnEntry *fns_lua   = (const X86FnEntry *)dlsym(lib, "x86_fns_lua51");
    const uint32_t   *cnt_lua   = (const uint32_t *)  dlsym(lib, "x86_fns_lua51_count");
    const X86FnEntry *fns_d3d   = (const X86FnEntry *)dlsym(lib, "x86_fns_direct3d11");
    const uint32_t   *cnt_d3d   = (const uint32_t *)  dlsym(lib, "x86_fns_direct3d11_count");
    const X86FnEntry *fns_di    = (const X86FnEntry *)dlsym(lib, "x86_fns_directinput");
    const uint32_t   *cnt_di    = (const uint32_t *)  dlsym(lib, "x86_fns_directinput_count");
    const X86FnEntry *fns_ds    = (const X86FnEntry *)dlsym(lib, "x86_fns_ds8sound");
    const uint32_t   *cnt_ds    = (const uint32_t *)  dlsym(lib, "x86_fns_ds8sound_count");
    const X86FnEntry *fns_eng   = (const X86FnEntry *)dlsym(lib, "x86_fns_engine");
    const uint32_t   *cnt_eng   = (const uint32_t *)  dlsym(lib, "x86_fns_engine_count");
    const X86FnEntry *fns_game  = (const X86FnEntry *)dlsym(lib, "x86_fns_game");
    const uint32_t   *cnt_game  = (const uint32_t *)  dlsym(lib, "x86_fns_game_count");
    const X86FnEntry *fns_gd    = (const X86FnEntry *)dlsym(lib, "x86_fns_grimdawn");
    const uint32_t   *cnt_gd    = (const uint32_t *)  dlsym(lib, "x86_fns_grimdawn_count");

    assert(init_log && fn_mem_init && fn_fault && fn_k32 && fn_sync && fn_di &&
           fn_ucrt && fn_w32 && fn_ds && fn_gfx && fn_dc && fn_main_th &&
           fn_load && fn_tls_reg && fn_tls_th && fn_resolve && fn_init_tree && fn_call);
    assert(fns_lua && cnt_lua && fns_d3d && cnt_d3d && fns_di && cnt_di &&
           fns_ds && cnt_ds && fns_eng && cnt_eng && fns_game && cnt_game &&
           fns_gd && cnt_gd);

    init_log("/data/local/tmp/ogd_probe/vk.log");
    fn_mem_init();
    fn_fault();
    fn_k32();
    fn_sync();
    fn_di();
    fn_ucrt();
    fn_w32();
    fn_ds();
    fn_gfx();
    fn_dc();

    RtThread *main_th = fn_main_th(1u << 20);
    X86Ctx *ctx = &main_th->ctx;

    struct {
        const char *file;
        const char *mod;
        const X86FnEntry *fns;
        uint32_t count;
    } specs[7] = {
        {"lua51.dll",       "lua51.dll",       fns_lua,  *cnt_lua},
        {"Direct3D11.dll",  "Direct3D11.dll",  fns_d3d,  *cnt_d3d},
        {"DirectInput.dll", "DirectInput.dll", fns_di,   *cnt_di},
        {"DS8Sound.dll",    "DS8Sound.dll",    fns_ds,   *cnt_ds},
        {"Engine.dll",      "Engine.dll",      fns_eng,  *cnt_eng},
        {"Game.dll",        "Game.dll",        fns_game, *cnt_game},
        {"Grim Dawn.exe",   "Grim Dawn.exe",   fns_gd,   *cnt_gd},
    };

    RtModule *mods[7];
    char path[1024];
    for (int i = 0; i < 7; i++) {
        snprintf(path, sizeof(path), "%s/%s", rebased_dir, specs[i].file);
        mods[i] = fn_load(path, specs[i].mod, specs[i].fns, specs[i].count);
        if (!mods[i]) {
            fprintf(stderr, "FAIL: could not load %s\n", path);
            return 1;
        }
        fn_tls_reg(mods[i]->base);
    }
    fn_tls_th(main_th);
    for (int i = 0; i < 7; i++) fn_resolve(mods[i]);

    RtModule *exe = mods[6];
    printf("Running rt_module_init_tree...\n");
    fn_init_tree(exe, ctx);
    printf("Calling Grim Dawn.exe entry %#x...\n", exe->entry);
    uint32_t rc = fn_call(ctx, exe->entry, 0, NULL);
    printf("Grim Dawn.exe returned %u (%#x)\n", rc, rc);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    const char *so_path = "./libgrimdawn.so";
    const char *boot_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--boot-pe") && i + 1 < argc) boot_dir = argv[++i];
        else if (argv[i][0] != '-') so_path = argv[i];
    }

    printf("=== Open Grim Dawn Android Device Probe ===\n");
    printf("[1/4] dlopen(%s, RTLD_NOW)...\n", so_path);

    void *lib = dlopen(so_path, RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "FAIL: dlopen failed: %s\n", dlerror());
        return 1;
    }
    if (boot_dir) return run_boot_pe(lib, boot_dir);

    const char *syms[] = {
        "ANativeActivity_onCreate",
        "CreateDXGIFactory1",
        "D3D11CreateDevice",
        "oa_dxbc_translate",
        "ogd_dsound_mix",
    };
    for (size_t i = 0; i < sizeof(syms) / sizeof(*syms); i++) {
        void *p = dlsym(lib, syms[i]);
        if (!p) {
            fprintf(stderr, "FAIL: missing symbol %s: %s\n", syms[i], dlerror());
            return 1;
        }
        printf("  dlsym(%s) = %p\n", syms[i], p);
    }

    printf("[2/4] Initializing Vulkan D3D11 backend on device GPU...\n");
    void (*init_log)(const char *) = (void (*)(const char *))dlsym(lib, "oa_vk_android_initialize_log");
    CreateDXGIFactory1Fn create_fac = (CreateDXGIFactory1Fn)dlsym(lib, "CreateDXGIFactory1");
    D3D11CreateDeviceFn create_dev = (D3D11CreateDeviceFn)dlsym(lib, "D3D11CreateDevice");
    assert(init_log && create_fac && create_dev);

    init_log("/data/local/tmp/ogd_probe/vk.log");

    static const uint8_t iid_fac1[16] = {
        0x78, 0xae, 0x0a, 0x77, 0x6f, 0xf2, 0xba, 0x4d,
        0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87
    };
    void *factory = NULL, *device = NULL, *ctx_imm = NULL;
    uint32_t fl = 0;
    int32_t hr = create_fac(iid_fac1, &factory);
    if (hr != 0 || !factory) {
        fprintf(stderr, "FAIL: CreateDXGIFactory1 hr=%#x\n", hr);
        return 1;
    }
    hr = create_dev(NULL, 0, NULL, 0, NULL, 0, 7, &device, &fl, &ctx_imm);
    if (hr != 0 || !device || !ctx_imm) {
        fprintf(stderr, "FAIL: D3D11CreateDevice hr=%#x dev=%p ctx=%p\n", hr, device, ctx_imm);
        return 1;
    }
    printf("  D3D11CreateDevice PASS: device=%p ctx=%p feature_level=%#x\n", device, ctx_imm, fl);

    printf("[3/4] Compiling & uploading all 6 internal DXBC shaders to VkShaderModule...\n");
    ComObj *dev_com = (ComObj *)device;
    CreateShaderFn create_vs = (CreateShaderFn)dev_com->lpVtbl[12];
    CreateShaderFn create_ps = (CreateShaderFn)dev_com->lpVtbl[15];

    struct {
        const char *name;
        const uint8_t *dxbc;
        size_t size;
        int is_ps;
    } shaders[] = {
        {"SimpleVertexShader",   k_dxbc_SimpleVertexShader,   sizeof(k_dxbc_SimpleVertexShader),   0},
        {"SimplePixelShader",    k_dxbc_SimplePixelShader,    sizeof(k_dxbc_SimplePixelShader),    1},
        {"InternalVertexShader", k_dxbc_InternalVertexShader, sizeof(k_dxbc_InternalVertexShader), 0},
        {"TexturedPixelShader",  k_dxbc_TexturedPixelShader,  sizeof(k_dxbc_TexturedPixelShader),  1},
        {"ColoredPixelShader",   k_dxbc_ColoredPixelShader,   sizeof(k_dxbc_ColoredPixelShader),   1},
        {"DSResolvePixelShader", k_dxbc_DSResolvePixelShader, sizeof(k_dxbc_DSResolvePixelShader), 1},
    };
    for (size_t i = 0; i < sizeof(shaders) / sizeof(*shaders); i++) {
        void *sh = NULL;
        hr = (shaders[i].is_ps ? create_ps : create_vs)(device, shaders[i].dxbc, shaders[i].size, NULL, &sh);
        if (hr != 0 || !sh) {
            fprintf(stderr, "FAIL: Create%sShader(%s) hr=%#x\n",
                    shaders[i].is_ps ? "Pixel" : "Vertex", shaders[i].name, hr);
            return 1;
        }
        ReleaseFn rel = (ReleaseFn)((ComObj *)sh)->lpVtbl[2];
        rel(sh);
        printf("  Vulkan VkShaderModule PASS %-22s (%zu DXBC bytes)\n", shaders[i].name, shaders[i].size);
    }

    ((ReleaseFn)((ComObj *)ctx_imm)->lpVtbl[2])(ctx_imm);
    ((ReleaseFn)dev_com->lpVtbl[2])(device);
    ((ReleaseFn)((ComObj *)factory)->lpVtbl[2])(factory);

    printf("[4/4] Checking HLE runtime + DirectSound8 + AAudio mixer on device...\n");
    void (*fn_mem_init)(void) = (void (*)(void))dlsym(lib, "rt_mem_init");
    void (*fn_k32)(void) = (void (*)(void))dlsym(lib, "rt_kernel32_register");
    void (*fn_sync)(void) = (void (*)(void))dlsym(lib, "rt_sync_register");
    void (*fn_di)(void) = (void (*)(void))dlsym(lib, "rt_dinput_register");
    void (*fn_ucrt)(void) = (void (*)(void))dlsym(lib, "ogd_ucrt_register");
    void (*fn_w32)(void) = (void (*)(void))dlsym(lib, "ogd_win32_register");
    void (*fn_ds)(void) = (void (*)(void))dlsym(lib, "ogd_dsound_register");
    void (*fn_gfx)(void) = (void (*)(void))dlsym(lib, "oa_graphics_register");
    void (*fn_dc)(void) = (void (*)(void))dlsym(lib, "ogd_d3dcompile_register");
    RtThread *(*fn_main_th)(uint32_t) = (RtThread *(*)(uint32_t))dlsym(lib, "rt_thread_create_main");
    uint32_t (*fn_thunk)(const char *, const char *) =
        (uint32_t (*)(const char *, const char *))dlsym(lib, "rt_hle_thunk");
    uint32_t (*fn_call)(X86Ctx *, uint32_t, int, const uint32_t *) =
        (uint32_t (*)(X86Ctx *, uint32_t, int, const uint32_t *))dlsym(lib, "rt_call");
    uint32_t (*fn_alloc)(uint32_t, int) = (uint32_t (*)(uint32_t, int))dlsym(lib, "rt_heap_alloc");
    uintptr_t *p_mem_base = (uintptr_t *)dlsym(lib, "x86_mem_base");
    void (*fn_mix)(int16_t *, uint32_t) = (void (*)(int16_t *, uint32_t))dlsym(lib, "ogd_dsound_mix");

    assert(fn_mem_init && fn_k32 && fn_sync && fn_di && fn_ucrt && fn_w32 &&
           fn_ds && fn_gfx && fn_dc && fn_main_th && fn_thunk && fn_call &&
           fn_alloc && p_mem_base && fn_mix);

    fn_mem_init();
    fn_k32();
    fn_sync();
    fn_di();
    fn_ucrt();
    fn_w32();
    fn_ds();
    fn_gfx();
    fn_dc();

    RtThread *th = fn_main_th(256u * 1024u);
    X86Ctx *gctx = &th->ctx;
    uint32_t ppDS = fn_alloc(4, 1);
    uint32_t dsa[3] = {0u, ppDS, 0u};
    uint32_t ds_hr = fn_call(gctx, fn_thunk("dsound.dll", "#11"), 3, dsa);
    uint32_t ds = *(uint32_t *)(*p_mem_base + ppDS);
    assert(ds_hr == 0 && ds != 0);

    /* Create & Play a secondary PCM16 buffer (triggers host_audio_start(48000, ogd_dsound_mix) on Android). */
    uint32_t wfx = fn_alloc(20, 1);
    uint8_t *w = (uint8_t *)(*p_mem_base + wfx);
    w[0] = 1; w[2] = 2;
    *(uint32_t *)(w + 4) = 48000u;
    *(uint32_t *)(w + 8) = 48000u * 4u;
    w[12] = 4; w[14] = 16;
    uint32_t desc = fn_alloc(36, 1);
    uint32_t *d = (uint32_t *)(*p_mem_base + desc);
    d[0] = 36u; d[1] = 0x80u; d[2] = 4800u * 4u; d[4] = wfx;
    uint32_t ppBuf = fn_alloc(4, 1);
    uint32_t ds_vt = *(uint32_t *)(*p_mem_base + ds);
    uint32_t cb_args[4] = {ds, desc, ppBuf, 0u};
    assert(fn_call(gctx, *(uint32_t *)(*p_mem_base + ds_vt + 12u), 4, cb_args) == 0);
    uint32_t dsb = *(uint32_t *)(*p_mem_base + ppBuf);
    assert(dsb != 0);
    uint32_t dsb_vt = *(uint32_t *)(*p_mem_base + dsb);
    uint32_t play_args[4] = {dsb, 0u, 0u, 1u};
    assert(fn_call(gctx, *(uint32_t *)(*p_mem_base + dsb_vt + 48u), 4, play_args) == 0);

    int16_t mix_out[480 * 2];
    fn_mix(mix_out, 480);

    uint32_t stop_args[1] = {dsb};
    assert(fn_call(gctx, *(uint32_t *)(*p_mem_base + dsb_vt + 72u), 1, stop_args) == 0);
    printf("  HLE & DirectSound8 + AAudio PASS: DS8=%#x, DSB=%#x, mixed 480 frames\n", ds, dsb);

    dlclose(lib);
    printf("=== Open Grim Dawn Android Device Probe PASS ===\n");
    return 0;
}
