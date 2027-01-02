/*
 * Clarity, trails, bump mapping and sharpening that fades with distance for
 * Vulkan programs, DXVK's and VKD3D's among them: over the program's own picture as it is
 * presented, after its anti-aliasing (winnx_aa.h) and before it is scaled, in
 * one pass.
 *
 * The shaders and what they are for are OpenGL's (horizon-wine/source/
 * gl_look.h, made SPIR-V by tools/make_postfx_shaders.py). Sharpening is FSR's
 * and the scaler's last step (tools/fshack_rcas.comp) otherwise; once a depth
 * buffer was found to go by it is done here, where a pixel of the picture is
 * one of the program's. Bump mapping goes by one too where it is found, and has
 * the same relief without.
 *
 * Included by vulkan.c after winnx_ao.h and winnx_bloom.h, whose helpers it
 * uses. An OpenGL program's frames do not come here, as for those.
 */
#include "../../horizon-wine/source/look.h"

/* runtime.c; followed from frame to frame: a swapchain always has what it
 * needs, but depth buffers are only watched in a device made with that on. */
extern int wine_nx_clarity __attribute__((weak));           /* look_mode, */
extern int wine_nx_trails __attribute__((weak));            /* likewise */
extern int wine_nx_sharpness_by_depth __attribute__((weak));
extern int wine_nx_bump_mapping __attribute__((weak));      /* look_mode */

static int nx_look_mode( const int *setting )
{
    const int mode = setting ? __atomic_load_n( setting, __ATOMIC_RELAXED ) : LOOK_OFF;

    return mode > LOOK_OFF && mode < LOOK_COUNT ? mode : LOOK_OFF;
}

static BOOL nx_far_on(void)
{
    return nx_upscaling_mode == 1 && &wine_nx_sharpness_by_depth && __atomic_load_n( &wine_nx_sharpness_by_depth, __ATOMIC_RELAXED );
}

static BOOL nx_bump_on(void)
{
    return nx_look_mode( &wine_nx_bump_mapping ) != LOOK_OFF;
}

struct look_constants
{
    float place[4], what[4], depths[4], spot[4], lit[4];
};

enum { NX_LOOK_LIGHT, NX_LOOK_DOWN, NX_LOOK_UP, NX_LOOK_PASSES };

struct nx_look
{
    BOOL ready, failed;
    BOOL laid;                  /* its textures are in the layout they are read in */
    BOOL shown;                 /* before has the picture that was shown last */
    BOOL deep;                  /* a depth buffer was found */
    BOOL said_deep;
    int said;                   /* modes that were, a bit each */
    struct look_trail trail;
    struct nx_over over;
    VkSampler linear, nearest;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool descriptors;
    VkDescriptorSet sets[LOOK_LEVELS + 1];      /* to read the picture, and each level */
    VkPipelineLayout layout;
    VkRenderPass fresh;
    VkPipeline pipelines[NX_LOOK_PASSES][LOOK_LEVELS], apply;   /* for the size of each level, and the picture's */
    struct nx_aa_texture picture, before, levels[LOOK_LEVELS];
    VkFramebuffer framebuffers[LOOK_LEVELS];
};

static void nx_look_release( struct vulkan_device *device, struct nx_look *look )
{
    const VkDevice host = device->host.device;
    const BOOL deep = look->deep;
    uint32_t i, k;

    nx_over_wait( device, &look->over );
    if (look->over.per) wine_nx_framegen_depth_forget( host );  /* one of its fences may be what it waits for */
    nx_over_release( device, &look->over );
    for (i = 0; i < LOOK_LEVELS; i++)
    {
        for (k = 0; k < NX_LOOK_PASSES; k++) device->p_vkDestroyPipeline( host, look->pipelines[k][i], NULL );
        device->p_vkDestroyFramebuffer( host, look->framebuffers[i], NULL );
        nx_bloom_texture_gone( device, &look->levels[i] );
    }
    device->p_vkDestroyPipeline( host, look->apply, NULL );
    nx_bloom_texture_gone( device, &look->picture );
    nx_bloom_texture_gone( device, &look->before );
    device->p_vkDestroyRenderPass( host, look->fresh, NULL );
    device->p_vkDestroyPipelineLayout( host, look->layout, NULL );
    device->p_vkDestroyDescriptorPool( host, look->descriptors, NULL );
    device->p_vkDestroyDescriptorSetLayout( host, look->set_layout, NULL );
    device->p_vkDestroySampler( host, look->linear, NULL );
    device->p_vkDestroySampler( host, look->nearest, NULL );
    memset( look, 0, sizeof(*look) );
    look->deep = deep;
}

static void nx_look_free( struct vulkan_device *device, struct nx_look *look )
{
    if (!look) return;
    nx_look_release( device, look );
    free( look );
}

/* What a set's textures are; the depth is another from frame to frame, the
 * picture in its place where there is none. */
static void nx_look_write_set( struct vulkan_device *device, struct nx_look *look, VkDescriptorSet set, VkImageView from,
                               VkImageView depth )
{
    const VkDescriptorImageInfo images[4] =
    {
        { look->linear, from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { look->linear, look->picture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { look->nearest, look->before.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { look->nearest, depth ? depth : look->picture.view,
          depth ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet writes[4] = {{0}};
    uint32_t i;

    for (i = 0; i < 4; i++)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    device->p_vkUpdateDescriptorSets( device->host.device, 4, writes, 0, NULL );
}

static VkResult nx_look_descriptors( struct vulkan_device *device, struct nx_look *look )
{
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const uint32_t count = LOOK_LEVELS + 1 + look->over.count;
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPipelineLayoutCreateInfo pipeline_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * count};
    VkPushConstantRange range = {stages, 0, sizeof(struct look_constants)};
    VkDescriptorSetLayoutBinding bindings[4] = {{0}};
    VkResult res;
    uint32_t i;

    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if ((res = device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &look->nearest ))) return res;
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    if ((res = device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &look->linear ))) return res;
    for (i = 0; i < 4; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].stageFlags = stages;
    }
    layout_info.bindingCount = 4;
    layout_info.pBindings = bindings;
    pipeline_info.setLayoutCount = pipeline_info.pushConstantRangeCount = 1;
    pipeline_info.pSetLayouts = &look->set_layout;
    pipeline_info.pPushConstantRanges = &range;
    pool_info.maxSets = count;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    if ((res = device->p_vkCreateDescriptorSetLayout( device->host.device, &layout_info, NULL, &look->set_layout )) ||
        (res = device->p_vkCreatePipelineLayout( device->host.device, &pipeline_info, NULL, &look->layout )) ||
        (res = device->p_vkCreateDescriptorPool( device->host.device, &pool_info, NULL, &look->descriptors )))
        return res;
    set_info.descriptorPool = look->descriptors;
    set_info.descriptorSetCount = 1;
    set_info.pSetLayouts = &look->set_layout;
    for (i = 0; i <= LOOK_LEVELS; i++)
    {
        if ((res = device->p_vkAllocateDescriptorSets( device->host.device, &set_info, &look->sets[i] ))) return res;
        nx_look_write_set( device, look, look->sets[i], i ? look->levels[i - 1].view : look->picture.view, VK_NULL_HANDLE );
    }
    for (i = 0; !res && i < look->over.count; i++)
        res = device->p_vkAllocateDescriptorSets( device->host.device, &set_info, &look->over.per[i].set );
    return res;
}

static VkResult nx_look_pipelines( struct vulkan_device *device, const VkExtent2D *extent, struct nx_look *look )
{
    static const struct { const uint32_t *code; size_t size; } shaders[NX_LOOK_PASSES] =
    {
        { look_light_frag_spv, sizeof(look_light_frag_spv) },
        { bloom_down_frag_spv, sizeof(bloom_down_frag_spv) },
        { bloom_up_frag_spv, sizeof(bloom_up_frag_spv) },
    };
    const VkPipelineColorBlendAttachmentState light = {.colorWriteMask = VK_COLOR_COMPONENT_R_BIT},
        colours = {.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
    VkShaderModule vert = VK_NULL_HANDLE, eye = VK_NULL_HANDLE;
    VkResult res;
    int i, k;

    if (!(res = nx_menu_shader( device, aa_vert_spv, sizeof(aa_vert_spv), &vert )) &&
        !(res = nx_menu_shader( device, look_vert_spv, sizeof(look_vert_spv), &eye )))
        res = nx_over_pipeline( device, eye, look_apply_frag_spv, sizeof(look_apply_frag_spv), look->layout, look->over.pass,
                                extent->width, extent->height, &colours, &look->apply );
    for (i = 0; !res && i < LOOK_LEVELS; i++)
    {
        const VkExtent2D size = nx_bloom_size( extent, i );

        for (k = 0; !res && k < NX_LOOK_PASSES; k++)
        {
            if ((k == NX_LOOK_LIGHT) != !i && k != NX_LOOK_UP) continue;
            if (k == NX_LOOK_UP && i == LOOK_LEVELS - 1) continue;
            res = nx_over_pipeline( device, vert, shaders[k].code, shaders[k].size, look->layout, look->fresh, size.width,
                                    size.height, &light, &look->pipelines[k][i] );
        }
    }
    device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
    device->p_vkDestroyShaderModule( device->host.device, eye, NULL );
    return res;
}

static VkResult nx_look_make( struct vulkan_queue *queue, struct swapchain *swapchain, struct nx_look *look )
{
    const VkImageUsageFlags copied = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    /* What is stored, whatever it says. */
    const VkFormat plain = nx_aa_plain( swapchain->nx_aa_format );
    struct vulkan_device *device = queue->device;
    const VkExtent2D *extent = &swapchain->nx_aa_extent;
    VkResult res;
    int i;

    if ((res = nx_over_make( queue, swapchain, "clarity, trails, bump mapping and sharpening by depth", &look->over )) ||
        (res = nx_over_pass( device, NX_OVER_FRESH, VK_FORMAT_R8_UNORM, &look->fresh )) ||
        (res = nx_aa_texture( device, plain, extent->width, extent->height, copied, 0, &look->picture )) ||
        (res = nx_aa_texture( device, plain, extent->width, extent->height, copied, 0, &look->before )))
        return res;
    for (i = 0; i < LOOK_LEVELS; i++)
    {
        const VkExtent2D size = nx_bloom_size( extent, i );

        if ((res = nx_aa_texture( device, VK_FORMAT_R8_UNORM, size.width, size.height,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &look->levels[i] )) ||
            (res = nx_over_framebuffer( device, look->fresh, look->levels[i].view, size.width, size.height,
                                        &look->framebuffers[i] )))
            return res;
    }
    if ((res = nx_look_descriptors( device, look ))) return res;
    return nx_look_pipelines( device, extent, look );
}

/* The image a pass drew over, or that has the program's picture, into one of
 * the textures; the image is then to be drawn over or to be presented. */
static void nx_look_copy( struct vulkan_device *device, const struct nx_over_image *per, VkImage texture, const VkExtent2D *extent,
                          BOOL present )
{
    const VkCommandBuffer cmd = per->cmd;
    VkImageCopy copy = {0};

    nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL );
    nx_aa_barrier( device, cmd, texture, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL );
    copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
    copy.extent = (VkExtent3D){ extent->width, extent->height, 1 };
    device->p_vkCmdCopyImage( cmd, per->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, texture,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
    nx_aa_barrier( device, cmd, texture, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL );
    if (present)
        nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR );
    else
        nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL );
}

/* As gl_look_draw: what is its uniform, bump how strong the relief is, depth
 * NULL without one. */
static VkResult nx_look_record( struct vulkan_device *device, struct swapchain *swapchain, struct nx_look *look, uint32_t index,
                                const float what[4], float bump, BOOL trails, const struct wine_nx_framegen_depth *depth )
{
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkExtent2D extent = swapchain->nx_aa_extent;
    const struct nx_over_image *per = &look->over.per[index];
    const VkCommandBuffer cmd = per->cmd;
    struct look_constants constants;
    VkExtent2D sizes[LOOK_LEVELS];
    VkResult res;
    int i;

    if ((res = nx_over_record( device, &look->over, index ))) return res;
    if (!look->laid)
        for (i = 0; i <= LOOK_LEVELS; i++)
            nx_aa_barrier( device, cmd, i ? look->levels[i - 1].image : look->before.image, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                           VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL );
    nx_look_copy( device, per, look->picture.image, &extent, FALSE );
    for (i = 0; i < LOOK_LEVELS; i++) sizes[i] = nx_bloom_size( &extent, i );
    for (i = 0; what[0] > 0.0f && i < 2 * LOOK_LEVELS - 1; i++)
    {
        const int down = i < LOOK_LEVELS, level = down ? i : 2 * LOOK_LEVELS - 2 - i;
        const VkExtent2D *read = !level && down ? &extent : &sizes[down ? level - 1 : level + 1];
        const struct bloom_constants level_constants =
        {
            .place = { 0.0f, 0.0f, 1.0f / sizes[level].width, 1.0f / sizes[level].height },
            .texel = { 1.0f / read->width, 1.0f / read->height },
            .how = { 1.0f },
        };

        device->p_vkCmdPushConstants( cmd, look->layout, stages, 0, sizeof(level_constants), &level_constants );
        nx_over_draw( device, cmd, look->fresh, look->framebuffers[level], sizes[level].width, sizes[level].height,
                      look->pipelines[!down ? NX_LOOK_UP : level ? NX_LOOK_DOWN : NX_LOOK_LIGHT][level], look->layout,
                      look->sets[down ? level : level + 2] );
    }
    memset( &constants, 0, sizeof(constants) );
    constants.place[2] = 1.0f / extent.width;
    constants.place[3] = 1.0f / extent.height;
    memcpy( constants.what, what, sizeof(constants.what) );
    look_lit( extent.width, extent.height, 0, constants.lit );
    constants.lit[2] = bump;
    if (depth)
    {
        const float far_plane = depth->values ? depth->far_plane
                                : look_far( 0, __atomic_load_n( &wine_nx_framegen_depth_adjusts[WINE_NX_DEPTH_FAR], __ATOMIC_RELAXED ) );
        VkMemoryBarrier drawn = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        struct gl_ao_lens lens;

        gl_ao_lens_guess( depth->turned, depth->values, far_plane, extent.width, extent.height, &lens );
        constants.depths[0] = lens.scale;
        constants.depths[1] = lens.base;
        constants.depths[2] = lens.values;
        constants.depths[3] = lens.far_plane;
        memcpy( constants.spot, depth->from, sizeof(depth->from) );
        memcpy( constants.spot + 2, depth->size, sizeof(depth->size) );
        /* As ambient occlusion has it (nx_ao_record). */
        drawn.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        drawn.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &drawn,
                                        0, NULL, 0, NULL );
    }
    device->p_vkCmdPushConstants( cmd, look->layout, stages, 0, sizeof(constants), &constants );
    nx_over_draw( device, cmd, look->over.pass, per->framebuffer, extent.width, extent.height, look->apply, look->layout, per->set );
    if (trails) nx_look_copy( device, per, look->before.image, &extent, TRUE );
    return nx_over_recorded( device, &look->over, index );
}

/* How strong the scaler's sharpening is to be for the frame presented next, in
 * swapchain->nx_strength, and whether it is done here instead. */
static void nx_look_strength( struct swapchain *swapchain )
{
    const struct nx_look *look = swapchain->nx_look;
    float strength;

    swapchain->nx_far = swapchain->fsr && nx_far_on() && look && look->deep && !look->failed && !swapchain->nx_displaced;
    strength = swapchain->nx_far ? 0.0f : fsr_strength( nx_sharpness() );
    __atomic_store( &swapchain->nx_strength, &strength, __ATOMIC_RELAXED );  /* frame generation's thread reads it */
}

/* asked: ambient occlusion has looked for this frame's depth buffer already. */
static void nx_look_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info, struct swapchain *swapchain, BOOL asked,
                             struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    const uint32_t index = present_info->pImageIndices[0];
    const int clarity = nx_look_mode( &wine_nx_clarity ), trails = nx_look_mode( &wine_nx_trails );
    const int bump = nx_look_mode( &wine_nx_bump_mapping );
    const BOOL by_depth = swapchain->fsr && nx_far_on();
    const int say = (clarity ? 1 << clarity : 0) | (trails ? 16 << trails : 0) | (bump ? 256 << bump : 0);
    struct wine_nx_framegen_depth depth;
    float what[4] = { look_clarity( clarity ) };
    struct nx_over_image *per;
    BOOL drawn = FALSE;
    struct nx_look *look;
    int found = 0;
    VkResult res;

    if (swapchain->nx_look && (!trails || swapchain->nx_displaced)) swapchain->nx_look->shown = FALSE;
    if (!swapchain->nx_bloom_usable || swapchain->nx_displaced || (!clarity && !trails && !bump && !by_depth)) return;
    if (!swapchain->nx_look && !(swapchain->nx_look = calloc( 1, sizeof(*swapchain->nx_look) ))) return;
    look = swapchain->nx_look;
    if (look->failed) return;
    if (!look->ready || look->over.queue != queue->host.queue)
    {
        nx_look_release( device, look );
        if ((res = nx_look_make( queue, swapchain, look )))
        {
            nx_vk_trace( "[NXVK] clarity, trails, bump mapping and sharpening by depth off: %d", res );
            nx_look_release( device, look );
            look->failed = TRUE;
            return;
        }
        look->ready = TRUE;
    }
    if (index >= look->over.count || !nx_over_again( device, &look->over, index )) return;
    per = &look->over.per[index];
    what[1] = look_trail_keeps( &look->trail, wine_nx_framegen_now() * 10000.0, trails );
    if (!look->shown) what[1] = 0.0f;
    if (swapchain->nx_far) what[2] = 4.0f * fsr_strength( nx_sharpness() );
    what[3] = nx_aa_plain( swapchain->nx_aa_format ) != swapchain->nx_aa_format;
    if (by_depth || bump)
    {
        found = asked ? wine_nx_framegen_depth_again( device->host.device, &depth )
                      : wine_nx_framegen_depth_early( device->host.device, swapchain->nx_aa_extent.width,
                                                      swapchain->nx_aa_extent.height, &depth );
        /* From the next frame on the scaler leaves it to this. */
        if (found) look->deep = TRUE;
    }
    if (what[0] > 0.0f || trails || bump || what[2] > 0.0f)
    {
        nx_look_write_set( device, look, per->set, look->levels[0].view, found ? depth.view : VK_NULL_HANDLE );
        drawn = !nx_look_record( device, swapchain, look, index, what, look_bump( bump ), trails != 0, found ? &depth : NULL ) &&
                nx_over_submit( queue, &look->over, index, present_info, pool );
    }
    if (by_depth || bump) wine_nx_framegen_depth_end( drawn && found ? per->fence : VK_NULL_HANDLE );
    if (found && !look->said_deep)
    {
        char report[600];

        wine_nx_framegen_depth_report( report, sizeof(report) );
        nx_vk_trace( "[NXVK] %s by depth, before the upscaling; depth buffer %s", !bump ? "sharpening goes" : !by_depth ?
                     "bump mapping goes" : "sharpening and bump mapping go", report );
        look->said_deep = TRUE;
    }
    if (!drawn) return;
    look->laid = TRUE;
    look->shown = trails != 0;
    if ((look->said & say) != say)
        nx_vk_trace( "[NXVK] clarity (%s), trails (%s) and bump mapping (%s) over the program's picture, %ux%u, format %d",
                     look_mode_name( clarity ), look_mode_name( trails ), look_mode_name( bump ), swapchain->nx_aa_extent.width, swapchain->nx_aa_extent.height, swapchain->nx_aa_format );
    look->said |= say;
    nx_over_waits( &look->over, index, present_info );
}
