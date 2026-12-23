/* Native ARM64 fast-paths for the hottest lifted x86 Engine.dll functions.
 * Linked via -Wl,--wrap=f_... so cross-object callers and dispatch_engine
 * invoke these directly while cold branches can still delegate to __real_*.
 */
#include "rt.h"
#include "ogd_fast_matmul.h"
#include "ogd_fast_engine.h"
#include <arm_neon.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void __real_f_10164840(X86Ctx *ctx);
void __real_f_100B5B90(X86Ctx *ctx);
void f_100D2480(X86Ctx *ctx);
void f_10215F10(X86Ctx *ctx);
#ifdef __APPLE__
#define __wrap_f_1021E5D0 f_1021E5D0
#define __wrap_f_10164840 f_10164840
#endif

static inline int32_t lookup_bone_track_10174CD0(uint32_t anim_ptr, uint32_t bone_ptr)
{
    uint32_t table = ld32(anim_ptr);
    if (!table) return -1;
    uint32_t key = ld32(bone_ptr);
    uint32_t empty = ld32(0x10368588u);
    uint32_t slot = key % 503u;
    uint32_t step = (key % 502u) + 1u;
    for (uint32_t i = 0; i < 503u; ++i) {
        uint32_t cur = ld32(table + slot * 0x6Cu);
        if (cur == empty) return -1;
        if (cur == key) return (int32_t)slot;
        slot += step;
        if (slot >= 503u) slot -= 503u;
    }
    return -1;
}

static inline void affine_mul_3x4(float out[12], const float a[12], const float b[12])
{
    float32x4_t b0 = vld1q_f32(b);
    float32x4_t b1 = vld1q_f32(b + 3);
    float32x4_t b2 = vld1q_f32(b + 6);
    float32x4_t b3 = vextq_f32(vld1q_f32(b + 8), vdupq_n_f32(0.0f), 1);

    float32x4_t r0 = vmulq_n_f32(b0, a[0]);
    r0 = vfmaq_n_f32(r0, b1, a[1]);
    r0 = vfmaq_n_f32(r0, b2, a[2]);

    float32x4_t r1 = vmulq_n_f32(b0, a[3]);
    r1 = vfmaq_n_f32(r1, b1, a[4]);
    r1 = vfmaq_n_f32(r1, b2, a[5]);

    float32x4_t r2 = vmulq_n_f32(b0, a[6]);
    r2 = vfmaq_n_f32(r2, b1, a[7]);
    r2 = vfmaq_n_f32(r2, b2, a[8]);

    float32x4_t r3 = vfmaq_n_f32(b3, b0, a[9]);
    r3 = vfmaq_n_f32(r3, b1, a[10]);
    r3 = vfmaq_n_f32(r3, b2, a[11]);

    vst1q_f32(out, r0);
    vst1q_f32(out + 3, r1);
    vst1q_f32(out + 6, r2);
    vst1_f32(out + 9, vget_low_f32(r3));
    out[11] = vgetq_lane_f32(r3, 2);
}

static void eval_bone_100A5AF0(X86Ctx *ctx, uint32_t self_ptr, uint32_t anim_ptr,
                               uint32_t out_mats, int32_t bone_idx, const float parent[12])
{
    uint32_t bone = ld32(self_ptr + 0x98u) + (uint32_t)((int64_t)bone_idx * 0x8C);

    int32_t track = lookup_bone_track_10174CD0(anim_ptr, bone);
    uint32_t local_ptr;
    if (track >= 0) {
        uint32_t entry = ld32(anim_ptr) + 4u + (uint32_t)((int64_t)track * 0x6C);
        if (entry != 0u) {
            local_ptr = entry + 0x38u;
        } else {
            uint32_t sp = ctx->esp;
            ctx->esp = sp - 4u;
            sts32(sp - 4u, 0x100A5B47u);
            f_10215F10(ctx);
            local_ptr = ctx->eax;
        }
    } else {
        uint32_t sp = ctx->esp;
        ctx->esp = sp - 4u;
        sts32(sp - 4u, 0x100A5B47u);
        f_10215F10(ctx);
        local_ptr = ctx->eax;
    }

    float m1[12], w[12], inv_i[12], out[12];
    const float *B = (const float *)rt_ptr(bone + 0x1Cu);
    const float *L = (const float *)rt_ptr(local_ptr);
    const float *I = (const float *)rt_ptr(bone + 0x4Cu);

    affine_mul_3x4(m1, B, parent);
    affine_mul_3x4(w, L, m1);

    inv_i[0] = I[0]; inv_i[1] = I[3]; inv_i[2] = I[6];
    inv_i[3] = I[1]; inv_i[4] = I[4]; inv_i[5] = I[7];
    inv_i[6] = I[2]; inv_i[7] = I[5]; inv_i[8] = I[8];
    inv_i[9]  = -(I[0] * I[9] + I[1] * I[10] + I[2] * I[11]);
    inv_i[10] = -(I[3] * I[9] + I[4] * I[10] + I[5] * I[11]);
    inv_i[11] = -(I[6] * I[9] + I[7] * I[10] + I[8] * I[11]);

    affine_mul_3x4(out, inv_i, w);
    memcpy(rt_ptr(out_mats + (uint32_t)((int64_t)bone_idx * 48)), out, sizeof(out));

    int32_t nchildren = (int32_t)ld32(bone + 0x80u);
    uint32_t first_child = ld32(bone + 0x84u);
    for (int32_t i = 0; i < nchildren; ++i) {
        eval_bone_100A5AF0(ctx, self_ptr, anim_ptr, out_mats,
                           (int32_t)(first_child + (uint32_t)i), w);
    }
}

/* __thiscall void UpdateBoneHierarchy(ecx=self, anim, out_mats, bone_idx, parent_mat) */
void ogd_fast_100A5AF0(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    uint32_t self_ptr = ctx->ecx;
    uint32_t anim_ptr = lds32(sp + 4u);
    uint32_t out_mats = lds32(sp + 8u);
    int32_t bone_idx = (int32_t)lds32(sp + 12u);
    uint32_t parent_ptr = lds32(sp + 16u);

    uint32_t save_ebx = ctx->ebx;
    uint32_t save_ebp = ctx->ebp;
    uint32_t save_esi = ctx->esi;
    uint32_t save_edi = ctx->edi;

    float parent[12];
    memcpy(parent, rt_ptr(parent_ptr), sizeof(parent));
    eval_bone_100A5AF0(ctx, self_ptr, anim_ptr, out_mats, bone_idx, parent);

    ctx->ebx = save_ebx;
    ctx->ebp = save_ebp;
    ctx->esi = save_esi;
    ctx->edi = save_edi;
    ctx->esp = sp + 20u;
}

/* __fastcall bool AABBvsFrustum(ecx = float aabb[6], edx = Frustum *f) */
void __wrap_f_1021E5D0(X86Ctx *ctx) { ogd_fast_aabb_vs_frustum(ctx); }

void __wrap_f_1004DA80(X86Ctx *ctx) { ogd_matmul4x4_fast(ctx); }

/* __thiscall void TouchFrameTimestamp(ecx = obj) */
void __wrap_f_10164840(X86Ctx *ctx)
{
    ogd_fast_touch_frame_timestamp(ctx, 0x1036248Cu, __real_f_10164840);
}

void __wrap_f_100D3F50(X86Ctx *ctx) { ogd_fast_hash_map_uint32_find(ctx); }
void __wrap_f_100D4660(X86Ctx *ctx) { ogd_fast_shader_set_param(ctx, 10u, 16u, 4u); }
void __wrap_f_100D4A20(X86Ctx *ctx) { ogd_fast_shader_set_param(ctx, 4u, 64u, 64u); }
void __wrap_f_100D4AF0(X86Ctx *ctx) { ogd_fast_shader_set_param(ctx, 7u, 4u, 4u); }
void __wrap_f_100D1D60(X86Ctx *ctx) { ogd_fast_shader_end(ctx, f_100D2480, 0x100D1E0Fu); }
void __wrap_f_100B5B90(X86Ctx *ctx)
{
    ogd_fast_get_param_float_ts(ctx, 0x103620E8u, 0x10363F2Cu, 0x10363F30u,
                                0x1036248Cu, 0x100B5C12u, __real_f_100B5B90, __real_f_10164840);
}
void __wrap_f_10112D50(X86Ctx *ctx) { ogd_fast_frustum_classify_aabb(ctx); }
void __wrap_f_10220D00(X86Ctx *ctx) { ogd_fast_transpose44(ctx); }
void __wrap_f_10220DC0(X86Ctx *ctx) { ogd_fast_orthonormal_inverse44(ctx); }

/* __thiscall uint32_t hash_map_uint32_find(ecx = map, out_ptr, key_ptr) */
void ogd_fast_100CF750(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    uint32_t self = ctx->ecx;
    uint32_t out_ptr = lds32(sp + 4u);
    uint32_t key = ld32(lds32(sp + 8u));
    uint32_t mask = ld32(self + 0x18u);
    uint32_t buckets = ld32(self + 0xCu);
    uint32_t end_node = ld32(self + 0x4u);
    uint32_t bucket_addr = buckets + (key & mask) * 8u;
    uint32_t node = ld32(bucket_addr);
    uint32_t stop_node = (node == end_node) ? end_node : ld32(ld32(bucket_addr + 4u));
    uint32_t res = end_node;
    while (node != stop_node) {
        if (ld32(node + 8u) == key) {
            res = node;
            break;
        }
        node = ld32(node);
    }
    st32(out_ptr, res);
    ctx->eax = out_ptr;
    ctx->esp = sp + 12u;
}

/* __stdcall uint32_t FrustumClassifyAABB(center, half, frustum, mask_ptr) */
void ogd_fast_10110780(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    const float *center = (const float *)rt_ptr(lds32(sp + 4u));
    const float *half = (const float *)rt_ptr(lds32(sp + 8u));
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
        const float *p = (const float *)rt_ptr(frustum + 4u);
        uint32_t mask = ld32(mask_ptr);

        for (uint32_t i = 0; i < nplanes; ++i, p += 4) {
            uint32_t bit = 1u << (i & 31u);
            if (!(mask & bit)) continue;
            float nx = p[0], ny = p[1], nz = p[2], d = p[3];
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

/* Matrix44Mul(ecx=out, edx=A, [esp+4]=B) -> returns eax=out, esp+=4 */
void ogd_fast_1004E7D0(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    uint32_t out_ptr = ctx->ecx;
    const float *A = (const float *)rt_ptr(ctx->edx);
    const float *B = (const float *)rt_ptr(lds32(sp + 4u));
    float *out = (float *)rt_ptr(out_ptr);

    float32x4_t b0 = vld1q_f32(B + 0);
    float32x4_t b1 = vld1q_f32(B + 4);
    float32x4_t b2 = vld1q_f32(B + 8);
    float32x4_t b3 = vld1q_f32(B + 12);

    float32x4_t r0 = vfmaq_n_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(b0, A[0]), b1, A[1]), b2, A[2]), b3, A[3]);
    float32x4_t r1 = vfmaq_n_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(b0, A[4]), b1, A[5]), b2, A[6]), b3, A[7]);
    float32x4_t r2 = vfmaq_n_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(b0, A[8]), b1, A[9]), b2, A[10]), b3, A[11]);
    float32x4_t r3 = vfmaq_n_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(b0, A[12]), b1, A[13]), b2, A[14]), b3, A[15]);

    vst1q_f32(out + 0, r0);
    vst1q_f32(out + 4, r1);
    vst1q_f32(out + 8, r2);
    vst1q_f32(out + 12, r3);
    ctx->eax = out_ptr;
    ctx->esp = sp + 4u;
}

/* __thiscall OrthonormalInverse44(ecx=in, [esp+4]=out) -> returns eax=out, esp+=8 */
void ogd_fast_10224260(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    const float *m = (const float *)rt_ptr(ctx->ecx);
    uint32_t out_ptr = lds32(sp + 4u);
    float *out = (float *)rt_ptr(out_ptr);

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
    ctx->eax = out_ptr;
    ctx->esp = sp + 8u;
}

typedef struct {
    float key;
    uint32_t idx;
} OgdSortKey;

static inline float render_item_dist2(const uint8_t *item, float cx, float cy, float cz)
{
    float x, y, z;
    memcpy(&x, item + 0x48u, 4);
    memcpy(&y, item + 0x4Cu, 4);
    memcpy(&z, item + 0x50u, 4);
    float dx = x - cx;
    float dy = y - cy;
    float dz = z - cz;
    float d2 = dx * dx + dy * dy + dz * dz;
    return isfinite(d2) ? d2 : -1.0f;
}

static int cmp_render_item_desc(const void *pa, const void *pb)
{
    const OgdSortKey *a = (const OgdSortKey *)pa;
    const OgdSortKey *b = (const OgdSortKey *)pb;
    if (a->key > b->key) return -1;
    if (a->key < b->key) return 1;
    return (a->idx < b->idx) ? -1 : (a->idx > b->idx);
}

static void sort_render_items_desc_dist2(uint32_t first, uint32_t last, uint32_t cam_ctx)
{
    if (!first || !last || last <= first || !cam_ctx) return;
    size_t n = (size_t)(last - first) / 0x84u;
    if (n < 2) return;

    float cx = ldf(cam_ctx + 0x24u);
    float cy = ldf(cam_ctx + 0x28u);
    float cz = ldf(cam_ctx + 0x2Cu);
    uint8_t *base = (uint8_t *)rt_ptr(first);

    if (n <= 64) {
        float keys[64];
        uint8_t tmp[0x84];
        for (size_t i = 0; i < n; i++)
            keys[i] = render_item_dist2(base + i * 0x84u, cx, cy, cz);
        for (size_t i = 1; i < n; i++) {
            float key = keys[i];
            if (!(keys[i - 1] < key)) continue;
            memcpy(tmp, base + i * 0x84u, 0x84u);
            size_t j = i;
            while (j > 0 && keys[j - 1] < key) {
                keys[j] = keys[j - 1];
                memcpy(base + j * 0x84u, base + (j - 1) * 0x84u, 0x84u);
                j--;
            }
            keys[j] = key;
            memcpy(base + j * 0x84u, tmp, 0x84u);
        }
        return;
    }

    OgdSortKey *keys = (OgdSortKey *)malloc(n * sizeof(OgdSortKey));
    uint8_t *scratch = (uint8_t *)malloc(n * 0x84u);
    if (!keys || !scratch) {
        free(keys);
        free(scratch);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        keys[i].key = render_item_dist2(base + i * 0x84u, cx, cy, cz);
        keys[i].idx = (uint32_t)i;
    }
    qsort(keys, n, sizeof(OgdSortKey), cmp_render_item_desc);
    for (size_t i = 0; i < n; i++)
        memcpy(scratch + i * 0x84u, base + (size_t)keys[i].idx * 0x84u, 0x84u);
    memcpy(base, scratch, n * 0x84u);
    free(keys);
    free(scratch);
}

/* __fastcall void SortRenderItems(ecx=first, edx=last, [esp+4]=depth, [esp+8]=cam_ctx) */
void ogd_fast_100C0180(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    sort_render_items_desc_dist2(ctx->ecx, ctx->edx, lds32(sp + 8u));
    ctx->esp = sp + 4u;
}

/* __fastcall void InsertionSortRenderItems(ecx=first, edx=last, [esp+4]=cam_ctx) */
void ogd_fast_100C0F20(X86Ctx *ctx)
{
    uint32_t sp = ctx->esp;
    sort_render_items_desc_dist2(ctx->ecx, ctx->edx, lds32(sp + 4u));
    ctx->esp = sp + 4u;
}

_Atomic uint64_t g_ogd_skills_visible_ms = 0;

void ogd_notify_skills_rendered(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ms = (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000ull);
    atomic_store_explicit(&g_ogd_skills_visible_ms, ms, memory_order_release);
}

_Atomic uint64_t g_ogd_hud_visible_ms = 0;

void ogd_notify_hud_rendered(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ms = (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000ull);
    atomic_store_explicit(&g_ogd_hud_visible_ms, ms, memory_order_release);
}

__attribute__((weak)) int ogd_get_buf_width(void) { return 1920; }
__attribute__((weak)) int ogd_get_buf_height(void) { return 1080; }

void ogd_adjust_rollover_pos(uint32_t esi, uint32_t ebp, float *px, float *py)
{
    if (!esi || !ebp || !px || !py) return;
    uint32_t parent_ptr = ld32(ebp + 0xCu);
    float anchor_x = (parent_ptr ? ldf(parent_ptr) : 0.0f) + ldf(esi + 0x24u);
    float anchor_y = (parent_ptr ? ldf(parent_ptr + 4u) : 0.0f) + ldf(esi + 0x28u);
    float box_w = ldf(esi + 0x78u);
    float box_h = ldf(esi + 0x7Cu);

    int bw = ogd_get_buf_width();
    int bh = ogd_get_buf_height();
    float sw = (bw > 0) ? (float)bw : 1920.0f;
    float sh = (bh > 0) ? (float)bh : 1080.0f;

    float x = *px;
    float y = *py;

    if (box_h > 130.0f) {
        if (y < 20.0f) y = 20.0f;
        if (y + box_h > sh - 20.0f) {
            float ny = sh - 20.0f - box_h;
            y = (ny > 20.0f) ? ny : 20.0f;
        }
    }

    int overlap_x = (x < anchor_x + 48.0f) && (x + box_w > anchor_x - 48.0f);
    int overlap_y = (y < anchor_y + 48.0f) && (y + box_h > anchor_y - 48.0f);
    if (box_h > 130.0f && overlap_x && overlap_y) {
        if (anchor_x < sw * 0.5f) {
            x = anchor_x + 68.0f;
            if (x + box_w > sw - 20.0f) x = sw - 20.0f - box_w;
        } else {
            x = anchor_x - box_w - 68.0f;
            if (x < 20.0f) x = 20.0f;
        }
    }

    *px = x;
    *py = y;
}

__attribute__((weak)) int ogd_camera_smooth(void) { return 1; }

void ogd_smooth_camera_target(uint32_t cam_ptr, uint32_t new_wv_ptr)
{
    if (!cam_ptr || !new_wv_ptr) return;
    uint32_t new_reg = ld32(new_wv_ptr);
    float nx = ldf(new_wv_ptr + 4u);
    float ny = ldf(new_wv_ptr + 8u);
    float nz = ldf(new_wv_ptr + 12u);

    static uint64_t s_prev_ns = 0;
    static uint32_t s_prev_cam = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    float dt = (s_prev_ns && now_ns > s_prev_ns) ? (float)(now_ns - s_prev_ns) * 1e-9f : 1.0f;
    s_prev_ns = now_ns;

    int mode = ogd_camera_smooth();
    uint32_t prev_reg = ld32(cam_ptr + 0x10Cu);
    float px = ldf(cam_ptr + 0x110u);
    float py = ldf(cam_ptr + 0x114u);
    float pz = ldf(cam_ptr + 0x118u);

    int same_cam = (cam_ptr == s_prev_cam);
    s_prev_cam = cam_ptr;

    if (mode <= 0 || !same_cam || !prev_reg || !new_reg || prev_reg != new_reg ||
        dt > 0.25f || !isfinite(px) || !isfinite(py) || !isfinite(pz) ||
        !isfinite(nx) || !isfinite(ny) || !isfinite(nz)) {
        st32(cam_ptr + 0x10Cu, new_reg);
        stf(cam_ptr + 0x110u, nx);
        stf(cam_ptr + 0x114u, ny);
        stf(cam_ptr + 0x118u, nz);
        return;
    }

    float dx = nx - px;
    float dy = ny - py;
    float dz = nz - pz;
    float dist2 = dx * dx + dy * dy + dz * dz;
    if (dist2 > 225.0f) {
        st32(cam_ptr + 0x10Cu, new_reg);
        stf(cam_ptr + 0x110u, nx);
        stf(cam_ptr + 0x114u, ny);
        stf(cam_ptr + 0x118u, nz);
        return;
    }

    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f) dt = 0.05f;

    float dist_xz = sqrtf(dx * dx + dz * dz);
    float lam_walk = (mode >= 2) ? 11.0f : 16.0f;
    float lam_dash = (mode >= 2) ? 7.0f  : 9.5f;
    float lam_y    = (mode >= 2) ? 9.0f  : 12.0f;

    float t = (dist_xz - 0.45f);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float lam_xz = lam_walk + (lam_dash - lam_walk) * t;

    float a_xz = 1.0f - expf(-lam_xz * dt);
    float a_y  = 1.0f - expf(-lam_y  * dt);

    float ox = px + dx * a_xz;
    float oy = py + dy * a_y;
    float oz = pz + dz * a_xz;

    float lag_x = nx - ox;
    float lag_z = nz - oz;
    float lag_xz = sqrtf(lag_x * lag_x + lag_z * lag_z);
    if (lag_xz > 3.5f) {
        float scale = 3.5f / lag_xz;
        ox = nx - lag_x * scale;
        oz = nz - lag_z * scale;
    }

    st32(cam_ptr + 0x10Cu, new_reg);
    stf(cam_ptr + 0x110u, ox);
    stf(cam_ptr + 0x114u, oy);
    stf(cam_ptr + 0x118u, oz);
}

/* GOG EditBox focus/click hooks (mirrors Steam f_004C8EF0 / f_004C9A80 in ogd_steam_api.c). */
extern void ogd_notify_editbox_focused(uint32_t ptr);
extern void ogd_notify_editbox_clicked(uint32_t ptr);
extern void __real_f_004C5CE0(X86Ctx *ctx);
extern void __real_f_004C6870(X86Ctx *ctx);

void __wrap_f_004C5CE0(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    uint32_t ev = lds32(ctx->esp + 4u);
    int is_lbutton = (ev >= 0x10000u && ev < 0xE0000000u && ld32(ev) == 1u);
    __real_f_004C5CE0(ctx);
    if (is_lbutton && self >= 0x10000u && self < 0xE0000000u && ld8(self + 0x1E8u)) {
        ogd_notify_editbox_clicked(self);
    }
}

void __wrap_f_004C6870(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    if (self >= 0x10000u && self < 0xE0000000u && ld8(self + 0x1E8u)) {
        ogd_notify_editbox_focused(self);
    }
    __real_f_004C6870(ctx);
}
