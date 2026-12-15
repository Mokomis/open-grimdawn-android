/*
 * Precompiled D3DCompile bridge for Grim Dawn's 6 internal HLSL shaders on ARM64 Android.
 */
#include "rt.h"
#include "ogd_internal_dxbc.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_blob_vtbl;

static void blob_qi(X86Ctx *ctx)
{
    uint32_t obj = rt_arg(ctx, 0);
    uint32_t ppv = rt_arg(ctx, 2);
    if (!ppv) { ctx->eax = 0x80004003u; return; }
    if (obj) st32(obj + 4, ld32(obj + 4) + 1);
    st32(ppv, obj);
    ctx->eax = 0;
}

static void blob_addref(X86Ctx *ctx)
{
    uint32_t obj = rt_arg(ctx, 0);
    uint32_t rc = obj ? ld32(obj + 4) + 1 : 1;
    if (obj) st32(obj + 4, rc);
    ctx->eax = rc;
}

static void blob_release(X86Ctx *ctx)
{
    uint32_t obj = rt_arg(ctx, 0);
    uint32_t rc = (obj && ld32(obj + 4) > 0) ? ld32(obj + 4) - 1 : 0;
    if (obj) st32(obj + 4, rc);
    ctx->eax = rc;
}

static void blob_get_ptr(X86Ctx *ctx)
{
    uint32_t obj = rt_arg(ctx, 0);
    ctx->eax = obj ? ld32(obj + 8) : 0;
}

static void blob_get_size(X86Ctx *ctx)
{
    uint32_t obj = rt_arg(ctx, 0);
    ctx->eax = obj ? ld32(obj + 12) : 0;
}

static void ensure_blob_vtbl(void)
{
    if (g_blob_vtbl) return;
    static const HleDef blob_methods[] = {
        {"ogd-d3dcompiler-blob", "qi",      blob_qi,       3},
        {"ogd-d3dcompiler-blob", "addref",  blob_addref,   1},
        {"ogd-d3dcompiler-blob", "release", blob_release,  1},
        {"ogd-d3dcompiler-blob", "ptr",     blob_get_ptr,  1},
        {"ogd-d3dcompiler-blob", "size",    blob_get_size, 1},
    };
    rt_hle_register(blob_methods, sizeof(blob_methods) / sizeof(*blob_methods));
    g_blob_vtbl = rt_heap_alloc(5 * 4, 1);
    st32(g_blob_vtbl + 0,  rt_hle_thunk("ogd-d3dcompiler-blob", "qi"));
    st32(g_blob_vtbl + 4,  rt_hle_thunk("ogd-d3dcompiler-blob", "addref"));
    st32(g_blob_vtbl + 8,  rt_hle_thunk("ogd-d3dcompiler-blob", "release"));
    st32(g_blob_vtbl + 12, rt_hle_thunk("ogd-d3dcompiler-blob", "ptr"));
    st32(g_blob_vtbl + 16, rt_hle_thunk("ogd-d3dcompiler-blob", "size"));
}

static uint32_t make_blob(const void *data, uint32_t size)
{
    ensure_blob_vtbl();
    uint32_t mem = rt_heap_alloc(size, 1);
    if (data && size) memcpy(rt_ptr(mem), data, size);
    uint32_t obj = rt_heap_alloc(16, 1);
    st32(obj + 0, g_blob_vtbl);
    st32(obj + 4, 1);
    st32(obj + 8, mem);
    st32(obj + 12, size);
    return obj;
}

static const uint8_t *select_internal_dxbc(const char *src, uint32_t len,
                                           const char *target, uint32_t *out_len)
{
    if (src && len) {
        char buf[1024];
        uint32_t n = len < sizeof(buf) - 1 ? len : (uint32_t)(sizeof(buf) - 1);
        memcpy(buf, src, n);
        buf[n] = '\0';

        if (len == 454 || strstr(buf, "objectToScreenMatrix")) {
            *out_len = sizeof(k_dxbc_SimpleVertexShader);
            return k_dxbc_SimpleVertexShader;
        }
        if (len == 263 || strstr(buf, "Texture2DMS")) {
            *out_len = sizeof(k_dxbc_DSResolvePixelShader);
            return k_dxbc_DSResolvePixelShader;
        }
        if (len == 234 || strstr(buf, "float4(t.rgb, 1.0)")) {
            *out_len = sizeof(k_dxbc_TexturedPixelShader);
            return k_dxbc_TexturedPixelShader;
        }
        if (len == 202 || strstr(buf, "tex2D(tex, input.texCoord) * input.color")) {
            *out_len = sizeof(k_dxbc_SimplePixelShader);
            return k_dxbc_SimplePixelShader;
        }
        if (len == 174 || strstr(buf, "return input.color;")) {
            *out_len = sizeof(k_dxbc_ColoredPixelShader);
            return k_dxbc_ColoredPixelShader;
        }
        if (len == 375 || strstr(buf, "float4(input.position, 1)")) {
            *out_len = sizeof(k_dxbc_InternalVertexShader);
            return k_dxbc_InternalVertexShader;
        }
    }

    if (target && (target[0] == 'v' || target[0] == 'V')) {
        *out_len = sizeof(k_dxbc_InternalVertexShader);
        return k_dxbc_InternalVertexShader;
    }
    *out_len = sizeof(k_dxbc_ColoredPixelShader);
    return k_dxbc_ColoredPixelShader;
}

static void hle_d3dcompile(X86Ctx *ctx)
{
    uint32_t src_va = rt_arg(ctx, 0);
    uint32_t src_len = rt_arg(ctx, 1);
    const char *target = rt_str(rt_arg(ctx, 6));
    uint32_t pp_code = rt_arg(ctx, 9);
    uint32_t pp_err = rt_arg(ctx, 10);

    if (pp_err) st32(pp_err, 0);
    if (!pp_code) { ctx->eax = 0x80070057u; return; }

    uint32_t blob_size = 0;
    const char *src = src_va ? (const char *)rt_ptr(src_va) : NULL;
    const uint8_t *dxbc = select_internal_dxbc(src, src_len, target, &blob_size);
    st32(pp_code, make_blob(dxbc, blob_size));
    rt_log("D3DCompile(target=%s, src=%u bytes) -> precompiled DXBC %u bytes",
           target ? target : "?", src_len, blob_size);
    ctx->eax = 0;
}

void ogd_d3dcompile_register(void)
{
    static const HleDef defs[] = {
        {"d3dcompiler_43.dll", "D3DCompile", hle_d3dcompile, 11},
    };
    rt_hle_register(defs, sizeof(defs) / sizeof(*defs));
}
