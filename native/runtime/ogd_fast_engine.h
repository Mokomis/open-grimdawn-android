/* Shared native ARM64 fast-paths for both GOG and Steam v1.3.1.2 builds.
 * Included by native/runtime/ogd_fast_guest.c and native/steam/ogd_steam_api.c.
 * Note: strictly unfused IEEE-754 floats (-ffp-contract=off) and TSO-compliant
 * guest memory ordering (ld32/st32/lds32/ldf).
 */
#ifndef OGD_FAST_ENGINE_H
#define OGD_FAST_ENGINE_H

#include "rt.h"
#include <arm_neon.h>
#include <string.h>

/* Branchless 4-plane-wide IEEE-754 AABBvsFrustum test.
 * __fastcall bool AABBvsFrustum(ecx = float aabb[6], edx = Frustum *f) */
static inline void ogd_fast_aabb_vs_frustum(X86Ctx *ctx)
{
    const float *aabb = (const float *)rt_ptr(ctx->ecx);
    uint32_t frustum = ctx->edx;
    uint32_t n = ld32(frustum);
    if (__builtin_expect(!n, 0)) {
        ctx->eax &= ~0xFFu;
        ctx->esp += 4u;
        return;
    }

    float cx = aabb[0], cy = aabb[1], cz = aabb[2];
    float hx = aabb[3], hy = aabb[4], hz = aabb[5];
    float minx = cx - hx, maxx = cx + hx;
    float miny = cy - hy, maxy = cy + hy;
    float minz = cz - hz, maxz = cz + hz;
    const float *p = (const float *)rt_ptr(frustum + 4u);

    uint32_t i = 0u;
    if (n >= 4u) {
        float32x4_t vminx = vdupq_n_f32(minx), vmaxx = vdupq_n_f32(maxx);
        float32x4_t vminy = vdupq_n_f32(miny), vmaxy = vdupq_n_f32(maxy);
        float32x4_t vminz = vdupq_n_f32(minz), vmaxz = vdupq_n_f32(maxz);
        for (; i + 4u <= n; i += 4u, p += 16) {
            float32x4x4_t pl = vld4q_f32(p);
            float32x4_t px = vbslq_f32(vcltzq_f32(pl.val[0]), vminx, vmaxx);
            float32x4_t py = vbslq_f32(vcltzq_f32(pl.val[1]), vminy, vmaxy);
            float32x4_t pz = vbslq_f32(vcltzq_f32(pl.val[2]), vminz, vmaxz);
            float32x4_t dot = vaddq_f32(vmulq_f32(px, pl.val[0]), vmulq_f32(py, pl.val[1]));
            dot = vaddq_f32(dot, vmulq_f32(pz, pl.val[2]));
            dot = vaddq_f32(dot, pl.val[3]);
            if (vmaxvq_u32(vcltzq_f32(dot))) {
                ctx->eax &= ~0xFFu;
                ctx->esp += 4u;
                return;
            }
        }
    }

    for (; i < n; ++i, p += 4) {
        float nx = p[0], ny = p[1], nz = p[2], d = p[3];
        float px = (nx < 0.0f) ? minx : maxx;
        float py = (ny < 0.0f) ? miny : maxy;
        float pz = (nz < 0.0f) ? minz : maxz;
        if (((px * nx + py * ny) + pz * nz) + d < 0.0f) {
            ctx->eax &= ~0xFFu;
            ctx->esp += 4u;
            return;
        }
    }

    ctx->eax = (ctx->eax & ~0xFFu) | 1u;
    ctx->esp += 4u;
}

static inline uint32_t ogd_hash_map_uint32_find_node(uint32_t map_ptr, uint32_t key)
{
    uint32_t mask = ld32(map_ptr + 0x18u);
    uint32_t buckets = ld32(map_ptr + 0xCu);
    uint32_t end_node = ld32(map_ptr + 0x4u);
    uint32_t bucket_addr = buckets + (key & mask) * 8u;
    uint32_t node = ld32(bucket_addr);
    if (node == end_node) return end_node;
    uint32_t stop_node = ld32(ld32(bucket_addr + 4u));
    while (node != stop_node) {
        if (ld32(node + 8u) == key) return node;
        node = ld32(node);
    }
    return end_node;
}

/* __thiscall uint32_t *hash_map_uint32_find(ecx = map, out_ptr, key_ptr) */
static inline void ogd_fast_hash_map_uint32_find(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    uint32_t out_ptr = lds32(sp + 4u);
    uint32_t key = ld32(lds32(sp + 8u));
    uint32_t res = ogd_hash_map_uint32_find_node(ctx->ecx, key);
    st32(out_ptr, res);
    ctx->eax = out_ptr;
    ctx->esp = sp + 12u;
}

/* Shared fast-path for GraphicsShader2::SetParameter variants (type 10 vec4, type 4 mat4x4, type 7 int/float scalar). */
static inline void ogd_fast_shader_set_param(X86Ctx *ctx, uint32_t expected_type,
                                             uint32_t elem_stride, uint32_t copy_bytes)
{
    uint32_t sp = ctx->esp;
    uint32_t shader = ctx->ecx;
    uint32_t key_ptr = lds32(sp + 4u);
    uint32_t idx = lds32(sp + 8u);
    uint32_t val_ptr = lds32(sp + 16u);
    uint32_t key = ld32(key_ptr);

    uint32_t node = ogd_hash_map_uint32_find_node(shader + 0xD0u, key);
    if (node == ld32(shader + 0xD4u)) {
        ctx->eax = (ctx->eax & ~0xFFu) | 1u;
        ctx->esp = sp + 20u;
        return;
    }
    uint32_t slot = ld32(node + 0xCu);
    if (slot == 0xFFFFFFFFu) {
        ctx->eax = (ctx->eax & ~0xFFu) | 1u;
        ctx->esp = sp + 20u;
        return;
    }

    uint32_t param = ld32(shader + 0x8Cu) + slot * 0x38u;
    uint32_t cur_scope = ld32(param + 0x2Cu);
    uint32_t shader_scope = ld32(shader + 0x80u);
    if (__builtin_expect(cur_scope != 0u && cur_scope != shader_scope, 0) ||
        __builtin_expect(ld32(param + 0x20u) != expected_type, 0) ||
        __builtin_expect(idx >= ld32(param + 0x1Cu), 0)) {
        ctx->eax &= ~0xFFu;
        ctx->esp = sp + 20u;
        return;
    }

    uint32_t hi = ld32(param + 0x28u);
    if (idx + 1u > hi) st32(param + 0x28u, idx + 1u);
    uint32_t dst = ld32(param + 0x24u) + idx * elem_stride;
    if (copy_bytes == 4u) {
        st32(dst, ld32(val_ptr));
    } else {
#if X86_TSO
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
        memcpy(rt_ptr(dst), rt_ptr(val_ptr), copy_bytes);
#if X86_TSO
        __atomic_thread_fence(__ATOMIC_ACQ_REL);
#endif
    }
    st32(param + 0x2Cu, shader_scope);
    st32(param + 0x30u, ld32(shader + 0xF0u));
    ctx->eax = (ctx->eax & ~0xFFu) | 1u;
    ctx->esp = sp + 20u;
}

/* __thiscall void GraphicsShader2::End(ecx = shader) */
static inline void ogd_fast_shader_end(X86Ctx *ctx, X86Fn flush_fn, uint32_t ret_addr)
{
    uint32_t sp = ctx->esp;
    uint32_t shader = ctx->ecx;
    uint32_t begin = ld32(shader + 0x8Cu);
    uint32_t end = ld32(shader + 0x90u);
    uint32_t scope = ld32(shader + 0x80u);
    uint32_t gen = ld32(shader + 0xF0u);

    if (end > begin) {
        uint32_t count = (end - begin) / 0x38u;
        for (uint32_t i = 0u, p = begin; i < count; ++i, p += 0x38u) {
            if (ld32(p + 0x2Cu) == scope) {
                st32(p + 0x28u, 0u);
                st32(p + 0x2Cu, 0u);
                st32(p + 0x30u, gen);
            }
        }
    }

    uint32_t new_scope = scope - 1u;
    st32(shader + 0x80u, new_scope);
    if (new_scope == 0u) {
        uint32_t pass_ptr = ld32(shader + 0xA4u) + ld32(shader + 0x88u) * 0x2Cu;
        sts32(sp - 4u, shader);
        sts32(sp - 8u, pass_ptr);
        sts32(sp - 12u, ret_addr);
        ctx->esp = sp - 12u;
        ctx->ecx = shader;
        ctx->eax = pass_ptr;
        flush_fn(ctx);
    }
    ctx->esp = sp + 4u;
}

static inline void ogd_fast_touch_frame_timestamp(X86Ctx *ctx, uint32_t frame_mgr_addr, X86Fn real_fn)
{
    uint32_t esi = ctx->ecx;
    if (__builtin_expect(esi < 0x10000u || esi == 0xFFFFFFFFu, 0)) {
        ctx->eax = 0u;
        ctx->esp += 4u;
        return;
    }
    if (ld32(esi + 0x2Cu) == 2u) {
        uint32_t frame = ld32(ld32(frame_mgr_addr) + 0x42Cu);
        st32(esi + 0x34u, frame);
        st32(esi + 0x38u, frame);
        uint32_t st = ld32(esi + 0x58u);
        if (st == 0u || st == 4u) {
            ctx->eax = st;
            ctx->esp += 4u;
            return;
        }
        uint32_t age = frame - ld32(esi + 0x54u);
        if (age <= 0x3Cu) {
            ctx->eax = age;
            ctx->esp += 4u;
            return;
        }
    }
    real_fn(ctx);
}

/* __thiscall float GetAnimParamFloat(ecx = obj, uint32_t idx) */
static inline void ogd_fast_get_param_float_ts(
    X86Ctx *ctx,
    uint32_t tls_idx_addr,
    uint32_t guard_addr,
    uint32_t tag_addr,
    uint32_t frame_mgr_addr,
    uint32_t ret_touch_addr,
    X86Fn real_self,
    X86Fn real_touch)
{
    uint32_t tls_arr = lds32(ctx->fs_base + 0x2Cu);
    uint32_t tls_idx = lds32(tls_idx_addr);
    uint32_t tls_slot = ld32(tls_arr + tls_idx * 4u);
    if (__builtin_expect((int32_t)ld32(guard_addr) > (int32_t)ld32(tls_slot + 4u), 0)) {
        real_self(ctx);
        return;
    }

    uint32_t sp = ctx->esp;
    uint32_t self = ctx->ecx;
    uint32_t sub = ld32(self + 0x4u);
    uint32_t idx = lds32(sp + 4u);

    if (__builtin_expect(sub >= 0x10000u && sub != 0xFFFFFFFFu && ld32(sub + 0x2Cu) == 2u, 1)) {
        uint32_t frame = ld32(ld32(frame_mgr_addr) + 0x42Cu);
        st32(sub + 0x34u, frame);
        st32(sub + 0x38u, frame);
        uint32_t st = ld32(sub + 0x58u);
        if (__builtin_expect(st != 0u && st != 4u && (frame - ld32(sub + 0x54u)) > 0x3Cu, 0)) {
            sts32(sp - 4u, ret_touch_addr);
            ctx->esp = sp - 4u;
            ctx->ecx = sub;
            real_touch(ctx);
            ctx->esp = sp;
        }
    } else if (sub >= 0x10000u && sub != 0xFFFFFFFFu) {
        sts32(sp - 4u, ret_touch_addr);
        ctx->esp = sp - 4u;
        ctx->ecx = sub;
        real_touch(ctx);
        ctx->esp = sp;
    }

    uint32_t arr_begin = ld32(self + 0x1C0u);
    uint32_t arr_end = ld32(self + 0x1C4u);
    uint32_t len = (uint32_t)((int32_t)(arr_end - arr_begin) >> 2);
    uint32_t tag = ld32(ld32(sub + 0x84u) + idx * 4u);

    float out;
    if (tag == ld32(tag_addr)) {
        out = (idx < len) ? (1.0f - ldf(arr_begin + idx * 4u)) : 0.0f;
    } else {
        out = (idx < len) ? ldf(arr_begin + idx * 4u) : 1.0f;
    }

    memset(&ctx->xmm[0], 0, 16);
    ctx->xmm[0].f[0] = out;
    ctx->esp = sp + 8u;
}

/* __stdcall uint32_t FrustumClassifyAABB(center, half, frustum, mask_ptr) */
static inline void ogd_fast_frustum_classify_aabb(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    float center[3], half[3];
    memcpy(center, (const void *)X86_PTR(lds32(sp + 4u)), sizeof(center));
    memcpy(half, (const void *)X86_PTR(lds32(sp + 8u)), sizeof(half));
    uint32_t frustum = lds32(sp + 12u);
    uint32_t mask_ptr = lds32(sp + 16u);
    uint32_t nplanes = ld32(frustum);
    uint32_t result = 2u;

    if (nplanes > 0u) {
        float cx = center[0], cy = center[1], cz = center[2];
        float hx = half[0], hy = half[1], hz = half[2];
        float minx = cx - hx, maxx = cx + hx;
        float miny = cy - hy, maxy = cy + hy;
        float minz = cz - hz, maxz = cz + hz;
        const uint8_t *p = (const uint8_t *)X86_PTR(frustum + 4u);
        uint32_t mask = ld32(mask_ptr);

        for (uint32_t i = 0; i < nplanes; ++i, p += 16) {
            uint32_t bit = 1u << (i & 31u);
            if (!(mask & bit)) continue;
            float plane[4];
            memcpy(plane, p, sizeof(plane));
            float nx = plane[0], ny = plane[1], nz = plane[2], d = plane[3];
            float px = (nx < 0.0f) ? minx : maxx;
            float py = (ny < 0.0f) ? miny : maxy;
            float pz = (nz < 0.0f) ? minz : maxz;
            if (px * nx + py * ny + pz * nz + d < 0.0f) {
                ctx->eax = 0u;
                ctx->esp = sp + 20u;
                return;
            }
            float qx = (nx < 0.0f) ? maxx : minx;
            float qy = (ny < 0.0f) ? maxy : miny;
            float qz = (nz < 0.0f) ? maxz : minz;
            if (qx * nx + qy * ny + qz * nz + d < 0.0f) {
                result = 1u;
            } else {
                mask &= ~bit;
                st32(mask_ptr, mask);
            }
        }
    }
    ctx->eax = result;
    ctx->esp = sp + 20u;
}

/* __thiscall uint32_t Transpose44(ecx = in, [esp+4] = out) -> returns eax = out, esp += 8 */
static inline void ogd_fast_transpose44(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    uint32_t out_ptr = lds32(sp + 4u);
    uint32_t m[16], o[16];
    memcpy(m, (const void *)X86_PTR(ctx->ecx), sizeof(m));
    o[0]  = m[0];  o[1]  = m[4];  o[2]  = m[8];  o[3]  = m[12];
    o[4]  = m[1];  o[5]  = m[5];  o[6]  = m[9];  o[7]  = m[13];
    o[8]  = m[2];  o[9]  = m[6];  o[10] = m[10]; o[11] = m[14];
    o[12] = m[3];  o[13] = m[7];  o[14] = m[11]; o[15] = m[15];
    memcpy((void *)X86_PTR(out_ptr), o, sizeof(o));
    ctx->eax = out_ptr;
    ctx->esp = sp + 8u;
}

/* __thiscall uint32_t OrthonormalInverse44(ecx = in, [esp+4] = out) -> returns eax = out, esp += 8 */
static inline void ogd_fast_orthonormal_inverse44(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    uint32_t out_ptr = lds32(sp + 4u);
    float m[16], out[16];
    memcpy(m, (const void *)X86_PTR(ctx->ecx), sizeof(m));

    float m00 = m[0],  m01 = m[1],  m02 = m[2];
    float m10 = m[4],  m11 = m[5],  m12 = m[6];
    float m20 = m[8],  m21 = m[9],  m22 = m[10];
    float tx  = m[12], ty  = m[13], tz  = m[14];

    out[0]  = m00; out[1]  = m10; out[2]  = m20; out[3]  = 0.0f;
    out[4]  = m01; out[5]  = m11; out[6]  = m21; out[7]  = 0.0f;
    out[8]  = m02; out[9]  = m12; out[10] = m22; out[11] = 0.0f;
    out[12] = -(tx * m00 + ty * m01 + tz * m02);
    out[13] = -(tx * m10 + ty * m11 + tz * m12);
    out[14] = -(tx * m20 + ty * m21 + tz * m22);
    out[15] = 1.0f;
    memcpy((void *)X86_PTR(out_ptr), out, sizeof(out));
    ctx->eax = out_ptr;
    ctx->esp = sp + 8u;
}

#endif
