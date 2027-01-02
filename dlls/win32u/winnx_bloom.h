/*
 * Bloom for Vulkan programs, DXVK's and VKD3D's among them: over the program's
 * own picture as it is presented, after its ambient occlusion (winnx_ao.h) and
 * before its anti-aliasing (winnx_aa.h) and all else.
 *
 * The shaders and what they are for are OpenGL's (horizon-wine/source/
 * gl_bloom.h, made SPIR-V by tools/make_postfx_shaders.py). Where the program's
 * status bar and menus are is not known here: white text shines a little too.
 *
 * Included by vulkan.c after winnx_ao.h, whose helpers it uses. An OpenGL
 * program's frames do not come here, as for that.
 */
#include "../../horizon-wine/source/bloom_look.h"

/* runtime.c; followed from frame to frame: a swapchain always has what it needs. */
extern int wine_nx_bloom __attribute__((weak));

static int nx_bloom_mode(void)
{
    const int mode = &wine_nx_bloom ? __atomic_load_n( &wine_nx_bloom, __ATOMIC_RELAXED ) : GL_BLOOM_OFF;

    return mode > GL_BLOOM_OFF && mode < GL_BLOOM_COUNT ? mode : GL_BLOOM_OFF;
}

struct bloom_constants
{
    float place[4], texel[4], how[4];
};

enum { NX_BLOOM_BRIGHT, NX_BLOOM_DOWN, NX_BLOOM_UP, NX_BLOOM_APPLY, NX_BLOOM_PASSES };

struct nx_bloom
{
    BOOL ready, failed;
    int said;                   /* the mode that was said */
    struct nx_over over;
    VkSampler sampler;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool descriptors;
    VkDescriptorSet sets[GL_BLOOM_LEVELS + 1];  /* to read the picture, and each level */
    VkPipelineLayout layout;
    VkRenderPass fresh, blended;
    VkPipeline pipelines[NX_BLOOM_PASSES][GL_BLOOM_LEVELS];     /* for the size of each level */
    struct nx_aa_texture picture, levels[GL_BLOOM_LEVELS];
    VkFramebuffer framebuffers[GL_BLOOM_LEVELS];
};

static VkImageUsageFlags nx_bloom_usage( const VkSwapchainCreateInfoKHR *info, VkImageUsageFlags supported )
{
    return nx_over_usage( info, supported, "bloom", nx_bloom_mode() );
}

static VkExtent2D nx_bloom_size( const VkExtent2D *extent, int level )
{
    return (VkExtent2D){ gl_bloom_size( extent->width, level ), gl_bloom_size( extent->height, level ) };
}

static void nx_bloom_texture_gone( struct vulkan_device *device, struct nx_aa_texture *texture )
{
    device->p_vkDestroyImageView( device->host.device, texture->view, NULL );
    device->p_vkDestroyImage( device->host.device, texture->image, NULL );
    device->p_vkFreeMemory( device->host.device, texture->memory, NULL );
}

static void nx_bloom_release( struct vulkan_device *device, struct nx_bloom *bloom )
{
    const VkDevice host = device->host.device;
    uint32_t i, k;

    nx_over_wait( device, &bloom->over );
    nx_over_release( device, &bloom->over );
    for (i = 0; i < GL_BLOOM_LEVELS; i++)
    {
        for (k = 0; k < NX_BLOOM_PASSES; k++) device->p_vkDestroyPipeline( host, bloom->pipelines[k][i], NULL );
        device->p_vkDestroyFramebuffer( host, bloom->framebuffers[i], NULL );
        nx_bloom_texture_gone( device, &bloom->levels[i] );
    }
    nx_bloom_texture_gone( device, &bloom->picture );
    device->p_vkDestroyRenderPass( host, bloom->fresh, NULL );
    device->p_vkDestroyRenderPass( host, bloom->blended, NULL );
    device->p_vkDestroyPipelineLayout( host, bloom->layout, NULL );
    device->p_vkDestroyDescriptorPool( host, bloom->descriptors, NULL );
    device->p_vkDestroyDescriptorSetLayout( host, bloom->set_layout, NULL );
    device->p_vkDestroySampler( host, bloom->sampler, NULL );
    memset( bloom, 0, sizeof(*bloom) );
}

static void nx_bloom_free( struct vulkan_device *device, struct nx_bloom *bloom )
{
    if (!bloom) return;
    nx_bloom_release( device, bloom );
    free( bloom );
}

static VkResult nx_bloom_descriptors( struct vulkan_device *device, struct nx_bloom *bloom )
{
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPipelineLayoutCreateInfo pipeline_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * (GL_BLOOM_LEVELS + 1)};
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(struct bloom_constants)};
    VkDescriptorSetLayoutBinding bindings[3] = {{0}};
    VkDescriptorSetLayout layouts[GL_BLOOM_LEVELS + 1];
    VkResult res;
    uint32_t i, k;

    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    if ((res = device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &bloom->sampler ))) return res;
    for (i = 0; i < 3; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].stageFlags = i == 2 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    layout_info.bindingCount = 3;
    layout_info.pBindings = bindings;
    pipeline_info.setLayoutCount = pipeline_info.pushConstantRangeCount = 1;
    pipeline_info.pSetLayouts = &bloom->set_layout;
    pipeline_info.pPushConstantRanges = &range;
    pool_info.maxSets = GL_BLOOM_LEVELS + 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    if ((res = device->p_vkCreateDescriptorSetLayout( device->host.device, &layout_info, NULL, &bloom->set_layout )) ||
        (res = device->p_vkCreatePipelineLayout( device->host.device, &pipeline_info, NULL, &bloom->layout )) ||
        (res = device->p_vkCreateDescriptorPool( device->host.device, &pool_info, NULL, &bloom->descriptors )))
        return res;
    for (i = 0; i <= GL_BLOOM_LEVELS; i++) layouts[i] = bloom->set_layout;
    set_info.descriptorPool = bloom->descriptors;
    set_info.descriptorSetCount = GL_BLOOM_LEVELS + 1;
    set_info.pSetLayouts = layouts;
    if ((res = device->p_vkAllocateDescriptorSets( device->host.device, &set_info, bloom->sets ))) return res;
    for (i = 0; i <= GL_BLOOM_LEVELS; i++)
    {
        const VkImageView views[3] = { i ? bloom->levels[i - 1].view : bloom->picture.view, bloom->picture.view,
                                       bloom->levels[GL_BLOOM_LEVELS - 1].view };
        VkDescriptorImageInfo images[3];
        VkWriteDescriptorSet writes[3] = {{0}};

        for (k = 0; k < 3; k++)
        {
            images[k] = (VkDescriptorImageInfo){ bloom->sampler, views[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[k].dstSet = bloom->sets[i];
            writes[k].dstBinding = k;
            writes[k].descriptorCount = 1;
            writes[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[k].pImageInfo = &images[k];
        }
        device->p_vkUpdateDescriptorSets( device->host.device, 3, writes, 0, NULL );
    }
    return VK_SUCCESS;
}

static VkResult nx_bloom_pipelines( struct vulkan_device *device, const VkExtent2D *extent, struct nx_bloom *bloom )
{
    const VkColorComponentFlags colours = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    /* So much of what is drawn and the rest of what is there; and as light is added to a screen. */
    const VkPipelineColorBlendAttachmentState none = {.colorWriteMask = colours},
        part = { VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO,
                 VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, colours },
        light = { VK_TRUE, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO,
                  VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, colours };
    VkShaderModule vert = VK_NULL_HANDLE, eye = VK_NULL_HANDLE;
    VkResult res;
    int i;

    if (!(res = nx_menu_shader( device, aa_vert_spv, sizeof(aa_vert_spv), &vert )) &&
        !(res = nx_menu_shader( device, bloom_vert_spv, sizeof(bloom_vert_spv), &eye )))
        res = nx_over_pipeline( device, eye, bloom_apply_frag_spv, sizeof(bloom_apply_frag_spv), bloom->layout, bloom->over.pass,
                                extent->width, extent->height, &light, &bloom->pipelines[NX_BLOOM_APPLY][0] );
    for (i = 0; !res && i < GL_BLOOM_LEVELS; i++)
    {
        const VkExtent2D size = nx_bloom_size( extent, i );

        if (!i) res = nx_over_pipeline( device, vert, bloom_bright_frag_spv, sizeof(bloom_bright_frag_spv), bloom->layout,
                                        bloom->fresh, size.width, size.height, &none, &bloom->pipelines[NX_BLOOM_BRIGHT][0] );
        else res = nx_over_pipeline( device, vert, bloom_down_frag_spv, sizeof(bloom_down_frag_spv), bloom->layout, bloom->fresh,
                                     size.width, size.height, &none, &bloom->pipelines[NX_BLOOM_DOWN][i] );
        if (!res && i < GL_BLOOM_LEVELS - 1)
            res = nx_over_pipeline( device, vert, bloom_up_frag_spv, sizeof(bloom_up_frag_spv), bloom->layout, bloom->blended,
                                    size.width, size.height, &part, &bloom->pipelines[NX_BLOOM_UP][i] );
    }
    device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
    device->p_vkDestroyShaderModule( device->host.device, eye, NULL );
    return res;
}

static VkResult nx_bloom_make( struct vulkan_queue *queue, struct swapchain *swapchain, struct nx_bloom *bloom )
{
    /* Any device can draw, blend and filter this one. */
    const VkFormat format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    struct vulkan_device *device = queue->device;
    const VkExtent2D *extent = &swapchain->nx_aa_extent;
    VkResult res;
    int i;

    if ((res = nx_over_make( queue, swapchain, "bloom", &bloom->over )) ||
        (res = nx_over_pass( device, NX_OVER_FRESH, format, &bloom->fresh )) ||
        (res = nx_over_pass( device, NX_OVER_TEXTURE, format, &bloom->blended )) ||
        (res = nx_aa_texture( device, VK_FORMAT_R8G8B8A8_UNORM, extent->width / 2, extent->height / 2,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &bloom->picture )))
        return res;
    for (i = 0; i < GL_BLOOM_LEVELS; i++)
    {
        const VkExtent2D size = nx_bloom_size( extent, i );

        if ((res = nx_aa_texture( device, format, size.width, size.height,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &bloom->levels[i] )) ||
            (res = nx_over_framebuffer( device, bloom->fresh, bloom->levels[i].view, size.width, size.height,
                                        &bloom->framebuffers[i] )))
            return res;
    }
    if ((res = nx_bloom_descriptors( device, bloom ))) return res;
    return nx_bloom_pipelines( device, extent, bloom );
}

static void nx_bloom_draw( struct vulkan_device *device, const struct nx_bloom *bloom, VkCommandBuffer cmd, int pass, int level,
                           const VkExtent2D *size, const VkExtent2D *read, const float how[4], int set, VkFramebuffer picture )
{
    const struct bloom_constants constants =
    {
        .place = { 0.0f, 0.0f, 1.0f / size->width, 1.0f / size->height },
        .texel = { 1.0f / read->width, 1.0f / read->height },
        .how = { how[0], how[1], how[2] },
    };

    device->p_vkCmdPushConstants( cmd, bloom->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants );
    nx_over_draw( device, cmd, picture ? bloom->over.pass : pass == NX_BLOOM_UP ? bloom->blended : bloom->fresh,
                  picture ? picture : bloom->framebuffers[level], size->width, size->height, bloom->pipelines[pass][level],
                  bloom->layout, bloom->sets[set] );
}

/* As gl_bloom_draw. */
static VkResult nx_bloom_record( struct vulkan_device *device, struct swapchain *swapchain, struct nx_bloom *bloom, uint32_t index,
                                 int mode )
{
    const VkExtent2D extent = swapchain->nx_aa_extent, half = { extent.width / 2, extent.height / 2 };
    const struct nx_over_image *per = &bloom->over.per[index];
    float how[4] = { GL_BLOOM_FROM, 0.0f, nx_aa_plain( swapchain->nx_aa_format ) != swapchain->nx_aa_format ? 2.2f : 1.0f };
    VkExtent2D sizes[GL_BLOOM_LEVELS];
    VkResult res;
    int i;

    if ((res = nx_over_record( device, &bloom->over, index ))) return res;
    nx_over_smaller( device, per, bloom->picture.image, 2, &extent );
    for (i = 0; i < GL_BLOOM_LEVELS; i++)
    {
        sizes[i] = nx_bloom_size( &extent, i );
        nx_bloom_draw( device, bloom, per->cmd, i ? NX_BLOOM_DOWN : NX_BLOOM_BRIGHT, i, &sizes[i], i ? &sizes[i - 1] : &half, how,
                       i, VK_NULL_HANDLE );
    }
    how[0] = GL_BLOOM_WIDE;
    for (i = GL_BLOOM_LEVELS - 2; i >= 0; i--)
        nx_bloom_draw( device, bloom, per->cmd, NX_BLOOM_UP, i, &sizes[i], &sizes[i + 1], how, i + 2, VK_NULL_HANDLE );
    gl_bloom_strength( mode, &how[0], &how[1] );
    nx_bloom_draw( device, bloom, per->cmd, NX_BLOOM_APPLY, 0, &extent, &sizes[0], how, 1, per->framebuffer );
    return nx_over_recorded( device, &bloom->over, index );
}

static void nx_bloom_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info, struct swapchain *swapchain,
                              struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    const uint32_t index = present_info->pImageIndices[0];
    const int mode = nx_bloom_mode();
    struct nx_bloom *bloom;
    VkResult res;

    if (!swapchain->nx_bloom_usable || swapchain->nx_displaced || mode == GL_BLOOM_OFF) return;
    if (!swapchain->nx_bloom && !(swapchain->nx_bloom = calloc( 1, sizeof(*swapchain->nx_bloom) ))) return;
    bloom = swapchain->nx_bloom;
    if (bloom->failed) return;
    if (!bloom->ready || bloom->over.queue != queue->host.queue)
    {
        nx_bloom_release( device, bloom );
        if ((res = nx_bloom_make( queue, swapchain, bloom )))
        {
            nx_vk_trace( "[NXVK] bloom off: %d", res );
            nx_bloom_release( device, bloom );
            bloom->failed = TRUE;
            return;
        }
        bloom->ready = TRUE;
    }
    if (index >= bloom->over.count || !nx_over_again( device, &bloom->over, index )) return;
    if (nx_bloom_record( device, swapchain, bloom, index, mode ) || !nx_over_submit( queue, &bloom->over, index, present_info, pool ))
        return;
    if (bloom->said != mode)
        nx_vk_trace( "[NXVK] bloom (%s) over the program's picture, %ux%u, format %d", gl_bloom_mode_name( mode ), swapchain->nx_aa_extent.width,
                     swapchain->nx_aa_extent.height, swapchain->nx_aa_format );
    bloom->said = mode;
    nx_over_waits( &bloom->over, index, present_info );
}
