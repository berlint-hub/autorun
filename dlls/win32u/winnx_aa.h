/*
 * FXAA and CMAA2 for Vulkan programs, DXVK's and VKD3D's among them: over the
 * program's own picture, as it is presented and before anything else is done
 * with it. FSR, frame generation and LSFG-VK then work on smooth edges, and
 * none of what is drawn over a picture is touched.
 *
 * The shaders are OpenGL's (horizon-wine/source/gl_postfx.h, made SPIR-V by
 * tools/make_postfx_shaders.py). The picture is copied out of the program's
 * image; FXAA draws over that image from the copy, and CMAA2 changes the copy
 * where there are edges and it is copied back.
 *
 * Included by vulkan.c. An OpenGL program's frames do not come here, not even
 * those Zink presents: they are smoothed at their swap (winnx_opengl.c).
 */
#include "../../horizon-wine/source/fxaa_steps.h"
#include "../../horizon-wine/source/postfx_spv.h"

/* The launcher's settings, which hold for a run. */
static int nx_aa_mode;              /* 1 FXAA, 2 CMAA2 */
static float nx_aa_threshold = 0.07f;
static BOOL nx_aa_color_edges, nx_aa_sharpening;
static int nx_aa_fxaa_preset = 12;
static BOOL nx_aa_no_edge_format;   /* the device cannot write R8_UINT images */

void wine_nx_vk_aa_configure( int anti_aliasing, float edge_threshold, int color_edges, int sharpening, int fxaa_preset )
{
    nx_aa_mode = anti_aliasing > 0 && anti_aliasing <= 2 ? anti_aliasing : 0;
    nx_aa_threshold = edge_threshold > 0 ? edge_threshold : 0.07f;
    nx_aa_color_edges = color_edges != 0;
    nx_aa_sharpening = sharpening != 0;
    nx_aa_fxaa_preset = fxaa_preset > 0 ? fxaa_preset : 12;
}

/* CMAA2's edges are R8_UINT, which a shader may write with this feature. */
static void nx_aa_device_features( struct vulkan_instance *instance, VkPhysicalDevice physical_device,
                                   VkPhysicalDeviceFeatures *features )
{
    VkPhysicalDeviceFeatures supported = {0};

    if (nx_aa_mode != 2) return;
    instance->p_vkGetPhysicalDeviceFeatures( physical_device, &supported );
    nx_aa_no_edge_format = !supported.shaderStorageImageExtendedFormats;
    if (!nx_aa_no_edge_format) features->shaderStorageImageExtendedFormats = VK_TRUE;
}

struct fxaa_constants
{
    float rcp[2];
    int step_count, linear;
    float steps[12];
};

struct cmaa2_constants
{
    int edges_size[2];
    float edge_threshold, edge_contrast;
    int color_edges;
    float shape_blur, dampen_base, dampen_div, blend_dampen;
};

enum { NX_AA_SHAPES, NX_AA_LOCATIONS, NX_AA_ITEMS, NX_AA_CONTROL, NX_AA_BUFFERS };
enum { NX_AA_EDGES_PASS, NX_AA_ARGS_PASS, NX_AA_CANDIDATES_PASS, NX_AA_APPLY_PASS, NX_AA_PASSES };

struct nx_aa_texture
{
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
};

/* For each image of the program's. The semaphore is free again when the image
 * comes back, and the fence tells when the GPU is done with all of it. */
struct nx_aa_image
{
    VkImage image;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkCommandBuffer cmd;
    VkSemaphore done;
    VkFence fence;
    BOOL used;
};

struct nx_aa
{
    int mode;                       /* CMAA2 gives way to FXAA */
    BOOL ready, failed;
    uint32_t family, count;
    VkQueue queue;
    VkCommandPool pool;
    VkSampler sampler;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool descriptors;
    VkDescriptorSet set;
    VkPipelineLayout layout;
    VkRenderPass pass;
    VkPipeline pipelines[NX_AA_PASSES];
    struct nx_aa_texture picture, edges, heads;
    VkImageView light;              /* the picture, read as sRGB */
    VkBuffer buffers[NX_AA_BUFFERS];
    VkDeviceMemory buffer_memory[NX_AA_BUFFERS];
    struct nx_aa_image *per;
    VkQueryPool times;              /* what it costs, for the log */
    float period;
    double cost;
    uint32_t costs;
};

/* The format its bits are stored in, and that with sRGB's curve. */
static VkFormat nx_aa_plain( VkFormat format )
{
    if (format == VK_FORMAT_B8G8R8A8_SRGB) return VK_FORMAT_B8G8R8A8_UNORM;
    if (format == VK_FORMAT_R8G8B8A8_SRGB) return VK_FORMAT_R8G8B8A8_UNORM;
    return format;
}

static VkFormat nx_aa_light( VkFormat format )
{
    return nx_aa_plain( format ) == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_R8G8B8A8_SRGB;
}

/* What the program's images are to be made for besides, 0 to leave its frames
 * alone: supported is what the screen's images can be, when they are those. */
static VkImageUsageFlags nx_aa_usage( const VkSwapchainCreateInfoKHR *info, VkImageUsageFlags supported )
{
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const VkFormat plain = nx_aa_plain( info->imageFormat );
    const char *why = NULL;

    if (!nx_aa_mode) return 0;
    if (plain != VK_FORMAT_B8G8R8A8_UNORM && plain != VK_FORMAT_R8G8B8A8_UNORM) why = "its format";
    else if (info->imageArrayLayers != 1) why = "its layers";
    else if (info->imageExtent.width >= 16384 || info->imageExtent.height >= 16384) why = "its size";
    else if ((supported & usage) != usage) why = "the screen's images cannot be read and drawn in";
    if (!why) return usage;
    nx_vk_trace( "[NXVK] anti-aliasing: not for a swapchain of %ux%u, format %d: %s", info->imageExtent.width,
                 info->imageExtent.height, info->imageFormat, why );
    return 0;
}

/* Waits for what was submitted, which the program's queue may still be at. */
static void nx_aa_release( struct vulkan_device *device, struct nx_aa *aa )
{
    const VkDevice host = device->host.device;
    struct nx_aa_texture *textures[] = { &aa->picture, &aa->edges, &aa->heads };
    uint32_t i;

    for (i = 0; aa->per && i < aa->count; i++)
        if (aa->per[i].used) device->p_vkWaitForFences( host, 1, &aa->per[i].fence, VK_TRUE, UINT64_MAX );
    for (i = 0; aa->per && i < aa->count; i++)
    {
        device->p_vkDestroyFence( host, aa->per[i].fence, NULL );
        device->p_vkDestroySemaphore( host, aa->per[i].done, NULL );
        device->p_vkDestroyFramebuffer( host, aa->per[i].framebuffer, NULL );
        device->p_vkDestroyImageView( host, aa->per[i].view, NULL );
    }
    free( aa->per );
    if (aa->times) device->p_vkDestroyQueryPool( host, aa->times, NULL );
    for (i = 0; i < NX_AA_PASSES; i++) device->p_vkDestroyPipeline( host, aa->pipelines[i], NULL );
    device->p_vkDestroyPipelineLayout( host, aa->layout, NULL );
    device->p_vkDestroyRenderPass( host, aa->pass, NULL );
    device->p_vkDestroyDescriptorPool( host, aa->descriptors, NULL );
    device->p_vkDestroyDescriptorSetLayout( host, aa->set_layout, NULL );
    device->p_vkDestroySampler( host, aa->sampler, NULL );
    device->p_vkDestroyImageView( host, aa->light, NULL );
    for (i = 0; i < ARRAY_SIZE(textures); i++)
    {
        device->p_vkDestroyImageView( host, textures[i]->view, NULL );
        device->p_vkDestroyImage( host, textures[i]->image, NULL );
        device->p_vkFreeMemory( host, textures[i]->memory, NULL );
    }
    for (i = 0; i < NX_AA_BUFFERS; i++)
    {
        device->p_vkDestroyBuffer( host, aa->buffers[i], NULL );
        device->p_vkFreeMemory( host, aa->buffer_memory[i], NULL );
    }
    if (aa->pool) device->p_vkDestroyCommandPool( host, aa->pool, NULL );
    memset( aa, 0, sizeof(*aa) );
}

static void nx_aa_free( struct vulkan_device *device, struct nx_aa *aa )
{
    if (!aa) return;
    nx_aa_release( device, aa );
    free( aa );
}

static VkResult nx_aa_allocate( struct vulkan_device *device, const VkMemoryRequirements *need, VkDeviceMemory *memory )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkPhysicalDeviceMemoryProperties properties;

    physical_device->instance->p_vkGetPhysicalDeviceMemoryProperties( physical_device->host.physical_device, &properties );
    info.allocationSize = need->size;
    for (; info.memoryTypeIndex < properties.memoryTypeCount; info.memoryTypeIndex++)
        if ((need->memoryTypeBits & (1u << info.memoryTypeIndex)) &&
            (properties.memoryTypes[info.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            return device->p_vkAllocateMemory( device->host.device, &info, NULL, memory );
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static VkResult nx_aa_view( struct vulkan_device *device, VkImage image, VkFormat format, VkImageUsageFlags usage,
                            VkImageView *view )
{
    VkImageViewUsageCreateInfo limited = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    VkImageViewCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};

    limited.usage = usage;
    if (usage) info.pNext = &limited;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    info.subresourceRange.levelCount = info.subresourceRange.layerCount = 1;
    return device->p_vkCreateImageView( device->host.device, &info, NULL, view );
}

static VkResult nx_aa_texture( struct vulkan_device *device, VkFormat format, uint32_t width, uint32_t height,
                               VkImageUsageFlags usage, VkImageCreateFlags flags, struct nx_aa_texture *texture )
{
    VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements need;
    VkResult res;

    info.flags = flags;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent.width = width;
    info.extent.height = height;
    info.extent.depth = info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    if ((res = device->p_vkCreateImage( device->host.device, &info, NULL, &texture->image ))) return res;
    device->p_vkGetImageMemoryRequirements( device->host.device, texture->image, &need );
    if ((res = nx_aa_allocate( device, &need, &texture->memory )) ||
        (res = device->p_vkBindImageMemory( device->host.device, texture->image, texture->memory, 0 )))
        return res;
    return nx_aa_view( device, texture->image, format, 0, &texture->view );
}

/* CMAA2's own sizes (vaCMAA2DX11.cpp), as gl_postfx_cmaa2_targets has them. */
static VkResult nx_aa_buffers( struct vulkan_device *device, const VkExtent2D *extent, struct nx_aa *aa )
{
    const uint32_t pixels = extent->width * extent->height;
    const uint32_t words[NX_AA_BUFFERS] =
    {
        min( pixels / 4 + 16, 65535u * 128 ), min( (pixels + 3) / 6 + 16, 65535u * 32 ),
        min( (pixels / 2 + 16) * 2, 2u << 26 ), 16
    };
    VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements need;
    VkResult res;
    int i;

    for (i = 0; i < NX_AA_BUFFERS; i++)
    {
        info.size = 4ull * words[i];
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (i == NX_AA_CONTROL) info.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if ((res = device->p_vkCreateBuffer( device->host.device, &info, NULL, &aa->buffers[i] ))) return res;
        device->p_vkGetBufferMemoryRequirements( device->host.device, aa->buffers[i], &need );
        if ((res = nx_aa_allocate( device, &need, &aa->buffer_memory[i] )) ||
            (res = device->p_vkBindBufferMemory( device->host.device, aa->buffers[i], aa->buffer_memory[i], 0 )))
            return res;
    }
    return VK_SUCCESS;
}

/* The bindings the shaders name, the layout with their constants and the set. */
static VkResult nx_aa_descriptors( struct vulkan_device *device, struct nx_aa *aa )
{
    const BOOL cmaa2 = aa->mode == 2;
    VkDescriptorSetLayoutBinding bindings[8] = {{0}};
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPushConstantRange range = {0};
    VkPipelineLayoutCreateInfo pipeline_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NX_AA_BUFFERS}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkDescriptorImageInfo images[8] = {{0}};
    VkDescriptorBufferInfo buffers[8] = {{0}};
    VkWriteDescriptorSet writes[8] = {{0}};
    const uint32_t count = cmaa2 ? 8 : 1;
    VkResult res;
    uint32_t i;

    sampler_info.magFilter = sampler_info.minFilter = cmaa2 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if ((res = device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &aa->sampler ))) return res;
    for (i = 0; i < count; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = cmaa2 ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[i].descriptorType = i == count - 1 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                     : i < NX_AA_BUFFERS ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    layout_info.bindingCount = count;
    layout_info.pBindings = bindings;
    range.stageFlags = bindings[0].stageFlags;
    range.size = cmaa2 ? sizeof(struct cmaa2_constants) : sizeof(struct fxaa_constants);
    pipeline_info.setLayoutCount = pipeline_info.pushConstantRangeCount = 1;
    pipeline_info.pSetLayouts = &aa->set_layout;
    pipeline_info.pPushConstantRanges = &range;
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = cmaa2 ? 3 : 1;
    pool_info.pPoolSizes = sizes;
    if ((res = device->p_vkCreateDescriptorSetLayout( device->host.device, &layout_info, NULL, &aa->set_layout )) ||
        (res = device->p_vkCreatePipelineLayout( device->host.device, &pipeline_info, NULL, &aa->layout )) ||
        (res = device->p_vkCreateDescriptorPool( device->host.device, &pool_info, NULL, &aa->descriptors )))
        return res;
    set_info.descriptorPool = aa->descriptors;
    set_info.descriptorSetCount = 1;
    set_info.pSetLayouts = &aa->set_layout;
    if ((res = device->p_vkAllocateDescriptorSets( device->host.device, &set_info, &aa->set ))) return res;
    for (i = 0; i < count; i++)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = aa->set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindings[i].descriptorType;
        writes[i].pImageInfo = &images[i];
        writes[i].pBufferInfo = &buffers[i];
        images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (i < NX_AA_BUFFERS) buffers[i].buffer = aa->buffers[i];
        buffers[i].range = VK_WHOLE_SIZE;
    }
    if (cmaa2)
    {
        images[4].imageView = aa->edges.view;
        images[5].imageView = aa->heads.view;
        images[6].imageView = aa->picture.view;
    }
    else images[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    images[count - 1].imageView = cmaa2 ? aa->light : aa->picture.view;
    images[count - 1].sampler = aa->sampler;
    device->p_vkUpdateDescriptorSets( device->host.device, count, writes, 0, NULL );
    return VK_SUCCESS;
}

static VkResult nx_aa_compute( struct vulkan_device *device, struct nx_aa *aa )
{
    static const struct { const uint32_t *code; size_t size; } passes[NX_AA_PASSES] =
    {
        { cmaa2_edges_comp_spv, sizeof(cmaa2_edges_comp_spv) }, { cmaa2_args_comp_spv, sizeof(cmaa2_args_comp_spv) },
        { cmaa2_candidates_comp_spv, sizeof(cmaa2_candidates_comp_spv) }, { cmaa2_apply_comp_spv, sizeof(cmaa2_apply_comp_spv) },
    };
    VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    VkResult res;
    int i;

    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.pName = "main";
    info.layout = aa->layout;
    for (i = 0; i < NX_AA_PASSES; i++)
    {
        if ((res = nx_menu_shader( device, passes[i].code, passes[i].size, &info.stage.module ))) return res;
        res = device->p_vkCreateComputePipelines( device->host.device, VK_NULL_HANDLE, 1, &info, NULL, &aa->pipelines[i] );
        device->p_vkDestroyShaderModule( device->host.device, info.stage.module, NULL );
        if (res) return res;
    }
    return VK_SUCCESS;
}

static VkResult nx_aa_drawing( struct vulkan_device *device, VkFormat format, const VkExtent2D *extent, struct nx_aa *aa )
{
    VkAttachmentDescription attachment = {0};
    VkAttachmentReference reference = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {0};
    VkSubpassDependency after = {0};
    VkRenderPassCreateInfo pass_info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    VkPipelineShaderStageCreateInfo stages[2] = {{0}, {0}};
    VkPipelineVertexInputStateCreateInfo vertex = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo viewport_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo multisample = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend = {0};
    VkPipelineColorBlendStateCreateInfo blend_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkViewport viewport = {0, 0, (float)extent->width, (float)extent->height, 0.0f, 1.0f};
    VkRect2D scissor = {{0, 0}, *extent};
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
    VkResult res;

    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;     /* for its alpha */
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    after.dstSubpass = VK_SUBPASS_EXTERNAL;
    after.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    after.dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    pass_info.attachmentCount = pass_info.subpassCount = pass_info.dependencyCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.pSubpasses = &subpass;
    pass_info.pDependencies = &after;
    if ((res = device->p_vkCreateRenderPass( device->host.device, &pass_info, NULL, &aa->pass ))) return res;

    if (!(res = nx_menu_shader( device, aa_vert_spv, sizeof(aa_vert_spv), &vert )) &&
        !(res = nx_menu_shader( device, fxaa_frag_spv, sizeof(fxaa_frag_spv), &frag )))
    {
        stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[0].pName = stages[1].pName = "main";
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        viewport_state.viewportCount = viewport_state.scissorCount = 1;
        viewport_state.pViewports = &viewport;
        viewport_state.pScissors = &scissor;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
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
        info.layout = aa->layout;
        info.renderPass = aa->pass;
        res = device->p_vkCreateGraphicsPipelines( device->host.device, VK_NULL_HANDLE, 1, &info, NULL, &aa->pipelines[0] );
    }
    device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
    device->p_vkDestroyShaderModule( device->host.device, frag, NULL );
    return res;
}

/* The images the program draws in: frame generation's, those a scaled
 * swapchain has for it, or the screen's own. */
static VkResult nx_aa_images( struct vulkan_device *device, struct swapchain *swapchain, uint32_t *count, VkImage *images )
{
#ifdef WINE_NX_MESA_SWITCH
    if (swapchain->nx_framegen) return nx_framegen_images( swapchain, count, images );
#endif
    if (!swapchain->fshack_dpi)
        return device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, count, images );
    if (!images) *count = swapchain->n_images;
    else for (uint32_t i = 0; i < *count; i++) images[i] = swapchain->fs_hack_images[i].user_image;
    return VK_SUCCESS;
}

static VkResult nx_aa_make( struct vulkan_device *device, struct swapchain *swapchain, struct nx_aa *aa )
{
    const VkFormat format = swapchain->nx_aa_format, plain = nx_aa_plain( format );
    const VkExtent2D *extent = &swapchain->nx_aa_extent;
    const uint32_t across = (extent->width + 1) / 2;
    VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFramebufferCreateInfo framebuffer_info = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    VkQueryPoolCreateInfo query_info = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    VkPhysicalDeviceProperties properties;
    VkImage *images = NULL;
    VkResult res;
    uint32_t i;

    pool_info.queueFamilyIndex = aa->family;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if ((res = device->p_vkCreateCommandPool( device->host.device, &pool_info, NULL, &aa->pool ))) return res;
    if (aa->mode == 2)
    {
        /* Written as it is stored and read as light: a view for each. */
        if ((res = nx_aa_texture( device, plain, extent->width, extent->height, VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                                  VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, &aa->picture )) ||
            (res = nx_aa_view( device, aa->picture.image, nx_aa_light( format ), VK_IMAGE_USAGE_SAMPLED_BIT, &aa->light )) ||
            (res = nx_aa_texture( device, VK_FORMAT_R8_UINT, across, extent->height, VK_IMAGE_USAGE_STORAGE_BIT, 0,
                                  &aa->edges )) ||
            (res = nx_aa_texture( device, VK_FORMAT_R32_UINT, across, (extent->height + 1) / 2, VK_IMAGE_USAGE_STORAGE_BIT, 0,
                                  &aa->heads )) ||
            (res = nx_aa_buffers( device, extent, aa )) || (res = nx_aa_descriptors( device, aa )) ||
            (res = nx_aa_compute( device, aa )))
            return res;
    }
    else if ((res = nx_aa_texture( device, plain, extent->width, extent->height,
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &aa->picture )) ||
             (res = nx_aa_descriptors( device, aa )) || (res = nx_aa_drawing( device, format, extent, aa )))
        return res;

    if ((res = nx_aa_images( device, swapchain, &aa->count, NULL ))) return res;
    if (!(images = calloc( aa->count, sizeof(*images) )) || !(aa->per = calloc( aa->count, sizeof(*aa->per) )))
    {
        free( images );
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    res = nx_aa_images( device, swapchain, &aa->count, images );
    cmd_info.commandPool = aa->pool;
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_info.commandBufferCount = 1;
    framebuffer_info.renderPass = aa->pass;
    framebuffer_info.attachmentCount = framebuffer_info.layers = 1;
    framebuffer_info.width = extent->width;
    framebuffer_info.height = extent->height;
    for (i = 0; !res && i < aa->count; i++)
    {
        struct nx_aa_image *per = &aa->per[i];

        per->image = images[i];
        framebuffer_info.pAttachments = &per->view;
        if ((res = device->p_vkCreateSemaphore( device->host.device, &semaphore_info, NULL, &per->done )) ||
            (res = device->p_vkCreateFence( device->host.device, &fence_info, NULL, &per->fence )) ||
            (res = device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &per->cmd )) || aa->mode == 2)
            continue;
        if (!(res = nx_aa_view( device, per->image, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &per->view )))
            res = device->p_vkCreateFramebuffer( device->host.device, &framebuffer_info, NULL, &per->framebuffer );
    }
    free( images );
    if (res) return res;

    device->physical_device->instance->p_vkGetPhysicalDeviceProperties( device->physical_device->host.physical_device,
                                                                        &properties );
    aa->period = properties.limits.timestampPeriod;
    query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    query_info.queryCount = 2 * aa->count;
    if (device->queue_props[aa->family].timestampValidBits &&
        device->p_vkCreateQueryPool( device->host.device, &query_info, NULL, &aa->times ))
        aa->times = VK_NULL_HANDLE;
    return VK_SUCCESS;
}

static void nx_aa_barrier( struct vulkan_device *device, VkCommandBuffer cmd, VkImage image, VkPipelineStageFlags from,
                           VkAccessFlags written, VkImageLayout old, VkPipelineStageFlags to, VkAccessFlags access,
                           VkImageLayout layout )
{
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};

    barrier.srcAccessMask = written;
    barrier.dstAccessMask = access;
    barrier.oldLayout = old;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount = 1;
    device->p_vkCmdPipelineBarrier( cmd, from, to, 0, 0, NULL, 0, NULL, 1, &barrier );
}

/* A pass of CMAA2's sees what the one before it wrote, its size too. */
static void nx_aa_pass( struct vulkan_device *device, VkCommandBuffer cmd, struct nx_aa *aa, int pass, uint32_t x, uint32_t y )
{
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER};

    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &barrier,
                                    0, NULL, 0, NULL );
    device->p_vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, aa->pipelines[pass] );
    if (x) device->p_vkCmdDispatch( cmd, x, y, 1 );
    else device->p_vkCmdDispatchIndirect( cmd, aa->buffers[NX_AA_CONTROL], 0 );
}

/* The same for each frame shown in this image: recorded once. What one frame
 * leaves in aa's own images and buffers is nothing to the next, which waits
 * for it, being on the same queue. */
static VkResult nx_aa_record( struct vulkan_device *device, struct swapchain *swapchain, struct nx_aa *aa, uint32_t index )
{
    const VkPipelineStageFlags work = aa->mode == 2 ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    const VkExtent2D extent = swapchain->nx_aa_extent;
    const struct nx_aa_image *per = &aa->per[index];
    const VkCommandBuffer cmd = per->cmd;
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkImageCopy copy = {0};
    VkResult res;

    if ((res = device->p_vkBeginCommandBuffer( cmd, &begin ))) return res;
    if (aa->times)
    {
        device->p_vkCmdResetQueryPool( cmd, aa->times, 2 * index, 2 );
        device->p_vkCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, aa->times, 2 * index );
    }
    nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL );
    nx_aa_barrier( device, cmd, aa->picture.image, work | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL );
    copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.srcSubresource.layerCount = copy.dstSubresource.layerCount = 1;
    copy.extent.width = extent.width;
    copy.extent.height = extent.height;
    copy.extent.depth = 1;
    device->p_vkCmdCopyImage( cmd, per->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, aa->picture.image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
    if (aa->mode == 2)
    {
        struct cmaa2_constants constants;

        constants.edges_size[0] = (extent.width + 1) / 2;
        constants.edges_size[1] = extent.height;
        /* As gl_postfx_cmaa2_run has them, with where they are from. */
        constants.edge_threshold = nx_aa_threshold;
        constants.edge_contrast = nx_aa_sharpening ? 0.15f : 0.10f;
        constants.color_edges = nx_aa_color_edges;
        constants.shape_blur = nx_aa_sharpening ? 0.07f : 0.10f;
        constants.dampen_base = nx_aa_sharpening ? 1.15f : 1.30f;
        constants.dampen_div = nx_aa_sharpening ? 8.0f : 10.0f;
        constants.blend_dampen = nx_aa_sharpening ? 0.11f : 0.15f;
        nx_aa_barrier( device, cmd, aa->picture.image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, work, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_GENERAL );
        nx_aa_barrier( device, cmd, aa->edges.image, work, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, work,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL );
        nx_aa_barrier( device, cmd, aa->heads.image, work, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, work,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL );
        {
            VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER};

            /* the last frame's counters */
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            device->p_vkCmdPipelineBarrier( cmd, work | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                            1, &barrier, 0, NULL, 0, NULL );
        }
        device->p_vkCmdFillBuffer( cmd, aa->buffers[NX_AA_CONTROL], 0, VK_WHOLE_SIZE, 0 );
        device->p_vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, aa->layout, 0, 1, &aa->set, 0, NULL );
        device->p_vkCmdPushConstants( cmd, aa->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants );
        nx_aa_pass( device, cmd, aa, NX_AA_EDGES_PASS, ((extent.width + 1) / 2 + 13) / 14, ((extent.height + 1) / 2 + 13) / 14 );
        nx_aa_pass( device, cmd, aa, NX_AA_ARGS_PASS, 2, 1 );
        nx_aa_pass( device, cmd, aa, NX_AA_CANDIDATES_PASS, 0, 0 );
        nx_aa_pass( device, cmd, aa, NX_AA_ARGS_PASS, 1, 2 );
        nx_aa_pass( device, cmd, aa, NX_AA_APPLY_PASS, 0, 0 );
        nx_aa_barrier( device, cmd, aa->picture.image, work, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL );
        nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL );
        device->p_vkCmdCopyImage( cmd, aa->picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, per->image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
        nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                       VK_IMAGE_LAYOUT_PRESENT_SRC_KHR );
    }
    else
    {
        VkRenderPassBeginInfo pass = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        struct fxaa_constants constants;

        memset( &constants, 0, sizeof(constants) );
        constants.rcp[0] = 1.0f / extent.width;
        constants.rcp[1] = 1.0f / extent.height;
        constants.step_count = gl_postfx_fxaa_steps( nx_aa_fxaa_preset, constants.steps );
        constants.linear = nx_aa_plain( swapchain->nx_aa_format ) != swapchain->nx_aa_format;
        nx_aa_barrier( device, cmd, aa->picture.image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, work, VK_ACCESS_SHADER_READ_BIT,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL );
        nx_aa_barrier( device, cmd, per->image, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL );
        pass.renderPass = aa->pass;
        pass.framebuffer = per->framebuffer;
        pass.renderArea.extent = extent;
        device->p_vkCmdBeginRenderPass( cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );
        device->p_vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, aa->pipelines[0] );
        device->p_vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, aa->layout, 0, 1, &aa->set, 0, NULL );
        device->p_vkCmdPushConstants( cmd, aa->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants );
        device->p_vkCmdDraw( cmd, 3, 1, 0, 0 );
        device->p_vkCmdEndRenderPass( cmd );
    }
    if (aa->times) device->p_vkCmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, aa->times, 2 * index + 1 );
    return device->p_vkEndCommandBuffer( cmd );
}

/* All of it, on the program's queue. */
static BOOL nx_aa_prepare( struct vulkan_queue *queue, struct swapchain *swapchain, struct nx_aa *aa )
{
    struct vulkan_device *device = queue->device;
    const VkQueueFlags can = device->queue_props[queue->info.queueFamilyIndex].queueFlags;
    VkResult res = VK_ERROR_FEATURE_NOT_PRESENT;
    uint32_t i;
    int mode;

    for (mode = nx_aa_mode; mode; mode--)
    {
        nx_aa_release( device, aa );
        aa->mode = mode;
        aa->family = queue->info.queueFamilyIndex;
        aa->queue = queue->host.queue;
        if (mode == 2 ? (can & VK_QUEUE_COMPUTE_BIT) && !nx_aa_no_edge_format : !!(can & VK_QUEUE_GRAPHICS_BIT))
        {
            res = nx_aa_make( device, swapchain, aa );
            for (i = 0; !res && i < aa->count; i++) res = nx_aa_record( device, swapchain, aa, i );
        }
        else res = VK_ERROR_FEATURE_NOT_PRESENT;
        if (!res)
        {
            aa->ready = TRUE;
            nx_vk_trace( "[NXVK] anti-aliasing: %s over the program's picture, %ux%u, format %d, before all else",
                         mode == 2 ? "CMAA2" : "FXAA", swapchain->nx_aa_extent.width, swapchain->nx_aa_extent.height,
                         swapchain->nx_aa_format );
            return TRUE;
        }
        nx_vk_trace( "[NXVK] anti-aliasing: no %s, %d%s", mode == 2 ? "CMAA2" : "FXAA", res,
                     mode == 2 ? "; FXAA instead" : ": the picture stays as the program drew it" );
    }
    nx_aa_release( device, aa );
    aa->failed = TRUE;
    return FALSE;
}

static void nx_aa_count( struct vulkan_device *device, struct nx_aa *aa, uint32_t index )
{
    uint64_t times[2];

    if (!aa->times || device->p_vkGetQueryPoolResults( device->host.device, aa->times, 2 * index, 2, sizeof(times), times,
                                                       sizeof(times[0]), VK_QUERY_RESULT_64_BIT ))
        return;
    if (times[1] > times[0]) aa->cost += (times[1] - times[0]) * (double)aa->period / 1e6;
    if (++aa->costs != 600) return;
    nx_vk_trace( "[NXVK] anti-aliasing: %s takes %.2f ms of the GPU a frame", aa->mode == 2 ? "CMAA2" : "FXAA",
                 aa->cost / aa->costs );
    aa->cost = 0.0;
    aa->costs = 0;
}

/* What the present waited for the smoothing waits for, and it for that. */
static void nx_aa_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info, struct swapchain *swapchain,
                           struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
    const uint32_t index = present_info->pImageIndices[0];
    VkPipelineStageFlags *stages;
    struct nx_aa_image *per;
    struct nx_aa *aa;
    uint32_t i;

    if (!swapchain->nx_aa_usable || swapchain->nx_displaced) return;
    if (!swapchain->nx_aa && !(swapchain->nx_aa = calloc( 1, sizeof(*swapchain->nx_aa) ))) return;
    aa = swapchain->nx_aa;
    if (aa->failed) return;
    if ((!aa->ready || aa->queue != queue->host.queue) && !nx_aa_prepare( queue, swapchain, aa )) return;
    if (index >= aa->count) return;
    per = &aa->per[index];
    if (!(stages = mem_alloc( pool, sizeof(*stages) * (present_info->waitSemaphoreCount + 1) ))) return;
    if (per->used)
    {
        /* Long done: the image has been shown and acquired since. */
        if (device->p_vkWaitForFences( device->host.device, 1, &per->fence, VK_TRUE, UINT64_MAX )) return;
        nx_aa_count( device, aa, index );
        if (device->p_vkResetFences( device->host.device, 1, &per->fence )) return;
        per->used = FALSE;
    }
    for (i = 0; i < present_info->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    submit.waitSemaphoreCount = present_info->waitSemaphoreCount;
    submit.pWaitSemaphores = present_info->pWaitSemaphores;
    submit.pWaitDstStageMask = stages;
    submit.commandBufferCount = submit.signalSemaphoreCount = 1;
    submit.pCommandBuffers = &per->cmd;
    submit.pSignalSemaphores = &per->done;
    if (device->p_vkQueueSubmit( queue->host.queue, 1, &submit, per->fence )) return;
    per->used = TRUE;
    present_info->waitSemaphoreCount = 1;
    present_info->pWaitSemaphores = &per->done;
}
