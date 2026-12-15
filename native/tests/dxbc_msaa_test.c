/* Unit test for Texture2DMS (dim=7), S_LD_MS (ldms), and oDepth in oa_dxbc.c. */
#include "oa_dxbc.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t op_tok(uint32_t opcode, uint32_t len, uint32_t extra)
{
    return (opcode & 0x7ffu) | ((len & 0x7fu) << 24) | extra;
}

/* SM4 operand token: 1D immediate32 index unless idx_dim==0 */
static uint32_t opr_tok(uint32_t ncomp_code, uint32_t sel_mode, uint32_t mask_or_swz,
                        uint32_t type, uint32_t idx_dim)
{
    return (ncomp_code & 3u) |
           ((sel_mode & 3u) << 2) |
           (mask_or_swz << 4) |
           ((type & 0xffu) << 12) |
           ((idx_dim & 3u) << 20);
}

int main(void)
{
    /* Minimal SM5 pixel shader SHEX chunk:
     *   dcl_resource_texture2dms(2) (float,float,float,float) t0
     *   dcl_temps 1
     *   dcl_output oDepth
     *   ldms r0.x, l(0,0,0,0), t0.xxxx, l(0)
     *   mov oDepth, r0.xxxx
     *   ret
     */
    uint32_t shex[64];
    size_t n = 0;
    shex[n++] = 0x00000050u; /* ps_5_0 */
    shex[n++] = 0;           /* length in dwords patched below */

    /* dcl_resource_texture2dms (opcode=88, dim=7 at bits 11..15, samples=2 at 16..22, len=4) */
    shex[n++] = op_tok(88, 4, (7u << 11) | (2u << 16));
    shex[n++] = opr_tok(0, 0, 0, 7 /* R_RESOURCE */, 1);
    shex[n++] = 0u; /* t0 */
    shex[n++] = 0x5555u; /* float,float,float,float */

    /* dcl_temps 1 (opcode=104, len=2) */
    shex[n++] = op_tok(104, 2, 0);
    shex[n++] = 1u;

    /* dcl_output oDepth (opcode=101, len=2) */
    shex[n++] = op_tok(101, 2, 0);
    shex[n++] = opr_tok(0, 0, 0, 12 /* R_DEPTH */, 0);

    /* ldms r0.x, l(0,0,0,0), t0.xxxx, l(0) (opcode=46, len=12) */
    shex[n++] = op_tok(46, 12, 0);
    shex[n++] = opr_tok(2 /* 4-comp */, 0 /* mask */, 0x1u /* .x */, 0 /* R_TEMP */, 1);
    shex[n++] = 0u; /* r0 */
    shex[n++] = opr_tok(2 /* 4-comp */, 1 /* swz */, 0xE4u, 4 /* R_IMM32 */, 0);
    shex[n++] = 0; shex[n++] = 0; shex[n++] = 0; shex[n++] = 0;
    shex[n++] = opr_tok(2 /* 4-comp */, 1 /* swz */, 0x00u /* .xxxx */, 7 /* R_RESOURCE */, 1);
    shex[n++] = 0u; /* t0 */
    shex[n++] = opr_tok(1 /* 1-comp */, 0, 0, 4 /* R_IMM32 */, 0);
    shex[n++] = 0u; /* sample 0 */

    /* mov oDepth, r0.xxxx (opcode=54, len=4) */
    shex[n++] = op_tok(54, 4, 0);
    shex[n++] = opr_tok(0, 0, 0, 12 /* R_DEPTH */, 0);
    shex[n++] = opr_tok(2, 1, 0x00u, 0 /* R_TEMP */, 1);
    shex[n++] = 0u;

    /* ret (opcode=62, len=1) */
    shex[n++] = op_tok(62, 1, 0);

    shex[1] = (uint32_t)n;

    /* Build DXBC container with 1 chunk ("SHEX") */
    uint32_t shex_bytes = (uint32_t)(n * 4);
    uint32_t chunk_off = 36u;
    uint32_t total = chunk_off + 8u + shex_bytes;
    uint8_t *dxbc = calloc(1, total);
    memcpy(dxbc + 0, "DXBC", 4);
    uint32_t one = 1u;
    memcpy(dxbc + 24, &total, 4);
    memcpy(dxbc + 28, &one, 4);
    memcpy(dxbc + 32, &chunk_off, 4);
    memcpy(dxbc + chunk_off, "SHEX", 4);
    memcpy(dxbc + chunk_off + 4, &shex_bytes, 4);
    memcpy(dxbc + chunk_off + 8, shex, shex_bytes);

    oa_shader_info info;
    uint32_t *spirv = NULL;
    size_t words = 0;
    char err[256] = {0};
    int ok = oa_dxbc_translate(dxbc, total, &info, &spirv, &words, err, sizeof(err));
    free(dxbc);

    if (!ok) {
        fprintf(stderr, "FAIL: oa_dxbc_translate failed: %s\n", err);
        return 1;
    }
    assert(words > 5);
    assert(spirv[0] == 0x07230203u);
    assert(info.is_pixel == 1);
    assert(info.writes_depth == 1);
    assert(info.texture_mask == 1u);
    assert(info.texture_dim[0] == 7u);
    free(spirv);

    printf("dxbc_msaa_test PASS: SPIR-V %zu words, texture_dim[0]=%u, writes_depth=%u\n",
           words, info.texture_dim[0], info.writes_depth);
    return 0;
}
