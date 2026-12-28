/*
 * Ambient occlusion for Vulkan programs, DXVK's and VKD3D's among them: over
 * the program's own picture as it is presented, before its anti-aliasing
 * (winnx_aa.h) and all else, out of the depth buffer it was drawn with, which
 * is found as frame generation finds it (framegen_depth.h).
 *
 * The shaders are OpenGL's (horizon-wine/source/gl_ao.h, made SPIR-V by
 * tools/make_postfx_shaders.py). What the program saw its world through is not
 * known here, nor where its status bar and menus are: a lens as most games
 * have it is taken, and what is bright gets less of it.
 *
 * Included by vulkan.c after winnx_aa.h, whose helpers it uses. An OpenGL
 * program's frames do not come here, not even those Zink presents: they get
 * theirs before the program draws its 2D (winnx_opengl.c).
 */
#include "../../horizon-wine/source/ao_lens.h"

/* runtime.c; followed from frame to frame, but what a device and a swapchain
 * need for it they have only if it was on when they were made. */
extern int wine_nx_ambient_occlusion __attribute__((weak));         /* gl_ao_mode */
extern int wine_nx_ambient_occlusion_view __attribute__((weak));    /* gl_ao_show */

static BOOL nx_ao_on(void)
{
    return &wine_nx_ambient_occlusion && __atomic_load_n( &wine_nx_ambient_occlusion, __ATOMIC_RELAXED ) > GL_AO_OFF;
}

struct ao_constants
{
    float place[4], depths[4], view[4], size[4], how[4];
};

enum { NX_AO_NEAR, NX_AO_LOW, NX_AO_MEDIUM, NX_AO_SMOOTH, NX_AO_APPLY, NX_AO_INSTEAD, NX_AO_PIPELINES };
enum { NX_AO_TO_NEAR, NX_AO_TO_SHADE, NX_AO_TO_PICTURE, NX_AO_TARGETS };     /* what is drawn into: R32F, R8, the picture */
enum { NX_AO_T_NEAR, NX_AO_T_OPEN, NX_AO_T_PICTURE, NX_AO_T_SMOOTH, NX_AO_TEXTURES };   /* half its size */

/* For each image of the program's, as nx_aa_image. */
struct nx_ao_image
{
    VkImage image;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkCommandBuffer cmd;
    VkSemaphore done;
    VkFence fence;
    VkDescriptorSet set;        /* with this frame's depth */
    BOOL used;
};

struct nx_ao
{
    BOOL ready, failed;
    uint32_t family, count;
    VkQueue queue;
    VkCommandPool pool;
    VkSampler nearest, linear;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool descriptors;
    VkDescriptorSet set;        /* for the passes in the half size */
    VkPipelineLayout layout;
    VkRenderPass passes[NX_AO_TARGETS];
    VkPipeline pipelines[NX_AO_PIPELINES];
    struct nx_aa_texture textures[NX_AO_TEXTURES];
    VkFramebuffer framebuffers[NX_AO_TEXTURES];
    struct nx_ao_image *per;
    int said, without;          /* times what it goes by was said; frames without a depth buffer, one after the other */
    VkQueryPool times;
    float period;
    double cost;
    uint32_t costs;
};

static VkImageUsageFlags nx_ao_usage( const VkSwapchainCreateInfoKHR *info, VkImageUsageFlags supported )
{
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const VkFormat plain = nx_aa_plain( info->imageFormat );
    const char *why = NULL;

    if (!nx_ao_on()) return 0;
    if (plain != VK_FORMAT_B8G8R8A8_UNORM && plain != VK_FORMAT_R8G8B8A8_UNORM && plain != VK_FORMAT_A2B10G10R10_UNORM_PACK32)
        why = "its format";
    else if (info->imageArrayLayers != 1) why = "its layers";
    else if (info->imageExtent.width < 320 || info->imageExtent.height < 200) why = "its size";
    else if ((supported & usage) != usage) why = "the screen's images cannot be read and drawn in";
    if (!why) return usage;
    nx_vk_trace( "[NXVK] ambient occlusion: not for a swapchain of %ux%u, format %d: %s", info->imageExtent.width,
                 info->imageExtent.height, info->imageFormat, why );
    return 0;
}

/* Waits for what was submitted, which the program's queue may still be at. */
static void nx_ao_release( struct vulkan_device *device, struct nx_ao *ao )
{
    const VkDevice host = device->host.device;
    uint32_t i;

    for (i = 0; ao->per && i < ao->count; i++)
        if (ao->per[i].used) device->p_vkWaitForFences( host, 1, &ao->per[i].fence, VK_TRUE, UINT64_MAX );
    if (ao->per) wine_nx_framegen_depth_forget( host );     /* one of these fences may be what it waits for */
    for (i = 0; ao->per && i < ao->count; i++)
    {
        device->p_vkDestroyFence( host, ao->per[i].fence, NULL );
        device->p_vkDestroySemaphore( host, ao->per[i].done, NULL );
        device->p_vkDestroyFramebuffer( host, ao->per[i].framebuffer, NULL );
        device->p_vkDestroyImageView( host, ao->per[i].view, NULL );
    }
    free( ao->per );
    if (ao->times) device->p_vkDestroyQueryPool( host, ao->times, NULL );
    for (i = 0; i < NX_AO_PIPELINES; i++) device->p_vkDestroyPipeline( host, ao->pipelines[i], NULL );
    for (i = 0; i < NX_AO_TARGETS; i++) device->p_vkDestroyRenderPass( host, ao->passes[i], NULL );
    device->p_vkDestroyPipelineLayout( host, ao->layout, NULL );
    device->p_vkDestroyDescriptorPool( host, ao->descriptors, NULL );
    device->p_vkDestroyDescriptorSetLayout( host, ao->set_layout, NULL );
    device->p_vkDestroySampler( host, ao->nearest, NULL );
    device->p_vkDestroySampler( host, ao->linear, NULL );
    for (i = 0; i < NX_AO_TEXTURES; i++)
    {
        device->p_vkDestroyFramebuffer( host, ao->framebuffers[i], NULL );
        device->p_vkDestroyImageView( host, ao->textures[i].view, NULL );
        device->p_vkDestroyImage( host, ao->textures[i].image, NULL );
        device->p_vkFreeMemory( host, ao->textures[i].memory, NULL );
    }
    if (ao->pool) device->p_vkDestroyCommandPool( host, ao->pool, NULL );
    memset( ao, 0, sizeof(*ao) );
}

static void nx_ao_free( struct vulkan_device *device, struct nx_ao *ao )
{
    if (!ao) return;
    nx_ao_release( device, ao );
    free( ao );
}

/* What a set's textures are: the depth's view is another from frame to frame. */
static void nx_ao_write_set( struct vulkan_device *device, struct nx_ao *ao, VkDescriptorSet set, int open, VkImageView depth )
{
    const VkImageView views[4] = { ao->textures[NX_AO_T_NEAR].view, ao->textures[open].view, ao->textures[NX_AO_T_PICTURE].view,
                                   depth };
    VkDescriptorImageInfo images[4] = {{0}};
    VkWriteDescriptorSet writes[4] = {{0}};
    uint32_t i, count = 0;

    for (i = 0; i < 4; i++)
    {
        if (!views[i]) continue;
        images[i].sampler = i == 2 ? ao->linear : ao->nearest;
        images[i].imageView = views[i];
        images[i].imageLayout = i == 3 ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[count].dstSet = set;
        writes[count].dstBinding = i;
        writes[count].descriptorCount = 1;
        writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[count++].pImageInfo = &images[i];
    }
    device->p_vkUpdateDescriptorSets( device->host.device, count, writes, 0, NULL );
}

static VkResult nx_ao_descriptors( struct vulkan_device *device, struct nx_ao *ao )
{
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPipelineLayoutCreateInfo pipeline_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * (ao->count + 1)};
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(struct ao_constants)};
    VkDescriptorSetLayoutBinding bindings[4] = {{0}};
    VkResult res;
    uint32_t i;

    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if ((res = device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &ao->nearest ))) return res;
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    if ((res = device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &ao->linear ))) return res;
    for (i = 0; i < 4; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    layout_info.bindingCount = 4;
    layout_info.pBindings = bindings;
    pipeline_info.setLayoutCount = pipeline_info.pushConstantRangeCount = 1;
    pipeline_info.pSetLayouts = &ao->set_layout;
    pipeline_info.pPushConstantRanges = &range;
    pool_info.maxSets = ao->count + 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    if ((res = device->p_vkCreateDescriptorSetLayout( device->host.device, &layout_info, NULL, &ao->set_layout )) ||
        (res = device->p_vkCreatePipelineLayout( device->host.device, &pipeline_info, NULL, &ao->layout )) ||
        (res = device->p_vkCreateDescriptorPool( device->host.device, &pool_info, NULL, &ao->descriptors )))
        return res;
    set_info.descriptorPool = ao->descriptors;
    set_info.descriptorSetCount = 1;
    set_info.pSetLayouts = &ao->set_layout;
    if ((res = device->p_vkAllocateDescriptorSets( device->host.device, &set_info, &ao->set ))) return res;
    for (i = 0; !res && i < ao->count; i++)
        res = device->p_vkAllocateDescriptorSets( device->host.device, &set_info, &ao->per[i].set );
    if (!res) nx_ao_write_set( device, ao, ao->set, NX_AO_T_OPEN, VK_NULL_HANDLE );
    return res;
}

/* Into a texture of its own nothing is kept that was there, and the next pass
 * reads it; the picture is drawn over, and presented. */
static VkResult nx_ao_pass( struct vulkan_device *device, int target, VkFormat format, VkRenderPass *pass )
{
    const BOOL picture = target == NX_AO_TO_PICTURE;
    VkAttachmentDescription attachment = {0};
    VkAttachmentReference reference = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {0};
    VkSubpassDependency depends[2] = {{0}, {0}};
    VkRenderPassCreateInfo info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};

    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = picture ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = picture ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = picture ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    /* The frame before may still read what this one draws over. */
    depends[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    depends[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    depends[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    depends[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    depends[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    depends[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    depends[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    depends[1].dstStageMask = picture ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    depends[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    depends[1].dstAccessMask = picture ? 0 : VK_ACCESS_SHADER_READ_BIT;
    info.attachmentCount = info.subpassCount = 1;
    info.dependencyCount = 2;
    info.pAttachments = &attachment;
    info.pSubpasses = &subpass;
    info.pDependencies = depends;
    return device->p_vkCreateRenderPass( device->host.device, &info, NULL, pass );
}

static VkResult nx_ao_pipelines( struct vulkan_device *device, const VkExtent2D *extent, struct nx_ao *ao )
{
    static const struct { const uint32_t *code; size_t size; int target; } shaders[NX_AO_PIPELINES] =
    {
        { ao_near_frag_spv, sizeof(ao_near_frag_spv), NX_AO_TO_NEAR },
        { ao_low_frag_spv, sizeof(ao_low_frag_spv), NX_AO_TO_SHADE },
        { ao_medium_frag_spv, sizeof(ao_medium_frag_spv), NX_AO_TO_SHADE },
        { ao_smooth_frag_spv, sizeof(ao_smooth_frag_spv), NX_AO_TO_SHADE },
        { ao_apply_frag_spv, sizeof(ao_apply_frag_spv), NX_AO_TO_PICTURE },
        { ao_apply_frag_spv, sizeof(ao_apply_frag_spv), NX_AO_TO_PICTURE },
    };
    VkPipelineShaderStageCreateInfo stages[2] = {{0}, {0}};
    VkPipelineVertexInputStateCreateInfo vertex = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo viewport_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo multisample = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend = {0};
    VkPipelineColorBlendStateCreateInfo blend_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkViewport viewport = {0, 0, 0, 0, 0.0f, 1.0f};
    VkRect2D scissor = {{0, 0}, {0, 0}};
    VkShaderModule vert = VK_NULL_HANDLE;
    VkResult res;
    int i;

    if ((res = nx_menu_shader( device, aa_vert_spv, sizeof(aa_vert_spv), &vert ))) return res;
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[0].pName = stages[1].pName = "main";
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    viewport_state.viewportCount = viewport_state.scissorCount = 1;
    viewport_state.pViewports = &viewport;
    viewport_state.pScissors = &scissor;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    /* What is there times what is drawn. */
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend_state.attachmentCount = 1;
    blend_state.pAttachments = &blend;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport_state;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend_state;
    info.layout = ao->layout;
    for (i = 0; !res && i < NX_AO_PIPELINES; i++)
    {
        const BOOL picture = shaders[i].target == NX_AO_TO_PICTURE;

        if ((res = nx_menu_shader( device, shaders[i].code, shaders[i].size, &stages[1].module ))) break;
        scissor.extent.width = picture ? extent->width : extent->width / 2;
        scissor.extent.height = picture ? extent->height : extent->height / 2;
        viewport.width = scissor.extent.width;
        viewport.height = scissor.extent.height;
        blend.blendEnable = i == NX_AO_APPLY;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | (picture ? VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT : 0);
        info.renderPass = ao->passes[shaders[i].target];
        res = device->p_vkCreateGraphicsPipelines( device->host.device, VK_NULL_HANDLE, 1, &info, NULL, &ao->pipelines[i] );
        device->p_vkDestroyShaderModule( device->host.device, stages[1].module, NULL );
    }
    device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
    return res;
}

static VkResult nx_ao_framebuffer( struct vulkan_device *device, VkRenderPass pass, VkImageView view, uint32_t width,
                                   uint32_t height, VkFramebuffer *framebuffer )
{
    VkFramebufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};

    info.renderPass = pass;
    info.attachmentCount = info.layers = 1;
    info.pAttachments = &view;
    info.width = width;
    info.height = height;
    return device->p_vkCreateFramebuffer( device->host.device, &info, NULL, framebuffer );
}

static VkResult nx_ao_make( struct vulkan_device *device, struct swapchain *swapchain, struct nx_ao *ao )
{
    static const struct { VkFormat format; VkImageUsageFlags usage; int target; } textures[NX_AO_TEXTURES] =
    {
        { VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, NX_AO_TO_NEAR },
        { VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, NX_AO_TO_SHADE },
        { VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT, -1 },
        { VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, NX_AO_TO_SHADE },
    };
    const VkExtent2D *extent = &swapchain->nx_aa_extent;
    const uint32_t across = extent->width / 2, down = extent->height / 2;
    VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkQueryPoolCreateInfo query_info = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    VkPhysicalDeviceProperties properties;
    VkImage *images = NULL;
    VkResult res;
    uint32_t i;

    pool_info.queueFamilyIndex = ao->family;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if ((res = device->p_vkCreateCommandPool( device->host.device, &pool_info, NULL, &ao->pool ))) return res;
    if ((res = nx_ao_pass( device, NX_AO_TO_NEAR, VK_FORMAT_R32_SFLOAT, &ao->passes[NX_AO_TO_NEAR] )) ||
        (res = nx_ao_pass( device, NX_AO_TO_SHADE, VK_FORMAT_R8_UNORM, &ao->passes[NX_AO_TO_SHADE] )) ||
        (res = nx_ao_pass( device, NX_AO_TO_PICTURE, swapchain->nx_aa_format, &ao->passes[NX_AO_TO_PICTURE] )))
        return res;
    for (i = 0; i < NX_AO_TEXTURES; i++)
    {
        if ((res = nx_aa_texture( device, textures[i].format, across, down, textures[i].usage | VK_IMAGE_USAGE_SAMPLED_BIT, 0,
                                  &ao->textures[i] )))
            return res;
        if (textures[i].target >= 0 && (res = nx_ao_framebuffer( device, ao->passes[textures[i].target], ao->textures[i].view,
                                                                 across, down, &ao->framebuffers[i] )))
            return res;
    }

    if ((res = nx_aa_images( device, swapchain, &ao->count, NULL ))) return res;
    if (!(images = calloc( ao->count, sizeof(*images) )) || !(ao->per = calloc( ao->count, sizeof(*ao->per) )))
    {
        free( images );
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    res = nx_aa_images( device, swapchain, &ao->count, images );
    cmd_info.commandPool = ao->pool;
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_info.commandBufferCount = 1;
    for (i = 0; !res && i < ao->count; i++)
    {
        struct nx_ao_image *per = &ao->per[i];

        per->image = images[i];
        if ((res = device->p_vkCreateSemaphore( device->host.device, &semaphore_info, NULL, &per->done )) ||
            (res = device->p_vkCreateFence( device->host.device, &fence_info, NULL, &per->fence )) ||
            (res = device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &per->cmd )) ||
            (res = nx_aa_view( device, per->image, swapchain->nx_aa_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &per->view )))
            break;
        res = nx_ao_framebuffer( device, ao->passes[NX_AO_TO_PICTURE], per->view, extent->width, extent->height,
                                 &per->framebuffer );
    }
    free( images );
    if (res || (res = nx_ao_descriptors( device, ao )) || (res = nx_ao_pipelines( device, extent, ao ))) return res;

    device->physical_device->instance->p_vkGetPhysicalDeviceProperties( device->physical_device->host.physical_device,
                                                                        &properties );
    ao->period = properties.limits.timestampPeriod;
    query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    query_info.queryCount = 2 * ao->count;
    if (device->queue_props[ao->family].timestampValidBits &&
        device->p_vkCreateQueryPool( device->host.device, &query_info, NULL, &ao->times ))
        ao->times = VK_NULL_HANDLE;
    return VK_SUCCESS;
}

static void nx_ao_draw( struct vulkan_device *device, struct nx_ao *ao, VkCommandBuffer cmd, int target, VkFramebuffer framebuffer,
                        const VkExtent2D *extent, int pipeline, const VkDescriptorSet *set )
{
    VkRenderPassBeginInfo pass = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};

    pass.renderPass = ao->passes[target];
    pass.framebuffer = framebuffer;
    pass.renderArea.extent = *extent;
    device->p_vkCmdBeginRenderPass( cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );
    device->p_vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao->pipelines[pipeline] );
    device->p_vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao->layout, 0, 1, set, 0, NULL );
    device->p_vkCmdDraw( cmd, 3, 1, 0, 0 );
    device->p_vkCmdEndRenderPass( cmd );
}

/* Another frame's may be another depth buffer: recorded for each. */
static VkResult nx_ao_record( struct vulkan_device *device, struct swapchain *swapchain, struct nx_ao *ao, uint32_t index,
                              const struct wine_nx_framegen_depth *depth, int mode, int show )
{
    const VkExtent2D extent = swapchain->nx_aa_extent, half = { extent.width / 2, extent.height / 2 };
    const struct nx_ao_image *per = &ao->per[index];
    const VkCommandBuffer cmd = per->cmd;
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkMemoryBarrier drawn = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    struct ao_constants constants;
    struct gl_ao_lens lens;
    VkImageBlit blit = {{0}};
    VkResult res;

    gl_ao_lens_guess( depth->turned, depth->values, depth->far_plane, extent.width, extent.height, &lens );
    constants = (struct ao_constants)
    {
        .place = { depth->from[0] * depth->width, depth->from[1] * depth->height, depth->size[0] * depth->width / extent.width,
                   depth->size[1] * depth->height / extent.height },
        .depths = { lens.scale, lens.base, lens.values, lens.far_plane },
        .view = { 4.0f * lens.slope[0] / extent.width, 4.0f * lens.slope[1] / extent.height,
                  (3.0f / extent.width - 1.0f) * lens.slope[0], (3.0f / extent.height - 1.0f) * lens.slope[1] },
        .size = { half.width, half.height, 0.18f * half.height, lens.range * gl_ao_steps( depth->coarse ? 16 : 24 ) },
        /* Drawing into an sRGB image multiplies light, not what is stored. */
        .how = { 0.0f, 0.0f, nx_aa_plain( swapchain->nx_aa_format ) != swapchain->nx_aa_format ? 2.2f : 1.0f, show },
    };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if ((res = device->p_vkBeginCommandBuffer( cmd, &begin ))) return res;
    if (ao->times)
    {
        device->p_vkCmdResetQueryPool( cmd, ao->times, 2 * index, 2 );
        device->p_vkCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, ao->times, 2 * index );
    }
    /* The depth stays in the layout the program has it in, which the driver
     * makes nothing of; its next frame waits until this is read. */
    drawn.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    drawn.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &drawn,
                                    0, NULL, 0, NULL );
    /* The picture in half its size, for how bright it is. */
    nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL );
    nx_aa_barrier( device, cmd, ao->textures[NX_AO_T_PICTURE].image, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                   VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL );
    blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
    blit.srcOffsets[1].x = 2 * half.width;
    blit.srcOffsets[1].y = 2 * half.height;
    blit.dstOffsets[1].x = half.width;
    blit.dstOffsets[1].y = half.height;
    blit.srcOffsets[1].z = blit.dstOffsets[1].z = 1;
    device->p_vkCmdBlitImage( cmd, per->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ao->textures[NX_AO_T_PICTURE].image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR );
    nx_aa_barrier( device, cmd, ao->textures[NX_AO_T_PICTURE].image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL );
    nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                   VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL );
    device->p_vkCmdPushConstants( cmd, ao->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants );
    nx_ao_draw( device, ao, cmd, NX_AO_TO_NEAR, ao->framebuffers[NX_AO_T_NEAR], &half, NX_AO_NEAR, &per->set );
    nx_ao_draw( device, ao, cmd, NX_AO_TO_SHADE, ao->framebuffers[NX_AO_T_OPEN], &half,
                mode == GL_AO_LOW ? NX_AO_LOW : NX_AO_MEDIUM, &ao->set );
    nx_ao_draw( device, ao, cmd, NX_AO_TO_SHADE, ao->framebuffers[NX_AO_T_SMOOTH], &half, NX_AO_SMOOTH, &ao->set );
    nx_ao_draw( device, ao, cmd, NX_AO_TO_PICTURE, per->framebuffer, &extent, show == GL_AO_PICTURE ? NX_AO_APPLY : NX_AO_INSTEAD,
                &per->set );
    if (ao->times) device->p_vkCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, ao->times, 2 * index + 1 );
    return device->p_vkEndCommandBuffer( cmd );
}

/* All of it, on the program's queue. */
static BOOL nx_ao_prepare( struct vulkan_queue *queue, struct swapchain *swapchain, struct nx_ao *ao )
{
    struct vulkan_device *device = queue->device;
    VkResult res = VK_ERROR_FEATURE_NOT_PRESENT;

    nx_ao_release( device, ao );
    ao->family = queue->info.queueFamilyIndex;
    ao->queue = queue->host.queue;
    if (device->queue_props[ao->family].queueFlags & VK_QUEUE_GRAPHICS_BIT) res = nx_ao_make( device, swapchain, ao );
    if (!res) return ao->ready = TRUE;
    nx_vk_trace( "[NXVK] ambient occlusion off: %d", res );
    nx_ao_release( device, ao );
    ao->failed = TRUE;
    return FALSE;
}

static void nx_ao_count( struct vulkan_device *device, struct nx_ao *ao, uint32_t index )
{
    uint64_t times[2];

    if (!ao->times || device->p_vkGetQueryPoolResults( device->host.device, ao->times, 2 * index, 2, sizeof(times), times,
                                                       sizeof(times[0]), VK_QUERY_RESULT_64_BIT ))
        return;
    if (times[1] > times[0]) ao->cost += (times[1] - times[0]) * (double)ao->period / 1e6;
    if (++ao->costs != 600) return;
    nx_vk_trace( "[NXVK] ambient occlusion takes %.2f ms of the GPU a frame", ao->cost / ao->costs );
    ao->cost = 0.0;
    ao->costs = 0;
}

/* What the present waited for this waits for, and it for this. */
static void nx_ao_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info, struct swapchain *swapchain,
                           struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    const int mode = nx_ao_on() ? __atomic_load_n( &wine_nx_ambient_occlusion, __ATOMIC_RELAXED ) : GL_AO_OFF;
    const int asked = &wine_nx_ambient_occlusion_view ? __atomic_load_n( &wine_nx_ambient_occlusion_view, __ATOMIC_RELAXED ) : 0;
    const int show = !asked && wine_nx_framegen_depth_view_left() ? GL_AO_DISTANCE : asked;
    const uint32_t index = present_info->pImageIndices[0];
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
    struct wine_nx_framegen_depth depth;
    VkPipelineStageFlags *stages;
    struct nx_ao_image *per;
    char report[600];
    struct nx_ao *ao;
    BOOL drawn = FALSE;
    uint32_t i;
    int found;

    if (!swapchain->nx_ao_usable || swapchain->nx_displaced || mode == GL_AO_OFF) return;
    if (!swapchain->nx_ao && !(swapchain->nx_ao = calloc( 1, sizeof(*swapchain->nx_ao) ))) return;
    ao = swapchain->nx_ao;
    if (ao->failed) return;
    if ((!ao->ready || ao->queue != queue->host.queue) && !nx_ao_prepare( queue, swapchain, ao )) return;
    if (index >= ao->count) return;
    per = &ao->per[index];
    if (!(stages = mem_alloc( pool, sizeof(*stages) * (present_info->waitSemaphoreCount + 1) ))) return;
    if (per->used)
    {
        /* Long done: the image has been shown and acquired since. */
        if (device->p_vkWaitForFences( device->host.device, 1, &per->fence, VK_TRUE, UINT64_MAX )) return;
        nx_ao_count( device, ao, index );
        per->used = FALSE;
    }
    found = wine_nx_framegen_depth_early( device->host.device, swapchain->nx_aa_extent.width, swapchain->nx_aa_extent.height, &depth );
    if (found)
    {
        nx_ao_write_set( device, ao, per->set, NX_AO_T_SMOOTH, depth.view );
        for (i = 0; i < present_info->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        submit.waitSemaphoreCount = present_info->waitSemaphoreCount;
        submit.pWaitSemaphores = present_info->pWaitSemaphores;
        submit.pWaitDstStageMask = stages;
        submit.commandBufferCount = submit.signalSemaphoreCount = 1;
        submit.pCommandBuffers = &per->cmd;
        submit.pSignalSemaphores = &per->done;
        drawn = !nx_ao_record( device, swapchain, ao, index, &depth, mode, show ) &&
                !device->p_vkResetFences( device->host.device, 1, &per->fence ) &&
                !device->p_vkQueueSubmit( queue->host.queue, 1, &submit, per->fence );
    }
    wine_nx_framegen_depth_end( drawn ? per->fence : VK_NULL_HANDLE );
    /* What it goes by is said when that is another, and when there is none for long. */
    ao->without = found ? 0 : ao->without + 1;
    if (((found && (depth.another || !ao->said)) || ao->without == 600) && ao->said < 30)
    {
        wine_nx_framegen_depth_report( report, sizeof(report) );
        if (found) nx_vk_trace( "[NXVK] ambient occlusion (%s) over the program's picture, %ux%u, format %d, before all else; "
                                "depth buffer %s", gl_ao_mode_name( mode ), swapchain->nx_aa_extent.width,
                                swapchain->nx_aa_extent.height, swapchain->nx_aa_format, report );
        else nx_vk_trace( "[NXVK] ambient occlusion: 600 frames without a depth buffer, %s", report );
        ao->said++;
    }
    if (!drawn) return;
    per->used = TRUE;
    present_info->waitSemaphoreCount = 1;
    present_info->pWaitSemaphores = &per->done;
}
