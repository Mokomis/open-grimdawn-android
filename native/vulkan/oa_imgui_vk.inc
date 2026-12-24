/* Dear ImGui Vulkan dynamic-rendering overlay renderer. Included by oa_vk_fullscreen.c. */

#include <time.h>
#include "ogd_imgui_shaders.h"
#include "../ui/ogd_imgui_menu.h"

#define OA_IMGUI_MAX_VTX_BYTES (512u * 1024u)
#define OA_IMGUI_MAX_IDX_BYTES (256u * 1024u)

typedef struct {
    float scale[2];
    float translate[2];
} OaImguiPush;

static int imgui_vk_ready;
static int imgui_vk_failed;
static int imgui_font_transitioned;
static oa_tex *imgui_font_tex;
static VkImageView imgui_font_view;
static VkSampler imgui_sampler;
static VkDescriptorSetLayout imgui_set_layout;
static VkDescriptorPool imgui_pool;
static VkDescriptorSet imgui_set;
static VkPipelineLayout imgui_layout;
#define OA_IMGUI_MAX_PIPE_CACHE 4
static VkPipeline imgui_pipelines[OA_IMGUI_MAX_PIPE_CACHE];
static VkFormat imgui_pipe_fmts[OA_IMGUI_MAX_PIPE_CACHE];
static int imgui_pipe_count;
static vk_buffer imgui_vbuf[FRAMES];
static vk_buffer imgui_ibuf[FRAMES];
static char imgui_gpu_name[128];

static VkPipeline imgui_get_pipeline(VkFormat format)
{
    for (int i = 0; i < imgui_pipe_count; ++i) {
        if (imgui_pipe_fmts[i] == format) return imgui_pipelines[i];
    }
    if (imgui_pipe_count >= OA_IMGUI_MAX_PIPE_CACHE) {
        return imgui_pipe_count > 0 ? imgui_pipelines[0] : VK_NULL_HANDLE;
    }

    VkShaderModule vs = hdr_module(ogd_imgui_vertex, sizeof(ogd_imgui_vertex));
    VkShaderModule ps = hdr_module(ogd_imgui_fragment, sizeof(ogd_imgui_fragment));
    if (!vs || !ps) return 0;

    const VkPipelineShaderStageCreateInfo stages[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = ps, .pName = "main"},
    };
    const VkVertexInputBindingDescription binding = {0, sizeof(OgdImVert), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, 16},
    };
    const VkPipelineVertexInputStateCreateInfo vertex = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = 3, .pVertexAttributeDescriptions = attrs,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    const VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f,
    };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineColorBlendAttachmentState blend_att = {
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &blend_att,
    };
    const VkDynamicState dyn_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyn_states,
    };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &format,
    };
    const VkGraphicsPipelineCreateInfo pipe_ci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &samples,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = imgui_layout,
    };
    VkPipeline new_pipe = VK_NULL_HANDLE;
    if (g_pcache) pthread_mutex_lock(&g_pcache_lock);
    VkResult rc = pvkCreateGraphicsPipelines(g_dev, g_pcache, 1, &pipe_ci, NULL, &new_pipe);
    if (g_pcache) pthread_mutex_unlock(&g_pcache_lock);
    pvkDestroyShaderModule(g_dev, vs, NULL);
    pvkDestroyShaderModule(g_dev, ps, NULL);
    if (rc != VK_SUCCESS || !new_pipe) return VK_NULL_HANDLE;
    int idx = imgui_pipe_count++;
    imgui_pipe_fmts[idx] = format;
    imgui_pipelines[idx] = new_pipe;
    return new_pipe;
}

static int imgui_vk_init(oa_chain *s)
{
    if (imgui_vk_failed) return 0;
    if (imgui_vk_ready) {
        ogd_imgui_resize((int)s->extent.width, (int)s->extent.height);
        return imgui_get_pipeline(s->swap_fmt) != VK_NULL_HANDLE;
    }

    ogd_imgui_init((int)s->extent.width, (int)s->extent.height);

    VkPhysicalDeviceProperties prop;
    pvkGetPhysicalDeviceProperties(g_phys, &prop);
    snprintf(imgui_gpu_name, sizeof(imgui_gpu_name), "%s", prop.deviceName);

    unsigned char *pixels = NULL;
    int fw = 0, fh = 0;
    ogd_imgui_get_font_rgba8(&pixels, &fw, &fh);
    if (!pixels || fw <= 0 || fh <= 0) goto fail;

    const uint32_t desc[11] = {(uint32_t)fw, (uint32_t)fh, 1, 1, 28 /* R8G8B8A8_UNORM */, 1, 0, 0, 8};
    const oa_init init = {pixels, (uint32_t)fw * 4u, (uint32_t)fw * (uint32_t)fh * 4u};
    if (create_texture(desc, &init, &imgui_font_tex, 0) != S_OK_ || !imgui_font_tex) goto fail;

    imgui_font_view = make_view(imgui_font_tex, VK_IMAGE_VIEW_TYPE_2D, imgui_font_tex->vkfmt,
                                VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    if (!imgui_font_view) goto fail;

    const VkSamplerCreateInfo samp_ci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (pvkCreateSampler(g_dev, &samp_ci, NULL, &imgui_sampler) != VK_SUCCESS) goto fail;

    const VkDescriptorSetLayoutBinding binding = {
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL,
    };
    const VkDescriptorSetLayoutCreateInfo dsl_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding,
    };
    if (pvkCreateDescriptorSetLayout(g_dev, &dsl_ci, NULL, &imgui_set_layout) != VK_SUCCESS) goto fail;

    const VkDescriptorPoolSize pool_sz = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    const VkDescriptorPoolCreateInfo pool_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_sz,
    };
    if (pvkCreateDescriptorPool(g_dev, &pool_ci, NULL, &imgui_pool) != VK_SUCCESS) goto fail;

    const VkDescriptorSetAllocateInfo alloc_ai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = imgui_pool, .descriptorSetCount = 1, .pSetLayouts = &imgui_set_layout,
    };
    if (pvkAllocateDescriptorSets(g_dev, &alloc_ai, &imgui_set) != VK_SUCCESS) goto fail;

    const VkDescriptorImageInfo img_info = {
        imgui_sampler, imgui_font_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    const VkWriteDescriptorSet wds = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = imgui_set,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &img_info,
    };
    pvkUpdateDescriptorSets(g_dev, 1, &wds, 0, NULL);
    ogd_imgui_set_font_tex_id((uint64_t)(uintptr_t)imgui_set);

    const VkPushConstantRange push_rng = {VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(OaImguiPush)};
    const VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &imgui_set_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push_rng,
    };
    if (pvkCreatePipelineLayout(g_dev, &pl_ci, NULL, &imgui_layout) != VK_SUCCESS) goto fail;

    for (unsigned i = 0; i < FRAMES; ++i) {
        if (!make_buffer(&imgui_vbuf[i], OA_IMGUI_MAX_VTX_BYTES, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) goto fail;
        if (!make_buffer(&imgui_ibuf[i], OA_IMGUI_MAX_IDX_BYTES, VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) goto fail;
    }

    if (!imgui_get_pipeline(s->swap_fmt)) goto fail;
    imgui_vk_ready = 1;
    logf_("IMGUI_VK initialized font=%dx%d swap=%ux%u fmt=%u",
          fw, fh, s->extent.width, s->extent.height, (unsigned)s->swap_fmt);
    return 1;

fail:
    imgui_vk_failed = 1;
    logf_("IMGUI_VK initialization failed");
    return 0;
}

static void imgui_update_telemetry(oa_chain *s)
{
    static long prev_draws;
    static int cur_draws;
    static uint64_t last_ns;
    static float smooth_fps;
    static uint32_t frame_counter;

    long d = g_n_draw - prev_draws;
    if (d >= 0) cur_draws = (int)d;
    prev_draws = g_n_draw;

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
    if (last_ns > 0 && now > last_ns) {
        uint64_t dt_ns = now - last_ns;
        if (dt_ns > UINT64_C(2000000000)) {
            last_ns = now;
        } else {
            float inst_fps = 1e9f / (float)dt_ns;
            if (inst_fps > 0.5f && inst_fps < 1000.0f) {
                smooth_fps = smooth_fps > 0.1f ? (smooth_fps * 0.90f + inst_fps * 0.10f) : inst_fps;
            }
            last_ns = now;
        }
    } else {
        last_ns = now;
    }

    if ((frame_counter++ & 15u) == 0u) {
        ogd_imgui_set_stats(smooth_fps, cur_draws, g_has_bc,
                            s->present_mode == VK_PRESENT_MODE_MAILBOX_KHR ? 1 : 0,
                            imgui_gpu_name);
    }
}

static void oa_imgui_render(oa_chain *s, oa_frame *f, uint32_t idx)
{
    if (!s || !f || !s->extent.width || !s->extent.height || !s->present.current || !s->present.current->images || !s->present.current->views)
        return;
    if (!imgui_vk_init(s))
        return;

    OgdImFrame frame;
    if (!ogd_imgui_build_c_frame(&frame))
        return;

    size_t vtx_bytes = (size_t)frame.vtx_count * sizeof(OgdImVert);
    size_t idx_bytes = (size_t)frame.idx_count * sizeof(uint16_t);
    if (vtx_bytes == 0 || idx_bytes == 0 || vtx_bytes > OA_IMGUI_MAX_VTX_BYTES || idx_bytes > OA_IMGUI_MAX_IDX_BYTES)
        return;

    size_t fi = (size_t)(f - g_f);
    if (fi >= FRAMES) fi = 0;
    vk_buffer *vb = &imgui_vbuf[fi];
    vk_buffer *ib = &imgui_ibuf[fi];
    memcpy(vb->ptr, frame.vtx, vtx_bytes);
    memcpy(ib->ptr, frame.idx, idx_bytes);

    VkMappedMemoryRange flushes[2];
    uint32_t flush_n = 0;
    if (!(vb->memory_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        flushes[flush_n++] = (VkMappedMemoryRange){
            .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = vb->mem, .offset = 0, .size = VK_WHOLE_SIZE,
        };
    }
    if (!(ib->memory_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        flushes[flush_n++] = (VkMappedMemoryRange){
            .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = ib->mem, .offset = 0, .size = VK_WHOLE_SIZE,
        };
    }
    if (flush_n) pvkFlushMappedMemoryRanges(g_dev, flush_n, flushes);

    if (!imgui_font_transitioned) {
        transition_tex(f->cmd, imgui_font_tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        imgui_font_transitioned = 1;
    }

    VkPipeline pipe = imgui_get_pipeline(s->swap_fmt);
    if (!pipe) return;

    VkImage swap_img = s->present.current->images[idx];
    VkImageView swap_view = s->present.current->views[idx];
    image_layout(f->cmd, swap_img, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    const VkRenderingAttachmentInfo att = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = swap_view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRect2D area = {{0, 0}, s->extent};
    const VkRenderingInfo ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = area,
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &att,
    };
    pvkCmdBeginRendering(f->cmd, &ri);
    pvkCmdBindPipeline(f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);

    const VkViewport vp = {0.0f, 0.0f, (float)s->extent.width, (float)s->extent.height, 0.0f, 1.0f};
    pvkCmdSetViewport(f->cmd, 0, 1, &vp);

    const VkDeviceSize vb_off = 0;
    pvkCmdBindVertexBuffers2(f->cmd, 0, 1, &vb->buf, &vb_off, NULL, NULL);
    pvkCmdBindIndexBuffer(f->cmd, ib->buf, 0, VK_INDEX_TYPE_UINT16);
    pvkCmdBindDescriptorSets(f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imgui_layout, 0, 1, &imgui_set, 0, NULL);

    OaImguiPush push;
    push.scale[0] = 2.0f / frame.disp_size_x;
    push.scale[1] = 2.0f / frame.disp_size_y;
    push.translate[0] = -1.0f - frame.disp_pos_x * push.scale[0];
    push.translate[1] = -1.0f - frame.disp_pos_y * push.scale[1];
    pvkCmdPushConstants(f->cmd, imgui_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);

    for (uint32_t ci = 0; ci < frame.cmd_count; ++ci) {
        const OgdImCmd *c = &frame.cmds[ci];
        float x0 = c->clip_x - frame.disp_pos_x;
        float y0 = c->clip_y - frame.disp_pos_y;
        float x1 = c->clip_z - frame.disp_pos_x;
        float y1 = c->clip_w - frame.disp_pos_y;
        if (x0 < 0.0f) x0 = 0.0f;
        if (y0 < 0.0f) y0 = 0.0f;
        if (x1 > (float)s->extent.width) x1 = (float)s->extent.width;
        if (y1 > (float)s->extent.height) y1 = (float)s->extent.height;
        if (x1 <= x0 || y1 <= y0) continue;

        const VkRect2D sc = {
            {(int32_t)x0, (int32_t)y0},
            {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)},
        };
        pvkCmdSetScissor(f->cmd, 0, 1, &sc);
        pvkCmdDrawIndexed(f->cmd, c->elem_count, 1, c->idx_offset, c->vtx_offset, 0);
    }

    pvkCmdEndRendering(f->cmd);
    image_layout(f->cmd, swap_img, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}
