/* Part of oa_vk_fullscreen.c: pipelines. Included in place; not compiled on its own. */
/* ---- pipelines ---- */
typedef struct {
    oa_shader *vs, *ps;
    oa_layout *layout;
    oa_state *blend, *depth, *raster;
    uint32_t topology;
    VkFormat rt[8], ds;
    uint32_t use_regions, use_motion;
} pipe_key;

typedef struct { oa_shader *vs, *ps; int use_motion; VkPipelineLayout layout; VkDescriptorSetLayout dsl; int used; } prog_entry;
typedef struct pipe_entry { pipe_key k; VkPipeline p; const prog_entry *program; int used; } pipe_entry;
static pipe_entry *g_pipes;
static uint32_t g_pipes_cap = 1u << 14, g_pipes_n;

static prog_entry g_progs[1u << 13];

static uint32_t hash_bytes(const void *p, size_t n) {
    const uint8_t *b = p;
    uint32_t h = 2166136261u;
    while (n--) h = (h ^ *b++) * 16777619u;
    return h;
}

static void add_bindings(const oa_shader_info *i, VkDescriptorSetLayoutBinding *b, uint32_t *n, VkShaderStageFlags stage) {
    uint32_t s;
    for (s = 0; s < 16; s++)
        if (i->cb_mask >> s & 1) {
            VkDescriptorSetLayoutBinding *x = &b[(*n)++];
            x->binding = i->binding_base + OA_BIND_CB + s; x->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; x->descriptorCount = 1; x->stageFlags = stage; x->pImmutableSamplers = NULL;
        }
    for (s = 0; s < 16; s++)
        if (i->sampler_mask >> s & 1) {
            VkDescriptorSetLayoutBinding *x = &b[(*n)++];
            x->binding = i->binding_base + OA_BIND_SAMPLER + s; x->descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; x->descriptorCount = 1; x->stageFlags = stage; x->pImmutableSamplers = NULL;
        }
    for (s = 0; s < 32; s++)
        if (i->texture_mask >> s & 1) {
            VkDescriptorSetLayoutBinding *x = &b[(*n)++];
            x->binding = i->binding_base + OA_BIND_TEXTURE + s; x->descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; x->descriptorCount = 1; x->stageFlags = stage; x->pImmutableSamplers = NULL;
        }
}

static int create_program_layout(const oa_shader *vs, const oa_shader *ps, int use_motion,
                                 VkDescriptorSetLayout *dsl, VkPipelineLayout *layout) {
    VkDescriptorSetLayoutBinding b[128];
    uint32_t n = 0;
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    add_bindings(&vs->info, b, &n, VK_SHADER_STAGE_VERTEX_BIT);
    if (use_motion) {
        for (uint32_t s = 0; s < 16; s++)
            if (vs->info.cb_mask >> s & 1) {
                VkDescriptorSetLayoutBinding *x = &b[n++];
                x->binding = OA_BIND_VS_BASE + OA_BIND_PREV_CB + s;
                x->descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                x->descriptorCount = 1;
                x->stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
                x->pImmutableSamplers = NULL;
            }
    }
    if (ps) add_bindings(&ps->info, b, &n, VK_SHADER_STAGE_FRAGMENT_BIT);
    dci.bindingCount = n;
    dci.pBindings = b;
    if (pvkCreateDescriptorSetLayout(g_dev, &dci, NULL, dsl) != VK_SUCCESS) return 0;
    lci.setLayoutCount = 1;
    lci.pSetLayouts = dsl;
    const VkPushConstantRange regions = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .size = sizeof(oa_dxbc_render_regions),
    };
    lci.pushConstantRangeCount = 1;
    lci.pPushConstantRanges = &regions;
    if (pvkCreatePipelineLayout(g_dev, &lci, NULL, layout) != VK_SUCCESS) {
        pvkDestroyDescriptorSetLayout(g_dev, *dsl, NULL);
        *dsl = VK_NULL_HANDLE;
        return 0;
    }
    return 1;
}

static prog_entry *program_of(oa_shader *vs, oa_shader *ps, int use_motion) {
    uint32_t h = (hash_bytes(&vs, sizeof(vs)) ^ hash_bytes(&ps, sizeof(ps)) * 31u) ^ (uint32_t)(use_motion * 16777619u);
    uint32_t m = (1u << 13) - 1, i = h & m;
    while (g_progs[i].used) {
        if (g_progs[i].vs == vs && g_progs[i].ps == ps && g_progs[i].use_motion == use_motion) return &g_progs[i];
        i = (i + 1) & m;
    }
    if (!create_program_layout(vs, ps, use_motion, &g_progs[i].dsl, &g_progs[i].layout))
        rt_fatal("Vulkan program layout creation failed");
    g_progs[i].vs = vs;
    g_progs[i].ps = ps;
    g_progs[i].use_motion = use_motion;
    g_progs[i].used = 1;
    return &g_progs[i];
}

static VkBlendFactor blend_factor(uint32_t b) {
    static const VkBlendFactor T[20] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA};
    VkBlendFactor f = b < 20 ? T[b] : VK_BLEND_FACTOR_ONE;
    if (!g_has_dual_src_blend) {
        if (f == VK_BLEND_FACTOR_SRC1_COLOR) f = VK_BLEND_FACTOR_SRC_COLOR;
        else if (f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR) f = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        else if (f == VK_BLEND_FACTOR_SRC1_ALPHA) f = VK_BLEND_FACTOR_SRC_ALPHA;
        else if (f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA) f = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    }
    return f;
}
static VkBlendOp blend_op(uint32_t o) {
    switch (o) { case 2: return VK_BLEND_OP_SUBTRACT; case 3: return VK_BLEND_OP_REVERSE_SUBTRACT; case 4: return VK_BLEND_OP_MIN; case 5: return VK_BLEND_OP_MAX; default: return VK_BLEND_OP_ADD; }
}
static VkStencilOp stencil_op(uint32_t o) {
    static const VkStencilOp T[9] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
    return o < 9 ? T[o] : VK_STENCIL_OP_KEEP;
}

static void pipeline_cache_note_creation(void);

static VkPipeline build_pipeline(const pipe_key *k, VkPipelineLayout layout, VkPipelineCache cache) {
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkPipelineShaderStageCreateInfo st[2];
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att[8];
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    static const VkDynamicState DYN[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    VkVertexInputBindingDescription vb[16];
    VkVertexInputAttributeDescription va[32];
    uint32_t nb = 0, na = 0, i, j, nrt = 0, seen = 0;
    VkPipeline p = VK_NULL_HANDLE;

    memset(st, 0, sizeof(st));
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = shader_module_for(k->vs, (int)k->use_regions, (int)k->use_motion);
    st[0].pName = "main";
    if (k->ps) {
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        st[1].module = shader_module_for(k->ps, (int)k->use_regions, (int)k->use_motion);
        st[1].pName = "main";
    }
    if (!layout || !st[0].module || (k->ps && !st[1].module)) {
        logf_("pipeline skipped: null shader module or layout");
        return VK_NULL_HANDLE;
    }
    /* Vertex attributes: the layout's elements matched to the shader's inputs by semantic. */
    for (i = 0; k->layout && i < (uint32_t)k->vs->info.input_count; i++) {
        const oa_sig_element *in = &k->vs->info.inputs[i];
        int found = 0;
        for (j = 0; j < (uint32_t)k->layout->n; j++) {
            const oa_elem *e = &k->layout->e[j];
            if (e->index == in->semantic_index && !_stricmp(e->name, in->name)) {
                if (na < 32) {
                    va[na].location = in->reg;
                    va[na].binding = e->slot;
                    va[na].format = dx_format(e->fmt).vk;
                    va[na].offset = e->offset;
                    na++;
                }
                if (e->slot < 16 && !(seen >> e->slot & 1) && nb < 16) {
                    seen |= 1u << e->slot;
                    vb[nb].binding = e->slot;
                    vb[nb].stride = 0;
                    vb[nb].inputRate = e->cls ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
                    nb++;
                }
                found = 1;
                break;
            }
        }
        if (!found && in->sysval == 0) {
            logf_("vertex shader input %s%u has no layout element", in->name, in->semantic_index);
            if (na < 32) {
                va[na].location = in->reg;
                va[na].binding = 4;
                va[na].format = VK_FORMAT_R32G32B32A32_SFLOAT;
                va[na].offset = 0;
                na++;
                if (!(seen & (1u << 4)) && nb < 16) {
                    seen |= 1u << 4;
                    vb[nb].binding = 4;
                    vb[nb].stride = 0;
                    vb[nb].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
                    nb++;
                }
            }
        }
    }
    vi.vertexBindingDescriptionCount = nb;
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = na;
    vi.pVertexAttributeDescriptions = va;
    switch (k->topology) {
    case 1: ia.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case 2: ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case 3: ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; ia.primitiveRestartEnable = VK_TRUE; break;
    case 5: ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; ia.primitiveRestartEnable = VK_TRUE; break;
    default: ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    }
    vp.viewportCount = vp.scissorCount = 1;
    /* Raster: Fill Cull FrontCCW DepthBias BiasClamp Slope DepthClip Scissor MS AA */
    rs.polygonMode = (g_has_fill_non_solid && k->raster && k->raster->desc[0] == 2) ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rs.cullMode = !k->raster ? VK_CULL_MODE_BACK_BIT : k->raster->desc[1] == 1 ? VK_CULL_MODE_NONE : k->raster->desc[1] == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
    rs.frontFace = (k->raster && k->raster->desc[2]) ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    if (k->raster) {
        int32_t bias = (int32_t)k->raster->desc[3];
        float clamp_, slope;
        memcpy(&clamp_, &k->raster->desc[4], 4);
        memcpy(&slope, &k->raster->desc[5], 4);
        rs.depthBiasEnable = bias != 0 || slope != 0.0f;
        rs.depthBiasConstantFactor = (float)bias;
        rs.depthBiasClamp = g_has_depth_bias_clamp ? clamp_ : 0.0f;
        rs.depthBiasSlopeFactor = slope;
        rs.depthClampEnable = (g_has_depth_clamp && !k->raster->desc[6]) ? VK_TRUE : VK_FALSE;
    }
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    /* Depth: Enable Write Func StencilEnable RW(bytes) Front(4) Back(4) */
    if (k->depth) {
        const uint32_t *d = k->depth->desc;
        ds.depthTestEnable = d[0] != 0;
        ds.depthWriteEnable = d[0] != 0 && d[1] != 0;
        ds.depthCompareOp = d[2] ? (VkCompareOp)(d[2] - 1) : VK_COMPARE_OP_ALWAYS;
        ds.stencilTestEnable = d[3] != 0;
        ds.front.failOp = stencil_op(d[5]); ds.front.depthFailOp = stencil_op(d[6]); ds.front.passOp = stencil_op(d[7]);
        ds.front.compareOp = d[8] ? (VkCompareOp)(d[8] - 1) : VK_COMPARE_OP_ALWAYS;
        ds.front.compareMask = d[4] & 0xff; ds.front.writeMask = (d[4] >> 8) & 0xff;
        ds.back.failOp = stencil_op(d[9]); ds.back.depthFailOp = stencil_op(d[10]); ds.back.passOp = stencil_op(d[11]);
        ds.back.compareOp = d[12] ? (VkCompareOp)(d[12] - 1) : VK_COMPARE_OP_ALWAYS;
        ds.back.compareMask = ds.front.compareMask; ds.back.writeMask = ds.front.writeMask;
    } else {
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS;
    }
    /* Blend: AlphaToCoverage Independent then 8 targets of Enable Src Dst Op SrcA DstA OpA Mask */
    memset(att, 0, sizeof(att));
    if (k->use_motion) {
        nrt = 1;
        att[0].blendEnable = VK_FALSE;
        att[0].colorWriteMask = 0xf;
    } else {
        for (i = 0; i < 8; i++) {
            if (k->rt[i]) nrt = i + 1;
        }
        for (i = 0; i < nrt; i++) {
            const uint32_t *r = NULL;
            if (k->blend) {
                const oa_blend *bl = (const oa_blend *)k->blend;
                r = bl->rt + ((bl->s.desc[1] && g_has_indep_blend) ? i : 0) * 8;
            }
            att[i].colorWriteMask = r ? (r[7] & 0xf) : 0xf;
            if (r && r[0]) {
                VkBlendFactor srcC = blend_factor(r[1]), dstC = blend_factor(r[2]);
                VkBlendOp opC = blend_op(r[3]);
                VkBlendFactor srcA = blend_factor(r[4]), dstA = blend_factor(r[5]);
                VkBlendOp opA = blend_op(r[6]);
                if (!(srcC == VK_BLEND_FACTOR_ONE && dstC == VK_BLEND_FACTOR_ZERO && opC == VK_BLEND_OP_ADD &&
                      srcA == VK_BLEND_FACTOR_ONE && dstA == VK_BLEND_FACTOR_ZERO && opA == VK_BLEND_OP_ADD)) {
                    att[i].blendEnable = VK_TRUE;
                    att[i].srcColorBlendFactor = srcC;
                    att[i].dstColorBlendFactor = dstC;
                    att[i].colorBlendOp = opC;
                    att[i].srcAlphaBlendFactor = srcA;
                    att[i].dstAlphaBlendFactor = dstA;
                    att[i].alphaBlendOp = opA;
                }
            }
        }
    }
    cb.attachmentCount = nrt;
    cb.pAttachments = att;
    dy.dynamicStateCount = 5;
    dy.pDynamicStates = DYN;
    ri.colorAttachmentCount = nrt;
    ri.pColorAttachmentFormats = k->rt;
    ri.depthAttachmentFormat = k->ds;
    if (k->ds == g_d24s8) ri.stencilAttachmentFormat = k->ds;
    ci.pNext = &ri;
    ci.stageCount = k->ps ? 2 : 1;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = layout;
    if (cache == g_pcache && g_pcache) pthread_mutex_lock(&g_pcache_lock);
    VkResult pipe_rc = pvkCreateGraphicsPipelines(g_dev, cache, 1, &ci, NULL, &p);
    if (cache == g_pcache && g_pcache) pthread_mutex_unlock(&g_pcache_lock);
    if (pipe_rc) logf_("pipeline failed");
    return p;
}

#include "oa_shader_preparation.inc"
#include "oa_shader_precompile.inc"

extern int oa_fast_draw_preparation;

enum { OA_CANON_PIPE_CAP = 16384 };
typedef struct {
    OaPipelineRecipe recipe;
    uint64_t recipe_hash;
    uint64_t vs_iface, ps_iface;
    uint32_t use_regions, use_motion;
    const prog_entry *program;
    VkPipeline pipeline;
    int used;
} canon_pipe_entry;
static canon_pipe_entry g_canon_pipes[OA_CANON_PIPE_CAP];
static uint32_t g_canon_pipes_n, g_pipes_vk_built;

static int grow_pipe_table(oa_context *c) {
    uint32_t new_cap = g_pipes_cap * 2;
    if (new_cap <= g_pipes_cap) return 0;
    pipe_entry *np = (pipe_entry *)calloc(new_cap, sizeof(pipe_entry));
    if (!np) return 0;
    uint32_t nm = new_cap - 1;
    for (uint32_t j = 0; j < g_pipes_cap; j++) {
        if (!g_pipes[j].used) continue;
        uint32_t pos = hash_bytes(&g_pipes[j].k, sizeof(g_pipes[j].k)) & nm;
        while (np[pos].used) pos = (pos + 1) & nm;
        np[pos] = g_pipes[j];
    }
    free(g_pipes);
    g_pipes = np;
    g_pipes_cap = new_cap;
    if (c) c->selected_pipe = NULL;
    if (g_ctx) g_ctx->selected_pipe = NULL;
    logf_("pipeline table grown to %u (used=%u)", g_pipes_cap, g_pipes_n);
    return 1;
}

static VkPipeline get_pipeline(oa_context *c, const pipe_key *k, int fast) {
    if (fast && c->selected_pipe && !memcmp(&c->selected_pipe->k, k, sizeof(*k))) {
        static int seen;
        if (!seen) { seen = 1; logf_("draw pipeline exact-key hit"); }
        return c->selected_pipe->p;
    }
    uint32_t m = g_pipes_cap - 1, i = hash_bytes(k, sizeof(*k)) & m;
    while (g_pipes[i].used) {
        if (!memcmp(&g_pipes[i].k, k, sizeof(*k))) {
            c->selected_pipe = &g_pipes[i];
            return g_pipes[i].p;
        }
        i = (i + 1) & m;
    }
    if ((uint64_t)(g_pipes_n + 1) * 4u >= (uint64_t)g_pipes_cap * 3u) {
        if (grow_pipe_table(c)) {
            m = g_pipes_cap - 1;
            i = hash_bytes(k, sizeof(*k)) & m;
            while (g_pipes[i].used) i = (i + 1) & m;
        }
    }
    if (g_pipes_n + 1 >= g_pipes_cap) {
        static int logged_full = 0;
        if (!logged_full) { logged_full = 1; logf_("pipeline table full"); }
        return VK_NULL_HANDLE;
    }
    g_pipes[i].k = *k;

    int can_canon = (k->vs && k->vs->recipe_id != 0);
    OaPipelineRecipe canon_rec;
    uint64_t canon_hash = 0;
    uint64_t vs_iface = 0, ps_iface = 0;
    uint32_t c_empty = OA_CANON_PIPE_CAP;
    if (can_canon) {
        canon_rec = describe_pipeline(k);
        canon_hash = shader_recipe_id(&canon_rec, recipe_size);
        vs_iface = k->vs->recipe_interface_id;
        ps_iface = k->ps ? k->ps->recipe_interface_id : 0;
        uint64_t key_mix = canon_hash ^ ((uint64_t)k->use_regions << 48) ^ ((uint64_t)k->use_motion << 40);
        uint32_t cm = OA_CANON_PIPE_CAP - 1;
        uint32_t ci = (uint32_t)((key_mix ^ (key_mix >> 32)) & cm);
        for (uint32_t probe = 0; probe < OA_CANON_PIPE_CAP; ++probe) {
            uint32_t pos = (ci + probe) & cm;
            if (!g_canon_pipes[pos].used) {
                c_empty = pos;
                break;
            }
            const canon_pipe_entry *ce = &g_canon_pipes[pos];
            if (ce->recipe_hash == canon_hash &&
                ce->use_regions == k->use_regions &&
                ce->use_motion == k->use_motion &&
                ce->vs_iface == vs_iface &&
                ce->ps_iface == ps_iface &&
                memcmp(&ce->recipe, &canon_rec, recipe_size) == 0) {
                g_pipes[i].program = ce->program;
                g_pipes[i].p = ce->pipeline;
                c->selected_pipe = &g_pipes[i];
                g_pipes[i].used = 1;
                g_pipes_n++;
                return g_pipes[i].p;
            }
        }
    }

    g_pipes[i].program = program_of(k->vs, k->ps, (int)k->use_motion);
    g_pipes[i].p = get_prepared_pipeline(k, g_pipes[i].program->layout);
    if (g_pipes[i].p) {
        __atomic_fetch_add(&g_pipes_vk_built, 1, __ATOMIC_RELAXED);
        ogd_precompile_record_pipeline(k);
        if (can_canon && c_empty < OA_CANON_PIPE_CAP && g_canon_pipes_n < 12288) {
            canon_pipe_entry *ce = &g_canon_pipes[c_empty];
            ce->recipe = canon_rec;
            ce->recipe_hash = canon_hash;
            ce->vs_iface = vs_iface;
            ce->ps_iface = ps_iface;
            ce->use_regions = k->use_regions;
            ce->use_motion = k->use_motion;
            ce->program = g_pipes[i].program;
            ce->pipeline = g_pipes[i].p;
            ce->used = 1;
            ++g_canon_pipes_n;
        }
    }
    c->selected_pipe = &g_pipes[i];
    g_pipes[i].used = 1;
    g_pipes_n++;
    return g_pipes[i].p;
}
