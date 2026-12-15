/* Part of oa_vk_fullscreen.c: Map/Unmap. Included in place; not compiled on its own. */
/* ---- map ---- */
typedef struct { void *p; UINT row, slice; } oa_mapped;

int oa_vk_is_ring_buffer(void *resource) {
    obj *o = resource;
    return o && o->kind == K_BUFFER && ((oa_buffer *)o)->ring != 0;
}

int oa_vk_get_ring_shadow(void *resource, uint32_t *out_guest, uint32_t *out_size) {
    obj *o = resource;
    if (!o || o->kind != K_BUFFER) return 0;
    oa_buffer *b = (oa_buffer *)o;
    if (!b->ring || !b->shadow_guest) return 0;
    *out_guest = b->shadow_guest;
    *out_size = b->size;
    return 1;
}

void oa_vk_rt_cb_upload(void *resource, const void *data, uint32_t bytes) {
    obj *o = resource;
    if (!o || o->kind != K_BUFFER || !data) return;
    oa_buffer *b = (oa_buffer *)o;
    if (!b->ring) return;
    uint32_t copy_bytes = bytes <= b->size ? bytes : b->size;
    uint8_t *dst = b->rt_shadow ? b->rt_shadow : b->shadow;
    memcpy(dst, data, copy_bytes);
    forget_upload(b);
    b->dirty = 1;
}

void oa_vk_rt_vb_range_upload(void *resource, uint32_t map_type, uint32_t off, uint32_t len, const void *data) {
    obj *o = resource;
    if (!o || o->kind != K_BUFFER || !data || !len) return;
    oa_buffer *b = (oa_buffer *)o;
    if (b->ring || off > b->size || len > b->size - off) return;
    if (map_type == 4 && b->gens[b->cur].last_used > g_done_frame) {
        size_t next = 0;
        while (next < b->ngens && b->gens[next].last_used > g_done_frame) next++;
        if (next == b->ngens && !buffer_add_gen(b)) {
            logf_("Vulkan async discard allocation failed: %u-byte buffer, %zu in-flight generations",
                  b->size, b->ngens);
            return;
        }
        b->cur = next;
    }
    memcpy(b->gens[b->cur].buffer.ptr + off, data, len);
    if (pass_frames) ++b->audit_version;
}

void oa_vk_restore_constant_shadow(void *resource) {
    obj *o = resource;
    if (o->kind == K_BUFFER) restore_upload_shadow((oa_buffer*)o);
}

int oa_vk_guest_discard_upload(void *context, void *resource, uint32_t written,
                               uint32_t *guest, uint32_t *bytes) {
    obj *o = resource;
    if (context != g_ctx || o->kind != K_BUFFER || !g_cur)
        return 0;
    oa_buffer *b = resource;
    oa_frame *f = g_cur;
    if (!b->ring || b->upload_mapped || b->shadow_mapped || written > b->size || written < 64 ||
        b->size - written > written || f->ring_cur || !f->rings[0].guest ||
        f->upload_owner_count == UPLOAD_OWNERS)
        return 0;
    const uint32_t alignment = (uint32_t)g_ubo_align;
    const uint32_t next = (f->ring_off + alignment - 1) & ~(alignment - 1);
    if (b->size > RING_SIZE - next)
        return 0;

    uint8_t *target = ring_alloc(b->size, &b->ring_buf, &b->ring_off);
    if (written < b->size) {
        /* Preserve the old shadow tail for games that discard only a prefix. */
        const uint8_t *previous = b->upload_data ? b->upload_data : b->shadow;
        memcpy(target + written, previous + written, b->size - written);
        upload_preserved_bytes += b->size - written;
    }
    forget_upload(b);
    b->upload_data = target;
    b->upload_owner = &f->upload_owners[f->upload_owner_count++];
    *b->upload_owner = b;
    b->upload_mapped = 1;
    b->upload_written = written;
    *guest = f->rings[0].guest + b->ring_off;
    *bytes = b->size;
    return 1;
}

int oa_vk_finish_discard_upload(void *context, void *resource) {
    obj *o = resource;
    if (context != g_ctx || o->kind != K_BUFFER)
        return 0;
    oa_buffer *b = resource;
    if (!b->upload_mapped)
        return 0;
    b->upload_mapped = 0;
    b->ring_frame = g_frame;
    b->dirty = 0;
    return 1;
}

int oa_vk_guest_constant_map(void*resource,const void*data,size_t bytes,uint32_t*guest){
 obj*o=resource;if(o->kind!=K_BUFFER)return 0;oa_buffer*b=(oa_buffer*)o;
 if(b->ring){
  if(data!=b->shadow||bytes>b->size||!b->shadow_guest)return 0;
  *guest=b->shadow_guest;return 1;
 }
 /* D3D11_MAP_WRITE_NO_OVERWRITE keeps the current GPU generation. */
 uint32_t mt = __atomic_load_n(&b->mapped_type, __ATOMIC_RELAXED);
 if(!g_dynamic_map_mode || (mt != 4 && mt != 5) || bytes != b->size) return 0;
 vk_buffer *gen=&b->gens[b->cur].buffer;
 if(!gen->pool_slot||data!=gen->ptr)return 0;
 *guest=gen->guest;
 static unsigned reported;
 if (!__atomic_load_n(&reported, __ATOMIC_RELAXED) &&
     !__atomic_exchange_n(&reported, 1, __ATOMIC_RELAXED))
    rt_log("DYNAMIC_MAP direct mapped bytes=%zu", bytes);
 return 1;
}
static HRESULT map_i(oa_context *c, obj *res, UINT sub, UINT type, UINT flags, oa_mapped *m) {
    (void)c; (void)flags;
    if (res->kind == K_BUFFER) {
        oa_buffer *b = (oa_buffer *)res;
        if (b->ring) {
            if (b->upload_mapped || b->shadow_mapped) return E_FAIL_;
            b->shadow_mapped = 1;
            m->p = b->shadow;
        } else {
            if (type == 4 && b->gens[b->cur].last_used > g_done_frame) {
                /* Discard: move to a copy the GPU is not reading. */
                size_t next = 0;
                while (next < b->ngens && b->gens[next].last_used > g_done_frame) next++;
                if (next == b->ngens && !buffer_add_gen(b)) {
                    logf_("Vulkan discard allocation failed: %u-byte buffer, %zu in-flight generations",
                          b->size, b->ngens);
                    return E_OOM_;
                }
                b->cur = next;
            }
            m->p = b->gens[b->cur].buffer.ptr;
            if (g_dynamic_map_mode) __atomic_store_n(&b->mapped_type,type,__ATOMIC_RELAXED);
        }
        m->row = m->slice = b->size;
        return S_OK_;
    }
    if (res->kind == K_TEX2D) {
        oa_tex *t = (oa_tex *)res;
        uint32_t mip = sub % t->mips, layer = sub / t->mips, w = mip_dim(t->w, mip), h = mip_dim(t->h, mip);
        if (!t->cpu) { logf_("Map of a texture with no CPU copy"); return E_FAIL_; }
        m->row = cpu_pitch_of(t, w);
        m->slice = m->row * cpu_rows_of(t, h);
        m->p = t->cpu + cpu_mip_offset(t, mip) + (t->cpu_size / t->layers) * layer;
        t->upload_mip = (int)sub;
        return S_OK_;
    }
    return E_FAIL_;
}

static void upload_region(oa_tex *t, uint32_t sub, const uint8_t *src, uint32_t row, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h, oa_context *c) {
    uint32_t mip = sub % t->mips, layer = sub / t->mips, rows = rows_of(t, h), pitch = pitch_of(t, w), y;
    VkBuffer buf;
    uint32_t off;
    uint8_t *dst;
    VkBufferImageCopy r = {0};
    end_rendering(c);
    flush_pending_clear(g_cur->cmd, t);
    dst = ring_alloc(pitch * rows, &buf, &off);
    if (t->sw_bc) ogd_bc_decode_2d(t->fmt, src, row, dst, w, h);
    else for (y = 0; y < rows; y++) memcpy(dst + (uint64_t)y * pitch, src + (uint64_t)y * row, pitch);
    r.bufferOffset = off;
    r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.imageSubresource.mipLevel = mip;
    r.imageSubresource.baseArrayLayer = layer;
    r.imageSubresource.layerCount = 1;
    r.imageOffset.x = (int32_t)dx;
    r.imageOffset.y = (int32_t)dy;
    r.imageExtent.width = w;
    r.imageExtent.height = h;
    r.imageExtent.depth = 1;
    transition_tex(g_cur->cmd, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    pvkCmdCopyBufferToImage(g_cur->cmd, buf, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    transition_tex(g_cur->cmd, t, t->is_rt
        ? (t->is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (t->region_level && !sub && !dx && !dy && w == t->w && h == t->h)
        set_texture_region(t, OA_RESOLUTION_FULL);
}

static void unmap_i(oa_context *c, obj *res, UINT sub) {
    if (res->kind == K_BUFFER) {
        oa_buffer *b = (oa_buffer *)res;
        if (b->ring) {
            if (b->rt_shadow && b->shadow) memcpy(b->rt_shadow, b->shadow, b->size);
            b->shadow_mapped = 0;
            b->dirty = 1; /* uploaded on first use */
        } else {
            if (g_dynamic_map_mode) __atomic_store_n(&b->mapped_type,0,__ATOMIC_RELAXED);
            if (pass_frames) ++b->audit_version;
        }
        return;
    }
    if (res->kind == K_TEX2D) {
        oa_tex *t = (oa_tex *)res;
        if (t->image && t->cpu) {
            uint32_t mip = sub % t->mips, layer = sub / t->mips, w = mip_dim(t->w, mip), h = mip_dim(t->h, mip);
            upload_region(t, sub, t->cpu + cpu_mip_offset(t, mip) + (t->cpu_size / t->layers) * layer, cpu_pitch_of(t, w), 0, 0, w, h, c);
        }
    }
}

static void COM c_copy_subresource(oa_context *c, obj *dst, UINT dsub, UINT x, UINT y, UINT z, obj *src, UINT ssub, const uint32_t *box) {
    oa_tex *d = (oa_tex *)dst, *s = (oa_tex *)src;
    static int warned;
    (void)z;
    if (dst->kind != K_TEX2D || src->kind != K_TEX2D) { if (!warned++) logf_("CopySubresourceRegion on buffers is not implemented"); return; }
    if (d->image && s->cpu) {
        uint32_t mip = ssub % s->mips, layer = ssub / s->mips, sw = mip_dim(s->w, mip), sh = mip_dim(s->h, mip), bx = box ? box[0] : 0, by = box ? box[1] : 0;
        uint32_t w = box ? box[3] - box[0] : sw, h = box ? box[4] - box[1] : sh, row = cpu_pitch_of(s, sw);
        uint32_t sblk = (s->sw_bc || s->block == 4) ? 4u : 1u;
        uint32_t sbytes = s->sw_bc ? ogd_bc_src_block_bytes(s->fmt) : (uint32_t)s->bytes;
        const uint8_t *p = s->cpu + cpu_mip_offset(s, mip) + (s->cpu_size / s->layers) * layer;
        p += (uint64_t)(sblk == 4 ? by / 4 : by) * row + (uint64_t)(sblk == 4 ? bx / 4 : bx) * sbytes;
        upload_region(d, dsub, p, row, x, y, w, h, c);
    } else if (d->image && s->image) {
        VkImageCopy r = {0};
        uint32_t smip = ssub % s->mips, dmip = dsub % d->mips;
        end_rendering(c);
        flush_pending_clear(g_cur->cmd, s);
        if (d != s) flush_pending_clear(g_cur->cmd, d);
        r.srcSubresource.aspectMask = tex_aspect(s);
        r.dstSubresource.aspectMask = tex_aspect(d);
        r.srcSubresource.mipLevel = smip;
        r.srcSubresource.baseArrayLayer = ssub / s->mips;
        r.srcSubresource.layerCount = 1;
        r.dstSubresource.mipLevel = dmip;
        r.dstSubresource.baseArrayLayer = dsub / d->mips;
        r.dstSubresource.layerCount = 1;
        r.srcOffset.x = box ? (int32_t)box[0] : 0;
        r.srcOffset.y = box ? (int32_t)box[1] : 0;
        r.dstOffset.x = (int32_t)x;
        r.dstOffset.y = (int32_t)y;
        r.extent.width = box ? box[3] - box[0] : mip_dim(s->w, smip);
        r.extent.height = box ? box[4] - box[1] : mip_dim(s->h, smip);
        r.extent.depth = 1;
        if (s == d) {
            transition_tex(g_cur->cmd, s, VK_IMAGE_LAYOUT_GENERAL);
            barrier_all(g_cur->cmd);
            pvkCmdCopyImage(g_cur->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        } else if (s->vkfmt != d->vkfmt && !s->is_depth && !d->is_depth) {
            VkImageBlit b = {0};
            b.srcSubresource = r.srcSubresource;
            b.dstSubresource = r.dstSubresource;
            b.srcOffsets[0] = r.srcOffset;
            b.srcOffsets[1] = (VkOffset3D){r.srcOffset.x + (int32_t)r.extent.width, r.srcOffset.y + (int32_t)r.extent.height, 1};
            b.dstOffsets[0] = r.dstOffset;
            b.dstOffsets[1] = (VkOffset3D){r.dstOffset.x + (int32_t)r.extent.width, r.dstOffset.y + (int32_t)r.extent.height, 1};
            transition_tex(g_cur->cmd, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            transition_tex(g_cur->cmd, d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            pvkCmdBlitImage(g_cur->cmd, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            d->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
        } else {
            transition_tex(g_cur->cmd, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            transition_tex(g_cur->cmd, d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            pvkCmdCopyImage(g_cur->cmd, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            d->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        }
        if (!s->is_rt) transition_tex(g_cur->cmd, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (!d->is_rt) transition_tex(g_cur->cmd, d, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (!dsub && !ssub && !x && !y && !box && d->w == s->w && d->h == s->h)
            set_texture_region(d, s->region_level);
    } else if (!warned++) {
        logf_("CopySubresourceRegion readback to CPU is not implemented");
    }
}

static void COM c_clear_rtv(oa_context *c, oa_view *v, const float *col) {
    if (!v || !v->tex->image) return;
    end_rendering(c);
    oa_tex *t = v->tex;
    if (t->pending_clear_color && t->pending_clear_level != v->level)
        flush_pending_clear(g_cur->cmd, t);
    t->pending_clear_color = 1;
    t->pending_clear_level = v->level;
    memcpy(t->clear_rgba, col, 16);
    if (!v->level) set_texture_region(t, OA_RESOLUTION_FULL);
}

static void COM c_clear_dsv(oa_context *c, oa_view *v, UINT flags, float depth, UINT8 stencil) {
    if (!v || !v->tex->image) return;
    uint32_t want_depth = (flags & 1u) != 0;
    uint32_t want_stencil = ((flags & 2u) != 0) && v->tex->has_stencil;
    if (!want_depth && !want_stencil) return;
    end_rendering(c);
    oa_tex *t = v->tex;
    if ((t->pending_clear_depth || t->pending_clear_stencil) && t->pending_clear_level != v->level)
        flush_pending_clear(g_cur->cmd, t);
    t->pending_clear_level = v->level;
    if (want_depth) { t->pending_clear_depth = 1; t->clear_depth = depth; }
    if (want_stencil) { t->pending_clear_stencil = 1; t->clear_stencil = stencil; }
    if (!v->level) set_texture_region(t, OA_RESOLUTION_FULL);
}

static void COM c_copy_resource(oa_context *c, obj *dst, obj *src) {
    if (!dst || !src) return;
    if (dst->kind == K_TEX2D && src->kind == K_TEX2D) {
        oa_tex *d = (oa_tex *)dst, *s = (oa_tex *)src;
        uint32_t total = s->mips * s->layers;
        if (d->mips * d->layers < total) total = d->mips * d->layers;
        for (uint32_t sub = 0; sub < total; sub++)
            c_copy_subresource(c, dst, sub, 0, 0, 0, src, sub, NULL);
        return;
    }
    if (dst->kind == K_BUFFER && src->kind == K_BUFFER) {
        oa_buffer *d = (oa_buffer *)dst, *s = (oa_buffer *)src;
        uint32_t bytes = d->size < s->size ? d->size : s->size;
        const uint8_t *s_shadow = s->rt_shadow ? s->rt_shadow : s->shadow;
        const void *sp = s->ring ? (s->upload_data ? s->upload_data : s_shadow) : s->gens[s->cur].buffer.ptr;
        void *dp = d->ring ? (d->rt_shadow ? d->rt_shadow : d->shadow) : d->gens[d->cur].buffer.ptr;
        if (sp && dp && bytes) {
            memcpy(dp, sp, bytes);
            if (d->ring) { forget_upload(d); d->dirty = 1; }
        }
    }
}

static void COM c_update_subresource(oa_context *c, obj *dst, UINT sub, const uint32_t *box, const void *data, UINT row_pitch, UINT depth_pitch) {
    (void)depth_pitch;
    if (!dst || !data) return;
    if (dst->kind == K_BUFFER) {
        oa_buffer *b = (oa_buffer *)dst;
        uint32_t off = box ? box[0] : 0;
        uint32_t bytes = box ? (box[3] - box[0]) : b->size;
        if (off >= b->size) return;
        if (bytes > b->size - off) bytes = b->size - off;
        if (b->ring) {
            restore_upload_shadow(b);
            uint8_t *dst_shadow = b->rt_shadow ? b->rt_shadow : b->shadow;
            memcpy(dst_shadow + off, data, bytes);
            b->dirty = 1;
        } else if (b->gens && b->gens[b->cur].buffer.ptr) {
            memcpy(b->gens[b->cur].buffer.ptr + off, data, bytes);
        }
        return;
    }
    if (dst->kind == K_TEX2D) {
        oa_tex *t = (oa_tex *)dst;
        if (!t->image) return;
        uint32_t mip = sub % t->mips;
        uint32_t mw = mip_dim(t->w, mip), mh = mip_dim(t->h, mip);
        uint32_t dx = box ? box[0] : 0, dy = box ? box[1] : 0;
        uint32_t w = box ? (box[3] - box[0]) : mw, h = box ? (box[4] - box[1]) : mh;
        uint32_t pitch = row_pitch ? row_pitch : cpu_pitch_of(t, w);
        upload_region(t, sub, (const uint8_t *)data, pitch, dx, dy, w, h, c);
    }
}

static void COM c_generate_mips(oa_context *c, oa_view *srv) {
    if (!srv || !srv->tex || !srv->tex->image || srv->tex->mips <= 1) return;
    oa_tex *t = srv->tex;
    end_rendering(c);
    flush_pending_clear(g_cur->cmd, t);
    transition_tex(g_cur->cmd, t, VK_IMAGE_LAYOUT_GENERAL);
    barrier_all(g_cur->cmd);
    for (uint32_t m = 1; m < t->mips; m++) {
        VkImageBlit blit = {0};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = m - 1;
        blit.srcSubresource.layerCount = t->layers;
        blit.srcOffsets[1] = (VkOffset3D){(int32_t)mip_dim(t->w, m - 1), (int32_t)mip_dim(t->h, m - 1), 1};
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.mipLevel = m;
        blit.dstSubresource.layerCount = t->layers;
        blit.dstOffsets[1] = (VkOffset3D){(int32_t)mip_dim(t->w, m), (int32_t)mip_dim(t->h, m), 1};
        pvkCmdBlitImage(g_cur->cmd, t->image, VK_IMAGE_LAYOUT_GENERAL, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        barrier_all(g_cur->cmd);
    }
    if (!t->is_rt) {
        transition_tex(g_cur->cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier_all(g_cur->cmd);
    }
}

static void COM c_resolve_subresource(oa_context *c, obj *dst, UINT dsub, obj *src, UINT ssub, UINT fmt) {
    (void)fmt;
    c_copy_subresource(c, dst, dsub, 0, 0, 0, src, ssub, NULL);
}
