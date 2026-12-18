#ifndef OGD_FAST_MATMUL_H
#define OGD_FAST_MATMUL_H

#include "rt.h"
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* Shared fast 4x4 matrix multiply for GOG (__wrap_f_1004DA80) and Steam (__wrap_f_1004E940).
 * Calling convention: ecx=out, edx=A, [esp+4]=B -> eax=out, caller cleans B.
 * Preserves exact IEEE-754 left-to-right mul+add order (unfused). */
static inline void ogd_matmul4x4_fast(X86Ctx *ctx)
{
    uint32_t out_g = ctx->ecx;
    uint32_t a_g = ctx->edx;
    uint32_t b_g = lds32(ctx->esp + 4u);

    float A[16], B[16], R[16];
    memcpy(A, rt_ptr(a_g), sizeof(A));
    memcpy(B, rt_ptr(b_g), sizeof(B));

#if defined(__aarch64__)
    float32x4_t b0 = vld1q_f32(B + 0);
    float32x4_t b1 = vld1q_f32(B + 4);
    float32x4_t b2 = vld1q_f32(B + 8);
    float32x4_t b3 = vld1q_f32(B + 12);

    for (int i = 0; i < 4; ++i) {
        const float *ar = A + i * 4;
        float32x4_t sum = vaddq_f32(vmulq_n_f32(b0, ar[0]), vmulq_n_f32(b1, ar[1]));
        sum = vaddq_f32(sum, vmulq_n_f32(b2, ar[2]));
        sum = vaddq_f32(sum, vmulq_n_f32(b3, ar[3]));
        vst1q_f32(R + i * 4, sum);
    }
#else
    for (int i = 0; i < 4; ++i) {
        const float *ar = A + i * 4;
        for (int j = 0; j < 4; ++j) {
            float sum = (ar[0] * B[0 + j]) + (ar[1] * B[4 + j]);
            sum = sum + (ar[2] * B[8 + j]);
            sum = sum + (ar[3] * B[12 + j]);
            R[i * 4 + j] = sum;
        }
    }
#endif

    memcpy(rt_ptr(out_g), R, sizeof(R));
    ctx->eax = out_g;
    ctx->esp += 4u;
}

#endif
