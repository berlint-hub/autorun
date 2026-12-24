/* Runs the Upscaling setting's FSR 1.0 passes, as dlls/win32u/vulkan.c ships
 * them (fshack_fsr.h), on a real Vulkan driver: Mesa's lavapipe in
 * tests/check-fshack-fsr.sh. The images, views, descriptors, barriers and
 * push constants are set up the way vulkan.c sets them for a scaled swapchain:
 * an sRGB game image read through a UNORM view, EASU into an RGBA8 image the
 * size of the screen, RCAS from there into a BGRA8 screen buffer, over the
 * place "Picture of another mode" gives it (source/picture_place.h).
 *
 *   fshack_fsr [OUT_DIR]   also writes the inputs and results as PNGs
 */
#include <assert.h>
#include <math.h>
#include <png.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "../../dlls/win32u/fshack_fsr.h"
#include "../source/picture_place.h"
#include "fsr_reference.h"

#define CHECK(x) do { VkResult r_ = (x); if (r_) { fprintf( stderr, "%s: %d\n", #x, r_ ); exit( 1 ); } } while (0)

static VkDevice dev;
static VkPhysicalDevice phys;
static VkQueue queue;
static uint32_t family;

/* Where a picture went on the screen, in whole pixels, and RCAS's sharpness. */
struct place { float offset[2], extents[2], sharpness; };

static uint32_t memory_type( uint32_t bits, VkMemoryPropertyFlags flags )
{
    VkPhysicalDeviceMemoryProperties props;
    uint32_t i;

    vkGetPhysicalDeviceMemoryProperties( phys, &props );
    for (i = 0; i < props.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) return i;
    abort();
}

static VkDeviceMemory bind_image( VkImage image )
{
    VkMemoryRequirements req;
    VkMemoryAllocateInfo info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkDeviceMemory memory;

    vkGetImageMemoryRequirements( dev, image, &req );
    info.allocationSize = req.size;
    info.memoryTypeIndex = memory_type( req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
    CHECK( vkAllocateMemory( dev, &info, NULL, &memory ) );
    CHECK( vkBindImageMemory( dev, image, memory, 0 ) );
    return memory;
}

static VkImage make_image( VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImageCreateFlags flags )
{
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkImage image;

    info.flags = flags;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent.width = w;
    info.extent.height = h;
    info.extent.depth = 1;
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    CHECK( vkCreateImage( dev, &info, NULL, &image ) );
    bind_image( image );
    return image;
}

static VkImageView make_view( VkImage image, VkFormat format )
{
    VkImageViewCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    VkImageView view;

    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    info.subresourceRange.levelCount = info.subresourceRange.layerCount = 1;
    CHECK( vkCreateImageView( dev, &info, NULL, &view ) );
    return view;
}

static VkBuffer make_buffer( VkDeviceSize size, VkBufferUsageFlags usage, void **map )
{
    VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    VkBuffer buffer;

    info.size = size;
    info.usage = usage;
    CHECK( vkCreateBuffer( dev, &info, NULL, &buffer ) );
    vkGetBufferMemoryRequirements( dev, buffer, &req );
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type( req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
    CHECK( vkAllocateMemory( dev, &alloc, NULL, &memory ) );
    CHECK( vkBindBufferMemory( dev, buffer, memory, 0 ) );
    CHECK( vkMapMemory( dev, memory, 0, size, 0, map ) );
    return buffer;
}

static VkPipeline make_pipeline( VkPipelineLayout layout, const uint32_t *code, size_t size )
{
    VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    VkShaderModule module;
    VkPipeline pipeline;

    module_info.codeSize = size;
    module_info.pCode = code;
    CHECK( vkCreateShaderModule( dev, &module_info, NULL, &module ) );
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = layout;
    CHECK( vkCreateComputePipelines( dev, VK_NULL_HANDLE, 1, &info, NULL, &pipeline ) );
    vkDestroyShaderModule( dev, module, NULL );
    return pipeline;
}

static void barrier( VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                     VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage )
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };

    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier( cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b );
}

/* src is BGRA, sRGB-encoded, w x h, shown by one of enum picture_mode; out
 * gets the screen's BGRA, W x H, and between, where wanted, EASU's RGBA. */
static void upscale( const uint8_t *src, uint32_t w, uint32_t h, int mode, uint8_t *between, uint8_t *out, uint32_t W,
                     uint32_t H, float sharpness, struct place *c )
{
    VkImage game, mid, screen;
    VkImageView gamma_view, mid_view, screen_view;
    VkSampler sampler;
    VkSamplerCreateInfo sampler_info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkDescriptorSetLayoutBinding bindings[4] = {{0}};
    VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkDescriptorSetLayout set_layout;
    VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct fsr_constants) };
    VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 } };
    VkDescriptorPoolCreateInfo pool_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    VkDescriptorPool pool;
    VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    VkDescriptorSet set;
    VkDescriptorImageInfo images[4] = {{0}};
    VkWriteDescriptorSet writes[4] = {{0}};
    VkPipeline easu, rcas;
    VkCommandPoolCreateInfo cmd_pool_info = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cmd_pool;
    VkCommandBufferAllocateInfo cmd_info = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkCommandBuffer cmd;
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkBufferImageCopy copy = {0};
    VkBuffer upload, download, download_mid;
    struct picture_scale scale;
    struct fsr_constants constants;
    uint32_t groups[2];
    void *up, *down, *down_mid;
    double width, height;
    int i;

    /* The game's image: sRGB with a UNORM view, as vulkan.c makes it for FSR. */
    game = make_image( VK_FORMAT_B8G8R8A8_SRGB, w, h, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                       VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT );
    gamma_view = make_view( game, VK_FORMAT_B8G8R8A8_UNORM );
    mid = make_image( VK_FORMAT_R8G8B8A8_UNORM, W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0 );
    mid_view = make_view( mid, VK_FORMAT_R8G8B8A8_UNORM );
    screen = make_image( VK_FORMAT_B8G8R8A8_UNORM, W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0 );
    screen_view = make_view( screen, VK_FORMAT_B8G8R8A8_UNORM );

    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxAnisotropy = 1;
    CHECK( vkCreateSampler( dev, &sampler_info, NULL, &sampler ) );

    for (i = 0; i < 4; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].descriptorType = i % 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    set_info.bindingCount = 4;
    set_info.pBindings = bindings;
    CHECK( vkCreateDescriptorSetLayout( dev, &set_info, NULL, &set_layout ) );
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    CHECK( vkCreatePipelineLayout( dev, &layout_info, NULL, &layout ) );
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    CHECK( vkCreateDescriptorPool( dev, &pool_info, NULL, &pool ) );
    alloc.descriptorPool = pool;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &set_layout;
    CHECK( vkAllocateDescriptorSets( dev, &alloc, &set ) );
    images[0].sampler = sampler;
    images[0].imageView = gamma_view;
    images[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    images[1].imageView = screen_view;
    images[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    images[2].imageView = mid_view;
    images[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    images[3] = images[2];
    images[3].sampler = sampler;
    for (i = 0; i < 4; i++)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindings[i].descriptorType;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets( dev, 4, writes, 0, NULL );
    easu = make_pipeline( layout, easu_comp_spv, sizeof(easu_comp_spv) );
    rcas = make_pipeline( layout, rcas_comp_spv, sizeof(rcas_comp_spv) );

    /* vulkan.c's rectangle for FSR on the Switch, of whole pixels
     * (nx_place_picture). */
    scale = picture_scale( mode, 0, w, h, W, H );
    width = floor( (double)w * scale.num_x / scale.den_x + 0.5 );
    height = floor( (double)h * scale.num_y / scale.den_y + 0.5 );
    assert( picture_is_for_easu( w, h, width, height ) );
    memset( c, 0, sizeof(*c) );
    c->offset[0] = floor( (W - width) / 2 );
    c->offset[1] = floor( (H - height) / 2 );
    c->extents[0] = width;
    c->extents[1] = height;
    c->sharpness = sharpness > 0 ? exp2f( -2.0f * (1.0f - sharpness) ) : 0;
    fsr_set_constants( &constants, groups, (uint32_t[]){ w, h },
                       (float[]){ c->offset[0], c->offset[1], c->extents[0], c->extents[1] }, (uint32_t[]){ W, H }, sharpness );

    upload = make_buffer( (VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up );
    download = make_buffer( (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &down );
    download_mid = make_buffer( (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &down_mid );
    memcpy( up, src, (size_t)w * h * 4 );

    cmd_pool_info.queueFamilyIndex = family;
    CHECK( vkCreateCommandPool( dev, &cmd_pool_info, NULL, &cmd_pool ) );
    cmd_info.commandPool = cmd_pool;
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_info.commandBufferCount = 1;
    CHECK( vkAllocateCommandBuffers( dev, &cmd_info, &cmd ) );
    CHECK( vkBeginCommandBuffer( cmd, &begin ) );
    barrier( cmd, game, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = w;
    copy.imageExtent.height = h;
    copy.imageExtent.depth = 1;
    vkCmdCopyBufferToImage( cmd, upload, game, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
    barrier( cmd, game, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
             VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT );
    /* From here, record_compute_cmd's order. */
    barrier( cmd, screen, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT );
    barrier( cmd, mid, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT );
    vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, easu );
    vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL );
    vkCmdPushConstants( cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants );
    vkCmdDispatch( cmd, groups[0], groups[1], 1 );
    barrier( cmd, mid, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
             VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT );
    vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rcas );
    vkCmdDispatch( cmd, (W + 7) / 8, (H + 7) / 8, 1 );
    barrier( cmd, screen, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
             VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
    copy.imageExtent.width = W;
    copy.imageExtent.height = H;
    vkCmdCopyImageToBuffer( cmd, screen, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, download, 1, &copy );
    barrier( cmd, mid, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
             VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
    vkCmdCopyImageToBuffer( cmd, mid, VK_IMAGE_LAYOUT_GENERAL, download_mid, 1, &copy );
    CHECK( vkEndCommandBuffer( cmd ) );
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    CHECK( vkQueueSubmit( queue, 1, &submit, VK_NULL_HANDLE ) );
    CHECK( vkQueueWaitIdle( queue ) );
    memcpy( out, down, (size_t)W * H * 4 );
    if (between) memcpy( between, down_mid, (size_t)W * H * 4 );
    CHECK( vkDeviceWaitIdle( dev ) );
}

static void save( const char *dir, const char *name, const uint8_t *bgra, uint32_t w, uint32_t h )
{
    png_image image = {0};
    char path[512];

    if (!dir) return;
    snprintf( path, sizeof(path), "%s/%s", dir, name );
    image.version = PNG_IMAGE_VERSION;
    image.width = w;
    image.height = h;
    image.format = PNG_FORMAT_BGRA;
    assert( png_image_write_to_file( &image, path, 0, bgra, 0, NULL ) );
}

static uint8_t *pixel( uint8_t *image, uint32_t stride, uint32_t x, uint32_t y )
{
    return image + ((size_t)y * stride + x) * 4;
}

/* What the plain blit would show, for the comparison PNG: bilinear on the
 * same rectangle, filtered in the same (perceptual) values. */
static void bilinear( const uint8_t *src, uint32_t w, uint32_t h, uint8_t *out, uint32_t W, uint32_t H,
                      const struct place *c )
{
    uint32_t x, y, k;

    memset( out, 0, (size_t)W * H * 4 );
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
        {
            float u = (x + 0.5f - c->offset[0]) / c->extents[0] * w - 0.5f;
            float v = (y + 0.5f - c->offset[1]) / c->extents[1] * h - 0.5f;
            int x0, y0, x1, y1;
            float fx, fy;

            out[((size_t)y * W + x) * 4 + 3] = 255;
            if (x < c->offset[0] || y < c->offset[1] || x >= c->offset[0] + c->extents[0] ||
                y >= c->offset[1] + c->extents[1]) continue;
            x0 = (int)floorf( u ); y0 = (int)floorf( v );
            fx = u - x0; fy = v - y0;
            x1 = x0 + 1; y1 = y0 + 1;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > (int)w - 1) x1 = w - 1;
            if (y1 > (int)h - 1) y1 = h - 1;
            if (x0 > (int)w - 1) x0 = w - 1;
            if (y0 > (int)h - 1) y0 = h - 1;
            for (k = 0; k < 3; k++)
            {
                float a = src[((size_t)y0 * w + x0) * 4 + k], b = src[((size_t)y0 * w + x1) * 4 + k];
                float d = src[((size_t)y1 * w + x0) * 4 + k], e = src[((size_t)y1 * w + x1) * 4 + k];
                out[((size_t)y * W + x) * 4 + k] =
                    (uint8_t)((a * (1 - fx) + b * fx) * (1 - fy) + (d * (1 - fx) + e * fx) * fy + 0.5f);
            }
        }
}

/* The steepest step between neighbours along a row: how sharp an edge is. */
static int steepest( const uint8_t *image, uint32_t W, uint32_t y, uint32_t from, uint32_t to )
{
    int step = 0;
    uint32_t x;

    for (x = from + 1; x < to; x++)
    {
        int d = abs( image[((size_t)y * W + x) * 4 + 1] - image[((size_t)y * W + x - 1) * 4 + 1] );
        if (d > step) step = d;
    }
    return step;
}

/* Every place the setting gives a picture of a quarter of a usual mode's size
 * on a quarter of the handheld's screen: each pixel of the screen is what
 * FSR's own arithmetic makes of the picture there, and black where there is
 * none. EASU has its odd pixel: where neighbours of other colours are equally
 * bright, its shader takes the rounding of their brightness for an edge. */
static void test_places(void)
{
    static const struct { int width, height, mode; const char *what; } cases[] =
    {
        { 160, 120, PICTURE_WHOLE, "640x480, whole" },
        { 160, 120, PICTURE_EDGES, "640x480, edges cropped" },
        { 160, 120, PICTURE_STRETCHED, "640x480, stretched" },
        { 200, 150, PICTURE_STRETCHED, "800x600, stretched" },
        { 256, 192, PICTURE_STRETCHED, "1024x768, stretched" },
        { 256, 192, PICTURE_EDGES, "1024x768, edges cropped" },
        { 180, 120, PICTURE_STRETCHED, "720x480, stretched" },
        { 240, 80, PICTURE_WHOLE, "960x320, whole" },
        { 240, 135, PICTURE_WHOLE, "960x540, whole" },
    };
    enum { W = 320, H = 180 };
    static uint8_t src[W * H * 2 * 4], between[W * H * 4], out[W * H * 4];
    static double colours[2][W * H * 2][3];
    struct cpu_picture picture = { .at = colours[0] }, shown = { .at = colours[1] };
    unsigned int n, i, k, inside = 0, odd = 0;
    double worst[2] = {0};

    cpu_quick = 1;
    for (n = 0; n < 2 * sizeof(cases) / sizeof(cases[0]); n++)
    {
        const int w = cases[n / 2].width, h = cases[n / 2].height;
        const float sharpness = n % 2 ? 0.4f : 0;
        int x, y, left, top, right, bottom, place_x, place_y;
        struct place c;

        assert( w * h <= W * H * 2 );
        /* Edges of every direction, a slope and some noise, another in each colour. */
        srand( 7 );
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
                uint8_t *p = pixel( src, w, x, y );
                p[2] = (hypot( x - w * 0.6, y - h * 0.4 ) < h * 0.3 ? 220 : 40) + rand() % 12;
                p[1] = (x + 2 * y > w ? 180 : 60) + rand() % 12;
                p[0] = 20 + 200 * x / w + rand() % 12;
                p[3] = 255;
            }
        upscale( src, w, h, cases[n / 2].mode, between, out, W, H, sharpness, &c );

        picture.width = w;
        picture.height = h;
        for (i = 0; i < (unsigned int)(w * h); i++)
            for (k = 0; k < 3; k++) picture.at[i][k] = src[i * 4 + 2 - k] / 255.0;
        /* Of the screen RCAS reads only what the place has of it. */
        place_x = c.offset[0];
        place_y = c.offset[1];
        left = place_x > 0 ? place_x : 0;
        top = place_y > 0 ? place_y : 0;
        right = fmin( place_x + c.extents[0], W );
        bottom = fmin( place_y + c.extents[1], H );
        shown.width = right - left;
        shown.height = bottom - top;
        for (y = top; y < bottom; y++)
            for (x = left; x < right; x++)
                for (k = 0; k < 3; k++)
                    shown.at[(y - top) * shown.width + x - left][k] = pixel( between, W, x, y )[k] / 255.0;
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++)
            {
                const uint8_t *easu = pixel( between, W, x, y ), *rcas = pixel( out, W, x, y );
                double off[2] = {0}, want[3];

                if (x < left || x >= right || y < top || y >= bottom)
                {
                    const int near_x = x < left ? left : x >= right ? right - 1 : x, near_y = y < top ? top : y >= bottom ? bottom - 1 : y;

                    assert( !rcas[0] && !rcas[1] && !rcas[2] );
                    /* Right beside the picture its edge is there again, for RCAS. */
                    if (abs( near_x - x ) <= 1 && abs( near_y - y ) <= 1)
                        assert( !memcmp( easu, pixel( between, W, near_x, near_y ), 3 ) );
                    continue;
                }
                off[0] = off_easu( &picture, x - place_x, y - place_y, c.extents[0], c.extents[1], easu );
                cpu_rcas( &shown, x - left, y - top, c.sharpness, want );
                for (k = 0; k < 3; k++) off[1] = fmax( off[1], fabs( rcas[2 - k] - want[k] * 255 ) );
                inside++;
                if (off[0] > 1) odd++;
                else worst[0] = fmax( worst[0], off[0] );
                worst[1] = fmax( worst[1], off[1] );
                if (off[0] <= 20 && off[1] <= 1) continue;
                fprintf( stderr, "%s%s: pixel %d,%d is %.1f off after EASU, %.1f after RCAS\n", cases[n / 2].what,
                         sharpness ? ", sharpened" : "", x, y, off[0], off[1] );
                assert( 0 );
            }
    }
    printf( "places: %u pictures as FSR's arithmetic has them, EASU within %.2f of 255 but for %u pixels of %u, RCAS within %.2f\n",
            n, worst[0], odd, inside, worst[1] );
    assert( odd * 2000ull < inside );
}

int main( int argc, char **argv )
{
    const char *dir = argc > 1 ? argv[1] : NULL;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo instance_info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkDeviceQueueCreateInfo queue_info = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo device_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkPhysicalDeviceFeatures features = {0};
    VkPhysicalDeviceProperties props;
    VkInstance instance;
    uint32_t count = 1, w = 320, h = 240, W = 1280, H = 720, x, y;
    float priority = 1.0f;
    uint8_t *src, *out, *ref;
    struct place c;
    int fsr_edge, bilinear_edge, sharp_edge;

    setvbuf( stdout, NULL, _IONBF, 0 );
    app.apiVersion = VK_API_VERSION_1_0;
    instance_info.pApplicationInfo = &app;
    CHECK( vkCreateInstance( &instance_info, NULL, &instance ) );
    CHECK( vkEnumeratePhysicalDevices( instance, &count, &phys ) );
    vkGetPhysicalDeviceProperties( phys, &props );
    printf( "device: %s\n", props.deviceName );
    family = 0;
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.pEnabledFeatures = &features;
    CHECK( vkCreateDevice( phys, &device_info, NULL, &dev ) );
    vkGetDeviceQueue( dev, family, 0, &queue );

    src = malloc( (size_t)w * h * 4 );
    out = malloc( (size_t)W * H * 4 );
    ref = malloc( (size_t)W * H * 4 );

    /* One colour everywhere: the picture keeps it, to the last bit, and the
     * bars beside a 4:3 picture are black. */
    for (x = 0; x < w * h; x++) memcpy( src + x * 4, (uint8_t[]){ 0x30, 0x80, 0xc0, 0xff }, 4 );
    upscale( src, w, h, PICTURE_WHOLE, NULL, out, W, H, 0.4f, &c );
    assert( c.offset[0] == 160 && c.offset[1] == 0 && c.extents[0] == 960 && c.extents[1] == 720 );
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
        {
            uint8_t *p = pixel( out, W, x, y );
            if (x < 160 || x >= 1120) assert( !p[0] && !p[1] && !p[2] );
            else assert( abs( p[0] - 0x30 ) <= 1 && abs( p[1] - 0x80 ) <= 1 && abs( p[2] - 0xc0 ) <= 1 );
        }
    printf( "flat colour: kept inside, black bars outside\n" );

    /* A hard vertical edge and diagonal ones. Across the vertical edge the row
     * only ever climbs (EASU does not ring), and it is steeper than bilinear's. */
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            int on = x >= w / 2 || (x + y) % 64 < 32 * (y < h / 2);
            uint8_t v = on ? 0xe0 : 0x20;
            memcpy( src + ((size_t)y * w + x) * 4, (uint8_t[]){ v, v, v, 0xff }, 4 );
        }
    save( dir, "edges-source.png", src, w, h );
    upscale( src, w, h, PICTURE_WHOLE, NULL, out, W, H, 0.0f, &c );
    save( dir, "edges-fsr-0.png", out, W, H );
    for (x = 161; x < 1119; x++)
        assert( pixel( out, W, x, 600 )[1] + 1 >= pixel( out, W, x - 1, 600 )[1] );
    for (x = 160; x < 1120; x++)
        assert( pixel( out, W, x, 600 )[1] >= 0x20 - 1 && pixel( out, W, x, 600 )[1] <= 0xe0 + 1 );
    fsr_edge = steepest( out, W, 600, 560, 720 );
    upscale( src, w, h, PICTURE_WHOLE, NULL, out, W, H, 1.0f, &c );
    save( dir, "edges-fsr-100.png", out, W, H );
    sharp_edge = steepest( out, W, 600, 560, 720 );
    bilinear( src, w, h, ref, W, H, &c );
    save( dir, "edges-bilinear.png", ref, W, H );
    bilinear_edge = steepest( ref, W, 600, 560, 720 );
    printf( "steepest step across the edge at x3: bilinear %d, EASU %d, EASU+RCAS 100%% %d\n",
            bilinear_edge, fsr_edge, sharp_edge );
    assert( fsr_edge > bilinear_edge && sharp_edge >= fsr_edge );

    /* A picture wider than the screen's shape: bars above and below. */
    free( src );
    w = 400; h = 100;
    src = malloc( (size_t)w * h * 4 );
    for (x = 0; x < w * h; x++) memcpy( src + x * 4, (uint8_t[]){ 0x80, 0x80, 0x80, 0xff }, 4 );
    upscale( src, w, h, PICTURE_WHOLE, NULL, out, W, H, 0.4f, &c );
    assert( c.offset[0] == 0 && c.extents[0] == 1280 && c.extents[1] == 320 && c.offset[1] == 200 );
    assert( !pixel( out, W, 640, 199 )[1] && abs( pixel( out, W, 640, 200 )[1] - 0x80 ) <= 1 &&
            abs( pixel( out, W, 640, 519 )[1] - 0x80 ) <= 1 && !pixel( out, W, 640, 520 )[1] );
    printf( "letterbox: bars above and below, edges of the picture not darkened\n" );

    /* 4:3 over all of the screen: no bar anywhere, and an edge as steep as
     * EASU has it between bars. */
    free( src );
    w = 640; h = 480;
    src = malloc( (size_t)w * h * 4 );
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            uint8_t v = x >= w / 2 ? 0xe0 : 0x20;
            memcpy( src + ((size_t)y * w + x) * 4, (uint8_t[]){ v, v, v, 0xff }, 4 );
        }
    upscale( src, w, h, PICTURE_STRETCHED, NULL, out, W, H, 0.0f, &c );
    save( dir, "stretched-fsr-0.png", out, W, H );
    assert( !c.offset[0] && !c.offset[1] && c.extents[0] == 1280 && c.extents[1] == 720 );
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            assert( pixel( out, W, x, y )[1] >= 0x20 - 1 && pixel( out, W, x, y )[1] <= 0xe0 + 1 );
    bilinear( src, w, h, ref, W, H, &c );
    fsr_edge = steepest( out, W, 600, 560, 720 );
    bilinear_edge = steepest( ref, W, 600, 560, 720 );
    printf( "640x480 over all of 1280x720: steepest step bilinear %d, FSR %d\n", bilinear_edge, fsr_edge );
    assert( fsr_edge > bilinear_edge );
    test_places();

    free( src ); free( out ); free( ref );
    vkDestroyDevice( dev, NULL );
    vkDestroyInstance( instance, NULL );
    printf( "fshack FSR: EASU and RCAS as shipped run and upscale correctly\n" );
    return 0;
}
