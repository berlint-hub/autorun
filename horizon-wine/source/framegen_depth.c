/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Which of a program's images its picture's depth is in (framegen_depth.h).
 *
 * What a command buffer does to depth buffers is written down as it is
 * recorded, and counts once it is submitted: Direct3D's next frame is recorded
 * while the one before it is still on its way to the screen. Of the buffers of
 * the picture's size, or shape, the one most of the frame's passes drew with is
 * it; if the camera's motion does not come out of that one for some seconds
 * though things move, another gets its turn, or for OpenGL the same one upside
 * down: what such a program draws anywhere but in its window has its first row
 * at the bottom, which the viewports Zink sets tell. All of it can be said by
 * hand instead (Carafe's menu).
 */
#ifdef __SWITCH__
#include "vulkan/vulkan.h"
#else
#include <vulkan/vulkan.h>
#endif

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framegen.h"
#include "framegen_depth.h"

#define DEPTH_BUCKETS   256
#define DEPTH_EVENTS    12          /* of a command buffer; the later ones go into the last */
#define DEPTH_PATIENCE  90          /* frames in which things moved, without the camera's motion, before another buffer is tried, */
#define DEPTH_TRUST     900         /* and for one it did come out of */
#define DEPTH_LEAST_W   320
#define DEPTH_LEAST_H   200

int wine_nx_framegen_depth;
int wine_nx_framegen_depth_adjusts[WINE_NX_DEPTH_ADJUSTS];

struct image
{
    struct image *next;
    VkDevice device;
    VkImage image;
    VkFormat format;
    uint32_t width, height;
    VkImageView view;           /* ours; made when it is first used */
    int turned;                 /* it was last cleared to 0 */
    unsigned int passes;        /* drawn with it since the last frame and the last clear, */
    unsigned int before;        /* and before that clear, in the same frame; */
    unsigned int last, last_before;     /* both of the frame before */
    int drawn;                  /* it has been drawn with: it has a number (rank) */
    int refused;                /* no view of it can be had */
    int way;                    /* 1 as the picture, -1 upside down, 0 not known */
    unsigned int tried[2];      /* when it last had its turn as it is, and upside down, and was of no use */
    unsigned int good[2];       /* frames it was */
};

enum { NODE_VIEW = 1, NODE_PASS, NODE_FRAMEBUFFER, NODE_COMMANDS };

struct event
{
    VkImage image;
    unsigned short passes, clears;      /* passes since the last of the clears, if there were any */
    unsigned short before;              /* passes before it */
    unsigned char turned;
    signed char way;
};

/* What else there is to know of the program's handles. */
struct node
{
    struct node *next;
    uint64_t handle;
    VkDevice device;
    int kind;
    union
    {
        VkImage image;                                      /* a view's, or a framebuffer's */
        struct { uint32_t depth; int clears, draws; } pass; /* the attachment, or ~0u */
        struct { unsigned int count; struct event events[DEPTH_EVENTS]; VkImage now; signed char way; } commands;
    } u;
};

#define DEPTH_FUNCS(F) F(CreateImage) F(DestroyImage) F(CreateImageView) F(DestroyImageView) F(CreateRenderPass) \
    F(CreateRenderPass2) F(DestroyRenderPass) F(CreateFramebuffer) F(DestroyFramebuffer) F(BeginCommandBuffer) \
    F(CmdBeginRendering) F(CmdBeginRenderPass) F(CmdBeginRenderPass2) F(CmdClearDepthStencilImage) \
    F(CmdClearAttachments) F(CmdSetViewport) F(CmdSetViewportWithCount) F(QueueSubmit) F(QueueSubmit2) F(GetDeviceImageMemoryRequirements)

static struct
{
#define F(name) PFN_vk##name name;
    DEPTH_FUNCS(F)
#undef F
    PFN_vkWaitForFences WaitForFences;
} vk;

/* read_lock, taken first: while a frame's work that reads a buffer is put
 * together, no buffer goes. The rest is under depth_lock, for moments only:
 * the program's threads take it for every pass they record. */
static pthread_mutex_t read_lock = PTHREAD_MUTEX_INITIALIZER, depth_lock = PTHREAD_MUTEX_INITIALIZER;
static struct image *images;
static struct node *nodes[DEPTH_BUCKETS];
static VkImage chosen;                  /* in use, */
static int over;                        /* upside down, */
static VkDevice chosen_device;
static VkFence chosen_read;             /* and what is signalled once it is not */
static unsigned int unsure, tries, changes;
static int flips;                       /* there is an OpenGL program, whose buffers can be upside down */
static int taken[3];                    /* how the last one was: turned, values, far plane */
static float part_from[2], part_size[2] = { 1.0f, 1.0f };
static int written;
static struct { int asked, found; VkDevice device; struct wine_nx_framegen_depth depth; } early;    /* the answer for this frame */
static const char *reason = "the game has made none of the picture's shape";

void wine_nx_framegen_depth_configure( int on )
{
    __atomic_store_n( &wine_nx_framegen_depth, on, __ATOMIC_RELAXED );
}

void wine_nx_framegen_depth_adjust( int what, int value )
{
    __atomic_store_n( &wine_nx_framegen_depth_adjusts[what], value, __ATOMIC_RELAXED );
}

static int adjust( int what )
{
    return __atomic_load_n( &wine_nx_framegen_depth_adjusts[what], __ATOMIC_RELAXED );
}

int wine_nx_framegen_depth_view_left( void )
{
    return adjust( WINE_NX_DEPTH_VIEW ) == 1 &&
           !(__atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED ) && wine_nx_framegen_active());
}

/* ------------------------------------------------------------------------- */
/* All of these under depth_lock */

static struct node **node_bucket( uint64_t handle )
{
    return &nodes[(handle * 0x9e3779b97f4a7c15ull) >> 56];
}

static struct node *node_find( int kind, uint64_t handle )
{
    struct node *node;

    for (node = *node_bucket( handle ); node; node = node->next)
        if (node->handle == handle && node->kind == kind) return node;
    return NULL;
}

static struct node *node_make( VkDevice device, int kind, uint64_t handle )
{
    struct node *node = node_find( kind, handle ), **bucket = node_bucket( handle );

    if (!node)
    {
        if (!(node = calloc( 1, sizeof(*node) ))) return NULL;
        node->next = *bucket;
        *bucket = node;
    }
    node->handle = handle;
    node->kind = kind;
    node->device = device;
    memset( &node->u, 0, sizeof(node->u) );
    return node;
}

static void node_drop( int kind, uint64_t handle )
{
    struct node **link, *node;

    for (link = node_bucket( handle ); (node = *link); link = &node->next)
    {
        if (node->handle != handle || node->kind != kind) continue;
        *link = node->next;
        free( node );
        return;
    }
}

static struct image *image_find( VkImage handle )
{
    struct image *image;

    for (image = images; image && image->image != handle; image = image->next) {}
    return image;
}

static struct event *event_for( VkCommandBuffer cmd, VkImage image )
{
    struct node *node = node_find( NODE_COMMANDS, (uint64_t)(uintptr_t)cmd );
    struct event *event;

    if (!node) return NULL;
    node->u.commands.now = image;
    if (!image) return NULL;
    if (node->u.commands.count)
    {
        event = &node->u.commands.events[node->u.commands.count - 1];
        for (unsigned int i = 0; event->image != image && i < node->u.commands.count; i++)
            if (node->u.commands.events[i].image == image) event = &node->u.commands.events[i];
        if (event->image == image)
        {
            if (node->u.commands.way) event->way = node->u.commands.way;
            return event;
        }
    }
    if (node->u.commands.count == DEPTH_EVENTS) return NULL;
    event = &node->u.commands.events[node->u.commands.count++];
    memset( event, 0, sizeof(*event) );
    event->image = image;
    event->way = node->u.commands.way;
    return event;
}

static void event_clear( struct event *event, float to )
{
    if (!event) return;
    event->before += event->passes;
    event->passes = 0;
    event->clears++;
    event->turned = to < 0.5f;
}

static void submitted( VkCommandBuffer cmd )
{
    struct node *node = node_find( NODE_COMMANDS, (uint64_t)(uintptr_t)cmd );

    for (unsigned int i = 0; node && i < node->u.commands.count; i++)
    {
        const struct event *event = &node->u.commands.events[i];
        struct image *image = image_find( event->image );

        if (!image) continue;
        if (event->clears)
        {
            image->before += image->passes + event->before;
            image->passes = 0;
            image->turned = event->turned;
        }
        image->passes += event->passes;
        image->drawn |= event->passes || event->before;
        if (event->way) image->way = event->way;
    }
}

/* ------------------------------------------------------------------------- */
/* The program's calls */

static int has_depth( VkFormat format )
{
    return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_X8_D24_UNORM_PACK32 || format == VK_FORMAT_D32_SFLOAT ||
           format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT ||
           format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

/* One that a whole picture could be drawn with, and that can be read then. */
static int of_use( const VkImageCreateInfo *info )
{
    return has_depth( info->format ) && info->imageType == VK_IMAGE_TYPE_2D && info->samples == VK_SAMPLE_COUNT_1_BIT &&
           info->arrayLayers == 1 && info->tiling == VK_IMAGE_TILING_OPTIMAL &&
           (info->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
           !(info->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) && info->extent.width >= DEPTH_LEAST_W &&
           info->extent.height >= DEPTH_LEAST_H && info->extent.width > info->extent.height;
}

static VkResult VKAPI_CALL depth_CreateImage( VkDevice device, const VkImageCreateInfo *info,
                                              const VkAllocationCallbacks *allocator, VkImage *image )
{
    VkImageCreateInfo with = *info;
    struct image *known;
    VkResult res;

    if (!of_use( info )) return vk.CreateImage( device, info, allocator, image );
    with.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((res = vk.CreateImage( device, &with, allocator, image ))) return res;
    if (!(known = calloc( 1, sizeof(*known) ))) return VK_SUCCESS;
    known->device = device;
    known->image = *image;
    known->format = info->format;
    known->width = info->extent.width;
    known->height = info->extent.height;
    pthread_mutex_lock( &depth_lock );
    known->next = images;
    images = known;
    pthread_mutex_unlock( &depth_lock );
    return VK_SUCCESS;
}

/* What it needs is asked for before some are made: the same is to be said. */
static void VKAPI_CALL depth_GetDeviceImageMemoryRequirements( VkDevice device, const VkDeviceImageMemoryRequirements *info,
                                                               VkMemoryRequirements2 *need )
{
    VkDeviceImageMemoryRequirements with = *info;
    VkImageCreateInfo image = *info->pCreateInfo;

    if (of_use( &image )) image.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    with.pCreateInfo = &image;
    vk.GetDeviceImageMemoryRequirements( device, &with, need );
}

static void VKAPI_CALL depth_DestroyImage( VkDevice device, VkImage handle, const VkAllocationCallbacks *allocator )
{
    struct image **link, *image;

    if (handle)
    {
        pthread_mutex_lock( &depth_lock );
        image = image_find( handle );
        pthread_mutex_unlock( &depth_lock );
        if (image)
        {
            pthread_mutex_lock( &read_lock );
            pthread_mutex_lock( &depth_lock );
            for (link = &images; (image = *link) && image->image != handle; link = &image->next) {}
            if (image) *link = image->next;
            if (chosen == handle) chosen = VK_NULL_HANDLE;
            if (early.depth.image == handle) early.asked = 0;
            pthread_mutex_unlock( &depth_lock );
            if (image && image->view)
            {
                /* The work for the last frame may still read it, which the program knows nothing of. */
                if (chosen_device == device && chosen_read)
                    vk.WaitForFences( device, 1, &chosen_read, VK_TRUE, 1000000000ull );
                vk.DestroyImageView( device, image->view, NULL );
            }
            free( image );
            pthread_mutex_unlock( &read_lock );
        }
    }
    vk.DestroyImage( device, handle, allocator );
}

static VkResult VKAPI_CALL depth_CreateImageView( VkDevice device, const VkImageViewCreateInfo *info,
                                                  const VkAllocationCallbacks *allocator, VkImageView *view )
{
    struct node *node;
    VkResult res = vk.CreateImageView( device, info, allocator, view );

    if (res || !has_depth( info->format )) return res;
    pthread_mutex_lock( &depth_lock );
    if (image_find( info->image ) && !info->subresourceRange.baseMipLevel &&
        (node = node_make( device, NODE_VIEW, (uint64_t)*view )))
        node->u.image = info->image;
    pthread_mutex_unlock( &depth_lock );
    return res;
}

#define DEPTH_DROP(name, type, kind) \
static void VKAPI_CALL depth_Destroy##name( VkDevice device, type handle, const VkAllocationCallbacks *allocator ) \
{ \
    pthread_mutex_lock( &depth_lock ); \
    node_drop( kind, (uint64_t)handle ); \
    pthread_mutex_unlock( &depth_lock ); \
    vk.Destroy##name( device, handle, allocator ); \
}
DEPTH_DROP(ImageView, VkImageView, NODE_VIEW)
DEPTH_DROP(RenderPass, VkRenderPass, NODE_PASS)
DEPTH_DROP(Framebuffer, VkFramebuffer, NODE_FRAMEBUFFER)

/* Of a render pass the first subpass is looked at. */
static void pass_known( VkDevice device, VkRenderPass handle, uint32_t depth, int clears, int draws )
{
    struct node *node;

    if (depth == VK_ATTACHMENT_UNUSED) return;
    pthread_mutex_lock( &depth_lock );
    if ((node = node_make( device, NODE_PASS, (uint64_t)handle )))
    {
        node->u.pass.depth = depth;
        node->u.pass.clears = clears;
        node->u.pass.draws = draws;
    }
    pthread_mutex_unlock( &depth_lock );
}

static VkResult VKAPI_CALL depth_CreateRenderPass( VkDevice device, const VkRenderPassCreateInfo *info,
                                                   const VkAllocationCallbacks *allocator, VkRenderPass *pass )
{
    VkResult res = vk.CreateRenderPass( device, info, allocator, pass );
    const VkAttachmentReference *depth = !res && info->subpassCount ? info->pSubpasses[0].pDepthStencilAttachment : NULL;

    if (depth && depth->attachment < info->attachmentCount)
        pass_known( device, *pass, depth->attachment,
                    info->pAttachments[depth->attachment].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR,
                    info->pSubpasses[0].colorAttachmentCount != 0 );
    return res;
}

static VkResult VKAPI_CALL depth_CreateRenderPass2( VkDevice device, const VkRenderPassCreateInfo2 *info,
                                                    const VkAllocationCallbacks *allocator, VkRenderPass *pass )
{
    VkResult res = vk.CreateRenderPass2( device, info, allocator, pass );
    const VkAttachmentReference2 *depth = !res && info->subpassCount ? info->pSubpasses[0].pDepthStencilAttachment : NULL;

    if (depth && depth->attachment < info->attachmentCount)
        pass_known( device, *pass, depth->attachment,
                    info->pAttachments[depth->attachment].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR,
                    info->pSubpasses[0].colorAttachmentCount != 0 );
    return res;
}

static VkResult VKAPI_CALL depth_CreateFramebuffer( VkDevice device, const VkFramebufferCreateInfo *info,
                                                    const VkAllocationCallbacks *allocator, VkFramebuffer *framebuffer )
{
    VkResult res = vk.CreateFramebuffer( device, info, allocator, framebuffer );
    struct node *pass, *view, *node;

    if (res || (info->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT)) return res;
    pthread_mutex_lock( &depth_lock );
    if ((pass = node_find( NODE_PASS, (uint64_t)info->renderPass )) && pass->u.pass.depth < info->attachmentCount &&
        (view = node_find( NODE_VIEW, (uint64_t)info->pAttachments[pass->u.pass.depth] )) &&
        (node = node_make( device, NODE_FRAMEBUFFER, (uint64_t)*framebuffer )))
        node->u.image = view->u.image;
    pthread_mutex_unlock( &depth_lock );
    return res;
}

static VkResult VKAPI_CALL depth_BeginCommandBuffer( VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info )
{
    pthread_mutex_lock( &depth_lock );
    node_make( VK_NULL_HANDLE, NODE_COMMANDS, (uint64_t)(uintptr_t)cmd );
    pthread_mutex_unlock( &depth_lock );
    return vk.BeginCommandBuffer( cmd, info );
}

static void VKAPI_CALL depth_CmdBeginRendering( VkCommandBuffer cmd, const VkRenderingInfo *info )
{
    const VkRenderingAttachmentInfo *depth = info->pDepthAttachment;
    const struct node *view = NULL;
    struct event *event;

    pthread_mutex_lock( &depth_lock );
    if (depth && depth->imageView) view = node_find( NODE_VIEW, (uint64_t)depth->imageView );
    event = event_for( cmd, view ? view->u.image : VK_NULL_HANDLE );
    if (event)
    {
        /* One that goes on is the same pass, or was cut in two. */
        if (depth->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) event_clear( event, depth->clearValue.depthStencil.depth );
        event->passes += info->colorAttachmentCount != 0;
    }
    pthread_mutex_unlock( &depth_lock );
    vk.CmdBeginRendering( cmd, info );
}

static void pass_begun( VkCommandBuffer cmd, const VkRenderPassBeginInfo *info )
{
    const VkRenderPassAttachmentBeginInfo *given = NULL;
    const struct node *pass, *framebuffer = NULL;
    const VkBaseInStructure *next;
    VkImage image = VK_NULL_HANDLE;
    struct event *event;

    for (next = info->pNext; next; next = next->pNext)
        if (next->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO)
            given = (const VkRenderPassAttachmentBeginInfo *)next;
    pthread_mutex_lock( &depth_lock );
    if ((pass = node_find( NODE_PASS, (uint64_t)info->renderPass )))
    {
        if (given && pass->u.pass.depth < given->attachmentCount)
            framebuffer = node_find( NODE_VIEW, (uint64_t)given->pAttachments[pass->u.pass.depth] );
        else framebuffer = node_find( NODE_FRAMEBUFFER, (uint64_t)info->framebuffer );
        if (framebuffer) image = framebuffer->u.image;
    }
    if ((event = event_for( cmd, image )))
    {
        if (pass->u.pass.clears && pass->u.pass.depth < info->clearValueCount)
            event_clear( event, info->pClearValues[pass->u.pass.depth].depthStencil.depth );
        event->passes += pass->u.pass.draws;
    }
    pthread_mutex_unlock( &depth_lock );
}

static void VKAPI_CALL depth_CmdBeginRenderPass( VkCommandBuffer cmd, const VkRenderPassBeginInfo *info,
                                                 VkSubpassContents contents )
{
    pass_begun( cmd, info );
    vk.CmdBeginRenderPass( cmd, info, contents );
}

static void VKAPI_CALL depth_CmdBeginRenderPass2( VkCommandBuffer cmd, const VkRenderPassBeginInfo *info,
                                                  const VkSubpassBeginInfo *subpass )
{
    pass_begun( cmd, info );
    vk.CmdBeginRenderPass2( cmd, info, subpass );
}

static void VKAPI_CALL depth_CmdClearDepthStencilImage( VkCommandBuffer cmd, VkImage image, VkImageLayout layout,
                                                        const VkClearDepthStencilValue *value, uint32_t count,
                                                        const VkImageSubresourceRange *ranges )
{
    if (count && (ranges[0].aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT))
    {
        pthread_mutex_lock( &depth_lock );
        if (image_find( image )) event_clear( event_for( cmd, image ), value->depth );
        pthread_mutex_unlock( &depth_lock );
    }
    vk.CmdClearDepthStencilImage( cmd, image, layout, value, count, ranges );
}

static void VKAPI_CALL depth_CmdClearAttachments( VkCommandBuffer cmd, uint32_t count, const VkClearAttachment *what,
                                                  uint32_t rect_count, const VkClearRect *rects )
{
    struct image *image;
    struct node *node;
    uint32_t i;

    for (i = 0; i < count && !(what[i].aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT); i++) {}
    if (i < count && rect_count)
    {
        pthread_mutex_lock( &depth_lock );
        /* All of it, not the place of a map in a corner; and what is drawn in the rest of the pass comes after. */
        if ((node = node_find( NODE_COMMANDS, (uint64_t)(uintptr_t)cmd )) && node->u.commands.now &&
            (image = image_find( node->u.commands.now )) &&
            rects[0].rect.extent.width >= image->width / 2 && rects[0].rect.extent.height >= image->height / 2)
        {
            struct event *event = event_for( cmd, image->image );

            event_clear( event, what[i].clearValue.depthStencil.depth );
            if (event) event->passes++;
        }
        pthread_mutex_unlock( &depth_lock );
    }
    vk.CmdClearAttachments( cmd, count, what, rect_count, rects );
}

/* It is set after the pass was begun, or stays from the one before. */
static void viewport_set( VkCommandBuffer cmd, uint32_t count, const VkViewport *viewports )
{
    struct node *node;

    if (!count) return;
    pthread_mutex_lock( &depth_lock );
    if ((node = node_find( NODE_COMMANDS, (uint64_t)(uintptr_t)cmd )))
    {
        node->u.commands.way = viewports[0].height < 0.0f ? 1 : -1;
        if (node->u.commands.now) event_for( cmd, node->u.commands.now );
    }
    pthread_mutex_unlock( &depth_lock );
}

static void VKAPI_CALL depth_CmdSetViewport( VkCommandBuffer cmd, uint32_t first, uint32_t count, const VkViewport *viewports )
{
    if (!first) viewport_set( cmd, count, viewports );
    vk.CmdSetViewport( cmd, first, count, viewports );
}

static void VKAPI_CALL depth_CmdSetViewportWithCount( VkCommandBuffer cmd, uint32_t count, const VkViewport *viewports )
{
    viewport_set( cmd, count, viewports );
    vk.CmdSetViewportWithCount( cmd, count, viewports );
}

static VkResult VKAPI_CALL depth_QueueSubmit( VkQueue queue, uint32_t count, const VkSubmitInfo *infos, VkFence fence )
{
    pthread_mutex_lock( &depth_lock );
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t k = 0; k < infos[i].commandBufferCount; k++) submitted( infos[i].pCommandBuffers[k] );
    pthread_mutex_unlock( &depth_lock );
    return vk.QueueSubmit( queue, count, infos, fence );
}

static VkResult VKAPI_CALL depth_QueueSubmit2( VkQueue queue, uint32_t count, const VkSubmitInfo2 *infos, VkFence fence )
{
    pthread_mutex_lock( &depth_lock );
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t k = 0; k < infos[i].commandBufferInfoCount; k++)
            submitted( infos[i].pCommandBufferInfos[k].commandBuffer );
    pthread_mutex_unlock( &depth_lock );
    return vk.QueueSubmit2( queue, count, infos, fence );
}

PFN_vkVoidFunction wine_nx_framegen_depth_proc( VkDevice device, PFN_vkGetDeviceProcAddr device_proc, const char *name,
                                                PFN_vkVoidFunction driver, int zink )
{
    size_t length;

    if (!driver || strncmp( name, "vk", 2 )) return NULL;
    if (zink) __atomic_store_n( &flips, 1, __ATOMIC_RELAXED );
    else if (!strncmp( name, "vkCmdSetViewport", 16 )) return NULL;
    if (!vk.WaitForFences) vk.WaitForFences = (PFN_vkWaitForFences)device_proc( device, "vkWaitForFences" );
#define F(func) \
    length = strlen( #func ); \
    if (!strncmp( name + 2, #func, length ) && (!name[2 + length] || !strcmp( name + 2 + length, "KHR" ) || !strcmp( name + 2 + length, "EXT" ))) \
    { \
        if (!vk.func) vk.func = (PFN_vk##func)driver; \
        return (PFN_vkVoidFunction)depth_##func; \
    }
    DEPTH_FUNCS(F)
#undef F
    return NULL;
}

void wine_nx_framegen_depth_device_gone( VkDevice device )
{
    struct image **link, *image;
    struct node **at, *node;

    pthread_mutex_lock( &read_lock );
    pthread_mutex_lock( &depth_lock );
    for (link = &images; (image = *link);)
    {
        if (image->device != device)
        {
            link = &image->next;
            continue;
        }
        if (image->view) vk.DestroyImageView( device, image->view, NULL );
        if (image->image == chosen) chosen = VK_NULL_HANDLE;
        *link = image->next;
        free( image );
    }
    for (unsigned int i = 0; i < DEPTH_BUCKETS; i++)
        for (at = &nodes[i]; (node = *at);)
        {
            /* A command buffer's device is not known; one that is begun again starts anew. */
            if (node->device != device && node->device)
            {
                at = &node->next;
                continue;
            }
            *at = node->next;
            free( node );
        }
    if (chosen_device == device) chosen_read = VK_NULL_HANDLE;
    if (early.device == device) early.asked = 0;
    pthread_mutex_unlock( &depth_lock );
    pthread_mutex_unlock( &read_lock );
}

/* ------------------------------------------------------------------------- */
/* Frame generation's */

static VkImageView view_of( struct image *image )
{
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };

    if (image->view || image->refused) return image->view;
    info.image = image->image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = image->format;
    info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    info.subresourceRange.levelCount = info.subresourceRange.layerCount = 1;
    if (vk.CreateImageView( image->device, &info, NULL, &image->view ))
    {
        image->view = VK_NULL_HANDLE;
        image->refused = 1;
    }
    return image->view;
}

/* How well it goes with a picture of that size: 0 not at all. */
static unsigned int fits( const struct image *image, uint32_t width, uint32_t height )
{
    const float shape = (float)image->width * height / ((float)image->height * width);

    if (image->width == width && image->height == height) return 4;
    if (shape < 0.97f || shape > 1.03f || image->width * 2 < width) return 0;
    return 1;
}

/* The number of one among those of its device that were ever drawn with, in
 * the order they were made: the list has the latest first. */
static unsigned int rank( const struct image *of )
{
    unsigned int number = 1;

    for (const struct image *image = of->next; image; image = image->next) number += image->device == of->device && image->drawn;
    return number;
}

void wine_nx_framegen_depth_adjusted( struct wine_nx_framegen_depth *depth )
{
    const int flip = adjust( WINE_NX_DEPTH_FLIP ), reversed = adjust( WINE_NX_DEPTH_REVERSED );
    const int plane = adjust( WINE_NX_DEPTH_FAR ) > 0 ? adjust( WINE_NX_DEPTH_FAR ) : 1000;

    if (flip && (flip == 2) != (depth->size[1] < 0.0f))
    {
        depth->from[1] += depth->size[1];
        depth->size[1] = -depth->size[1];
    }
    if (reversed) depth->turned = reversed == 2;
    depth->values = adjust( WINE_NX_DEPTH_VALUES );
    depth->far_plane = plane;
    if (taken[0] != (depth->turned | (depth->size[1] < 0.0f) << 1) || taken[1] != depth->values || (depth->values && taken[2] != plane))
        depth->another = 1;
    taken[0] = depth->turned | (depth->size[1] < 0.0f) << 1;
    taken[1] = depth->values;
    taken[2] = plane;
}

/* Which one, both locks held, and the count for the next frame begins. */
static int choose( VkDevice device, uint32_t width, uint32_t height, int sure, struct wine_nx_framegen_depth *depth )
{
    const unsigned int wanted = adjust( WINE_NX_DEPTH_BUFFER );
    const int upside = __atomic_load_n( &flips, __ATOMIC_RELAXED );
    struct image *image, *best = NULL;
    unsigned int points, most = 0, any = 0, cleared = 0, oldest = 0;
    int side = 0, k, tired = 0;

    memset( depth, 0, sizeof(*depth) );
    if (sure >= 0) unsure = sure ? 0 : unsure + 1;
    for (image = images; image; image = image->next)
    {
        const unsigned int fit = image->device == device ? fits( image, width, height ) : 0;

        if (fit) any = 1;
        cleared |= fit && !image->passes && image->before;
        if (image->image == chosen)
        {
            image->good[over] += sure > 0;
            if (unsure > (image->good[over] > DEPTH_PATIENCE ? DEPTH_TRUST : DEPTH_PATIENCE))
            {
                image->tried[over] = ++tries;
                image->good[over] = 0;
                tired = 1;
            }
        }
        /* The one that was asked for, whatever its size, if the frame was drawn with it. */
        if (wanted) points = image->device == device && image->drawn && rank( image ) == wanted && image->passes ? 1 : 0;
        else points = fit * image->passes;
        if (!points) continue;
        for (k = 0; k < 1 + upside; k++)
        {
            /* The way up the last one had first, what was of no use last, and
             * it stays with the one it has unless another has far more. */
            const int wrong = image->way && k != (image->way < 0);
            unsigned int all = image->tried[k] || wrong ? 1 : 8 * points + (k == over ? 4 * points : 0) +
                                                     (image->image == chosen && k == over ? 6 * points : 0);

            if (all < most || (all == most && image->tried[k] >= oldest)) continue;
            most = all;
            oldest = image->tried[k];
            best = image;
            side = k;
        }
    }
    if (tired) unsure = 0;
    for (image = images; image; image = image->next)
    {
        if (image->device != device) continue;
        image->last = image->passes;
        image->last_before = image->before;
        image->passes = image->before = 0;
    }
    if (!best || !view_of( best ))
    {
        reason = wanted ? "the frame was not drawn with the one asked for" : !any ? "the game has made none of the picture's shape" :
                 cleared ? "the game clears it before the frame is shown" : "the frame was not drawn with one";
        chosen = VK_NULL_HANDLE;
        return 0;
    }
    depth->another = best->image != chosen || side != over;
    over = side;
    if (depth->another)
    {
        unsure = 0;
        changes++;
    }
    chosen = depth->image = best->image;
    chosen_device = device;
    depth->view = best->view;
    depth->width = best->width;
    depth->height = best->height;
    depth->coarse = best->format == VK_FORMAT_D16_UNORM || best->format == VK_FORMAT_D16_UNORM_S8_UINT;
    depth->turned = best->turned;
    depth->size[0] = depth->size[1] = 1.0f;
    if (over)
    {
        depth->from[1] = 1.0f;
        depth->size[1] = -1.0f;
    }
    else if (best->width == width && best->height == height)
    {
        memcpy( depth->from, part_from, sizeof(part_from) );
        memcpy( depth->size, part_size, sizeof(part_size) );
    }
    wine_nx_framegen_depth_adjusted( depth );
    return 1;
}

int wine_nx_framegen_depth_early( VkDevice device, uint32_t width, uint32_t height, struct wine_nx_framegen_depth *depth )
{
    pthread_mutex_lock( &read_lock );
    pthread_mutex_lock( &depth_lock );
    early.found = choose( device, width, height, -1, &early.depth );
    early.device = device;
    early.asked = 1;
    *depth = early.depth;
    pthread_mutex_unlock( &depth_lock );
    return early.found;
}

int wine_nx_framegen_depth_again( VkDevice device, struct wine_nx_framegen_depth *depth )
{
    int found;

    pthread_mutex_lock( &read_lock );
    pthread_mutex_lock( &depth_lock );
    /* The buffer may have gone meanwhile, and the answer with it. */
    found = early.asked && early.found && early.device == device;
    if (found) *depth = early.depth;
    pthread_mutex_unlock( &depth_lock );
    return found;
}

int wine_nx_framegen_depth_begin( VkDevice device, uint32_t width, uint32_t height, int sure,
                                  struct wine_nx_framegen_depth *depth )
{
    struct image *image;
    int found;

    pthread_mutex_lock( &read_lock );
    pthread_mutex_lock( &depth_lock );
    if (early.asked && early.device == device)
    {
        early.asked = 0;
        found = early.found;
        *depth = early.depth;
        /* What is said of the last one is for the next choice, if it is still about the same. */
        if (sure >= 0 && found && !depth->another && (image = image_find( chosen )))
        {
            unsure = sure ? 0 : unsure + 1;
            image->good[over] += sure > 0;
        }
    }
    else found = choose( device, width, height, sure, depth );
    pthread_mutex_unlock( &depth_lock );
    return found;
}

void wine_nx_framegen_depth_part( const float from[2], const float size[2] )
{
    pthread_mutex_lock( &depth_lock );
    memcpy( part_from, from, sizeof(part_from) );
    memcpy( part_size, size, sizeof(part_size) );
    pthread_mutex_unlock( &depth_lock );
}

void wine_nx_framegen_depth_written( void )
{
    __atomic_store_n( &written, 1, __ATOMIC_RELEASE );
}

int wine_nx_framegen_depth_was_written( void )
{
    return __atomic_exchange_n( &written, 0, __ATOMIC_ACQ_REL );
}

void wine_nx_framegen_depth_end( VkFence read )
{
    if (read) chosen_read = read;
    pthread_mutex_unlock( &read_lock );
}

void wine_nx_framegen_depth_forget( VkDevice device )
{
    pthread_mutex_lock( &read_lock );
    if (chosen_device == device) chosen_read = VK_NULL_HANDLE;
    pthread_mutex_unlock( &read_lock );
}

static const char *format_name( VkFormat format )
{
    switch (format)
    {
        case VK_FORMAT_D16_UNORM: return "D16";
        case VK_FORMAT_D16_UNORM_S8_UINT: return "D16S8";
        case VK_FORMAT_X8_D24_UNORM_PACK32: return "D24";
        case VK_FORMAT_D24_UNORM_S8_UINT: return "D24S8";
        case VK_FORMAT_D32_SFLOAT: return "D32F";
        default: return "D32FS8";
    }
}

static void add( char *text, size_t size, size_t *used, const char *format, ... )
{
    va_list args;
    int more;

    va_start( args, format );
    more = vsnprintf( text + *used, size - *used, format, args );
    va_end( args );
    if (more > 0) *used += (size_t)more < size - *used ? (size_t)more : size - *used - 1;
}

void wine_nx_framegen_depth_report( char *text, size_t size )
{
    struct image *image, *used_one;
    unsigned int count = 0, number;
    size_t used = 0;

    pthread_mutex_lock( &depth_lock );
    for (image = images; image; image = image->next) count += image->drawn && (!chosen || image->device == chosen_device);
    used_one = chosen ? image_find( chosen ) : NULL;
    if (used_one)
        add( text, size, &used, "number %u of %u%s%s%s, changed %u times", rank( used_one ), count, taken[0] & 1 ? ", 0 far away" : "",
             taken[0] & 2 ? ", upside down" : "", taken[1] == 1 ? ", logarithms" : taken[1] ? ", distances" : "", changes );
    else add( text, size, &used, "none: %s", reason );
    for (number = 1; number <= count && number <= 8; number++)
        for (image = images; image; image = image->next)
            if (image->drawn && (!chosen || image->device == chosen_device) && rank( image ) == number)
            {
                add( text, size, &used, "%s%u is %ux%u %s, %u passes", number == 1 ? " (" : "; ", number, image->width, image->height,
                     format_name( image->format ), image->last );
                if (image->last_before) add( text, size, &used, " after a clear, %u before it", image->last_before );
                break;
            }
    if (count) add( text, size, &used, ")" );
    changes = 0;
    pthread_mutex_unlock( &depth_lock );
}

void wine_nx_framegen_depth_label( char *text, size_t size )
{
    struct image *image;
    unsigned int count = 0;

    pthread_mutex_lock( &depth_lock );
    for (image = images; image; image = image->next) count += image->drawn && (!chosen || image->device == chosen_device);
    if ((image = chosen ? image_find( chosen ) : NULL))
        snprintf( text, size, "DEPTH %u OF %u: %uX%u %s%s%s%s", rank( image ), count, image->width, image->height,
                  format_name( image->format ), taken[0] & 1 ? " REVERSED" : "", taken[0] & 2 ? " FLIPPED" : "",
                  taken[1] == 1 ? " LOG" : taken[1] == 2 ? " LINEAR" : "" );
    else snprintf( text, size, "NO DEPTH BUFFER, %u KNOWN", count );
    pthread_mutex_unlock( &depth_lock );
}
