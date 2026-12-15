/*
 * Milestone 0.5: Isolated Direct3D11.dll ARM64 Smoke Test.
 *
 * Loads the rebased & statically lifted 32-bit Direct3D11.dll (0x12000000) and
 * executes it on ARM64 through:
 *   1. DllMain(DLL_PROCESS_ATTACH)
 *   2. CreateRenderDevice(gEngine, false)
 *   3. Direct3DDevice11::Initialize() -> D3D11CreateDevice, D3DCompile (x6), D3DReflect, CreateVS/CreatePS
 *   4. Direct3DDevice11::CreatePrimarySurface(EWindow*, RenderDeviceSettings*) -> CreateSwapChain, GetBuffer, CreateRTV
 *   5. Direct3DDevice11::PresentSurface(RenderSurface*) -> IDXGISwapChain::Present
 */
#include "rt.h"
#include "guest_layout.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const X86FnEntry x86_fns_direct3d11[];
extern const uint32_t x86_fns_direct3d11_count;

void rt_kernel32_register(void);
void rt_sync_register(void);
void ogd_ucrt_register(void);

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))
#define S_OK_ 0u
#define E_FAIL_ 0x80004005u
#define E_NOINTERFACE_ 0x80004002u
#define DXGI_ERROR_NOT_FOUND_ 0x887A0002u

/* -------------------------------------------------------------------------
 * Call counters & guest globals
 * ------------------------------------------------------------------------- */
static struct {
    int d3d11_create_device;
    int dxgi_create_factory1;
    int dxgi_enum_adapters;
    int dxgi_create_swapchain;
    int dxgi_make_window_assoc;
    int d3d_compile;
    int d3d_reflect;
    int dev_create_vs;
    int dev_create_ps;
    int dev_create_rtv;
    int dev_create_dsv;
    int dev_create_tex2d;
    int dev_create_buffer;
    int dev_create_blend;
    int dev_create_depth;
    int dev_create_raster;
    int dev_create_sampler;
    int dev_check_msaa;
    int dev_check_format;
    int sc_get_buffer;
    int sc_present;
    int ctx_clear_rtv;
    int ctx_clear_dsv;
} g_counts;

static uint32_t g_guest_engine_obj;
static uint32_t g_guest_engine_ptr_var;
static uint32_t g_guest_log_release_var;
static uint32_t g_guest_no_name_var;

/* Override weak rt_stub_for from rt_host_posix.c to provide Engine.dll data imports. */
int rt_stub_for(const char *dll, const char *name, HleFn *fn, uint8_t *nargs, int *is_data)
{
    (void)fn;
    (void)nargs;
    if (!strcasecmp(dll, "engine.dll")) {
        if (!strcmp(name, "?gEngine@GAME@@3PAVEngine@1@A") ||
            !strcmp(name, "?gLogRelease@GAME@@3IA") ||
            !strcmp(name, "?noName@Name@GAME@@2V12@B")) {
            *is_data = 1;
            return 1;
        }
    }
    return 0;
}

static void patch_engine_data_iat(RtModule *m)
{
    uint32_t pe = ld32(m->base + 0x3C);
    uint32_t irva = ld32(m->base + pe + 24 + 104);
    for (uint32_t d = m->base + irva; ld32(d + 12); d += 20) {
        const char *dll = rt_str(m->base + ld32(d + 12));
        if (strcasecmp(dll, "engine.dll") != 0) continue;
        uint32_t lookup = ld32(d) ? ld32(d) : ld32(d + 16);
        uint32_t iat = ld32(d + 16);
        for (uint32_t i = 0;; i++) {
            uint32_t ent = ld32(m->base + lookup + 4 * i);
            if (!ent) break;
            if (ent & 0x80000000u) continue;
            const char *name = rt_str(m->base + ent + 2);
            if (!strcmp(name, "?gEngine@GAME@@3PAVEngine@1@A")) {
                st32(m->base + iat + 4 * i, g_guest_engine_ptr_var);
            } else if (!strcmp(name, "?gLogRelease@GAME@@3IA")) {
                st32(m->base + iat + 4 * i, g_guest_log_release_var);
            } else if (!strcmp(name, "?noName@Name@GAME@@2V12@B")) {
                st32(m->base + iat + 4 * i, g_guest_no_name_var);
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * Guest COM Helper
 * ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    HleFn fn;
    uint8_t nargs;
} ComSlot;

static uint32_t build_com_vtable(const char *tag, const ComSlot *slots, uint32_t nslots)
{
    HleDef *defs = calloc(nslots, sizeof(*defs));
    char (*names)[80] = calloc(nslots, 80);
    for (uint32_t i = 0; i < nslots; i++) {
        snprintf(names[i], 80, "%s.%s", tag, slots[i].name ? slots[i].name : "stub");
        defs[i].dll = "ogd-smoke-com";
        defs[i].name = names[i];
        defs[i].fn = slots[i].fn;
        defs[i].nargs = slots[i].nargs;
    }
    rt_hle_register(defs, nslots);
    uint32_t vt = rt_heap_alloc(4 * nslots, 1);
    for (uint32_t i = 0; i < nslots; i++)
        st32(vt + 4 * i, rt_hle_thunk("ogd-smoke-com", names[i]));
    return vt;
}

static uint32_t make_com_obj(uint32_t vt, uint32_t tag, uint32_t extra0, uint32_t extra1)
{
    uint32_t o = rt_heap_alloc(20, 1);
    st32(o + 0, vt);
    st32(o + 4, 1);     /* refcount */
    st32(o + 8, tag);   /* object kind */
    st32(o + 12, extra0);
    st32(o + 16, extra1);
    return o;
}

static uint32_t vt_dxgi_factory, vt_dxgi_adapter, vt_dxgi_output, vt_dxgi_device, vt_dxgi_swapchain;
static uint32_t vt_d3d_device, vt_d3d_context, vt_d3d_resource, vt_d3d_blob, vt_d3d_reflect, vt_d3d_cb_reflect;

static void com_addref(X86Ctx *ctx)
{
    uint32_t o = A(0);
    uint32_t r = o ? ld32(o + 4) + 1 : 1;
    if (o) st32(o + 4, r);
    RET(r);
}

static void com_release(X86Ctx *ctx)
{
    uint32_t o = A(0);
    uint32_t r = o && ld32(o + 4) > 0 ? ld32(o + 4) - 1 : 0;
    if (o) st32(o + 4, r);
    RET(r);
}

static void com_ok(X86Ctx *ctx) { RET(S_OK_); }
static void com_void(X86Ctx *ctx) { (void)ctx; }
static void com_get_private(X86Ctx *ctx) { if (A(2)) st32(A(2), 0); RET(DXGI_ERROR_NOT_FOUND_); }

static void com_qi(X86Ctx *ctx)
{
    uint32_t self_obj = A(0), iid = A(1), out = A(2);
    if (!out) { RET(E_FAIL_); return; }
    uint32_t d1 = iid ? ld32(iid) : 0;
    /* IDXGIDevice: 54ec77fa, IDXGIDevice1: 77db970f */
    if (d1 == 0x54ec77fau || d1 == 0x77db970fu) {
        st32(out, make_com_obj(vt_dxgi_device, 1, 0, 0));
        RET(S_OK_);
        return;
    }
    /* Default: return self with AddRef */
    if (self_obj) st32(self_obj + 4, ld32(self_obj + 4) + 1);
    st32(out, self_obj);
    RET(S_OK_);
}

/* ---- DXGI ---- */
static void dxgi_get_parent(X86Ctx *ctx)
{
    uint32_t iid = A(1), out = A(2);
    uint32_t d1 = iid ? ld32(iid) : 0;
    /* IDXGIAdapter / IDXGIAdapter1: 2411e7e1 / 29038f61 */
    if (d1 == 0x2411e7e1u || d1 == 0x29038f61u) {
        st32(out, make_com_obj(vt_dxgi_adapter, 2, 0, 0));
    } else {
        st32(out, make_com_obj(vt_dxgi_factory, 3, 0, 0));
    }
    RET(S_OK_);
}

static void dxgi_dev_get_adapter(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), make_com_obj(vt_dxgi_adapter, 2, 0, 0));
    RET(S_OK_);
}

static void dxgi_enum_adapters(X86Ctx *ctx)
{
    g_counts.dxgi_enum_adapters++;
    if (A(1) == 0) {
        st32(A(2), make_com_obj(vt_dxgi_adapter, 2, 0, 0));
        RET(S_OK_);
        return;
    }
    if (A(2)) st32(A(2), 0);
    RET(DXGI_ERROR_NOT_FOUND_);
}

static void dxgi_enum_outputs(X86Ctx *ctx)
{
    if (A(1) == 0) {
        st32(A(2), make_com_obj(vt_dxgi_output, 4, 0, 0));
        RET(S_OK_);
        return;
    }
    if (A(2)) st32(A(2), 0);
    RET(DXGI_ERROR_NOT_FOUND_);
}

static void dxgi_adapter_get_desc(X86Ctx *ctx)
{
    uint32_t p = A(1);
    if (p) {
        memset(rt_ptr(p), 0, 292);
        const char *name = "Open Grim Dawn Vulkan Adapter";
        for (size_t i = 0; name[i]; i++) st16(p + (uint32_t)(2 * i), (uint16_t)name[i]);
        st32(p + 256, 0x5143u);
        st32(p + 260, 0x0001u);
        st32(p + 272, 2u << 30); /* 2 GB dedicated VRAM */
    }
    RET(S_OK_);
}

static void dxgi_adapter_get_desc1(X86Ctx *ctx)
{
    dxgi_adapter_get_desc(ctx);
    if (A(1)) st32(A(1) + 292, 0); /* Flags */
    RET(S_OK_);
}

static void dxgi_output_get_desc(X86Ctx *ctx)
{
    uint32_t p = A(1);
    if (p) {
        memset(rt_ptr(p), 0, 92);
        const char *name = "\\\\.\\DISPLAY1";
        for (size_t i = 0; name[i]; i++) st16(p + (uint32_t)(2 * i), (uint16_t)name[i]);
        st32(p + 64, 0); st32(p + 68, 0);
        st32(p + 72, 1280); st32(p + 76, 720);
        st32(p + 80, 1); /* AttachedToDesktop */
    }
    RET(S_OK_);
}

static void dxgi_output_modes(X86Ctx *ctx)
{
    uint32_t pnum = A(3), pdesc = A(4);
    if (!pdesc) {
        if (pnum) st32(pnum, 1);
        RET(S_OK_);
        return;
    }
    uint32_t n = pnum ? ld32(pnum) : 0;
    if (n >= 1) {
        memset(rt_ptr(pdesc), 0, 28);
        st32(pdesc + 0, 1280);
        st32(pdesc + 4, 720);
        st32(pdesc + 8, 60000);
        st32(pdesc + 12, 1000);
        st32(pdesc + 16, 87); /* DXGI_FORMAT_B8G8R8A8_UNORM */
    }
    if (pnum) st32(pnum, 1);
    RET(S_OK_);
}

static void dxgi_make_window_assoc(X86Ctx *ctx)
{
    g_counts.dxgi_make_window_assoc++;
    RET(S_OK_);
}

static void dxgi_create_swapchain(X86Ctx *ctx)
{
    uint32_t desc = A(2), out = A(3);
    g_counts.dxgi_create_swapchain++;
    if (desc) {
        rt_log("  [DXGI] CreateSwapChain %ux%u fmt=%u samples=%u buffers=%u hwnd=%#x windowed=%u",
               ld32(desc + 0), ld32(desc + 4), ld32(desc + 16), ld32(desc + 28),
               ld32(desc + 40), ld32(desc + 44), ld32(desc + 48));
    }
    if (out) st32(out, make_com_obj(vt_dxgi_swapchain, 5, ld32(desc + 0), ld32(desc + 4)));
    RET(S_OK_);
}

static void sc_get_buffer(X86Ctx *ctx)
{
    g_counts.sc_get_buffer++;
    if (A(3)) st32(A(3), make_com_obj(vt_d3d_resource, 10, 0, 0));
    RET(S_OK_);
}

static void sc_present(X86Ctx *ctx)
{
    g_counts.sc_present++;
    rt_log("  [DXGI] IDXGISwapChain::Present(sync=%u, flags=%#x) [call #%d]", A(1), A(2), g_counts.sc_present);
    RET(S_OK_);
}

static void sc_get_containing_output(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), make_com_obj(vt_dxgi_output, 4, 0, 0));
    RET(S_OK_);
}

static void sc_get_desc(X86Ctx *ctx)
{
    uint32_t sc = A(0), d = A(1);
    if (d) {
        memset(rt_ptr(d), 0, 60);
        st32(d + 0, ld32(sc + 12));
        st32(d + 4, ld32(sc + 16));
        st32(d + 16, 87);
        st32(d + 28, 1);
        st32(d + 36, 0x30);
        st32(d + 40, 2);
        st32(d + 48, 1);
    }
    RET(S_OK_);
}

/* ---- ID3D11Device & ID3D11DeviceContext ---- */
static void dev_create_buffer(X86Ctx *ctx) { g_counts.dev_create_buffer++; if (A(3)) st32(A(3), make_com_obj(vt_d3d_resource, 11, 0, 0)); RET(S_OK_); }
static void dev_create_tex2d(X86Ctx *ctx) {
    uint32_t d = A(1);
    g_counts.dev_create_tex2d++;
    if (d) rt_log("  [D3D11] CreateTexture2D %ux%u fmt=%u bind=%#x", ld32(d), ld32(d + 4), ld32(d + 16), ld32(d + 32));
    if (A(3)) st32(A(3), make_com_obj(vt_d3d_resource, 12, d ? ld32(d) : 0, d ? ld32(d + 4) : 0));
    RET(S_OK_);
}
static void dev_create_srv(X86Ctx *ctx) { if (A(3)) st32(A(3), make_com_obj(vt_d3d_resource, 13, 0, 0)); RET(S_OK_); }
static void dev_create_rtv(X86Ctx *ctx) { g_counts.dev_create_rtv++; if (A(3)) st32(A(3), make_com_obj(vt_d3d_resource, 14, 0, 0)); RET(S_OK_); }
static void dev_create_dsv(X86Ctx *ctx) { g_counts.dev_create_dsv++; if (A(3)) st32(A(3), make_com_obj(vt_d3d_resource, 15, 0, 0)); RET(S_OK_); }
static void dev_create_layout(X86Ctx *ctx) { if (A(5)) st32(A(5), make_com_obj(vt_d3d_resource, 16, 0, 0)); RET(S_OK_); }
static void dev_create_vs(X86Ctx *ctx) { g_counts.dev_create_vs++; if (A(4)) st32(A(4), make_com_obj(vt_d3d_resource, 17, 0, 0)); RET(S_OK_); }
static void dev_create_ps(X86Ctx *ctx) { g_counts.dev_create_ps++; if (A(4)) st32(A(4), make_com_obj(vt_d3d_resource, 18, 0, 0)); RET(S_OK_); }
static void dev_create_blend(X86Ctx *ctx) { g_counts.dev_create_blend++; if (A(2)) st32(A(2), make_com_obj(vt_d3d_resource, 19, 0, 0)); RET(S_OK_); }
static void dev_create_depth(X86Ctx *ctx) { g_counts.dev_create_depth++; if (A(2)) st32(A(2), make_com_obj(vt_d3d_resource, 20, 0, 0)); RET(S_OK_); }
static void dev_create_raster(X86Ctx *ctx) { g_counts.dev_create_raster++; if (A(2)) st32(A(2), make_com_obj(vt_d3d_resource, 21, 0, 0)); RET(S_OK_); }
static void dev_create_sampler(X86Ctx *ctx) { g_counts.dev_create_sampler++; if (A(2)) st32(A(2), make_com_obj(vt_d3d_resource, 22, 0, 0)); RET(S_OK_); }
static void dev_check_format(X86Ctx *ctx) { g_counts.dev_check_format++; if (A(2)) st32(A(2), 0x000FFFFFu); RET(S_OK_); }
static void dev_check_msaa(X86Ctx *ctx) { g_counts.dev_check_msaa++; if (A(3)) st32(A(3), A(2) == 1 ? 1u : 0u); RET(S_OK_); }
static void dev_get_feature_level(X86Ctx *ctx) { (void)ctx; RET(0xB000u); }
static void dev_get_immediate_ctx(X86Ctx *ctx) { if (A(1)) st32(A(1), make_com_obj(vt_d3d_context, 30, 0, 0)); }

static void res_get_desc(X86Ctx *ctx)
{
    uint32_t obj = A(0), out = A(1);
    if (out) {
        memset(rt_ptr(out), 0, 44);
        st32(out + 0, ld32(obj + 12) ? ld32(obj + 12) : 1280);
        st32(out + 4, ld32(obj + 16) ? ld32(obj + 16) : 720);
        st32(out + 8, 1);
        st32(out + 12, 1);
        st32(out + 16, 87);
        st32(out + 20, 1);
    }
}

static void ctx_map(X86Ctx *ctx)
{
    uint32_t mapped = A(5);
    if (mapped) {
        st32(mapped + 0, rt_heap_alloc(4096, 1));
        st32(mapped + 4, 4096);
        st32(mapped + 8, 4096);
    }
    RET(S_OK_);
}

static void ctx_clear_rtv(X86Ctx *ctx)
{
    g_counts.ctx_clear_rtv++;
    (void)ctx;
}

static void ctx_clear_dsv(X86Ctx *ctx)
{
    g_counts.ctx_clear_dsv++;
    (void)ctx;
}

/* ---- ID3DBlob & ID3D11ShaderReflection ---- */
static void blob_get_ptr(X86Ctx *ctx) { RET(ld32(A(0) + 12)); }
static void blob_get_size(X86Ctx *ctx) { RET(ld32(A(0) + 16)); }

static void sref_get_desc(X86Ctx *ctx)
{
    uint32_t out = A(1);
    if (out) memset(rt_ptr(out), 0, 152);
    RET(S_OK_);
}

static void sref_get_cb_idx(X86Ctx *ctx) { (void)ctx; RET(make_com_obj(vt_d3d_cb_reflect, 41, 0, 0)); }
static void sref_get_res_desc(X86Ctx *ctx) { (void)ctx; RET(E_FAIL_); }
static void sref_get_res_by_name(X86Ctx *ctx) { (void)ctx; RET(E_FAIL_); }
static void sref_get_param_desc(X86Ctx *ctx) { (void)ctx; RET(E_FAIL_); }

static void cbref_get_desc(X86Ctx *ctx)
{
    uint32_t out = A(1);
    if (out) memset(rt_ptr(out), 0, 20);
    RET(S_OK_);
}

/* ---- Top-level D3D11 / DXGI / D3DCompiler HLEs ---- */
static void hle_CreateDXGIFactory1(X86Ctx *ctx)
{
    g_counts.dxgi_create_factory1++;
    if (A(1)) st32(A(1), make_com_obj(vt_dxgi_factory, 3, 0, 0));
    RET(S_OK_);
}

static void hle_D3D11CreateDevice(X86Ctx *ctx)
{
    uint32_t adapter = A(0), driver = A(1), flags = A(3);
    uint32_t p_dev = A(7), p_lvl = A(8), p_ctx = A(9);
    g_counts.d3d11_create_device++;
    rt_log("  [D3D11] D3D11CreateDevice(adapter=%#x, driver=%u, flags=%#x, out_dev=%#x, out_ctx=%#x)",
           adapter, driver, flags, p_dev, p_ctx);
    if (p_dev) st32(p_dev, make_com_obj(vt_d3d_device, 29, 0, 0));
    if (p_lvl) st32(p_lvl, 0xB000u);
    if (p_ctx) st32(p_ctx, make_com_obj(vt_d3d_context, 30, 0, 0));
    RET(S_OK_);
}

static void hle_D3DCompile(X86Ctx *ctx)
{
    uint32_t src = A(0), sz = A(1), entry = A(5), target = A(6), fl1 = A(7), pp_code = A(9), pp_err = A(10);
    g_counts.d3d_compile++;
    rt_log("  [D3DCompiler] D3DCompile(#%d: entry=%s target=%s flags=%#x bytes=%u)",
           g_counts.d3d_compile, entry ? rt_str(entry) : "?", target ? rt_str(target) : "?", fl1, sz);
    (void)src;
    if (pp_err) st32(pp_err, 0);
    if (pp_code) {
        uint32_t buf = rt_heap_alloc(32, 1);
        memcpy(rt_ptr(buf), "DXBC", 4);
        st32(buf + 24, 32);
        st32(pp_code, make_com_obj(vt_d3d_blob, 40, buf, 32));
    }
    RET(S_OK_);
}

static void hle_D3DReflect(X86Ctx *ctx)
{
    uint32_t pp_ref = A(3);
    g_counts.d3d_reflect++;
    if (pp_ref) st32(pp_ref, make_com_obj(vt_d3d_reflect, 41, 0, 0));
    RET(S_OK_);
}

/* -------------------------------------------------------------------------
 * Engine.dll & USER32/GDI32 Smoke Stubs
 * ------------------------------------------------------------------------- */
static void eng_ret_this(X86Ctx *ctx) { RET(ctx->ecx); }
static void eng_noop(X86Ctx *ctx) { (void)ctx; }
static void eng_ret_one(X86Ctx *ctx) { RET(1); }
static void eng_get_time(X86Ctx *ctx) { RET((uint32_t)(host_ticks_ns() / 1000000ull)); }

static void eng_viewport_init(X86Ctx *ctx)
{
    uint32_t t = ctx->ecx;
    if (t) {
        st32(t + 0, A(0));
        st32(t + 4, A(1));
        st32(t + 8, A(2));
        st32(t + 12, A(3));
    }
    RET(t);
}

static uint32_t fnv1a_32(const char *s)
{
    uint32_t h = 2166136261u;
    for (; s && *s; s++) {
        h ^= (uint8_t)*s;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static void eng_name_create(X86Ctx *ctx)
{
    uint32_t sret = A(0), str_ptr = A(1);
    const char *s = str_ptr ? rt_str(str_ptr) : "";
    if (sret) st32(sret, fnv1a_32(s));
    RET(sret);
}

static void win_ret_one(X86Ctx *ctx) { RET(1); }
static void win_ret_handle(X86Ctx *ctx) { RET(0x00010010u); }
static void win_get_hwnd(X86Ctx *ctx) { (void)ctx; RET(0x00010010u); }

static const HleDef smoke_defs[] = {
    {"d3d11.dll", "D3D11CreateDevice", hle_D3D11CreateDevice, 10},
    {"dxgi.dll", "CreateDXGIFactory1", hle_CreateDXGIFactory1, 2},
    {"d3dcompiler_43.dll", "D3DCompile", hle_D3DCompile, 11},
    {"d3dcompiler_43.dll", "D3DReflect", hle_D3DReflect, 4},

    /* USER32 / GDI32 imports of Direct3D11.dll */
    {"user32.dll", "CreateIconIndirect", win_ret_handle, 1},
    {"user32.dll", "GetDC", win_ret_handle, 1},
    {"user32.dll", "SetWindowPos", win_ret_one, 7},
    {"user32.dll", "GetDesktopWindow", win_ret_handle, 0},
    {"user32.dll", "DestroyIcon", win_ret_one, 1},
    {"user32.dll", "ShowCursor", win_ret_one, 1},
    {"user32.dll", "SetCursor", win_ret_handle, 1},
    {"gdi32.dll", "CreateCompatibleBitmap", win_ret_handle, 3},
    {"gdi32.dll", "SetDeviceGammaRamp", win_ret_one, 2},
    {"gdi32.dll", "SetDIBits", win_ret_one, 7},
    {"gdi32.dll", "CreateBitmap", win_ret_handle, 5},

    /* Engine.dll imports of Direct3D11.dll */
    {"engine.dll", "??0RenderVertexDeclaration@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderVertexDeclaration@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderVertexShader@GAME@@QAE@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z", eng_ret_this, 1},
    {"engine.dll", "??1RenderVertexShader@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderPixelShader@GAME@@QAE@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z", eng_ret_this, 1},
    {"engine.dll", "??1RenderPixelShader@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderVertexBuffer@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderVertexBuffer@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderDynamicVertexBuffer@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderDynamicVertexBuffer@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderIndexBuffer@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderIndexBuffer@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderDynamicIndexBuffer@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderDynamicIndexBuffer@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderTexture@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderTexture@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderSurface@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderSurface@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderPass@GAME@@QAE@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z", eng_ret_this, 1},
    {"engine.dll", "??1RenderPass@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0RenderDevice@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1RenderDevice@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "??0WindowEventHandler@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??0CriticalSection@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??1CriticalSection@GAME@@UAE@XZ", eng_noop, 0},
    {"engine.dll", "?Enter@CriticalSection@GAME@@QAEXPBD@Z", eng_noop, 1},
    {"engine.dll", "?Exit@CriticalSection@GAME@@QAEXXZ", eng_noop, 0},
    {"engine.dll", "??0Viewport@GAME@@QAE@XZ", eng_ret_this, 0},
    {"engine.dll", "??0Viewport@GAME@@QAE@HHHH@Z", eng_viewport_init, 4},
    {"engine.dll", "?Create@Name@GAME@@SA?AV12@PBD@Z", eng_name_create, 0},
    {"engine.dll", "?GetMachineTime@GAME@@YAHXZ", eng_get_time, 0},
    {"engine.dll", "?CreateLogCategory@Engine@GAME@@QAEIPBD@Z", eng_ret_one, 1},
    {"engine.dll", "?AllowAlphaToCoverage@Engine@GAME@@QAE_NXZ", eng_ret_one, 0},
    {"engine.dll", "?PostDeviceReset@Engine@GAME@@QAEXXZ", eng_noop, 0},
    {"engine.dll", "?PreDeviceReset@Engine@GAME@@QAEXXZ", eng_noop, 0},
    {"engine.dll", "?GetFrameCount@Engine@GAME@@QBEIXZ", eng_ret_one, 0},
    {"engine.dll", "?DeviceLost@RenderDevice@GAME@@UAE_NXZ", eng_noop, 0},
    {"engine.dll", "?Resume@RenderDevice@GAME@@UAEXXZ", eng_noop, 0},
    {"engine.dll", "?Suspend@RenderDevice@GAME@@UAEXXZ", eng_noop, 0},
    {"engine.dll", "?OnRestore@WindowEventHandler@GAME@@UAEXXZ", eng_noop, 0},
    {"engine.dll", "?OnMinimize@WindowEventHandler@GAME@@UAEXXZ", eng_noop, 0},
    {"engine.dll", "?OnToggleFullscreen@WindowEventHandler@GAME@@UAEXXZ", eng_noop, 0},
};

static void init_com_vtables(void)
{
    static const ComSlot factory_slots[13] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [6] = {"GetParent", dxgi_get_parent, 3}, [7] = {"EnumAdapters", dxgi_enum_adapters, 3},
        [8] = {"MakeWindowAssociation", dxgi_make_window_assoc, 3}, [9] = {"GetWindowAssociation", com_ok, 2},
        [10] = {"CreateSwapChain", dxgi_create_swapchain, 4}, [12] = {"EnumAdapters1", dxgi_enum_adapters, 3},
    };
    static const ComSlot adapter_slots[11] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [6] = {"GetParent", dxgi_get_parent, 3}, [7] = {"EnumOutputs", dxgi_enum_outputs, 3},
        [8] = {"GetDesc", dxgi_adapter_get_desc, 2}, [10] = {"GetDesc1", dxgi_adapter_get_desc1, 2},
    };
    static const ComSlot output_slots[19] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [6] = {"GetParent", dxgi_get_parent, 3}, [7] = {"GetDesc", dxgi_output_get_desc, 2},
        [8] = {"GetDisplayModeList", dxgi_output_modes, 5},
    };
    static const ComSlot dxgidev_slots[12] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [6] = {"GetParent", dxgi_get_parent, 3}, [7] = {"GetAdapter", dxgi_dev_get_adapter, 2},
    };
    static const ComSlot swapchain_slots[18] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [6] = {"GetParent", dxgi_get_parent, 3}, [8] = {"Present", sc_present, 3},
        [9] = {"GetBuffer", sc_get_buffer, 4}, [10] = {"SetFullscreenState", com_ok, 3},
        [12] = {"GetDesc", sc_get_desc, 2}, [13] = {"ResizeBuffers", com_ok, 6},
        [15] = {"GetContainingOutput", sc_get_containing_output, 2},
    };
    static const ComSlot dev_slots[43] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [3] = {"CreateBuffer", dev_create_buffer, 4}, [5] = {"CreateTexture2D", dev_create_tex2d, 4},
        [7] = {"CreateShaderResourceView", dev_create_srv, 4}, [9] = {"CreateRenderTargetView", dev_create_rtv, 4},
        [10] = {"CreateDepthStencilView", dev_create_dsv, 4}, [11] = {"CreateInputLayout", dev_create_layout, 6},
        [12] = {"CreateVertexShader", dev_create_vs, 5}, [15] = {"CreatePixelShader", dev_create_ps, 5},
        [20] = {"CreateBlendState", dev_create_blend, 3}, [21] = {"CreateDepthStencilState", dev_create_depth, 3},
        [22] = {"CreateRasterizerState", dev_create_raster, 3}, [23] = {"CreateSamplerState", dev_create_sampler, 3},
        [29] = {"CheckFormatSupport", dev_check_format, 3}, [30] = {"CheckMultisampleQualityLevels", dev_check_msaa, 4},
        [34] = {"GetPrivateData", com_get_private, 4}, [35] = {"SetPrivateData", com_ok, 4},
        [37] = {"GetFeatureLevel", dev_get_feature_level, 1}, [40] = {"GetImmediateContext", dev_get_immediate_ctx, 2},
    };
    static const ComSlot ctx_slots[115] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [7] = {"VSSetConstantBuffers", com_void, 4}, [8] = {"PSSetShaderResources", com_void, 4},
        [9] = {"PSSetShader", com_void, 4}, [10] = {"PSSetSamplers", com_void, 4},
        [11] = {"VSSetShader", com_void, 4}, [12] = {"DrawIndexed", com_void, 4},
        [14] = {"Map", ctx_map, 6}, [15] = {"Unmap", com_void, 3},
        [16] = {"PSSetConstantBuffers", com_void, 4}, [17] = {"IASetInputLayout", com_void, 2},
        [18] = {"IASetVertexBuffers", com_void, 6}, [19] = {"IASetIndexBuffer", com_void, 4},
        [24] = {"IASetPrimitiveTopology", com_void, 2}, [33] = {"OMSetRenderTargets", com_void, 4},
        [35] = {"OMSetBlendState", com_void, 4}, [36] = {"OMSetDepthStencilState", com_void, 3},
        [43] = {"RSSetState", com_void, 2}, [44] = {"RSSetViewports", com_void, 3},
        [45] = {"RSSetScissorRects", com_void, 3}, [46] = {"CopySubresourceRegion", com_void, 9},
        [47] = {"CopyResource", com_void, 3}, [48] = {"UpdateSubresource", com_void, 7},
        [50] = {"ClearRenderTargetView", ctx_clear_rtv, 3}, [53] = {"ClearDepthStencilView", ctx_clear_dsv, 5},
        [54] = {"GenerateMips", com_void, 2}, [57] = {"ResolveSubresource", com_void, 6},
        [110] = {"ClearState", com_void, 1}, [111] = {"Flush", com_void, 1},
    };
    static const ComSlot res_slots[12] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [10] = {"GetDesc", res_get_desc, 2},
    };
    static const ComSlot blob_slots[5] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [3] = {"GetBufferPointer", blob_get_ptr, 1}, [4] = {"GetBufferSize", blob_get_size, 1},
    };
    static const ComSlot sref_slots[12] = {
        [0] = {"QI", com_qi, 3}, [1] = {"AddRef", com_addref, 1}, [2] = {"Release", com_release, 1},
        [3] = {"GetDesc", sref_get_desc, 2}, [4] = {"GetConstantBufferByIndex", sref_get_cb_idx, 2},
        [6] = {"GetResourceBindingDesc", sref_get_res_desc, 3}, [8] = {"GetOutputParameterDesc", sref_get_param_desc, 3},
        [11] = {"GetResourceBindingDescByName", sref_get_res_by_name, 3},
    };
    static const ComSlot cbref_slots[4] = {
        [0] = {"GetDesc", cbref_get_desc, 2},
    };

    vt_dxgi_factory   = build_com_vtable("IDXGIFactory1", factory_slots, 13);
    vt_dxgi_adapter   = build_com_vtable("IDXGIAdapter1", adapter_slots, 11);
    vt_dxgi_output    = build_com_vtable("IDXGIOutput", output_slots, 19);
    vt_dxgi_device    = build_com_vtable("IDXGIDevice1", dxgidev_slots, 12);
    vt_dxgi_swapchain = build_com_vtable("IDXGISwapChain", swapchain_slots, 18);
    vt_d3d_device     = build_com_vtable("ID3D11Device", dev_slots, 43);
    vt_d3d_context    = build_com_vtable("ID3D11DeviceContext", ctx_slots, 115);
    vt_d3d_resource   = build_com_vtable("ID3D11Resource", res_slots, 12);
    vt_d3d_blob       = build_com_vtable("ID3DBlob", blob_slots, 5);
    vt_d3d_reflect    = build_com_vtable("ID3D11ShaderReflection", sref_slots, 12);
    vt_d3d_cb_reflect = build_com_vtable("ID3D11ShaderReflectionCB", cbref_slots, 4);
}

static uint32_t build_fake_engine(void)
{
    static const ComSlot eng_slots[16] = {
        [0] = {"slot0", eng_noop, 0}, [1] = {"slot1", eng_noop, 0},
        [2] = {"Log2", eng_noop, 0},  [3] = {"Log3", eng_noop, 0},
        [4] = {"slot4", eng_noop, 0}, [5] = {"slot5", eng_noop, 0},
        [6] = {"slot6", eng_noop, 0}, [7] = {"slot7", eng_noop, 0},
    };
    uint32_t vt = build_com_vtable("Engine", eng_slots, 16);
    uint32_t obj = rt_heap_alloc(512, 1);
    st32(obj + 0, vt);
    return obj;
}

static uint32_t build_fake_ewindow(void)
{
    static const ComSlot win_slots[28] = {
        [0] = {"dtor", eng_noop, 1},
        [1] = {"Initialize", win_ret_one, 1},
        [2] = {"ProcessMessages", win_ret_one, 0},
        [3] = {"RegisterEventHandler", eng_noop, 1},
        [4] = {"UnregisterEventHandler", eng_noop, 1},
        [24] = {"GetHWND", win_get_hwnd, 0},
    };
    uint32_t vt = build_com_vtable("EWindow", win_slots, 28);
    uint32_t obj = rt_heap_alloc(128, 1);
    st32(obj + 0, vt);
    return obj;
}

int main(void)
{
    setenv("ME_PC_LOG_PATH", "build/d3d11_smoke.log", 1);
    setenv("ME_PC_LOG_MISSING", "1", 1);

    rt_mem_init();
    host_install_fault_handler();
    RtThread *main_t = rt_thread_create_main(4u << 20);
    X86Ctx *ctx = &main_t->ctx;

    rt_kernel32_register();
    rt_sync_register();
    ogd_ucrt_register();
    rt_hle_register(smoke_defs, sizeof(smoke_defs) / sizeof(*smoke_defs));
    init_com_vtables();

    g_guest_engine_obj = build_fake_engine();
    g_guest_engine_ptr_var = rt_heap_alloc(4, 1);
    st32(g_guest_engine_ptr_var, g_guest_engine_obj);
    g_guest_log_release_var = rt_heap_alloc(4, 1);
    st32(g_guest_log_release_var, 0);
    g_guest_no_name_var = rt_heap_alloc(4, 1);
    st32(g_guest_no_name_var, 0);

    RtModule *d3d = rt_load_module("build/rebased/Direct3D11.dll", "direct3d11.dll",
                                   x86_fns_direct3d11, x86_fns_direct3d11_count);
    rt_resolve_imports(d3d);
    patch_engine_data_iat(d3d);

    printf("[1/5] Running Direct3D11.dll DllMain...\n");
    rt_module_init(d3d, ctx);

    uint32_t fn_create = rt_export(d3d, "CreateRenderDevice");
    uint32_t fn_init = rt_export(d3d, OGD_SYM_D3D11_INITIALIZE);
    uint32_t fn_create_surf = rt_export(d3d, OGD_SYM_D3D11_CREATE_PRIMARY_SURFACE);
    uint32_t fn_present = rt_export(d3d, OGD_SYM_D3D11_PRESENT_SURFACE);
    if (!fn_create || !fn_init || !fn_create_surf || !fn_present) {
        fprintf(stderr, "FAIL: missing expected export (create=%#x init=%#x surf=%#x present=%#x)\n",
                fn_create, fn_init, fn_create_surf, fn_present);
        return 1;
    }

    printf("[2/5] Calling CreateRenderDevice(%#x, 0)...\n", g_guest_engine_obj);
    uint32_t create_args[2] = {g_guest_engine_obj, 0};
    uint32_t dev = rt_call(ctx, fn_create, 2, create_args);
    ctx->esp += 8; /* CreateRenderDevice is cdecl */
    if (!dev) {
        fprintf(stderr, "FAIL: CreateRenderDevice returned NULL\n");
        return 1;
    }
    printf("  -> Direct3DDevice11* = %#x\n", dev);

    printf("[3/5] Calling Direct3DDevice11::Initialize()...\n");
    ctx->ecx = dev;
    uint32_t init_ok = rt_call(ctx, fn_init, 0, NULL) & 0xFFu;
    if (!init_ok) {
        fprintf(stderr, "FAIL: Direct3DDevice11::Initialize returned false\n");
        return 1;
    }
    printf("  -> Initialize() = true (D3D11Device=%#x, Context=%#x)\n",
           ld32(dev + D3D11_DEV_DEVICE), ld32(dev + D3D11_DEV_IMMEDIATE_CONTEXT));

    printf("[4/5] Calling Direct3DDevice11::CreatePrimarySurface()...\n");
    uint32_t ewindow = build_fake_ewindow();
    uint32_t settings = rt_heap_alloc(64, 1);
    st32(settings + RENDER_SETTINGS_WIDTH, 1280);
    st32(settings + RENDER_SETTINGS_HEIGHT, 720);
    st32(settings + RENDER_SETTINGS_FLAGS, 0);
    st32(settings + RENDER_SETTINGS_SAMPLE_COUNT, 1);
    st32(settings + RENDER_SETTINGS_REFRESH_NUM, 60);
    st32(settings + RENDER_SETTINGS_REFRESH_DEN, 1);

    uint32_t surf_args[2] = {ewindow, settings};
    ctx->ecx = dev;
    uint32_t surface = rt_call(ctx, fn_create_surf, 2, surf_args);
    if (!surface) {
        fprintf(stderr, "FAIL: CreatePrimarySurface returned NULL\n");
        return 1;
    }
    printf("  -> RenderSurface* = %#x (SwapChain=%#x)\n",
           surface, ld32(dev + D3D11_DEV_PRIMARY_SWAPCHAIN));

    printf("[5/5] Calling Direct3DDevice11::PresentSurface(%#x)...\n", surface);
    uint32_t pres_args[1] = {surface};
    ctx->ecx = dev;
    rt_call(ctx, fn_present, 1, pres_args);

    printf("\n=== Direct3D11.dll ARM64 Smoke Test PASS ===\n");
    printf("  D3D11CreateDevice calls : %d\n", g_counts.d3d11_create_device);
    printf("  CreateDXGIFactory1 calls: %d\n", g_counts.dxgi_create_factory1);
    printf("  CreateSwapChain calls   : %d\n", g_counts.dxgi_create_swapchain);
    printf("  D3DCompile calls        : %d\n", g_counts.d3d_compile);
    printf("  D3DReflect calls        : %d\n", g_counts.d3d_reflect);
    printf("  CreateVertexShader      : %d\n", g_counts.dev_create_vs);
    printf("  CreatePixelShader       : %d\n", g_counts.dev_create_ps);
    printf("  CreateTexture2D         : %d\n", g_counts.dev_create_tex2d);
    printf("  CreateRenderTargetView  : %d\n", g_counts.dev_create_rtv);
    printf("  CreateDepthStencilView  : %d\n", g_counts.dev_create_dsv);
    printf("  IDXGISwapChain::GetBuffer: %d\n", g_counts.sc_get_buffer);
    printf("  IDXGISwapChain::Present : %d\n", g_counts.sc_present);
    return (g_counts.d3d11_create_device > 0 && g_counts.d3d_compile >= 6 &&
            g_counts.dxgi_create_swapchain == 1 && g_counts.sc_present == 1) ? 0 : 1;
}
