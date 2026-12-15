/* Universal Z-prepass per-pixel motion vectors (Stage 3a / Stage 3o world-transform matching). Included in place by oa_vk_fullscreen.c. */
enum {
    MV_HASH_CAP = 8192u,
    MV_MAX_DRAWS = 4096u,
    MV_CB_RING_SIZE = 4u << 20,
    MV_CB_RINGS = FRAMES + 1u,
};

typedef struct {
    uint64_t bk;
    uint32_t off[14];
    uint32_t size[14];
    float wx, wy, wz;
    uint16_t next;
    uint8_t has_pos;
    uint8_t matched;
} MvHistEntry;

static oa_tex mv_tex;
static VkImageView mv_view;
static uint32_t mv_w, mv_h;
static uint64_t mv_cleared_frame;
static int mv_sentinel_ready;

static vk_buffer mv_cb_buf[MV_CB_RINGS];
static uint32_t mv_cb_used[MV_CB_RINGS];
static int mv_cb_ready[MV_CB_RINGS];

static MvHistEntry mv_pool[2][MV_MAX_DRAWS];
static uint32_t mv_pool_n[2];
static uint16_t mv_head[2][MV_HASH_CAP];
static int mv_head_inited;
static unsigned mv_cb_curr, mv_cb_prev = MV_CB_RINGS - 1u;
static unsigned mv_hist_curr, mv_hist_prev = 1u;
static uint64_t mv_active_frame, mv_ended_frame;

static VkBuffer mv_draw_prev_buf[14];
static uint32_t mv_draw_prev_off[14];
static uint32_t mv_draw_prev_size[14];
static int mv_draw_valid;

static uint64_t mv_stat_draws, mv_stat_hits, mv_stat_bytes, mv_stat_frames;
static int mv_stat_overflow;

static uint64_t mv_hash64(uint64_t h, uint64_t v)
{
    h ^= v;
    h *= 0x9e3779b97f4a7c15ull;
    h ^= h >> 30;
    return h;
}

static int mv_active_for_frame(void)
{
    return render_region_level != OA_RESOLUTION_FULL &&
           veil_upscaler_mode(NULL) == OA_UPSCALE_SGSR2;
}

static int mv_is_zprepass(const oa_context *c)
{
    return mv_active_for_frame() && c == g_ctx && !c->rtv[0] &&
           c->dsv && c->dsv->tex && c->dsv->tex->is_depth &&
           c->dsv->tex->w == region_ceiling_width &&
           c->dsv->tex->h == region_ceiling_height &&
           c->dsv->tex->region_level == render_region_level;
}

static int mv_ensure_resources(uint32_t w, uint32_t h)
{
    if (!mv_head_inited) {
        memset(mv_head, 0xff, sizeof(mv_head));
        mv_head_inited = 1;
    }
    if (!w || !h) return 0;
    for (unsigned i = 0; i < MV_CB_RINGS; ++i) {
        if (!mv_cb_ready[i]) {
            if (!make_buffer(&mv_cb_buf[i], MV_CB_RING_SIZE, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) {
                logf_("MV CB ring alloc failed idx=%u", i);
                return 0;
            }
            mv_cb_ready[i] = 1;
        }
    }
    if (mv_w == w && mv_h == h && mv_view) return 1;
    if (mv_view || mv_tex.image) {
        pvkQueueWaitIdle(g_queue);
        if (mv_view) pvkDestroyImageView(g_dev, mv_view, NULL);
        if (mv_tex.image) pvkDestroyImage(g_dev, mv_tex.image, NULL);
        if (mv_tex.mem) pvkFreeMemory(g_dev, mv_tex.mem, NULL);
        mv_view = VK_NULL_HANDLE;
    }
    mv_tex = (oa_tex){
        .w = w, .h = h, .depth = 1, .mips = 1, .layers = 1,
        .vkfmt = VK_FORMAT_R16G16_SFLOAT,
    };
    if (!make_image(&mv_tex, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, VK_IMAGE_TYPE_2D)) {
        logf_("MV target image creation failed %ux%u", w, h);
        return 0;
    }
    mv_view = make_view(&mv_tex, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16_SFLOAT,
                        VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    if (!mv_view) return 0;
    mv_w = w;
    mv_h = h;
    mv_sentinel_ready = 0;
    return 1;
}

static void mv_rotate_tables(void)
{
    mv_cb_prev = mv_cb_curr;
    mv_cb_curr = (mv_cb_curr + 1u) % MV_CB_RINGS;
    mv_hist_prev = mv_hist_curr;
    mv_hist_curr ^= 1u;
    memset(mv_head[mv_hist_curr], 0xff, sizeof(mv_head[mv_hist_curr]));
    mv_pool_n[mv_hist_curr] = 0;
    mv_cb_used[mv_cb_curr] = 0;
}

static void mv_snapshot_and_lookup(const oa_context *c, UINT n, UINT first, INT base)
{
    mv_draw_valid = 0;
    if (!c->rendering_motion || !c->vs || !mv_cb_ready[mv_cb_curr] || !mv_cb_ready[mv_cb_prev])
        return;
    if (!mv_head_inited) {
        memset(mv_head, 0xff, sizeof(mv_head));
        mv_head_inited = 1;
    }

    if (mv_active_frame != g_frame) {
        if (mv_active_frame != 0 && mv_ended_frame != mv_active_frame)
            mv_rotate_tables();
        mv_active_frame = g_frame;
    }

    uint64_t bk = 0xcbf29ce484222325ull;
    bk = mv_hash64(bk, (uint64_t)(uintptr_t)c->ib);
    bk = mv_hash64(bk, (uint64_t)(uintptr_t)c->vb[0]);
    bk = mv_hash64(bk, (uint64_t)c->vb_off[0]);
    bk = mv_hash64(bk, (uint64_t)c->ib_off);
    bk = mv_hash64(bk, (uint64_t)(uintptr_t)c->vs_cb[0]);
    bk = mv_hash64(bk, (uint64_t)(uintptr_t)c->vs);
    bk = mv_hash64(bk, (uint64_t)n);
    bk = mv_hash64(bk, (uint64_t)first);
    bk = mv_hash64(bk, (uint64_t)(int64_t)base);

    uint32_t align = (uint32_t)(g_ubo_align > 64 ? g_ubo_align : 256);
    uint32_t mask = c->vs->info.cb_mask & 0x3fffu;
    uint32_t cur_off[14] = {0};
    uint32_t cur_sz[14] = {0};
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
    uint8_t has_pos = 0;

    for (uint32_t m = mask; m; m &= m - 1u) {
        uint32_t s = (uint32_t)__builtin_ctz(m);
        oa_buffer *cb = c->vs_cb[s];
        if (cb && cb->size) {
            const uint8_t *cb_shadow = cb->rt_shadow ? cb->rt_shadow : cb->shadow;
            const uint8_t *src = cb->ring ? (cb->upload_data ? cb->upload_data : cb_shadow)
                                          : (cb->ngens ? (const uint8_t *)cb->gens[cb->cur].buffer.ptr : NULL);
            if (src) {
                uint32_t off = (mv_cb_used[mv_cb_curr] + align - 1u) & ~(align - 1u);
                if (off + cb->size <= MV_CB_RING_SIZE) {
                    memcpy(mv_cb_buf[mv_cb_curr].ptr + off, src, cb->size);
                    mv_cb_used[mv_cb_curr] = off + cb->size;
                    cur_off[s] = off;
                    cur_sz[s] = cb->size;
                    mv_stat_bytes += cb->size;
                    if (s == 4u && cb->size >= 64u) {
                        const float *f4 = (const float *)(mv_cb_buf[mv_cb_curr].ptr + off);
                        wx = f4[12];
                        wy = f4[13];
                        wz = f4[14];
                        has_pos = 1;
                    }
                } else if (!mv_stat_overflow) {
                    mv_stat_overflow = 1;
                    logf_("MV CB ring overflow at %u bytes", off + cb->size);
                }
            }
        }
    }

    uint32_t bucket = (uint32_t)bk & (MV_HASH_CAP - 1u);
    if (mv_pool_n[mv_hist_curr] < MV_MAX_DRAWS) {
        uint32_t idx = mv_pool_n[mv_hist_curr]++;
        MvHistEntry *cur_entry = &mv_pool[mv_hist_curr][idx];
        cur_entry->bk = bk;
        memcpy(cur_entry->off, cur_off, sizeof(cur_off));
        memcpy(cur_entry->size, cur_sz, sizeof(cur_sz));
        cur_entry->wx = wx;
        cur_entry->wy = wy;
        cur_entry->wz = wz;
        cur_entry->has_pos = has_pos;
        cur_entry->matched = 0;
        cur_entry->next = mv_head[mv_hist_curr][bucket];
        mv_head[mv_hist_curr][bucket] = (uint16_t)idx;
    }

    MvHistEntry *best = NULL;
    if (mv_ended_frame + 1 == g_frame) {
        float best_d2 = 100000.0f;
        for (uint16_t idx = mv_head[mv_hist_prev][bucket]; idx != 0xffffu; ) {
            MvHistEntry *e = &mv_pool[mv_hist_prev][idx];
            idx = e->next;
            if (e->matched || e->bk != bk) continue;
            if (has_pos && e->has_pos) {
                float dx = wx - e->wx, dy = wy - e->wy, dz = wz - e->wz;
                float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 <= best_d2) {
                    best_d2 = d2;
                    best = e;
                    if (d2 == 0.0f) break;
                }
            } else if (!has_pos && !e->has_pos) {
                best = e;
                break;
            }
        }
        if (best) best->matched = 1;
    }

    memset(mv_draw_prev_buf, 0, sizeof(mv_draw_prev_buf));
    memset(mv_draw_prev_off, 0, sizeof(mv_draw_prev_off));
    memset(mv_draw_prev_size, 0, sizeof(mv_draw_prev_size));
    for (uint32_t m = mask; m; m &= m - 1u) {
        uint32_t s = (uint32_t)__builtin_ctz(m);
        if (best && best->size[s] && best->size[s] == cur_sz[s]) {
            mv_draw_prev_buf[s] = mv_cb_buf[mv_cb_prev].buf;
            mv_draw_prev_off[s] = best->off[s];
            mv_draw_prev_size[s] = best->size[s];
        } else if (cur_sz[s]) {
            mv_draw_prev_buf[s] = mv_cb_buf[mv_cb_curr].buf;
            mv_draw_prev_off[s] = cur_off[s];
            mv_draw_prev_size[s] = cur_sz[s];
        }
    }
    ++mv_stat_draws;
    if (best) ++mv_stat_hits;
    mv_draw_valid = 1;
}

static void mv_end_frame(void)
{
    if (mv_active_frame != g_frame || mv_ended_frame == g_frame) return;
    mv_ended_frame = g_frame;
    ++mv_stat_frames;
    if ((mv_stat_frames % 600u) == 10u || (mv_stat_frames % 600u) == 0u) {
        logf_("MV_STATS frame=%llu draws=%llu hits=%llu (%.1f%%) cb_kb=%.1f res=%ux%u",
              (unsigned long long)g_frame,
              (unsigned long long)mv_stat_draws,
              (unsigned long long)mv_stat_hits,
              mv_stat_draws ? 100.0 * (double)mv_stat_hits / (double)mv_stat_draws : 0.0,
              (double)mv_cb_used[mv_cb_curr] / 1024.0,
              mv_w, mv_h);
    }
    mv_rotate_tables();
}
