/* Qualcomm SGSR v1/v2 and AMD FSR 1.0 upscalers. Included in place by oa_vk_fullscreen.c. */
#include "oa_upscale_shaders.h"
#include "veil_native_scaling.h"

enum { UPSCALE_FORMAT_SLOTS = 4 };

typedef struct {
    VkDescriptorSet pass1_set, pass2_set;
    VkDescriptorSet pre_ui_pass1_set, pre_ui_pass2_set;
    VkDescriptorSet sgsr2_convert_set, sgsr2_upscale_set;
    oa_tex fsr_inter;
    VkImageView fsr_inter_view;
    oa_tex pre_ui_inter;
    VkImageView pre_ui_inter_view;
} OaUpscaleFrame;

typedef struct {
    VkFormat format;
    VkPipeline sgsr;
    VkPipeline rcas;
    VkPipeline sgsr2_upscale;
    VkPipeline oled_grade;
} OaUpscalePipelines;

typedef struct {
    float srcInvSize[2];
    float srcOrigin[2];
    float srcSpan[2];
    float sharpness;
    float pad;
} OaUpscalePush;

typedef struct {
    float clipToPrevClip[16];
    float srcOrigin[2];
    float srcSpan[2];
    float renderInvSize[2];
    float texInvSize[2];
    float extra[4];
} OaSgsr2ConvertPush;

typedef struct {
    float srcOrigin[2];
    float srcSpan[2];
    float renderSize[2];
    float texInvSize[2];
    float displaySize[2];
    float jitterOffset[2];
    float resetHistory;
    float sharpness;
    float pad[2];
} OaSgsr2UpscalePush;

static OaUpscaleFrame upscale_frames[FRAMES];
static VkDescriptorSetLayout upscale_set_layout;
static VkDescriptorSetLayout sgsr2_convert_set_layout;
static VkDescriptorSetLayout sgsr2_upscale_set_layout;
static VkPipelineLayout upscale_layout;
static VkPipelineLayout sgsr2_convert_layout;
static VkPipelineLayout sgsr2_upscale_layout;
static VkDescriptorPool upscale_pool;
static VkSampler upscale_sampler;
static VkSampler upscale_nearest_sampler;
static VkShaderModule upscale_vertex;
static VkShaderModule upscale_sgsr_frag;
static VkShaderModule upscale_fsr_easu_frag;
static VkShaderModule upscale_fsr_rcas_frag;
static VkShaderModule sgsr2_convert_frag;
static VkShaderModule sgsr2_upscale_frag;
static VkShaderModule oled_grade_frag;
static VkPipeline upscale_easu_pipeline;
static VkPipeline sgsr2_convert_pipeline;
static OaUpscalePipelines upscale_formats[UPSCALE_FORMAT_SLOTS];
static int upscale_init_result;

static oa_tex sgsr2_history[2];
static VkImageView sgsr2_history_view[2];
static int sgsr2_history_ready[2];
static oa_tex sgsr2_md[2];
static VkImageView sgsr2_md_view[2];
static int sgsr2_md_ready[2];
static uint32_t sgsr2_md_w, sgsr2_md_h;
static unsigned sgsr2_hist_idx;
static int sgsr2_hist_valid;
static uint32_t sgsr2_hist_w, sgsr2_hist_h, sgsr2_prev_src_w, sgsr2_prev_src_h;
static uint64_t sgsr2_prev_frame;
static float sgsr2_prev_vp[16];
static float sgsr2_prev_cam[3];
static int sgsr2_prev_have_cam;

static int upscale_initialize(void)
{
    if (upscale_init_result) return upscale_init_result > 0;
    const VkDescriptorSetLayoutBinding binding = {
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL,
    };
    const VkDescriptorSetLayoutCreateInfo set = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding,
    };
    if (pvkCreateDescriptorSetLayout(g_dev, &set, NULL, &upscale_set_layout) != VK_SUCCESS)
        goto fail;
    const VkDescriptorSetLayoutBinding sgsr2_convert_bindings[3] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
    };
    const VkDescriptorSetLayoutCreateInfo sgsr2_conv_set = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3, .pBindings = sgsr2_convert_bindings,
    };
    if (pvkCreateDescriptorSetLayout(g_dev, &sgsr2_conv_set, NULL, &sgsr2_convert_set_layout) != VK_SUCCESS)
        goto fail;
    const VkDescriptorSetLayoutBinding sgsr2_bindings[3] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
    };
    const VkDescriptorSetLayoutCreateInfo sgsr2_set = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3, .pBindings = sgsr2_bindings,
    };
    if (pvkCreateDescriptorSetLayout(g_dev, &sgsr2_set, NULL, &sgsr2_upscale_set_layout) != VK_SUCCESS)
        goto fail;
    const VkPushConstantRange push = {
        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OaUpscalePush),
    };
    const VkPipelineLayoutCreateInfo layout = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &upscale_set_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
    };
    if (pvkCreatePipelineLayout(g_dev, &layout, NULL, &upscale_layout) != VK_SUCCESS)
        goto fail;
    const VkPushConstantRange convert_push = {
        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OaSgsr2ConvertPush),
    };
    const VkPipelineLayoutCreateInfo convert_layout = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &sgsr2_convert_set_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &convert_push,
    };
    if (pvkCreatePipelineLayout(g_dev, &convert_layout, NULL, &sgsr2_convert_layout) != VK_SUCCESS)
        goto fail;
    const VkPushConstantRange upscale2_push = {
        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OaSgsr2UpscalePush),
    };
    const VkPipelineLayoutCreateInfo upscale2_layout = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &sgsr2_upscale_set_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &upscale2_push,
    };
    if (pvkCreatePipelineLayout(g_dev, &upscale2_layout, NULL, &sgsr2_upscale_layout) != VK_SUCCESS)
        goto fail;
    const VkDescriptorPoolSize pool_size = {
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, FRAMES * 10,
    };
    const VkDescriptorPoolCreateInfo pool = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = FRAMES * 6, .poolSizeCount = 1, .pPoolSizes = &pool_size,
    };
    if (pvkCreateDescriptorPool(g_dev, &pool, NULL, &upscale_pool) != VK_SUCCESS)
        goto fail;
    const VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = upscale_pool, .descriptorSetCount = 1, .pSetLayouts = &upscale_set_layout,
    };
    const VkDescriptorSetAllocateInfo alloc2 = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = upscale_pool, .descriptorSetCount = 1, .pSetLayouts = &sgsr2_convert_set_layout,
    };
    const VkDescriptorSetAllocateInfo alloc3 = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = upscale_pool, .descriptorSetCount = 1, .pSetLayouts = &sgsr2_upscale_set_layout,
    };
    for (unsigned i = 0; i < FRAMES; ++i) {
        if (pvkAllocateDescriptorSets(g_dev, &alloc, &upscale_frames[i].pass1_set) != VK_SUCCESS ||
            pvkAllocateDescriptorSets(g_dev, &alloc, &upscale_frames[i].pass2_set) != VK_SUCCESS ||
            pvkAllocateDescriptorSets(g_dev, &alloc, &upscale_frames[i].pre_ui_pass1_set) != VK_SUCCESS ||
            pvkAllocateDescriptorSets(g_dev, &alloc, &upscale_frames[i].pre_ui_pass2_set) != VK_SUCCESS ||
            pvkAllocateDescriptorSets(g_dev, &alloc2, &upscale_frames[i].sgsr2_convert_set) != VK_SUCCESS ||
            pvkAllocateDescriptorSets(g_dev, &alloc3, &upscale_frames[i].sgsr2_upscale_set) != VK_SUCCESS)
            goto fail;
    }
    const VkSamplerCreateInfo sampler = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (pvkCreateSampler(g_dev, &sampler, NULL, &upscale_sampler) != VK_SUCCESS)
        goto fail;
    const VkSamplerCreateInfo nearest = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (pvkCreateSampler(g_dev, &nearest, NULL, &upscale_nearest_sampler) != VK_SUCCESS)
        goto fail;
    upscale_vertex = hdr_module(oa_hdr_vertex, sizeof(oa_hdr_vertex));
    upscale_sgsr_frag = hdr_module(oa_upscale_sgsr_fragment, sizeof(oa_upscale_sgsr_fragment));
    upscale_fsr_easu_frag = hdr_module(oa_upscale_fsr_easu_fragment, sizeof(oa_upscale_fsr_easu_fragment));
    upscale_fsr_rcas_frag = hdr_module(oa_upscale_fsr_rcas_fragment, sizeof(oa_upscale_fsr_rcas_fragment));
    sgsr2_convert_frag = hdr_module(oa_upscale_sgsr2_convert_fragment, sizeof(oa_upscale_sgsr2_convert_fragment));
    sgsr2_upscale_frag = hdr_module(oa_upscale_sgsr2_upscale_fragment, sizeof(oa_upscale_sgsr2_upscale_fragment));
    oled_grade_frag = hdr_module(ogd_oled_grade_fragment, sizeof(ogd_oled_grade_fragment));
    if (!upscale_vertex || !upscale_sgsr_frag || !upscale_fsr_easu_frag || !upscale_fsr_rcas_frag ||
        !sgsr2_convert_frag || !sgsr2_upscale_frag || !oled_grade_frag)
        goto fail;
    upscale_init_result = 1;
    return 1;
fail:
    upscale_init_result = -1;
    logf_("UPSCALE pipeline initialization failed");
    return 0;
}

static OaUpscalePipelines *upscale_slot(VkFormat format)
{
    for (int i = 0; i < UPSCALE_FORMAT_SLOTS; ++i) {
        if (upscale_formats[i].format == format) return &upscale_formats[i];
        if (!upscale_formats[i].format) {
            upscale_formats[i].format = format;
            return &upscale_formats[i];
        }
    }
    return NULL;
}

static VkPipeline upscale_sgsr_pipeline(VkFormat swap_fmt)
{
    if (!upscale_initialize()) return VK_NULL_HANDLE;
    OaUpscalePipelines *slot = upscale_slot(swap_fmt);
    if (!slot) return VK_NULL_HANDLE;
    if (!slot->sgsr)
        slot->sgsr = fullscreen_pipeline(swap_fmt, upscale_vertex, upscale_sgsr_frag, upscale_layout);
    return slot->sgsr;
}

static VkPipeline upscale_fsr_easu_pipeline(void)
{
    if (!upscale_initialize()) return VK_NULL_HANDLE;
    if (!upscale_easu_pipeline)
        upscale_easu_pipeline = fullscreen_pipeline(VK_FORMAT_R8G8B8A8_UNORM, upscale_vertex,
                                                    upscale_fsr_easu_frag, upscale_layout);
    return upscale_easu_pipeline;
}

static VkPipeline upscale_fsr_rcas_pipeline(VkFormat swap_fmt)
{
    if (!upscale_initialize()) return VK_NULL_HANDLE;
    OaUpscalePipelines *slot = upscale_slot(swap_fmt);
    if (!slot) return VK_NULL_HANDLE;
    if (!slot->rcas)
        slot->rcas = fullscreen_pipeline(swap_fmt, upscale_vertex, upscale_fsr_rcas_frag, upscale_layout);
    return slot->rcas;
}

static VkPipeline upscale_oled_pipeline(VkFormat swap_fmt)
{
    if (!upscale_initialize()) return VK_NULL_HANDLE;
    OaUpscalePipelines *slot = upscale_slot(swap_fmt);
    if (!slot) return VK_NULL_HANDLE;
    if (!slot->oled_grade)
        slot->oled_grade = fullscreen_pipeline(swap_fmt, upscale_vertex, oled_grade_frag, upscale_layout);
    return slot->oled_grade;
}

static VkPipeline sgsr2_convert_pipe(void)
{
    if (!upscale_initialize()) return VK_NULL_HANDLE;
    if (!sgsr2_convert_pipeline)
        sgsr2_convert_pipeline = fullscreen_pipeline(VK_FORMAT_R16G16B16A16_SFLOAT, upscale_vertex,
                                                     sgsr2_convert_frag, sgsr2_convert_layout);
    return sgsr2_convert_pipeline;
}

static VkPipeline sgsr2_upscale_pipe(VkFormat dst_fmt)
{
    if (!upscale_initialize()) return VK_NULL_HANDLE;
    OaUpscalePipelines *slot = upscale_slot(dst_fmt);
    if (!slot) return VK_NULL_HANDLE;
    if (!slot->sgsr2_upscale) {
        const VkFormat formats[2] = {dst_fmt, VK_FORMAT_R8G8B8A8_UNORM};
        slot->sgsr2_upscale = fullscreen_pipeline_n(2, formats, upscale_vertex,
                                                    sgsr2_upscale_frag, sgsr2_upscale_layout);
    }
    return slot->sgsr2_upscale;
}

static int mat4_invert(const float m[16], float out[16])
{
    double aug[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            aug[r][c] = (double)m[r * 4 + c];
            aug[r][4 + c] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int piv = col;
        double best = fabs(aug[col][col]);
        for (int r = col + 1; r < 4; ++r) {
            double v = fabs(aug[r][col]);
            if (v > best) { best = v; piv = r; }
        }
        if (best < 1e-12) return 0;
        if (piv != col) {
            for (int c = 0; c < 8; ++c) {
                double t = aug[col][c];
                aug[col][c] = aug[piv][c];
                aug[piv][c] = t;
            }
        }
        double inv_p = 1.0 / aug[col][col];
        for (int c = 0; c < 8; ++c) aug[col][c] *= inv_p;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            double f = aug[r][col];
            if (f == 0.0) continue;
            for (int c = 0; c < 8; ++c)
                aug[r][c] -= f * aug[col][c];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = (float)aug[r][4 + c];
    return 1;
}

static void mat4_mul_row(const float a[16], const float b[16], float out[16])
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += (double)a[r * 4 + k] * (double)b[k * 4 + c];
            out[r * 4 + c] = (float)s;
        }
    }
}

static int upscale_ensure_image(oa_tex *image, VkImageView *view, uint32_t width, uint32_t height, VkFormat format)
{
    if (image->w == width && image->h == height && image->vkfmt == format && *view)
        return 1;
    if (*view) pvkDestroyImageView(g_dev, *view, NULL);
    if (image->image) pvkDestroyImage(g_dev, image->image, NULL);
    if (image->mem) pvkFreeMemory(g_dev, image->mem, NULL);
    *view = VK_NULL_HANDLE;
    *image = (oa_tex){
        .w = width, .h = height, .depth = 1, .mips = 1, .layers = 1,
        .vkfmt = format,
    };
    if (!make_image(image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    0, VK_IMAGE_TYPE_2D))
        return 0;
    *view = make_view(image, VK_IMAGE_VIEW_TYPE_2D, format, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, 0);
    return *view != VK_NULL_HANDLE;
}

static void upscale_write_descriptor(VkDescriptorSet set, VkImageView view, VkImageLayout layout)
{
    const VkDescriptorImageInfo info = {upscale_sampler, view, layout};
    const VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &info,
    };
    pvkUpdateDescriptorSets(g_dev, 1, &write, 0, NULL);
}

static void upscale_draw(VkCommandBuffer cmd, VkPipeline pipeline, VkDescriptorSet set,
                         VkImageView target, VkImageLayout image_layout,
                         VkExtent2D area, VkRect2D rect, VkAttachmentLoadOp load_op,
                         const OaUpscalePush *push)
{
    const VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target, .imageLayout = image_layout,
        .loadOp = load_op, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue.color.float32 = {0, 0, 0, 1},
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = area, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &color,
    };
    const VkViewport viewport = {
        (float)rect.offset.x, (float)rect.offset.y,
        (float)rect.extent.width, (float)rect.extent.height, 0.0f, 1.0f,
    };
    pvkCmdBeginRendering(cmd, &rendering);
    pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    pvkCmdSetViewport(cmd, 0, 1, &viewport);
    pvkCmdSetScissor(cmd, 0, 1, &rect);
    pvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, upscale_layout, 0, 1, &set, 0, NULL);
    pvkCmdPushConstants(cmd, upscale_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(*push), push);
    pvkCmdDraw(cmd, 3, 1, 0, 0);
    pvkCmdEndRendering(cmd);
}

static int upscale_run_filter(VkCommandBuffer cmd, VkDescriptorSet p1_set, VkDescriptorSet p2_set,
                              oa_tex *inter_tex, VkImageView *inter_view,
                              VkImageView src_view, VkImageLayout src_layout,
                              uint32_t src_tex_w, uint32_t src_tex_h,
                              int src_x, int src_y, int src_w, int src_h,
                              VkImageView dst_view, VkImage dst_img,
                              VkImageLayout dst_old_layout, VkImageLayout dst_render_layout,
                              VkImageLayout dst_final_layout, VkFormat dst_fmt,
                              VkExtent2D dst_area, VkRect2D dst_rect,
                              VkAttachmentLoadOp dst_load_op, int mode)
{
    const OaUpscalePush pass1_push = {
        .srcInvSize = {1.0f / (float)src_tex_w, 1.0f / (float)src_tex_h},
        .srcOrigin = {(float)src_x / (float)src_tex_w, (float)src_y / (float)src_tex_h},
        .srcSpan = {(float)src_w / (float)src_tex_w, (float)src_h / (float)src_tex_h},
        .sharpness = (mode == OA_UPSCALE_SGSR || mode == OA_UPSCALE_SGSR2) ? 0.5f : 0.0f,
        .pad = 0.0f,
    };

    if (mode == OA_UPSCALE_SGSR || mode == OA_UPSCALE_SGSR2) {
        VkPipeline sgsr = upscale_sgsr_pipeline(dst_fmt);
        if (!sgsr) return 0;
        upscale_write_descriptor(p1_set, src_view, src_layout);
        if (dst_old_layout != dst_render_layout)
            image_layout(cmd, dst_img, VK_IMAGE_ASPECT_COLOR_BIT, dst_old_layout, dst_render_layout);
        upscale_draw(cmd, sgsr, p1_set, dst_view, dst_render_layout,
                     dst_area, dst_rect, dst_load_op, &pass1_push);
        if (dst_final_layout != dst_render_layout)
            image_layout(cmd, dst_img, VK_IMAGE_ASPECT_COLOR_BIT, dst_render_layout, dst_final_layout);
        return 1;
    }

    if (mode == OA_UPSCALE_FSR1) {
        VkPipeline easu = upscale_fsr_easu_pipeline();
        VkPipeline rcas = upscale_fsr_rcas_pipeline(dst_fmt);
        if (!easu || !rcas ||
            !upscale_ensure_image(inter_tex, inter_view, dst_rect.extent.width, dst_rect.extent.height,
                                  VK_FORMAT_R8G8B8A8_UNORM))
            return 0;
        upscale_write_descriptor(p1_set, src_view, src_layout);
        upscale_write_descriptor(p2_set, *inter_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        const VkExtent2D inter_extent = dst_rect.extent;
        const VkRect2D inter_rect = {{0, 0}, inter_extent};
        image_layout(cmd, inter_tex->image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        upscale_draw(cmd, easu, p1_set, *inter_view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     inter_extent, inter_rect, VK_ATTACHMENT_LOAD_OP_DONT_CARE, &pass1_push);
        image_layout(cmd, inter_tex->image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        inter_tex->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        extern float ogd_cas_sharpness(void);
        float cas_s = ogd_cas_sharpness();
        const OaUpscalePush pass2_push = {
            .srcInvSize = {1.0f / (float)dst_rect.extent.width, 1.0f / (float)dst_rect.extent.height},
            .srcOrigin = {0.0f, 0.0f},
            .srcSpan = {1.0f, 1.0f},
            .sharpness = (cas_s > 0.01f) ? cas_s : 0.8f,
            .pad = 0.0f,
        };
        if (dst_old_layout != dst_render_layout)
            image_layout(cmd, dst_img, VK_IMAGE_ASPECT_COLOR_BIT, dst_old_layout, dst_render_layout);
        upscale_draw(cmd, rcas, p2_set, dst_view, dst_render_layout,
                     dst_area, dst_rect, dst_load_op, &pass2_push);
        if (dst_final_layout != dst_render_layout)
            image_layout(cmd, dst_img, VK_IMAGE_ASPECT_COLOR_BIT, dst_render_layout, dst_final_layout);
        return 1;
    }

    return 0;
}

static int oa_upscale_sgsr2(oa_context *c, oa_tex *src, oa_tex *dst,
                            uint32_t src_w, uint32_t src_h)
{
    if (sgsr2_state.valid && sgsr2_state.frame == g_frame &&
        (!mv_view || mv_w != src_w || mv_h != src_h))
        mv_ensure_resources(src_w, src_h);
    if (!sgsr2_state.valid || sgsr2_state.frame != g_frame || !sgsr2_state.depth_tex ||
        !sgsr2_state.depth_tex->image || sgsr2_state.depth_tex->w != src->w ||
        sgsr2_state.depth_tex->h != src->h || !mv_view || mv_w != src_w || mv_h != src_h ||
        !upscale_initialize())
        return 0;
    if (mv_cleared_frame != g_frame && !mv_sentinel_ready) {
        static const VkClearColorValue clear_val = { .float32 = { 1000.0f, 1000.0f, 0.0f, 0.0f } };
        static const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        transition_tex(g_cur->cmd, &mv_tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        pvkCmdClearColorImage(g_cur->cmd, mv_tex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear_val, 1, &range);
        mv_sentinel_ready = 1;
        mv_cleared_frame = g_frame;
    }

    VkPipeline conv_pipe = sgsr2_convert_pipe();
    VkPipeline upsc_pipe = sgsr2_upscale_pipe(dst->vkfmt);
    VkImageView src_view = hdr_texture_view(src);
    VkImageView dst_view = hdr_texture_view(dst);
    VkImageView depth_view = hdr_texture_view(sgsr2_state.depth_tex);
    if (!conv_pipe || !upsc_pipe || !src_view || !dst_view || !depth_view)
        return 0;

    OaUpscaleFrame *uf = &upscale_frames[g_cur - g_f];
    if (sgsr2_md_w != src_w || sgsr2_md_h != src_h) {
        sgsr2_md_ready[0] = 0;
        sgsr2_md_ready[1] = 0;
        sgsr2_hist_valid = 0;
        sgsr2_md_w = src_w;
        sgsr2_md_h = src_h;
    }
    if (!upscale_ensure_image(&sgsr2_md[0], &sgsr2_md_view[0],
                              src_w, src_h, VK_FORMAT_R16G16B16A16_SFLOAT) ||
        !upscale_ensure_image(&sgsr2_md[1], &sgsr2_md_view[1],
                              src_w, src_h, VK_FORMAT_R16G16B16A16_SFLOAT))
        return 0;
    if (sgsr2_hist_w != dst->w || sgsr2_hist_h != dst->h) {
        sgsr2_history_ready[0] = 0;
        sgsr2_history_ready[1] = 0;
        sgsr2_hist_valid = 0;
        sgsr2_hist_w = dst->w;
        sgsr2_hist_h = dst->h;
    }
    if (!upscale_ensure_image(&sgsr2_history[0], &sgsr2_history_view[0],
                              dst->w, dst->h, VK_FORMAT_R8G8B8A8_UNORM) ||
        !upscale_ensure_image(&sgsr2_history[1], &sgsr2_history_view[1],
                              dst->w, dst->h, VK_FORMAT_R8G8B8A8_UNORM))
        return 0;

    float inv_curr[16];
    int reset = !sgsr2_hist_valid || sgsr2_prev_src_w != src_w || sgsr2_prev_src_h != src_h ||
                sgsr2_prev_frame + 1 != g_frame || !mat4_invert(sgsr2_state.curr_vp, inv_curr);
    float dot_fwd = 1.0f;
    float cam_dx = 0.0f, cam_dy = 0.0f, cam_dz = 0.0f;
    if (!reset) {
        dot_fwd = sgsr2_state.curr_vp[3] * sgsr2_prev_vp[3] +
                  sgsr2_state.curr_vp[7] * sgsr2_prev_vp[7] +
                  sgsr2_state.curr_vp[11] * sgsr2_prev_vp[11];
        if (dot_fwd < 0.7f) reset = 1;
        if (!reset && sgsr2_state.have_cam && sgsr2_prev_have_cam) {
            cam_dx = sgsr2_state.curr_cam[0] - sgsr2_prev_cam[0];
            cam_dy = sgsr2_state.curr_cam[1] - sgsr2_prev_cam[1];
            cam_dz = sgsr2_state.curr_cam[2] - sgsr2_prev_cam[2];
            if (cam_dx * cam_dx + cam_dy * cam_dy + cam_dz * cam_dz > 160000.0f) reset = 1;
        }
    }

    const unsigned prev_idx = sgsr2_hist_idx & 1u;
    const unsigned curr_idx = prev_idx ^ 1u;

    end_rendering(c);
    VkCommandBuffer cmd = g_cur->cmd;
    transition_tex(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_tex(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    transition_tex(cmd, sgsr2_state.depth_tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_tex(cmd, &mv_tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!sgsr2_history_ready[prev_idx]) {
        image_layout(cmd, sgsr2_history[prev_idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        sgsr2_history_ready[prev_idx] = 1;
        reset = 1;
    }
    if (!sgsr2_md_ready[prev_idx]) {
        image_layout(cmd, sgsr2_md[prev_idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        sgsr2_md_ready[prev_idx] = 1;
        reset = 1;
    }

    OaSgsr2ConvertPush convert_push = {
        .srcOrigin = {0.0f, 0.0f},
        .srcSpan = {(float)src_w / (float)src->w, (float)src_h / (float)src->h},
        .renderInvSize = {1.0f / (float)src_w, 1.0f / (float)src_h},
        .texInvSize = {1.0f / (float)src->w, 1.0f / (float)src->h},
        .extra = {reset ? 0.0f : 1.0f, fabsf(sgsr2_state.curr_vp[14]), 0.0f, 0.0f},
    };
    if (reset) {
        memset(convert_push.clipToPrevClip, 0, sizeof(convert_push.clipToPrevClip));
        convert_push.clipToPrevClip[0] = 1.0f;
        convert_push.clipToPrevClip[5] = 1.0f;
        convert_push.clipToPrevClip[10] = 1.0f;
        convert_push.clipToPrevClip[15] = 1.0f;
    } else {
        float t_delta[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };
        if (sgsr2_state.have_cam && sgsr2_prev_have_cam) {
            t_delta[12] = cam_dx;
            t_delta[13] = cam_dy;
            t_delta[14] = cam_dz;
        }
        float tmp[16];
        mat4_mul_row(inv_curr, t_delta, tmp);
        mat4_mul_row(tmp, sgsr2_prev_vp, convert_push.clipToPrevClip);
    }

    const VkDescriptorImageInfo conv_imgs[3] = {
        {upscale_nearest_sampler, depth_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {upscale_nearest_sampler, sgsr2_md_view[prev_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {upscale_nearest_sampler, mv_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    const VkWriteDescriptorSet conv_writes[3] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uf->sgsr2_convert_set,
         .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &conv_imgs[0]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uf->sgsr2_convert_set,
         .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &conv_imgs[1]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uf->sgsr2_convert_set,
         .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &conv_imgs[2]},
    };
    const VkDescriptorImageInfo upsc_imgs[3] = {
        {upscale_sampler, src_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {upscale_nearest_sampler, sgsr2_md_view[curr_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {upscale_sampler, sgsr2_history_view[prev_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    const VkWriteDescriptorSet upsc_writes[3] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uf->sgsr2_upscale_set,
         .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &upsc_imgs[0]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uf->sgsr2_upscale_set,
         .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &upsc_imgs[1]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uf->sgsr2_upscale_set,
         .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &upsc_imgs[2]},
    };
    pvkUpdateDescriptorSets(g_dev, 3, conv_writes, 0, NULL);
    pvkUpdateDescriptorSets(g_dev, 3, upsc_writes, 0, NULL);

    image_layout(cmd, sgsr2_md[curr_idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                 sgsr2_md_ready[curr_idx] ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    image_layout(cmd, sgsr2_history[curr_idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                 sgsr2_history_ready[curr_idx] ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    const VkExtent2D conv_area = {src_w, src_h};
    const VkRect2D conv_rect = {{0, 0}, conv_area};
    const VkRenderingAttachmentInfo conv_att = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = sgsr2_md_view[curr_idx],
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo conv_ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = conv_area, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &conv_att,
    };
    const VkViewport conv_vp = {0.0f, 0.0f, (float)src_w, (float)src_h, 0.0f, 1.0f};
    pvkCmdBeginRendering(cmd, &conv_ri);
    pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, conv_pipe);
    pvkCmdSetViewport(cmd, 0, 1, &conv_vp);
    pvkCmdSetScissor(cmd, 0, 1, &conv_rect);
    pvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sgsr2_convert_layout,
                             0, 1, &uf->sgsr2_convert_set, 0, NULL);
    pvkCmdPushConstants(cmd, sgsr2_convert_layout, VK_SHADER_STAGE_FRAGMENT_BIT,
                        0, sizeof(convert_push), &convert_push);
    pvkCmdDraw(cmd, 3, 1, 0, 0);
    pvkCmdEndRendering(cmd);

    image_layout(cmd, sgsr2_md[curr_idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    sgsr2_md[curr_idx].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    sgsr2_md_ready[curr_idx] = 1;

    const OaSgsr2UpscalePush upscale_push = {
        .srcOrigin = {0.0f, 0.0f},
        .srcSpan = {(float)src_w / (float)src->w, (float)src_h / (float)src->h},
        .renderSize = {(float)src_w, (float)src_h},
        .texInvSize = {1.0f / (float)src->w, 1.0f / (float)src->h},
        .displaySize = {(float)dst->w, (float)dst->h},
        .jitterOffset = {sgsr2_state.jitter[0], sgsr2_state.jitter[1]},
        .resetHistory = reset ? 1.0f : 0.0f,
        .sharpness = 0.65f,
    };
    const VkExtent2D dst_area = {dst->w, dst->h};
    const VkRect2D dst_rect = {{0, 0}, dst_area};
    const VkRenderingAttachmentInfo upsc_atts[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = dst_view,
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        },
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = sgsr2_history_view[curr_idx],
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        },
    };
    const VkRenderingInfo upsc_ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = dst_area, .layerCount = 1,
        .colorAttachmentCount = 2, .pColorAttachments = upsc_atts,
    };
    const VkViewport dst_vp = {0.0f, 0.0f, (float)dst->w, (float)dst->h, 0.0f, 1.0f};
    pvkCmdBeginRendering(cmd, &upsc_ri);
    pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, upsc_pipe);
    pvkCmdSetViewport(cmd, 0, 1, &dst_vp);
    pvkCmdSetScissor(cmd, 0, 1, &dst_rect);
    pvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sgsr2_upscale_layout,
                             0, 1, &uf->sgsr2_upscale_set, 0, NULL);
    pvkCmdPushConstants(cmd, sgsr2_upscale_layout, VK_SHADER_STAGE_FRAGMENT_BIT,
                        0, sizeof(upscale_push), &upscale_push);
    pvkCmdDraw(cmd, 3, 1, 0, 0);
    pvkCmdEndRendering(cmd);

    image_layout(cmd, sgsr2_history[curr_idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    sgsr2_history[curr_idx].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    sgsr2_history_ready[curr_idx] = 1;

    c->pipeline_valid = 0;
    c->cache_valid = 0;
    c->region_bindings_epoch = 0;
    if (!src->is_rt) transition_tex(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    set_texture_region(dst, OA_RESOLUTION_FULL);

    memcpy(sgsr2_prev_vp, sgsr2_state.curr_vp, sizeof(sgsr2_prev_vp));
    memcpy(sgsr2_prev_cam, sgsr2_state.curr_cam, sizeof(sgsr2_prev_cam));
    sgsr2_prev_have_cam = sgsr2_state.have_cam;
    sgsr2_prev_src_w = src_w;
    sgsr2_prev_src_h = src_h;
    sgsr2_prev_frame = g_frame;
    sgsr2_hist_idx = curr_idx;
    sgsr2_hist_valid = 1;
    sgsr2_jitter_scale = 1.0f;
    return 1;
}

static int oa_upscale_region_to_backbuffer(oa_context *c, oa_tex *src, oa_tex *dst)
{
    if (c != g_ctx || !src || !dst || !dst->is_backbuffer ||
        src->region_level == OA_RESOLUTION_FULL || !src->image || !dst->image)
        return 0;
    uint32_t src_w = oa_resolution_dimension(src->w, src->region_level);
    uint32_t src_h = oa_resolution_dimension(src->h, src->region_level);
    if (src_w >= dst->w || src_h >= dst->h || src_w < 16 || src_h < 16)
        return 0;

    end_rendering(c);
    flush_pending_clear(g_cur->cmd, src);
    flush_pending_clear(g_cur->cmd, dst);

    int mode = veil_upscaler_mode(NULL);
    int log_mode = mode;
    if (mode == OA_UPSCALE_SGSR2 && sgsr2_is_enabled_for_frame() &&
        oa_upscale_sgsr2(c, src, dst, src_w, src_h)) {
        log_mode = 10;
        goto log_active;
    }
    VkImageView src_view = VK_NULL_HANDLE;
    VkImageView dst_view = VK_NULL_HANDLE;
    if (mode == OA_UPSCALE_SGSR || mode == OA_UPSCALE_FSR1 ||
        mode == OA_UPSCALE_SGSR2) {
        if (!upscale_initialize()) return 0;
        src_view = hdr_texture_view(src);
        dst_view = hdr_texture_view(dst);
        if (!src_view || !dst_view) return 0;
    }

    end_rendering(c);
    VkCommandBuffer cmd = g_cur->cmd;

    if (mode == OA_UPSCALE_SGSR || mode == OA_UPSCALE_FSR1 ||
        mode == OA_UPSCALE_SGSR2) {
        transition_tex(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        transition_tex(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        OaUpscaleFrame *uf = &upscale_frames[g_cur - g_f];
        const VkExtent2D dst_area = {dst->w, dst->h};
        const VkRect2D dst_rect = {{0, 0}, dst_area};
        if (!upscale_run_filter(cmd, uf->pre_ui_pass1_set, uf->pre_ui_pass2_set,
                                &uf->pre_ui_inter, &uf->pre_ui_inter_view,
                                src_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                src->w, src->h, 0, 0, (int)src_w, (int)src_h,
                                dst_view, dst->image,
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                dst->vkfmt, dst_area, dst_rect,
                                VK_ATTACHMENT_LOAD_OP_DONT_CARE, mode))
            return 0;
    } else {
        transition_tex(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition_tex(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit = {0};
        blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
        blit.srcOffsets[1] = (VkOffset3D){(int32_t)src_w, (int32_t)src_h, 1};
        blit.dstOffsets[1] = (VkOffset3D){(int32_t)dst->w, (int32_t)dst->h, 1};
        pvkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    c->pipeline_valid = 0;
    c->cache_valid = 0;
    c->region_bindings_epoch = 0;

    if (!src->is_rt) transition_tex(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    set_texture_region(dst, OA_RESOLUTION_FULL);

log_active:
    mv_end_frame();
    {
        static int logged_mode;
        static uint32_t logged_sw, logged_sh, logged_dw, logged_dh;
        if (logged_mode != log_mode || logged_sw != src_w || logged_sh != src_h ||
            logged_dw != dst->w || logged_dh != dst->h) {
            logged_mode = log_mode;
            logged_sw = src_w;
            logged_sh = src_h;
            logged_dw = dst->w;
            logged_dh = dst->h;
            logf_("UPSCALE_PRE_UI active mode=%s src=%ux%u dst=%ux%u src_fmt=%d dst_fmt=%d",
                  log_mode == 10 ? "SGSR2" :
                  (log_mode == OA_UPSCALE_SGSR || log_mode == OA_UPSCALE_SGSR2) ? "SGSR" :
                  log_mode == OA_UPSCALE_FSR1 ? "FSR1" : "LINEAR",
                  src_w, src_h, dst->w, dst->h, (int)src->vkfmt, (int)dst->vkfmt);
        }
    }
    return 1;
}

static int oa_rcas_pre_ui_to_backbuffer(oa_context *c, oa_tex *src, oa_tex *dst, float sharpness)
{
    extern int ogd_edge_aa(void);
    extern float ogd_bloom_strength(void);
    int edge_aa = ogd_edge_aa();
    float bloom = ogd_bloom_strength();
    if (bloom < 0.0f) bloom = 0.0f;
    if (bloom > 1.0f) bloom = 1.0f;
    if (c != g_ctx || !src || !dst || !dst->is_backbuffer ||
        !src->image || !dst->image ||
        (sharpness <= 0.01f && edge_aa <= 0 && bloom <= 0.01f))
        return 0;
    if (!upscale_initialize()) return 0;
    VkPipeline rcas = upscale_fsr_rcas_pipeline(dst->vkfmt);
    VkImageView src_view = hdr_texture_view(src);
    VkImageView dst_view = hdr_texture_view(dst);
    if (!rcas || !src_view || !dst_view) return 0;

    end_rendering(c);
    VkCommandBuffer cmd = g_cur->cmd;
    flush_pending_clear(cmd, src);
    flush_pending_clear(cmd, dst);
    transition_tex(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_tex(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    OaUpscaleFrame *uf = &upscale_frames[g_cur - g_f];
    upscale_write_descriptor(uf->pre_ui_pass1_set, src_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkExtent2D dst_area = {dst->w, dst->h};
    const VkRect2D dst_rect = {{0, 0}, dst_area};
    const OaUpscalePush rcas_push = {
        .srcInvSize = {1.0f / (float)src->w, 1.0f / (float)src->h},
        .srcOrigin = {0.0f, 0.0f},
        .srcSpan = {1.0f, 1.0f},
        .sharpness = sharpness,
        .pad = (edge_aa > 0 ? 10.0f : 0.0f) + bloom,
    };
    upscale_draw(cmd, rcas, uf->pre_ui_pass1_set, dst_view,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, dst_area, dst_rect,
                 VK_ATTACHMENT_LOAD_OP_DONT_CARE, &rcas_push);

    c->pipeline_valid = 0;
    c->cache_valid = 0;
    c->region_bindings_epoch = 0;

    static float logged_sharp = -1.0f;
    static int logged_aa = -1;
    static float logged_bloom = -1.0f;
    static uint32_t logged_w, logged_h;
    if (fabsf(sharpness - logged_sharp) > 0.01f || edge_aa != logged_aa ||
        fabsf(bloom - logged_bloom) > 0.01f || logged_w != dst->w || logged_h != dst->h) {
        logged_sharp = sharpness;
        logged_aa = edge_aa;
        logged_bloom = bloom;
        logged_w = dst->w;
        logged_h = dst->h;
        logf_("RCAS_PRE_UI active sharpness=%.2f aa=%d bloom=%.2f (%ux%u)",
              sharpness, edge_aa, bloom, dst->w, dst->h);
    }
    return 1;
}

static int oa_upscale_present(oa_chain *s, oa_frame *f, uint32_t idx,
                              int src_x, int src_y, int src_w, int src_h,
                              OaViewport viewport, int mode)
{
    if (!s->present.current || !s->present.current->views ||
        viewport.width <= 0 || viewport.height <= 0 || src_w <= 0 || src_h <= 0)
        return 0;
    VkImageView back_view = hdr_texture_view(s->back);
    VkImageView swap_view = s->present.current->views[idx];
    VkImage swap_img = s->present.current->images[idx];
    if (!back_view || !swap_view || !upscale_initialize())
        return 0;

    OaUpscaleFrame *uf = &upscale_frames[f - g_f];
    transition_tex(f->cmd, s->back, VK_IMAGE_LAYOUT_GENERAL);
    const VkRect2D dst_rect = {
        {viewport.x, viewport.y}, {(uint32_t)viewport.width, (uint32_t)viewport.height},
    };
    if (!upscale_run_filter(f->cmd, uf->pass1_set, uf->pass2_set,
                            &uf->fsr_inter, &uf->fsr_inter_view,
                            back_view, VK_IMAGE_LAYOUT_GENERAL,
                            s->w, s->h, src_x, src_y, src_w, src_h,
                            swap_view, swap_img,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, s->swap_fmt,
                            s->extent, dst_rect, VK_ATTACHMENT_LOAD_OP_CLEAR, mode))
        return 0;

    static int logged_mode, logged_sw, logged_sh, logged_dw, logged_dh;
    if (logged_mode != mode || logged_sw != src_w || logged_sh != src_h ||
        logged_dw != viewport.width || logged_dh != viewport.height) {
        logged_mode = mode;
        logged_sw = src_w;
        logged_sh = src_h;
        logged_dw = viewport.width;
        logged_dh = viewport.height;
        logf_("UPSCALE active mode=%s src=%dx%d dst=%dx%d",
              (mode == OA_UPSCALE_SGSR || mode == OA_UPSCALE_SGSR2) ? "SGSR" : "FSR1",
              src_w, src_h, viewport.width, viewport.height);
    }
    return 1;
}

static int oa_oled_present(oa_chain *s, oa_frame *f, uint32_t idx, int mode)
{
    extern int ogd_vmouse_get(float *out_x, float *out_y);
    extern int ogd_colorblind_mode(void);
    float cx = -100.0f, cy = -100.0f;
    int vmouse_on = ogd_vmouse_get(&cx, &cy);
    int cb_mode = ogd_colorblind_mode();
    if ((mode <= 0 && cb_mode <= 0 && !vmouse_on) || !s->present.current || !s->present.current->views)
        return 0;
    VkImageView back_view = hdr_texture_view(s->back);
    VkImageView swap_view = s->present.current->views[idx];
    VkImage swap_img = s->present.current->images[idx];
    VkPipeline pipe = upscale_oled_pipeline(s->swap_fmt);
    if (!back_view || !swap_view || !pipe)
        return 0;

    OaUpscaleFrame *uf = &upscale_frames[f - g_f];
    flush_pending_clear(f->cmd, s->back);
    transition_tex(f->cmd, s->back, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image_layout(f->cmd, swap_img, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    const VkDescriptorImageInfo img_info = {
        upscale_sampler, back_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    const VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = uf->pass1_set,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &img_info,
    };
    pvkUpdateDescriptorSets(g_dev, 1, &write, 0, NULL);

    const OaUpscalePush push = {
        .srcInvSize = {s->w ? 1.0f / (float)s->w : 0.0f, s->h ? 1.0f / (float)s->h : 0.0f},
        .srcOrigin = {vmouse_on ? cx : -100.0f, vmouse_on ? cy : -100.0f},
        .srcSpan = {1.0f, 1.0f},
        .sharpness = (float)mode,
        .pad = (float)cb_mode,
    };
    const VkRect2D dst_rect = {{0, 0}, s->extent};
    const VkViewport vp = {0.0f, 0.0f, (float)s->extent.width, (float)s->extent.height, 0.0f, 1.0f};
    const VkRenderingAttachmentInfo att = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = swap_view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo ri = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = dst_rect,
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &att,
    };
    pvkCmdBeginRendering(f->cmd, &ri);
    pvkCmdBindPipeline(f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    pvkCmdSetViewport(f->cmd, 0, 1, &vp);
    pvkCmdSetScissor(f->cmd, 0, 1, &dst_rect);
    pvkCmdBindDescriptorSets(f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, upscale_layout,
                             0, 1, &uf->pass1_set, 0, NULL);
    pvkCmdPushConstants(f->cmd, upscale_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    pvkCmdDraw(f->cmd, 3, 1, 0, 0);
    pvkCmdEndRendering(f->cmd);
    image_layout(f->cmd, swap_img, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

    static int logged_oled = -1;
    static int logged_cb = -1;
    if ((mode > 0 || cb_mode > 0) && (logged_oled != mode || logged_cb != cb_mode)) {
        logged_oled = mode;
        logged_cb = cb_mode;
        static const char *const kNames[] = {
            "OFF", "OLED_RICH", "FILMIC_ACES", "GOTHIC", "TORCHLIGHT", "VIBRANT", "GRIMDARK"
        };
        const char *mname = (mode >= 0 && mode <= 6) ? kNames[mode] : "CUSTOM";
        logf_("OLED_GRADE active mode=%s(%d) cb=%d (%ux%u)",
              mname, mode, cb_mode, s->extent.width, s->extent.height);
    }
    return 1;
}
