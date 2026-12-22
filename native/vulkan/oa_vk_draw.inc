/* Part of oa_vk_fullscreen.c: draw calls. Included in place; not compiled on its own. */
/* ---- draw ---- */
static oa_tex *g_dummy2d, *g_dummycube, *g_dummy3d;
static oa_view *g_null2d, *g_nullcube, *g_null3d;
static oa_state *g_null_sampler;
static vk_buffer g_zero_ubo;

static long g_n_null_srv, g_n_dim_bad, g_n_no_view, g_c_push, g_c_vb, g_c_pipe, g_c_ib;
static int64_t g_t_draw, g_t_map, g_t_unmap;
static struct { const void *shader; uint32_t slot; long n; } g_nulls[24];
static uint32_t g_null_seen[64];

typedef struct {
    VkWriteDescriptorSet w[128];
    VkDescriptorImageInfo img[96];
    VkDescriptorBufferInfo buf[32];
    uint32_t dyn[32];
    uint64_t key[192];
    uint32_t nw, nimg, nbuf, nkey;
} desc_build;

/* Descriptor sets, reused whenever a draw needs the same textures, samplers and buffers. Constant buffer positions are dynamic offsets. */
#define DESC_TABLE (1u << 17)
#define DESC_POOL_SETS 32768u
typedef struct { uint32_t hash, nkey; uint64_t *key; VkDescriptorSet set; } desc_entry;
static desc_entry *g_desc;
static uint32_t g_desc_n;
static uint64_t g_desc_pool_epoch;
static VkDescriptorPool g_pool;
static struct { VkDescriptorPool pool; uint64_t frame; } g_old_pools[8];
static long g_c_set_miss, g_c_pools;

static void desc_new_pool(void) {
    VkDescriptorPoolSize sz[3];
    VkDescriptorPoolCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    uint32_t i;
    if (g_pool) {
        for (i = 0; i < 8; i++)
            if (!g_old_pools[i].pool) { g_old_pools[i].pool = g_pool; g_old_pools[i].frame = g_frame; break; }
        if (i == 8) logf_("too many retired descriptor pools");
    }
    sz[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; sz[0].descriptorCount = DESC_POOL_SETS * 8;
    sz[1].type = VK_DESCRIPTOR_TYPE_SAMPLER; sz[1].descriptorCount = DESC_POOL_SETS * 12;
    sz[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; sz[2].descriptorCount = DESC_POOL_SETS * 12;
    ci.maxSets = DESC_POOL_SETS;
    ci.poolSizeCount = 3;
    ci.pPoolSizes = sz;
    if (pvkCreateDescriptorPool(g_dev, &ci, NULL, &g_pool)) logf_("descriptor pool failed");
    if (!g_desc) g_desc = calloc(DESC_TABLE, sizeof(desc_entry));
    for (i = 0; i < DESC_TABLE; i++) {
        free(g_desc[i].key);
        g_desc[i].key = NULL;
    }
    g_desc_n = 0;
    ++g_desc_pool_epoch;
    g_c_pools++;
}

static void desc_retire_pools(void) {
    uint32_t i;
    for (i = 0; i < 8; i++)
        if (g_old_pools[i].pool && g_old_pools[i].frame + FRAMES + 2 < g_frame && g_old_pools[i].frame <= g_done_frame) {
            pvkDestroyDescriptorPool(g_dev, g_old_pools[i].pool, NULL);
            g_old_pools[i].pool = VK_NULL_HANDLE;
        }
}

static void add_descriptor_write(desc_build *d, uint32_t binding,
                                 VkDescriptorType type, const VkDescriptorBufferInfo *buffer,
                                 const VkDescriptorImageInfo *image) {
    d->w[d->nw++] = (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstBinding = binding,
        .descriptorCount = 1,
        .descriptorType = type,
        .pBufferInfo = buffer,
        .pImageInfo = image
    };
}

/* Keys and resource values are gathered in binding order. On a cache miss
   materialize the Vulkan update using that same snapshot. */
static void emit_stage_writes(desc_build *d, const oa_shader_info *i,
                              uint32_t *buffer, uint32_t *image, int prev_cbs) {
    for (uint32_t mask = i->cb_mask & 0xffffu; mask; mask &= mask - 1)
        add_descriptor_write(d, i->binding_base + OA_BIND_CB + __builtin_ctz(mask),
                             VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, &d->buf[(*buffer)++], NULL);
    if (prev_cbs) {
        for (uint32_t mask = i->cb_mask & 0xffffu; mask; mask &= mask - 1)
            add_descriptor_write(d, i->binding_base + OA_BIND_PREV_CB + __builtin_ctz(mask),
                                 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, &d->buf[(*buffer)++], NULL);
    }
    for (uint32_t mask = i->sampler_mask & 0xffffu; mask; mask &= mask - 1)
        add_descriptor_write(d, i->binding_base + OA_BIND_SAMPLER + __builtin_ctz(mask),
                             VK_DESCRIPTOR_TYPE_SAMPLER, NULL, &d->img[(*image)++]);
    for (uint32_t mask = i->texture_mask; mask; mask &= mask - 1)
        add_descriptor_write(d, i->binding_base + OA_BIND_TEXTURE + __builtin_ctz(mask),
                             VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, NULL, &d->img[(*image)++]);
}

static VkDescriptorSet desc_get(const prog_entry *prog, desc_build *d, int lazy) {
    uint32_t h = 2166136261u, i, m = DESC_TABLE - 1, at;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorSet set = VK_NULL_HANDLE;
    d->key[d->nkey++] = (uint64_t)prog->dsl;
    for (i = 0; i < d->nkey; i++) h = (h ^ (uint32_t)d->key[i] ^ (uint32_t)(d->key[i] >> 32)) * 16777619u;
    at = h & m;
    while (g_desc[at].key) {
        if (g_desc[at].hash == h && g_desc[at].nkey == d->nkey && !memcmp(g_desc[at].key, d->key, d->nkey * 8)) {
            static int lazy_seen;
            if (lazy && !lazy_seen) { lazy_seen = 1; logf_("draw descriptor cache hit skipped writes"); }
            return g_desc[at].set;
        }
        at = (at + 1) & m;
    }
    if (g_desc_n >= DESC_POOL_SETS - 1) {
        desc_new_pool();
        at = h & m;
    }
    ai.descriptorPool = g_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &prog->dsl;
    if (pvkAllocateDescriptorSets(g_dev, &ai, &set)) {
        desc_new_pool();
        at = h & m;
        ai.descriptorPool = g_pool;
        if (pvkAllocateDescriptorSets(g_dev, &ai, &set)) { logf_("descriptor set allocation failed"); return VK_NULL_HANDLE; }
    }
    if (lazy) {
        uint32_t buffer = 0, image = 0;
        if (prog->ps) emit_stage_writes(d, &prog->ps->info, &buffer, &image, 0);
        emit_stage_writes(d, &prog->vs->info, &buffer, &image, prog->use_motion);
    }
    for (i = 0; i < d->nw; i++) d->w[i].dstSet = set;
    if (d->nw) pvkUpdateDescriptorSets(g_dev, d->nw, d->w, 0, NULL);
    g_desc[at].hash = h;
    g_desc[at].nkey = d->nkey;
    g_desc[at].key = malloc(d->nkey * 8);
    memcpy(g_desc[at].key, d->key, d->nkey * 8);
    g_desc[at].set = set;
    g_desc_n++;
    g_c_set_miss++;
    return set;
}

#include "oa_af.inc"
#include "veil_native_scaling.h"

typedef struct {
    uint64_t frame;
    int valid;
    float curr_vp[16];
    float curr_cam[3];
    int have_cam;
    float jitter[2];
    oa_tex *depth_tex;
} OaSgsr2FrameState;

static OaSgsr2FrameState sgsr2_state;
static int sgsr2_force_v1;
static int sgsr2_no_jitter;
static float sgsr2_jitter_scale = 1.0f;
static int sgsr2_is_enabled_for_frame(void);

static float sgsr2_halton(unsigned index, unsigned base)
{
    float f = 1.0f, r = 0.0f;
    while (index > 0) {
        f /= (float)base;
        r += f * (float)(index % base);
        index /= base;
    }
    return r;
}

static void sgsr2_current_jitter(float out[2])
{
    if (sgsr2_no_jitter == 1) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        return;
    }
    unsigned phase = (unsigned)((g_frame & 15u) + 1u);
    out[0] = (sgsr2_halton(phase, 2u) - 0.5f) * sgsr2_jitter_scale;
    out[1] = (sgsr2_halton(phase, 3u) - 0.5f) * sgsr2_jitter_scale;
}

static void sgsr2_capture_camera(const oa_context *c, oa_buffer *x)
{
    if ((sgsr2_state.frame == g_frame && sgsr2_state.valid) ||
        !sgsr2_is_enabled_for_frame() || c != g_ctx || !x || x->size < 64 ||
        !c->dsv || !c->dsv->tex || !c->dsv->tex->is_depth ||
        c->dsv->tex->w != region_ceiling_width || c->dsv->tex->h != region_ceiling_height ||
        c->dsv->tex->region_level != render_region_level ||
        !c->rtv[0] || c->rtv[0]->tex->is_backbuffer ||
        c->rtv[0]->tex->w != region_ceiling_width || c->rtv[0]->tex->h != region_ceiling_height)
        return;

    const uint8_t *base_shadow = x->rt_shadow ? x->rt_shadow : x->shadow;
    const uint8_t *source = x->ring ? (x->upload_data ? x->upload_data : base_shadow)
                                    : (x->ngens ? (const uint8_t *)x->gens[x->cur].buffer.ptr : NULL);
    if (!source) return;

    float m[16];
    if (x->size == 1296) {
        memcpy(m, source, sizeof(m));
        if (!(isfinite(m[0]) && fabsf(m[0]) > 0.01f && fabsf(m[0]) < 100.0f &&
              isfinite(m[5]) && fabsf(m[5]) > 0.01f && fabsf(m[5]) < 100.0f &&
              isfinite(m[10]) && fabsf(m[10]) > 0.001f && fabsf(m[10]) < 100.0f &&
              fabsf(m[15]) < 1e-3f &&
              (fabsf(m[11]) > 0.1f || fabsf(m[14]) > 0.01f)))
            return;
        sgsr2_no_jitter = 1;
        sgsr2_state.frame = g_frame;
        sgsr2_state.valid = 1;
        memcpy(sgsr2_state.curr_vp, m, sizeof(m));
        sgsr2_current_jitter(sgsr2_state.jitter);
        sgsr2_state.depth_tex = c->dsv->tex;
        sgsr2_state.have_cam = 0;
        return;
    }

    if (x->size < 192) return;
    memcpy(m, source + 128, sizeof(m));
    float fwd_len2 = m[3] * m[3] + m[7] * m[7] + m[11] * m[11];
    if (!(fabsf(m[12]) < 1e-4f && fabsf(m[13]) < 1e-4f && fabsf(m[15]) < 1e-4f &&
          fabsf(m[14]) > 1.0f && fabsf(m[14]) < 1000.0f &&
          fwd_len2 > 0.8f && fwd_len2 < 1.25f &&
          fabsf(m[2] - m[3]) < 0.05f &&
          fabsf(m[6] - m[7]) < 0.05f &&
          fabsf(m[10] - m[11]) < 0.05f))
        return;

    sgsr2_state.frame = g_frame;
    sgsr2_state.valid = 1;
    memcpy(sgsr2_state.curr_vp, m, sizeof(m));
    sgsr2_current_jitter(sgsr2_state.jitter);
    sgsr2_state.depth_tex = c->dsv->tex;
    oa_buffer *cb3 = c->vs_cb[3];
    if (cb3 && cb3->size >= 32) {
        const uint8_t *raw3_shadow = cb3->rt_shadow ? cb3->rt_shadow : cb3->shadow;
        const uint8_t *raw3 = cb3->ring ? (cb3->upload_data ? cb3->upload_data : raw3_shadow)
                                        : (cb3->ngens ? (const uint8_t *)cb3->gens[cb3->cur].buffer.ptr : NULL);
        if (raw3) {
            memcpy(sgsr2_state.curr_cam, raw3 + 16, sizeof(sgsr2_state.curr_cam));
            sgsr2_state.have_cam = 1;
        } else {
            sgsr2_state.have_cam = 0;
        }
    } else {
        sgsr2_state.have_cam = 0;
    }
}

static void write_stage(desc_build *d, const oa_shader_info *i, oa_buffer **cbs,
                    oa_view **srv, oa_state **smp, int eager, int uniforms_only, const oa_shader *shader, int af_material,
                    const oa_context *ctx, int prev_cbs) {
    for (uint32_t mask = i->cb_mask & 0xffffu; mask; mask &= mask - 1) {
        uint32_t s = __builtin_ctz(mask);
        VkDescriptorBufferInfo *b = &d->buf[d->nbuf++];
        oa_buffer *x = s < 14 ? cbs[s] : NULL;
        if (eager)
            add_descriptor_write(d, i->binding_base + OA_BIND_CB + s,
                                 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, b, NULL);
        if (x && x->ring) {
            if (x->ring_frame != g_frame || x->dirty) {
                void *p = ring_alloc(x->size, &x->ring_buf, &x->ring_off);
                /* The previous frame's slot is valid as a CPU source only.
                   Never reference it from this frame's GPU commands. */
                const uint8_t *base_shadow = x->rt_shadow ? x->rt_shadow : x->shadow;
                const uint8_t *source = x->upload_data ? x->upload_data : base_shadow;
                memcpy(p, source, x->size);
                ++upload_draw_copies;
                upload_draw_bytes += x->size;
                x->upload_written = 0;
                x->ring_frame = g_frame;
                x->dirty = 0;
            } else if (x->upload_written) {
                ++upload_skipped_copies;
                upload_skipped_bytes += x->upload_written;
                x->upload_written = 0;
            }
            b->buffer = x->ring_buf;
            b->offset = 0;
            b->range = x->size;
            d->dyn[d->nbuf - 1] = x->ring_off;
        } else if (x) {
            b->buffer = x->gens[x->cur].buffer.buf;
            b->offset = 0;
            b->range = x->size;
            d->dyn[d->nbuf - 1] = 0;
            x->gens[x->cur].last_used = g_frame;
        } else {
            b->buffer = g_zero_ubo.buf;
            b->offset = 0;
            b->range = 65536;
            d->dyn[d->nbuf - 1] = 0;
        }
        if (!i->is_pixel && (s == 2 || s == 4) && x)
            sgsr2_capture_camera(ctx, x);
        if (pass_frames) {
            pass_constants = audit_hash(pass_constants, x ? x->size : 0);
            if (x) {
                const uint8_t *base_shadow = x->rt_shadow ? x->rt_shadow : x->shadow;
                const void *data = x->ring ?
                    (x->upload_data ? x->upload_data : base_shadow) : x->gens[x->cur].buffer.ptr;
                pass_constants = audit_bytes(pass_constants, data, x->size);
            }
        }
        if (!uniforms_only) {
            d->key[d->nkey++] = (uint64_t)b->buffer;
            d->key[d->nkey++] = b->range;
        }
    }
    if (prev_cbs) {
        for (uint32_t mask = i->cb_mask & 0xffffu; mask; mask &= mask - 1) {
            uint32_t s = __builtin_ctz(mask);
            VkDescriptorBufferInfo *b = &d->buf[d->nbuf++];
            if (eager)
                add_descriptor_write(d, i->binding_base + OA_BIND_PREV_CB + s,
                                     VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, b, NULL);
            if (s < 14 && mv_draw_valid && mv_draw_prev_buf[s]) {
                b->buffer = mv_draw_prev_buf[s];
                b->offset = 0;
                b->range = mv_draw_prev_size[s];
                d->dyn[d->nbuf - 1] = mv_draw_prev_off[s];
            } else {
                b->buffer = g_zero_ubo.buf;
                b->offset = 0;
                b->range = 65536;
                d->dyn[d->nbuf - 1] = 0;
            }
            if (!uniforms_only) {
                d->key[d->nkey++] = (uint64_t)b->buffer;
                d->key[d->nkey++] = b->range;
            }
        }
    }
    if (uniforms_only) return;
    for (uint32_t mask = i->sampler_mask & 0xffffu; mask; mask &= mask - 1) {
        uint32_t s = __builtin_ctz(mask);
        VkDescriptorImageInfo *g = &d->img[d->nimg++];
        VkSampler sampler = smp[s] ? smp[s]->sampler : g_null_sampler->sampler;
        if (af_material && smp[s] && smp[s]->af_sampler[0] && af_is_material(shader, s, srv)) {
            ++af_active_draws;
            unsigned stock = smp[s]->desc[0] & 0x40u ? smp[s]->desc[5] : 1;
            if (stock <= 16) af_stock_mask |= 1u << stock;
            if (af_requested && smp[s]->af_sampler[af_requested == 16])
                sampler = smp[s]->af_sampler[af_requested == 16];
            if (ctx && ctx->region_extent.width < region_ceiling_width &&
                render_region_level >= 1 && render_region_level <= 3 &&
                veil_upscaler_mode(NULL) != OA_UPSCALE_NONE &&
                smp[s]->lod_sampler[render_region_level - 1])
                sampler = smp[s]->lod_sampler[render_region_level - 1];
        }
        *g = (VkDescriptorImageInfo){.sampler = sampler};
        if (eager)
            add_descriptor_write(d, i->binding_base + OA_BIND_SAMPLER + s,
                                 VK_DESCRIPTOR_TYPE_SAMPLER, NULL, g);
        if (pass_frames) pass_textures = audit_hash(pass_textures, (uint64_t)g->sampler);
        d->key[d->nkey++] = (uint64_t)g->sampler;
    }
    for (uint32_t mask = i->texture_mask; mask; mask &= mask - 1) {
        uint32_t s = __builtin_ctz(mask);
        VkDescriptorImageInfo *g = &d->img[d->nimg++];
        oa_view *v = srv[s];
        if (!v || !v->view) {
            int ni;
            if (v) g_n_no_view++;
            else g_n_null_srv++;
            for (ni = 0; ni < 24; ni++) {
                if (!g_nulls[ni].shader) {
                    g_nulls[ni].shader = i;
                    g_nulls[ni].slot = s;
                    logf_("texture slot unbound: %s shader %p t%u dim %d, view object %p", i->is_pixel ? "pixel" : "vertex", (const void *)i, s, i->texture_dim[s], (void *)v);
                }
                if (g_nulls[ni].shader == i && g_nulls[ni].slot == s) { g_nulls[ni].n++; break; }
            }
            v = i->texture_dim[s] == 6 ? g_nullcube : i->texture_dim[s] == 5 ? g_null3d : g_null2d;
        } else {
            int want = i->texture_dim[s], have = v->tex->type3d ? 5 : v->tex->layers == 6 ? 6 : 3;
            if (want != have) {
                uint32_t key = (uint32_t)want * 16u + (uint32_t)have, h;
                g_n_dim_bad++;
                for (h = 0; h < 64 && g_null_seen[h] && g_null_seen[h] != key; h++) {}
                if (h < 64 && !g_null_seen[h]) { g_null_seen[h] = key; logf_("texture dimension mismatch: shader wants %d, bound %ux%u layers %u", want, v->tex->w, v->tex->h, v->tex->layers); }
                v = want == 6 ? g_nullcube : want == 5 ? g_null3d : g_null2d;
            }
        }
        VkImageLayout srv_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (v->tex) {
            if (ctx && ctx->dsv && ctx->dsv->tex == v->tex)
                srv_layout = dsv_image_layout(ctx->dsv->dsv_flags, v->tex->has_stencil);
            else if (ctx && tex_bound_as_rtv(ctx, v->tex))
                srv_layout = VK_IMAGE_LAYOUT_GENERAL;
        }
        *g = (VkDescriptorImageInfo){.imageView = v->view, .imageLayout = srv_layout};
        if (eager)
            add_descriptor_write(d, i->binding_base + OA_BIND_TEXTURE + s,
                                 VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, NULL, g);
        if (pass_frames) pass_textures = audit_hash(pass_textures, v->uid);
        d->key[d->nkey++] = (uint64_t)v->uid | ((uint64_t)srv_layout << 32);
    }
}

static long g_n_draw, g_n_skip_vs, g_n_skip_rt, g_n_skip_pipe, g_n_skip_ib, g_n_skip_query, g_n_query_kept;

static void draw_descriptors(oa_context *c, desc_build *d, int eager, int uniforms_only) {
    d->nw = d->nimg = d->nbuf = d->nkey = 0;
    if (pass_frames) pass_constants = pass_textures = UINT64_C(14695981039346656037);
    /* Pixel bindings precede vertex bindings in the dynamic-offset array. */
    if (c->ps) write_stage(d, &c->ps->info, c->ps_cb, c->ps_srv, c->ps_smp, eager, uniforms_only, c->ps,
                            c->dsv && c->rtv[0] && !c->rtv[0]->tex->is_backbuffer, c, 0);
    write_stage(d, &c->vs->info, c->vs_cb, c->vs_srv, c->vs_smp, eager, uniforms_only, c->vs, 0, c, c->rendering_motion);
}

/* D3D11 discards depth (and stencil) writes through a read-only depth-stencil
   view. Mirror that with a twin of the depth state whose writes are disabled,
   so the pipeline never writes an image the pass may also be sampling. The twin
   is a distinct state, so it gets its own pipeline and prepared recipe. */
static oa_state *pipeline_depth_state(oa_context *c)
{
    static oa_state default_state[3];
    const uint32_t ro = c->dsv ? c->dsv->dsv_flags & (DSV_READ_ONLY_DEPTH | DSV_READ_ONLY_STENCIL) : 0;
    if (!ro) return c->depth;
    oa_state *twin = c->depth ? c->depth->read_only[ro - 1] : &default_state[ro - 1];
    if (twin && twin->o.kind == K_DEPTH) return twin; /* already built */
    if (c->depth && !twin) {
        twin = calloc(1, sizeof(*twin));
        if (!twin) return c->depth;
        c->depth->read_only[ro - 1] = twin;
    }
    if (c->depth) memcpy(twin->desc, c->depth->desc, sizeof(twin->desc));
    else {
        twin->desc[0] = 1; /* D3D11 default: depth test on, LESS, stencil off */
        twin->desc[2] = 2;
    }
    if (ro & DSV_READ_ONLY_DEPTH) twin->desc[1] = 0;            /* DepthWriteMask */
    if (ro & DSV_READ_ONLY_STENCIL) twin->desc[4] &= ~0xff00u;  /* StencilWriteMask */
    twin->o.kind = K_DEPTH;
    return twin;
}

static VkPipeline draw_pipeline(oa_context *c, int fast) {
    pipe_key k = {0};
    k.vs = c->vs; k.ps = c->ps; k.layout = c->layout;
    k.blend = c->blend; k.depth = pipeline_depth_state(c); k.raster = c->raster; k.topology = c->topology;
    for (uint32_t i = 0; i < 8; ++i)
        k.rt[i] = c->rtv[i] ? c->rtv[i]->format : VK_FORMAT_UNDEFINED;
    if (c->rendering_motion) k.rt[0] = VK_FORMAT_R16G16_SFLOAT;
    k.ds = c->dsv ? c->dsv->format : VK_FORMAT_UNDEFINED;
    k.use_regions = (uint32_t)shader_uses_regions();
    k.use_motion = (uint32_t)c->rendering_motion;
    VkPipeline p = get_pipeline(c, &k, fast);
    c->pipeline_inputs_dirty = !p;
    return p;
}

static void texture_regions(const oa_shader *shader, oa_view *const *views, uint32_t regions[2])
{
    regions[0] = regions[1] = 0;
    if (!shader) return;
    for (uint32_t mask = shader->info.texture_mask; mask; mask &= mask - 1) {
        unsigned slot = __builtin_ctz(mask);
        const oa_view *view = views[slot];
        if (view && view->view && !view->level && view->tex->region_level &&
            shader->info.texture_dim[slot] == 3) {
            if (view->tex->region_level & 1u) regions[0] |= 1u << slot;
            if (view->tex->region_level & 2u) regions[1] |= 1u << slot;
        }
    }
}

static void push_render_regions(oa_context *c, VkCommandBuffer cmd, VkPipelineLayout layout)
{
    if (!shader_uses_regions()) return;
    if (render_regions_epoch && (c->region_bindings_epoch != render_regions_epoch ||
                                 c->region_material_epoch != c->material_epoch)) {
        texture_regions(c->vs, c->vs_srv, c->region_state.vertex_regions);
        texture_regions(c->ps, c->ps_srv, c->region_state.pixel_regions);
        c->region_bindings_epoch = render_regions_epoch;
        c->region_material_epoch = c->material_epoch;
    }
    if (sgsr2_is_enabled_for_frame() && sgsr2_no_jitter != 1 && c == g_ctx &&
        c->region_extent.width < region_ceiling_width &&
        c->dsv && c->dsv->tex && c->dsv->tex->is_depth &&
        c->dsv->tex->w == region_ceiling_width && c->dsv->tex->h == region_ceiling_height &&
        c->dsv->tex->region_level == render_region_level &&
        !(c->dsv->dsv_flags & DSV_READ_ONLY_DEPTH) &&
        c->depth && c->depth->desc[0]) {
        float jit[2];
        sgsr2_current_jitter(jit);
        c->region_state.jitter_clip[0] = 2.0f * jit[0] / (float)c->region_extent.width;
        c->region_state.jitter_clip[1] = -2.0f * jit[1] / (float)c->region_extent.height;
    } else {
        c->region_state.jitter_clip[0] = 0.0f;
        c->region_state.jitter_clip[1] = 0.0f;
    }
    if (!c->regions_pushed || memcmp(&c->pushed_regions, &c->region_state, sizeof(c->region_state))) {
        pvkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                            0, sizeof(c->region_state), &c->region_state);
        c->pushed_regions = c->region_state;
        c->regions_pushed = 1;
    }
}

static void flush_srv_pending_clears(oa_context *c, const oa_shader *shader, oa_view *const *views) {
    if (!shader) return;
    for (uint32_t mask = shader->info.texture_mask; mask; mask &= mask - 1) {
        oa_view *v = views[__builtin_ctz(mask)];
        if (!v || !v->tex || !v->tex->image) continue;
        oa_tex *t = v->tex;
        if (t->pending_clear_color || t->pending_clear_depth || t->pending_clear_stencil) {
            end_rendering(c);
            flush_pending_clear(g_cur->cmd, t);
        }
        VkImageLayout want = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (c->dsv && c->dsv->tex == t)
            want = dsv_image_layout(c->dsv->dsv_flags, t->has_stencil);
        else if (tex_bound_as_rtv(c, t))
            want = VK_IMAGE_LAYOUT_GENERAL;
        if (t->layout != want) {
            end_rendering(c);
            transition_tex(g_cur->cmd, t, want);
        }
    }
}

volatile int oa_vk_prep_stage;

static int prepare_draw(oa_context *c, UINT n, UINT first, INT base, int is_indexed) {
    VkCommandBuffer cmd;
    VkPipeline p;
    uint32_t i;
    static desc_build d;
    if (c->deferred) return 0;
    if (c->q_active) g_n_query_kept++;
    if (!c->vs) { g_n_skip_vs++; return 0; }
    if (!c->rtv[0] && !c->dsv) { g_n_skip_rt++; return 0; }
    if (c->rtv[0] && !c->rtv[0]->view) { g_n_skip_rt++; return 0; }
    if (!c->rtv[0] && c->dsv && !c->dsv->view) { g_n_skip_rt++; return 0; }
    flush_srv_pending_clears(c, c->vs, c->vs_srv);
    flush_srv_pending_clears(c, c->ps, c->ps_srv);
    if (short_render_waits && c->rendering && !c->rendering_waits_for_vertex &&
        c->vs->info.texture_mask && vertex_reads_render_target(c))
        end_rendering(c);
    oa_vk_prep_stage = 1;
    begin_rendering(c);
    if (c->rendering_motion && is_indexed)
        mv_snapshot_and_lookup(c, n, first, base);
    else
        mv_draw_valid = 0;
    cmd = g_cur->cmd;
    int use_regions = shader_uses_regions();
    if (use_regions != c->last_use_regions) {
        c->last_use_regions = use_regions;
        c->pipeline_inputs_dirty = 1;
    }
    if (c->rendering_motion != c->last_use_motion) {
        c->last_use_motion = c->rendering_motion;
        c->pipeline_inputs_dirty = 1;
    }
    const int fast = __atomic_load_n(&oa_fast_draw_preparation, __ATOMIC_RELAXED);
    const int batch = fast && __atomic_load_n(&oa_fast_pass_batches, __ATOMIC_RELAXED);
    if (batch && !c->pipeline_inputs_dirty && c->selected_pipe && c->selected_pipe->p) {
        p = c->selected_pipe->p;
        ++batch_pipeline_reused;
        if (pass_frames && draw_pipeline(c, fast) != p)
            rt_fatal("reused pipeline differs from full lookup");
    } else {
        oa_vk_prep_stage = 2;
        p = draw_pipeline(c, fast);
    }
    if (!p) { oa_vk_prep_stage = 0; g_n_skip_pipe++; return 0; }
    g_n_draw++;
    if (!c->pipeline_valid || p != c->last_pipeline) {
        oa_vk_prep_stage = 3;
        pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        g_c_pipe++;
        c->last_pipeline = p;
        c->pipeline_valid = 1;
    }
    if (!c->cache_valid) {
        memset(&c->set_vp, 0, sizeof(c->set_vp));
        memset(&c->set_scissor, 0, sizeof(c->set_scissor));
        c->set_stencil = 0xffffffffu;
        c->set_blend[0] = -1.0f;
        memset(c->set_vb, 0, sizeof(c->set_vb));
        c->set_ib = VK_NULL_HANDLE;
        c->set_layout = VK_NULL_HANDLE;
        c->set_desc = VK_NULL_HANDLE;
        c->regions_pushed = 0;
        c->cache_valid = 1;
    }
    {
        float sx = 1.0f / c->region_state.position_to_logical[0];
        float sy = 1.0f / c->region_state.position_to_logical[1];
        if (c->dsv && c->dsv->tex && c->dsv->tex->shadow_scale > 1 &&
            (!c->rtv[0] || (c->rtv[0]->tex && c->rtv[0]->tex->shadow_scale == c->dsv->tex->shadow_scale))) {
            sx *= (float)c->dsv->tex->shadow_scale;
            sy *= (float)c->dsv->tex->shadow_scale;
        }
        VkViewport vp = c->vp;
        if (c->have_vp) {
            vp.x *= sx;
            vp.y *= sy;
            vp.width *= sx;
            vp.height *= sy;
            if (memcmp(&vp, &c->set_vp, sizeof(vp))) {
                pvkCmdSetViewport(cmd, 0, 1, &vp);
                c->set_vp = vp;
            }
        }
        VkRect2D r = {{0, 0}, c->region_extent};
        if (c->raster && c->raster->desc[7] && c->have_scissor) {
            if (sx == 1.0f && sy == 1.0f) {
                r = c->scissor;
            } else {
                r.offset.x = (int32_t)floorf(c->scissor.offset.x * sx);
                r.offset.y = (int32_t)floorf(c->scissor.offset.y * sy);
                r.extent.width = (uint32_t)ceilf((c->scissor.offset.x + (float)c->scissor.extent.width) * sx) - r.offset.x;
                r.extent.height = (uint32_t)ceilf((c->scissor.offset.y + (float)c->scissor.extent.height) * sy) - r.offset.y;
            }
        }
        if (memcmp(&r, &c->set_scissor, sizeof(r))) { pvkCmdSetScissor(cmd, 0, 1, &r); c->set_scissor = r; }
    }
    if (c->stencil_ref != c->set_stencil) { pvkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, c->stencil_ref); c->set_stencil = c->stencil_ref; }
    if (memcmp(c->blend_factor, c->set_blend, 16)) { pvkCmdSetBlendConstants(cmd, c->blend_factor); memcpy(c->set_blend, c->blend_factor, 16); }
    {
        VkBuffer bufs[5];
        VkDeviceSize offs[5], strides[5];
        int changed = 0;
        for (i = 0; i < 4; i++) {
            oa_buffer *b = c->vb[i];
            if (b && !b->ring) {
                bufs[i] = b->gens[b->cur].buffer.buf;
                offs[i] = c->vb_off[i];
                strides[i] = c->vb_stride[i];
                b->gens[b->cur].last_used = g_frame;
            } else {
                bufs[i] = g_zero_ubo.buf;
                offs[i] = 0;
                strides[i] = 0;
            }
            if (bufs[i] != c->set_vb[i] || offs[i] != c->set_off[i] || strides[i] != c->set_stride[i]) changed = 1;
        }
        bufs[4] = g_zero_ubo.buf;
        offs[4] = 0;
        strides[4] = 0;
        if (bufs[4] != c->set_vb[4] || offs[4] != c->set_off[4] || strides[4] != c->set_stride[4]) changed = 1;
        if (changed) {
            /* No sizes: VK_WHOLE_SIZE in pSizes needs maintenance5, which isn't enabled.
               Mesa drivers can treat it as a literal size and read past the buffer. */
            oa_vk_prep_stage = 4;
            pvkCmdBindVertexBuffers2(cmd, 0, 5, bufs, offs, NULL, strides);
            g_c_vb++;
            memcpy(c->set_vb, bufs, sizeof(bufs));
            memcpy(c->set_off, offs, sizeof(offs));
            memcpy(c->set_stride, strides, sizeof(strides));
        }
    }
    const prog_entry *prog = fast ? c->selected_pipe->program : program_of(c->vs, c->ps, c->rendering_motion);
    oa_vk_prep_stage = 5;
    push_render_regions(c, cmd, prog->layout);
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (batch && c->cached_material_set && c->cached_program == prog &&
        c->cached_material_epoch == c->material_epoch && c->cached_pool_epoch == g_desc_pool_epoch &&
        c->cached_af_generation == af_generation) {
        draw_descriptors(c, &d, 0, 1);
        if (d.nbuf == c->cached_uniform_count &&
            !memcmp(d.buf, c->cached_uniforms, d.nbuf * sizeof(d.buf[0]))) {
            set = c->cached_material_set;
            ++batch_descriptor_reused;
            if (pass_frames) {
                uint32_t offsets[32], count = d.nbuf;
                memcpy(offsets, d.dyn, count * sizeof(offsets[0]));
                draw_descriptors(c, &d, 0, 0);
                if (desc_get(prog, &d, 1) != set || d.nbuf != count ||
                    memcmp(offsets, d.dyn, count * sizeof(offsets[0])))
                    rt_fatal("reused descriptor differs from full lookup");
                ++batch_verified;
            }
        }
    }
    if (!set) {
        draw_descriptors(c, &d, !fast, 0);
        if (d.nbuf || d.nimg) {
            oa_vk_prep_stage = 6;
            set = desc_get(prog, &d, fast);
            if (batch && set) {
                c->cached_program = prog;
                c->cached_material_epoch = c->material_epoch;
                c->cached_af_generation = af_generation;
                c->cached_pool_epoch = g_desc_pool_epoch;
                c->cached_material_set = set;
                c->cached_uniform_count = d.nbuf;
                memcpy(c->cached_uniforms, d.buf, d.nbuf * sizeof(d.buf[0]));
            }
        }
    }
    if (set) {
        if (set != c->set_desc || prog->layout != c->set_layout || d.nbuf != c->set_ndyn || memcmp(d.dyn, c->set_dyn, d.nbuf * 4)) {
            oa_vk_prep_stage = 7;
            pvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, prog->layout, 0, 1, &set, d.nbuf, d.dyn);
            g_c_push++;
            c->set_desc = set;
            c->set_layout = prog->layout;
            c->set_ndyn = d.nbuf;
            memcpy(c->set_dyn, d.dyn, d.nbuf * 4);
        }
    }
    oa_vk_prep_stage = 0;
    return 1;
}

static int pred_skips(const oa_context *c) {
    const oa_pred *p = c->pred;
    if (!p || !g_cull || p->visible || p->tested_frame + 8 < g_frame) return 0;
    g_n_culled++;
    return 1;
}

/* Hidden objects are tested every frame. Visible ones only every 4th, since each test costs two Vulkan calls. */
static int query_begin(oa_context *c) {
    oa_pred *p = c->q_active;
    oa_frame *f = g_cur;
    uint32_t i;
    if (!p) return 0;
    if (p->visible && ((g_frame + ((uintptr_t)p >> 6)) & 3)) { g_n_test_skipped++; return 0; }
    if (!g_cull && __atomic_load_n(&oa_fast_pass_batches, __ATOMIC_RELAXED)) {
        ++batch_queries_omitted;
        return 0;
    }
    if (f->qused >= QUERY_MAX) return 0;
    i = f->qused++;
    f->qlist[i] = p;
    pvkCmdBeginQuery(f->cmd, f->qpool, i, 0);
    g_n_tests++;
    return 1;
}
static void query_end(void) { pvkCmdEndQuery(g_cur->cmd, g_cur->qpool, g_cur->qused - 1); }

#include "oa_hdr_shaders.h"

static VkShaderModule hdr_module(const uint32_t *words, size_t size)
{
    VkShaderModule shader = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = size;
    info.pCode = words;
    if (pvkCreateShaderModule(g_dev, &info, NULL, &shader) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return shader;
}

static VkPipeline fullscreen_pipeline_n(uint32_t count, const VkFormat *formats,
                                        VkShaderModule vertex_module,
                                        VkShaderModule fragment, VkPipelineLayout layout)
{
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (!count || count > 2) return VK_NULL_HANDLE;
    VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = count;
    rendering.pColorAttachmentFormats = formats;
    const VkPipelineShaderStageCreateInfo stages[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex_module, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main"},
    };
    const VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    const VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f,
    };
    const VkPipelineMultisampleStateCreateInfo sample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineColorBlendAttachmentState attachments[2] = {
        {.colorWriteMask = 0xf},
        {.colorWriteMask = 0xf},
    };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = count, .pAttachments = attachments,
    };
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = states,
    };
    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &sample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    if (g_pcache) pthread_mutex_lock(&g_pcache_lock);
    VkResult result = pvkCreateGraphicsPipelines(g_dev, g_pcache, 1, &info, NULL, &pipeline);
    if (g_pcache) pthread_mutex_unlock(&g_pcache_lock);
    if (result != VK_SUCCESS) logf_("Fullscreen pipeline failed format=%d count=%u result=%d", formats[0], count, result);
    return result == VK_SUCCESS ? pipeline : VK_NULL_HANDLE;
}

static VkPipeline fullscreen_pipeline(VkFormat format, VkShaderModule vertex_module,
                                      VkShaderModule fragment, VkPipelineLayout layout)
{
    return fullscreen_pipeline_n(1, &format, vertex_module, fragment, layout);
}

static VkImageView hdr_texture_view(oa_tex *texture)
{
    if (!texture->hdr_view)
        texture->hdr_view = make_view(texture, VK_IMAGE_VIEW_TYPE_2D, texture->vkfmt,
                                      texture->is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                                      0, 1, 0, 1, 0);
    return texture->hdr_view;
}

static int sgsr2_is_enabled_for_frame(void)
{
    return render_region_level != OA_RESOLUTION_FULL &&
           !sgsr2_force_v1 && veil_upscaler_mode(NULL) == OA_UPSCALE_SGSR2;
}

static int oa_upscale_region_to_backbuffer(oa_context *c, oa_tex *src, oa_tex *dst);
static int oa_rcas_pre_ui_to_backbuffer(oa_context *c, oa_tex *src, oa_tex *dst, float sharpness);

static void draw_i(oa_context *c, UINT n, UINT first) {
    int q;
    if (pred_skips(c) || !prepare_draw(c, n, first, 0, 0)) return;
    if (c == g_ctx && n == 3 && !first &&
        c->rtv[0] && c->rtv[0]->tex->is_backbuffer &&
        c->ps && c->ps->info.texture_mask == 1 &&
        c->ps_srv[0] && c->ps_srv[0]->tex &&
        c->ps_srv[0]->tex->region_level != OA_RESOLUTION_FULL &&
        c->ps_srv[0]->tex->w == c->rtv[0]->tex->w &&
        c->ps_srv[0]->tex->h == c->rtv[0]->tex->h &&
        oa_upscale_region_to_backbuffer(c, c->ps_srv[0]->tex, c->rtv[0]->tex))
        return;
    q = query_begin(c);
    pass_record_draw(c, 0, n, first, 0);
    pvkCmdDraw(g_cur->cmd, n, 1, first, 0);
    if (q) query_end();
}

static oa_tex *gd_post_tex;
static oa_view *gd_post_rtv;

static oa_view *gd_get_post_rtv(const oa_tex *bb)
{
    if (gd_post_tex && gd_post_tex->w == bb->w && gd_post_tex->h == bb->h && gd_post_tex->fmt == bb->fmt)
        return gd_post_rtv;
    uint32_t desc[11] = { bb->w, bb->h, 1, 1, bb->fmt, 1, 0, 0,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    oa_tex *t = NULL;
    oa_view *v = NULL;
    if (d_create_tex2d(NULL, desc, NULL, &t) != S_OK_ || !t) return NULL;
    if (d_create_rtv(NULL, t, NULL, &v) != S_OK_ || !v) return NULL;
    gd_post_tex = t;
    gd_post_rtv = v;
    return gd_post_rtv;
}

static void draw_indexed_i(oa_context *c, UINT n, UINT first, INT base) {
    if (!c->ib || c->ib->ring || !c->ib->gens[c->ib->cur].buffer.buf) { g_n_skip_ib++; return; }
    if (pred_skips(c)) return;
    static uint64_t gd_upscaled_frame;
    int gd_upscale_redirect = 0;
    float cas_sharp = 0.0f;
    oa_view *gd_orig_rtv = NULL, *gd_orig_dsv = NULL;
    if (c == g_ctx && n == 4 && !first && !base &&
        gd_upscaled_frame != g_frame &&
        c->rtv[0] && c->rtv[0]->tex->is_backbuffer &&
        c->ps_srv[0] && c->ps_srv[0]->tex &&
        c->ps_srv[0]->tex != c->rtv[0]->tex &&
        c->ps_srv[0]->tex->w == c->rtv[0]->tex->w &&
        c->ps_srv[0]->tex->h == c->rtv[0]->tex->h) {
        int rt0_opaque = 1;
        if (c->blend) {
            const oa_blend *bl = (const oa_blend *)c->blend;
            const uint32_t *r = bl->rt;
            if ((r[7] & 0x7u) != 0x7u) {
                rt0_opaque = 0;
            } else if (r[0] && !(blend_factor(r[1]) == VK_BLEND_FACTOR_ONE &&
                                 blend_factor(r[2]) == VK_BLEND_FACTOR_ZERO &&
                                 blend_op(r[3]) == VK_BLEND_OP_ADD)) {
                rt0_opaque = 0;
            }
        }
        extern float ogd_cas_sharpness(void);
        extern int ogd_edge_aa(void);
        extern float ogd_bloom_strength(void);
        cas_sharp = ogd_cas_sharpness();
        int edge_aa = ogd_edge_aa();
        float bloom_str = ogd_bloom_strength();
        int need_up = (c->ps_srv[0]->tex->region_level != OA_RESOLUTION_FULL &&
                       veil_upscaler_mode(NULL) != OA_UPSCALE_NONE) ? 1 : 0;
        int need_cas = (c->ps_srv[0]->tex->region_level == OA_RESOLUTION_FULL &&
                        (cas_sharp > 0.01f || edge_aa > 0 || bloom_str > 0.01f)) ? 2 : 0;
        int redir = rt0_opaque ? (need_up ? need_up : need_cas) : 0;
        if (redir) {
            oa_view *post_rtv = gd_get_post_rtv(c->rtv[0]->tex);
            if (post_rtv) {
                gd_upscaled_frame = g_frame;
                end_rendering(c);
                gd_orig_rtv = c->rtv[0];
                gd_orig_dsv = c->dsv;
                c->rtv[0] = post_rtv;
                c->dsv = NULL;
                gd_upscale_redirect = redir;
            }
        }
    }
    if (!prepare_draw(c, n, first, base, 1)) {
        if (gd_upscale_redirect) {
            c->rtv[0] = gd_orig_rtv;
            c->dsv = gd_orig_dsv;
        }
        return;
    }
    c->ib->gens[c->ib->cur].last_used = g_frame;
    {
        VkBuffer b = c->ib->gens[c->ib->cur].buffer.buf;
        uint32_t ty = c->ib_fmt == 42 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        if (b != c->set_ib || c->ib_off != c->set_ib_off || ty != c->set_ib_type) {
            pvkCmdBindIndexBuffer(g_cur->cmd, b, c->ib_off, (VkIndexType)ty);
            g_c_ib++;
            c->set_ib = b; c->set_ib_off = c->ib_off; c->set_ib_type = ty;
        }
    }
    {
        int q = query_begin(c);
        pass_record_draw(c, 1, n, first, base);
        pvkCmdDrawIndexed(g_cur->cmd, n, 1, first, base, 0);
        if (q) query_end();
    }
    if (gd_upscale_redirect) {
        end_rendering(c);
        c->rtv[0] = gd_orig_rtv;
        c->dsv = gd_orig_dsv;
        if (gd_upscale_redirect == 1) {
            oa_upscale_region_to_backbuffer(c, gd_post_tex, gd_orig_rtv->tex);
        } else if (gd_upscale_redirect == 2) {
            oa_rcas_pre_ui_to_backbuffer(c, gd_post_tex, gd_orig_rtv->tex, cas_sharp);
        }
    }
}

static int g_sample;
#define TIMED(store, call) do { if (g_sample) { LARGE_INTEGER t0_, t1_; QueryPerformanceCounter(&t0_); call; QueryPerformanceCounter(&t1_); store += t1_.QuadPart - t0_.QuadPart; } else { call; } } while (0)
static void COM c_draw(oa_context *c, UINT n, UINT first) { TIMED(g_t_draw, draw_i(c, n, first)); }
static void COM c_draw_indexed(oa_context *c, UINT n, UINT first, INT base) { TIMED(g_t_draw, draw_indexed_i(c, n, first, base)); }
static HRESULT COM c_map(oa_context *c, obj *res, UINT sub, UINT type, UINT flags, oa_mapped *m) { HRESULT hr; TIMED(g_t_map, hr = map_i(c, res, sub, type, flags, m)); return hr; }
static void COM c_unmap(oa_context *c, obj *res, UINT sub) { TIMED(g_t_unmap, unmap_i(c, res, sub)); }
