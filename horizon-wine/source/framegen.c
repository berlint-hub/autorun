/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Frame generation: frames of the moments between two of a program's own, made
 * on the GPU from the motion between them, and the screen's refreshes shared
 * out among them (framegen_pace.h).
 *
 * A Vulkan program's swapchain, Direct3D's among them (dlls/win32u/vulkan.c),
 * has pictures made here, not the screen's. An OpenGL program's frames come
 * the same way: Zink has a swapchain like any other Vulkan program, and nvc0
 * hands its own pictures over (dlls/win32u/winnx_gl_present.h). What the
 * program draws goes this way:
 *
 * - vkQueuePresentKHR, on the program's thread and queue: what the picture
 *   shows is compared with the one before it (tools/framegen). How each part
 *   of it moved, from either to the other, is left in two small fields beside
 *   the picture, with what keeps its place on the screen (the overlay: a
 *   speedometer, a map, text), straight after the frame itself. Each pass of
 *   it is a small part of a millisecond: the GPU leaves the program's work for
 *   a picture that is due only between two of them.
 * - The pacing thread wakes a few milliseconds ahead of each refresh of the
 *   screen. It takes the moment of the program's world that refresh is to
 *   show, makes the frame for it from the two real ones round it, or takes
 *   one of them as it is, scales it into the screen's image, has the keyboard
 *   and the menus drawn over, and presents it. That is on a queue of its own,
 *   a second one of the same family: the GPU takes turns between the two, so
 *   the program's next frame does not hold the picture back.
 * - vkAcquireNextImageKHR: a picture the pacing thread is done with, and the
 *   GPU too: nothing reads it any more. The semaphore and the fence are
 *   signalled on the second queue.
 *
 * What fits no motion (another scene: the cut's judge counts them) is not
 * mixed: the nearer real frame is shown. A program that comes near the
 * screen's rate gets its frames shown as they are, without the work for their
 * motion. Anything Vulkan refuses here ends frame generation for that
 * swapchain: the program is told it is out of date, makes another, and that
 * one is made without after a few of those.
 *
 * tests/framegen.c runs all of it on a computer, over Mesa's lavapipe, against
 * a screen in memory.
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include "framegen.h"
#include "framegen_pace.h"
#include "framegen_world.h"
#include "framegen_depth.h"
#include "framegen_text.h"
#include "framegen_turn.h"
#include "scanlines.h"
#include "framegen_spv.h"
#include "../../dlls/win32u/winnx_fps.h"
#include "../../dlls/win32u/winnx_egl_presenter.h"

#ifdef __SWITCH__
/* What win32u is handed for OpenGL's frames: libnx's types, which it cannot
 * compare its own with (winnx_gl_present.h). */
#define FG_SAME(ours, field, theirs, member) \
    _Static_assert( offsetof(ours, field) == offsetof(theirs, member), "winnx_egl_presenter.h: " #member )
_Static_assert( sizeof(struct nx_gpu_fences) == sizeof(NvMultiFence) && sizeof(struct nx_gpu_plane) == sizeof(NvSurface) &&
                sizeof(struct nx_gpu_buffer) == sizeof(NvGraphicBuffer), "winnx_egl_presenter.h: sizes" );
FG_SAME( struct nx_gpu_fences, fences, NvMultiFence, fences );
FG_SAME( struct nx_gpu_plane, pitch, NvSurface, pitch );
FG_SAME( struct nx_gpu_plane, offset, NvSurface, offset );
FG_SAME( struct nx_gpu_plane, kind, NvSurface, kind );
FG_SAME( struct nx_gpu_plane, block_height_log2, NvSurface, block_height_log2 );
FG_SAME( struct nx_gpu_buffer, nvmap_id, NvGraphicBuffer, nvmap_id );
FG_SAME( struct nx_gpu_buffer, format, NvGraphicBuffer, format );
FG_SAME( struct nx_gpu_buffer, total_size, NvGraphicBuffer, total_size );
FG_SAME( struct nx_gpu_buffer, planes, NvGraphicBuffer, planes );
_Static_assert( NX_GPU_FORMAT_RGBA_8888 == PIXEL_FORMAT_RGBA_8888 && NX_GPU_FORMAT_RGBX_8888 == PIXEL_FORMAT_RGBX_8888,
                "winnx_egl_presenter.h: formats" );
#endif

#define FG_IMAGES     WINE_NX_FRAMEGEN_IMAGES
#define FG_LEVELS     5         /* of the search for motion, each half the size of the one before */
#define FG_FINEST     640.0f    /* the finest is at most this wide, and at most half the picture */
#define FG_LEAST      5         /* pictures from outside there have to be */
#define FG_JOBS       3         /* pictures for the screen on their way at once */
#define FG_SCREEN     8         /* images a screen's swapchain has at most */
#define FG_WAITING    3         /* the program's frames that may wait to be shown before it is held back: one the GPU still has, the
                                 * next picture and one to spare. With two a game that could keep up began each frame only when
                                 * another was on the screen, and stayed at 40 a second */
#define FG_CHECK      5000.0    /* ms between two made frames measured for the log */
#define FG_REFUSED    3         /* swapchains it went wrong for before a device does without */
#define FG_APART      0.35f     /* the parts of a picture may differ so much, as log2, in how much further they go (pace.comp) */
#define FG_BEGUN      16        /* the program's beginnings that are kept, of a frame each */
#define FG_BEHIND     6         /* so many of them at most since that of a frame just handed over: a driver's thread is behind */
#define FG_COUNTED    64        /* frames, and there are too few beginnings after theirs if none has fewer than two */
#define FG_AHEAD      2         /* of the program's frames, that many may be the GPU's to do when it begins another, */
#define FG_HOLD       100.0     /* but it is held for that no longer than this, in ms */
#define FG_OFFSETS    128       /* pictures that say how far apart the GPU's clock and the processor's are, before some are forgotten */
#define FG_EVEN       0.12      /* two frames are whole refreshes apart, give or take this part */
#define FG_SMEAR      0.04f     /* motion blur: a picture is smeared by at most this part of its width for each refresh */
#define FG_KNOWN      6         /* frames looked at before what keeps its place on the screen is told apart */
#define FG_MOVES      0.1f      /* of the picture, for there to be anything to tell the camera's motion by */
#define FG_LATELY     48        /* frames the log has the times of, */
#define FG_LINE       24        /* on a line, which has a thousand characters at most */

enum
{
    PASS_MARKS, PASS_OVERLAY, PASS_CROWD, PASS_FEATURE1, PASS_FEATURE, PASS_WHOLE, PASS_FIRST, PASS_PATCH, PASS_GUESS, PASS_SLOPE, PASS_CHESS,
    PASS_JUDGE, PASS_PACE, PASS_NEARNESS, PASS_CAMERA, PASS_DENSE, PASS_CHOOSE, PASS_MIX, PASS_STREAK, PASS_REACH, PASS_BLUR, PASS_COPY,
    PASS_CHECK, PASS_VIEW, PASSES
};

/* The shaders, and how many rows each of their groups does (8 columns all;
 * chess.comp eight of a list). */
#define FG_PASS(name, rows) { framegen_##name##_spv, sizeof(framegen_##name##_spv), rows }
static const struct { const uint32_t *code; size_t size; uint32_t rows; } passes[PASSES] =
{
    FG_PASS(marks, 8), FG_PASS(overlay, 8), FG_PASS(crowd, 8), FG_PASS(feature1, 8), FG_PASS(feature, 8),
    FG_PASS(whole, 1), FG_PASS(first, 4), FG_PASS(patch, 4),
    FG_PASS(guess, 4), FG_PASS(slope, 4), FG_PASS(chess, 1), FG_PASS(judge, 4), FG_PASS(pace, 1), FG_PASS(nearness, 8),
    FG_PASS(camera, 1), FG_PASS(dense, 4),
    FG_PASS(choose, 8), FG_PASS(mix, 8), FG_PASS(streak, 8), FG_PASS(reach, 8), FG_PASS(blur, 8), FG_PASS(copy, 8), FG_PASS(check, 8),
    FG_PASS(view, 8),
};

#define FG_SAMPLED    8         /* bindings 0 to 7 of a pass's set are pictures it reads, */
#define FG_STORED     2         /* 8 and 9 ones it writes, */
#define FG_BUFFERS    3         /* 10 what it counts, 11 the patches that wait, and 12 the camera's motion */
#define FG_PUSH       112       /* bytes of parameters, at most */
#define FG_COUNTS     512       /* bytes of counts apart, */
#define FG_LIST_AT    ((FG_IMAGES + FG_JOBS) * FG_COUNTS)       /* and where they end */
/* The passes of one real frame: marks, overlay, crowd, the levels, how far
 * all of it goes, for each level a patch, a slope and a chess both ways, the judge, the pace, how near
 * things are, the camera's motion, and a field both ways. Chess goes in rounds, all with the one set. */
#define FG_WORK_SETS  (3 + FG_LEVELS + 1 + 6 * FG_LEVELS + 2 + 2 + 2)
#define FG_JOB_SETS   8
#define FG_ROUNDS(l)  ((l) == 1 || (l) == FG_LEVELS ? 4 : 2)    /* of a level's chess, on the patches of the one colour or the other */
/* The parts of the GPU's work for a frame, and of that for a picture, one after the other: its clock is looked at before
 * the first and after each. */
enum
{
    PART_MARKS, PART_OVERLAY, PART_FINEST, PART_LEVELS, PART_COARSE, PART_PATCH = PART_COARSE + FG_LEVELS - 1, PART_SLOPE,
    PART_CHESS, PART_JUDGE, PART_PACE, PART_FIELDS, PARTS
};
enum { PART_CHOOSE, PART_MIX, PART_STREAK, PART_REACH, PART_BLUR, PART_SHOW, PICTURE_PARTS };
#define FG_STAMPS     (PARTS + 1)

#define FG_INSTANCE_FUNCS(F) F(GetPhysicalDeviceMemoryProperties) F(GetPhysicalDeviceProperties) \
    F(GetPhysicalDeviceQueueFamilyProperties)
#define FG_DEVICE_FUNCS(F) F(AcquireNextImageKHR) F(AllocateCommandBuffers) F(AllocateDescriptorSets) \
    F(AllocateMemory) F(BeginCommandBuffer) F(BindBufferMemory) F(BindImageMemory) F(CmdBindDescriptorSets) \
    F(CmdBindPipeline) F(CmdClearColorImage) F(CmdCopyBufferToImage) F(CmdDispatch) F(CmdPipelineBarrier) \
    F(CmdPushConstants) F(CmdResetQueryPool) F(CmdWriteTimestamp) F(CreateBuffer) F(CreateCommandPool) \
    F(CreateComputePipelines) F(CreateDescriptorPool) F(CreateDescriptorSetLayout) F(CreateFence) F(CreateImage) \
    F(CreateImageView) F(CreatePipelineLayout) F(CreateQueryPool) F(CreateSampler) F(CreateSemaphore) \
    F(CreateShaderModule) F(DestroyBuffer) F(DestroyCommandPool) F(DestroyDescriptorPool) \
    F(DestroyDescriptorSetLayout) F(DestroyFence) F(DestroyImage) F(DestroyImageView) F(DestroyPipeline) \
    F(DestroyPipelineLayout) F(DestroyQueryPool) F(DestroySampler) F(DestroySemaphore) F(DestroyShaderModule) \
    F(EndCommandBuffer) F(FreeMemory) F(GetBufferMemoryRequirements) F(GetFenceStatus) F(GetImageMemoryRequirements) \
    F(GetQueryPoolResults) F(GetSwapchainImagesKHR) F(MapMemory) F(QueuePresentKHR) F(QueueSubmit) F(QueueWaitIdle) \
    F(ResetFences) F(UpdateDescriptorSets) F(WaitForFences)

struct funcs
{
#define F(name) PFN_vk##name name;
    FG_INSTANCE_FUNCS(F) FG_DEVICE_FUNCS(F)
#undef F
};

struct wine_nx_framegen_device
{
    struct wine_nx_framegen_device_info info;
    struct funcs vk;
    pthread_mutex_t lock;           /* round the second queue */
    VkPhysicalDeviceMemoryProperties memory;
    double tick;                    /* ms of the GPU's clock's units; 0 without one */
    VkSampler sampler, border, exact;       /* beyond the edges: what is at them; nothing; nothing, and texels are not mixed */
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipelines[PASSES];
    int ready;
    int refused;                    /* swapchains Vulkan let down */
};

/* A picture of frame generation's own. All of them stay in the general layout. */
struct image
{
    VkImage image;
    VkImageView view;
};

/* Pictures that share an allocation. */
struct arena
{
    VkDeviceMemory memory;
    VkDeviceSize size;
    uint32_t types;
    unsigned int count;
    struct { struct image *image; VkFormat view; VkDeviceSize at; int own; } placed[64];
};

/* A pass's descriptor set and what it was last given. */
struct bound
{
    VkDescriptorSet set;
    VkImageView sampled[FG_SAMPLED], stored[FG_STORED];
    int counts, list, camera;       /* where in the buffer, plus one; and it has the list, or the camera's motion */
};

struct counts                       /* counts.glsl */
{
    uint32_t known, bad, pairs, rough;
    float further, apart;
    uint32_t told;
    float pace;
    uint32_t ratios[64];
    uint32_t waiting[4 * FG_LEVELS];
    float whole[2];
};
struct camera { float its[24], sure, unit; uint32_t fit, all; float moves; };       /* camera.glsl */
struct sums { uint32_t earlier, later, apart, light; };         /* check.comp */

/* One of the program's images, and what is known of the picture in it. */
struct slot
{
    struct arena arena;
    struct image picture, level[2], field[2], overlay, crowd, near;    /* level: the finest two of the search */
    VkImageView linear;             /* the picture read as light, for the scaler */
    VkCommandBuffer work, restore;
    VkFence fence;                  /* the work's, and so the picture's */
    struct bound sets[FG_WORK_SETS];
    enum { SLOT_FREE, SLOT_PROGRAM, SLOT_QUEUED } state;
    uint64_t freed;                 /* counted, for the one free the longest */
    int shown_before;               /* it left the layout the program gave it back in */
    int timed;
    int has_near;                   /* how near things are was seen */
    unsigned int watched;           /* the program's threads that wait for the fence: not to be reset */
};

/* One of the program's frames, from its present until no refresh needs it. */
struct frame
{
    unsigned int slot;
    uint64_t number;                /* from 1 */
    double at;                      /* when it was handed over, */
    double stamp;                   /* and its moment */
    int64_t begun;                  /* the beginning it is from, by the count of them */
    int motion;                     /* how it differs from the one before is worked out, */
    int pair;                       /* and frames can be made between the two; */
    int known;                      /* what keeps its place on the screen is told apart in it */
    double apart;                   /* from the moment of the one before to its own, once it is ready */
    int over;                       /* the GPU is done with it, */
    double done;                    /* since then, 0 when that is not known; */
    int ready;                      /* what it says of it has been looked at, */
    int cut;                        /* and it found another scene in it */
};

/* When the program's thread went on with a frame. */
struct beginning
{
    double at;
    double turn;                    /* the refreshes' own time for it, 0 without one, */
    double moved;                   /* and how much later all of them were by then (framegen_turn.h) */
};

/* What a search is told of the time between its frames. */
struct timing
{
    int history;                    /* how the earlier one came of the one before it is known, */
    float pace;                     /* and these are so many times as far apart, by the hand-over; the GPU has its own */
    float lean;                     /* word for that, how much further things went, but for so much, as log2 */
};

/* A picture for the screen. */
struct job
{
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore acquired;           /* the screen is done with the image it goes into, */
    VkFence free;                   /* for the processor too */
    VkFence drawn;                  /* what goes over the picture is in it */
    struct bound sets[FG_JOB_SETS];
    VkDescriptorSet scale;
    int timed, checked;
};

#define FG_SPREAD     128       /* counts of what took 0, 1, 2 ms and so on; the last has all that took longer */

struct stats
{
    double since;
    unsigned int frames, refreshes, made, own, held, cuts, late, skipped, checks, works, pictures, pictures_made, pictures_blurred;
    unsigned int busy, let_go, hurried;     /* had to wait for the screen's image; refreshes without; the clock moved on */
    unsigned int switched;                  /* from making frames to the program's own, or back */
    float unlike, alike;                    /* how unlike the frames before the cuts were, added up, and the others at most */
    unsigned int seen, told;                /* frames the search was done for; it could say how far things went; and */
    unsigned int by[FRAMEGEN_WORLD_CLOCKS + 1];     /* what told a frame's moment: a clock (framegen_world.h), or tics */
    unsigned int gaps[FG_SPREAD], begun[FG_SPREAD]; /* from frame to frame as they were handed over, and begun, */
    unsigned int steps[FG_SPREAD];                  /* and of the world's from a picture shown to the next */
    double behind, latency, longest;                    /* the last two without the busy ones */
    double behind_begun;                    /* behind the program's beginning with what was shown, in so many refreshes */
    unsigned int behinds;
    unsigned int turns, holds;              /* the program asked when it may go on, and was held for the GPU, */
    double hold;                            /* for so long */
    double over, back;      /* of that, for what goes over the picture; when the busy ones' image came back after a refresh */
    double work[PARTS], picture[PICTURE_PARTS];     /* the GPU's ms */
    unsigned int near, camera;              /* frames with a depth buffer; and the camera's motion came out of it; how many */
    double fit;                             /* patches went as it says, as parts of those looked at, added up */
    double again;                                       /* parts of the finest level's patches done again, added up */
    unsigned long long earlier, later, apart, light;
};

struct wine_nx_framegen
{
    struct wine_nx_framegen_device *device;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *next;  /* under live_lock */

    pthread_mutex_t lock;
    pthread_cond_t freed;           /* a slot, or the end */
    pthread_t thread;
    int started, ended, stop;       /* the pacing thread; atomic */
    VkResult failed;                /* what Vulkan refused; the program's calls answer out of date */
    int halted;                     /* the screen is another's */
    int counted;                    /* in active */

    /* under lock */
    struct framegen_pace pace;
    struct framegen_world world;
    struct framegen_ahead ahead;
    struct frame frames[FG_IMAGES];
    unsigned int frame_count;
    unsigned int waiting;           /* the program's threads that wait for a slot */
    uint64_t numbers, frees;
    unsigned int steps;             /* the refreshes a frame takes, for a program that keeps to whole ones */
    int making;
    int looking;                    /* frames are looked at and searched: to make others, or for motion blur alone */
    double ready_stamp;             /* the moment of the latest frame that was ready */
    double vsync, period;           /* the screen's */
    struct framegen_turn turns;     /* when the program's next frame may go on */
    double looks;                   /* so long after a refresh is chosen what it shows, lately */
    unsigned int looked;
    double hooked;                  /* when Direct3D's present or OpenGL's swap last asked for a turn */
    unsigned int watching;          /* threads of the program's on their way through take_turn */
    double offset[2];               /* from the GPU's clock to the processor's: the least of late, and of before that; */
    unsigned int offsets;           /* and so many pictures told of it */
    struct beginning begun[FG_BEGUN];       /* when the program's thread did go on, with a frame each time; */
    uint64_t begun_count;
    uint64_t begun_unasked;         /* that count after the latest that no hook asked for, 0 since one did */
    int64_t begun_first;            /* the count of the one that frame 1 is from; it may be long gone, or never have been */
    unsigned int begun_least, begun_seen;   /* the fewest after a frame's own when it was handed over, of so many frames */
    int64_t begun_placed;           /* begun_first for the latest frame that got its moment */
    unsigned int evenly;            /* frames whose moments were whole refreshes apart, in a row but for one now and then */
    struct lately { float handed, begun, given, further; int by; } lately[FG_LATELY];   /* ms after the one before each */
    unsigned int lately_count;
    double lately_at, lately_begun;
    unsigned int second_frames;     /* the program's since fg->second */
    uint64_t shown;                 /* the number of the frame on the screen, */
    double shown_t;                 /* how far it is on the way to the next, */
    double shown_moment;            /* and the moment of the program's world that is */
    struct stats stats;

    /* the program's presents alone */
    unsigned int seen;              /* frames looked at in a row */
    unsigned int last;              /* the slot of the latest */
    int have_motion;                /* its fields are known */
    double last_stamp, last_apart, last_at;

    /* the pacing thread's alone */
    uint64_t job_count;
    uint32_t image;                 /* the screen's image a refresh left without a picture has kept, */
    int has_image;                  /* for the next one, with its job's semaphore and fence */
    int lined, grained, edged;      /* the scanlines', film grain's and edges' settings the log knows of */
    unsigned int grain_turn;        /* pictures with grain */
    double checked_at;
    double second;                  /* the frames shown since then, made ones among them */
    unsigned int second_shown, second_made;

    unsigned int slot_count, screen_count;
    struct slot slots[FG_IMAGES];
    struct job jobs[FG_JOBS];
    VkImage screen[FG_SCREEN];
    VkImageView screen_view[FG_SCREEN];
    VkSemaphore screen_done[FG_SCREEN];

    int from_outside;               /* the pictures are not made here (info.pictures) */
    int same_size;                  /* no scaler: the picture is the screen's size */
    VkSampler scale_sampler;
    VkDescriptorSetLayout scale_set_layout;
    VkPipelineLayout scale_layout;
    VkPipeline scale[2];

    /* the search for motion */
    float scale_down;               /* the frame's pixels in one of the finest level's, */
    float field[2];                 /* and in the whole of a field, which has one for four of those: 1 over it */
    uint32_t size[FG_LEVELS + 1][2], cells[FG_LEVELS + 1][2];
    struct arena arena;
    struct image state, marks[2], feature[2][FG_LEVELS + 1];    /* but the finest two levels: the slots have them */
    struct image patch[FG_LEVELS + 1][2];       /* how each patch moved, either way; and how that changes across, */
    struct image grow[FG_LEVELS + 1][2][2];     /* as it was taken over, and as its neighbours have it */
    struct image motion, shares;    /* what choose.comp leaves to mix.comp */
    struct image made, between;     /* a frame made, before it is scaled; between the two scalers */
    struct image streak, reach;     /* motion blur: how far each place goes; and whether all on its way does */
    struct image blurred;           /* the picture with it, before it is scaled */
    VkImageView made_linear, blurred_linear;

    VkCommandPool work_pool, job_pool;
    VkDescriptorPool set_pool;
    VkQueryPool queries;
    VkBuffer counts;
    VkDeviceMemory counts_memory;
    unsigned char *counts_mapped;
    VkDeviceSize camera_at;                     /* in that buffer */
    const volatile struct camera *camera;

    /* the counter's label, copied into each picture: "30/60 FPS" */
    VkBuffer label;
    VkDeviceMemory label_memory;
    uint32_t *label_mapped;         /* NULL without the counter */
    uint32_t label_width, label_height;
    uint32_t label_across;          /* how much of it is in use, 0 while there is nothing to say */
    unsigned int label_rate, label_shown;
    VkBuffer note;                  /* and the line over the view of the depth buffer */
    VkDeviceMemory note_memory;
    uint32_t *note_mapped, note_across;
    int viewed;                     /* what is shown instead of the pictures, WINE_NX_DEPTH_VIEW */
};

int wine_nx_framegen;
int wine_nx_framegen_blur;

/* The program's Low latency setting (low_latency.c): its frames are to begin as
 * late as they are still in time. */
extern int wine_nx_low_latency __attribute__((weak));

/* The swapchains there are. Taken before any one's lock, never after. */
static pthread_mutex_t live_lock = PTHREAD_MUTEX_INITIALIZER;
static struct wine_nx_framegen *live;
static int active;              /* those of them that have the screen; atomic, as the rest is */
static unsigned int shown_rate;
static int stopped;             /* wine_nx_framegen_stop */

/* What the thread hands to the GPU now is frame generation's, for a queue of
 * its own: the GPU takes that before the program's (gpu_priority.c). */
static __thread int own_work;

int wine_nx_framegen_own_work( void )
{
    return own_work > 0;
}

extern void wine_nx_runtime_trace( const char *line ) __attribute__((weak));
#ifdef __SWITCH__
/* carafe_diag.c: what the thread made next is called in the [NATIVE-CPU] line. */
extern __thread const char *carafe_native_thread_name;
#endif

static void __attribute__((format(printf, 1, 2))) trace( const char *format, ... )
{
    char line[512];
    va_list args;

    if (!&wine_nx_runtime_trace) return;
    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

double wine_nx_framegen_now( void )
{
#ifdef __SWITCH__
    return armGetSystemTick() * 1000.0 / armGetSystemTickFreq();
#else
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return now.tv_sec * 1000.0 + now.tv_nsec / 1000000.0;
#endif
}

static void sleep_for( double ms )
{
    struct timespec time;

    if (ms <= 0.0) return;
#ifdef __SWITCH__
    svcSleepThread( (s64)(ms * 1000000.0) );
    (void)time;
#else
    time.tv_sec = (time_t)(ms / 1000.0);
    time.tv_nsec = (long)((ms - time.tv_sec * 1000.0) * 1000000.0);
    while (nanosleep( &time, &time ) && errno == EINTR) {}
#endif
}

/* Until the condition is signalled, or ms are over. */
static void wait_for( pthread_cond_t *cond, pthread_mutex_t *lock, double ms )
{
#ifdef __SWITCH__
    /* libnx's relative wait: newlib's pthread_cond_timedwait reads the
     * realtime clock, which fails until the time service has set it. */
    condvarWaitTimeout( &cond->cond, &lock->normal, (u64)(ms * 1000000.0) );
#else
    struct timespec until;

    clock_gettime( CLOCK_REALTIME, &until );
    until.tv_nsec += (long)(fmod( ms, 1000.0 ) * 1000000.0);
    until.tv_sec += (time_t)(ms / 1000.0) + until.tv_nsec / 1000000000l;
    until.tv_nsec %= 1000000000l;
    pthread_cond_timedwait( cond, lock, &until );
#endif
}

/* The pacing thread's way to take a lock. The program's threads are gone at
 * its end, and one of them may have left with it held. */
static int take( struct wine_nx_framegen *fg, pthread_mutex_t *lock )
{
    while (pthread_mutex_trylock( lock ))
    {
        if (__atomic_load_n( &fg->stop, __ATOMIC_ACQUIRE )) return 0;
        sleep_for( 0.05 );
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* The device */

static VkResult make_pipelines( struct wine_nx_framegen_device *device )
{
    const struct funcs *vk = &device->vk;
    VkComputePipelineCreateInfo pipeline = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    VkShaderModuleCreateInfo code = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkShaderModule module;
    double begun = wine_nx_framegen_now();
    VkResult res;
    unsigned int i;

    if (device->ready) return VK_SUCCESS;
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.pName = "main";
    pipeline.layout = device->layout;
    pipeline.basePipelineIndex = -1;
    for (i = 0; i < PASSES; i++)
    {
        if (device->pipelines[i]) continue;
        code.codeSize = passes[i].size;
        code.pCode = passes[i].code;
        if ((res = vk->CreateShaderModule( device->info.device, &code, NULL, &module ))) return res;
        pipeline.stage.module = module;
        res = vk->CreateComputePipelines( device->info.device, VK_NULL_HANDLE, 1, &pipeline, NULL,
                                          &device->pipelines[i] );
        vk->DestroyShaderModule( device->info.device, module, NULL );
        if (res) return res;
    }
    device->ready = 1;
    trace( "[FRAMEGEN] its %u shaders are ready, after %.0f ms", PASSES, wine_nx_framegen_now() - begun );
    return VK_SUCCESS;
}

struct wine_nx_framegen_device *wine_nx_framegen_device_create( const struct wine_nx_framegen_device_info *info )
{
    VkDescriptorSetLayoutCreateInfo sets = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkSamplerCreateInfo sampler = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO }, border, exact;
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, FG_PUSH };
    VkDescriptorSetLayoutBinding bindings[FG_SAMPLED + FG_STORED + FG_BUFFERS];
    struct wine_nx_framegen_device *device;
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties properties;
    uint32_t count = 16, i;
    pthread_mutexattr_t attr;
    const char *missing = NULL;
    struct funcs *vk;

    if (!(device = calloc( 1, sizeof(*device) ))) return NULL;
    device->info = *info;
    vk = &device->vk;
#define F(name) if (!(vk->name = (PFN_vk##name)info->instance_proc( info->instance, "vk" #name ))) missing = "vk" #name;
    FG_INSTANCE_FUNCS(F)
#undef F
#define F(name) if (!(vk->name = (PFN_vk##name)info->device_proc( info->device, "vk" #name ))) missing = "vk" #name;
    FG_DEVICE_FUNCS(F)
#undef F
    if (missing)
    {
        trace( "[FRAMEGEN] off for this device: no %s", missing );
        free( device );
        return NULL;
    }
    pthread_mutexattr_init( &attr );
    pthread_mutexattr_settype( &attr, PTHREAD_MUTEX_RECURSIVE );
    pthread_mutex_init( &device->lock, &attr );
    pthread_mutexattr_destroy( &attr );
    vk->GetPhysicalDeviceMemoryProperties( info->physical, &device->memory );
    vk->GetPhysicalDeviceProperties( info->physical, &properties );
    vk->GetPhysicalDeviceQueueFamilyProperties( info->physical, &count, families );
    if (info->family < count && families[info->family].timestampValidBits >= 48)
        device->tick = properties.limits.timestampPeriod / 1000000.0;

    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    border = sampler;
    border.addressModeU = border.addressModeV = border.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    border.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    exact = border;
    exact.magFilter = exact.minFilter = VK_FILTER_NEAREST;
    memset( bindings, 0, sizeof(bindings) );
    for (i = 0; i < FG_SAMPLED + FG_STORED + FG_BUFFERS; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorType = i < FG_SAMPLED ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
                                     i < FG_SAMPLED + FG_STORED ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE :
                                                                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    sets.bindingCount = FG_SAMPLED + FG_STORED + FG_BUFFERS;
    sets.pBindings = bindings;
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &device->set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    if (vk->CreateSampler( info->device, &sampler, NULL, &device->sampler ) ||
        vk->CreateSampler( info->device, &border, NULL, &device->border ) ||
        vk->CreateSampler( info->device, &exact, NULL, &device->exact ) ||
        vk->CreateDescriptorSetLayout( info->device, &sets, NULL, &device->set_layout ) ||
        vk->CreatePipelineLayout( info->device, &layout, NULL, &device->layout ))
    {
        trace( "[FRAMEGEN] off for this device: it could not set up its shaders' layout" );
        wine_nx_framegen_device_destroy( device );
        return NULL;
    }
    return device;
}

void wine_nx_framegen_device_destroy( struct wine_nx_framegen_device *device )
{
    const struct funcs *vk;
    struct wine_nx_framegen *fg;
    unsigned int i;

    if (!device || wine_nx_framegen_stopped()) return;
    vk = &device->vk;
    /* A program that destroys its device before its swapchains: they are not
     * its device's any more, and the pacing thread has to go. */
    for (;;)
    {
        pthread_mutex_lock( &live_lock );
        for (fg = live; fg && fg->device != device; fg = fg->next) {}
        pthread_mutex_unlock( &live_lock );
        if (!fg) break;
        wine_nx_framegen_destroy( fg );
        if (wine_nx_framegen_stopped()) return;
    }
    for (i = 0; i < PASSES; i++) vk->DestroyPipeline( device->info.device, device->pipelines[i], NULL );
    vk->DestroyPipelineLayout( device->info.device, device->layout, NULL );
    vk->DestroyDescriptorSetLayout( device->info.device, device->set_layout, NULL );
    vk->DestroySampler( device->info.device, device->sampler, NULL );
    vk->DestroySampler( device->info.device, device->border, NULL );
    vk->DestroySampler( device->info.device, device->exact, NULL );
    pthread_mutex_destroy( &device->lock );
    free( device );
}

void wine_nx_framegen_device_lock( struct wine_nx_framegen_device *device )
{
    pthread_mutex_lock( &device->lock );
}

void wine_nx_framegen_device_unlock( struct wine_nx_framegen_device *device )
{
    pthread_mutex_unlock( &device->lock );
}

/* ------------------------------------------------------------------------- */
/* What a swapchain is made of */

static uint32_t memory_type( const struct wine_nx_framegen_device *device, uint32_t types, VkMemoryPropertyFlags wanted )
{
    uint32_t i;

    for (i = 0; i < device->memory.memoryTypeCount; i++)
        if ((types & (1u << i)) && (device->memory.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    return ~0u;
}

/* A picture that is to have a place in arena; own: frame generation's own. */
static VkResult image_make( struct wine_nx_framegen *fg, struct arena *arena, struct image *image, VkFormat format,
                            VkFormat view, uint32_t width, uint32_t height, VkImageUsageFlags usage,
                            VkImageCreateFlags flags, int own )
{
    const struct funcs *vk = &fg->device->vk;
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkMemoryRequirements need;
    VkResult res;

    info.flags = flags;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent.width = width;
    info.extent.height = height;
    info.extent.depth = 1;
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (arena->count == sizeof(arena->placed) / sizeof(arena->placed[0])) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if ((res = vk->CreateImage( fg->device->info.device, &info, NULL, &image->image ))) return res;
    vk->GetImageMemoryRequirements( fg->device->info.device, image->image, &need );
    if (!arena->count) arena->types = ~0u;
    arena->types &= need.memoryTypeBits;
    arena->size = (arena->size + need.alignment - 1) / need.alignment * need.alignment;
    arena->placed[arena->count].image = image;
    arena->placed[arena->count].view = view;
    arena->placed[arena->count].at = arena->size;
    arena->placed[arena->count].own = own;
    arena->count++;
    arena->size += need.size;
    return VK_SUCCESS;
}

/* One written by one pass and read by others. */
static VkResult own_make( struct wine_nx_framegen *fg, struct arena *arena, struct image *image, VkFormat format,
                          uint32_t width, uint32_t height )
{
    return image_make( fg, arena, image, format, format, width, height,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, 1 );
}

static VkResult view_make( struct wine_nx_framegen *fg, VkImage image, VkFormat format, VkImageUsageFlags usage,
                           VkImageView *view )
{
    VkImageViewUsageCreateInfo limited = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };

    /* A view of another format is made for what that format can do. */
    limited.usage = usage;
    if (usage) info.pNext = &limited;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    info.subresourceRange.levelCount = info.subresourceRange.layerCount = 1;
    return fg->device->vk.CreateImageView( fg->device->info.device, &info, NULL, view );
}

/* The memory for the pictures placed in arena, and their views. */
static VkResult arena_fill( struct wine_nx_framegen *fg, struct arena *arena )
{
    const struct funcs *vk = &fg->device->vk;
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkResult res;
    unsigned int i;

    info.allocationSize = arena->size;
    info.memoryTypeIndex = memory_type( fg->device, arena->types, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
    if (info.memoryTypeIndex == ~0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if ((res = vk->AllocateMemory( fg->device->info.device, &info, NULL, &arena->memory ))) return res;
    for (i = 0; i < arena->count; i++)
    {
        struct image *image = arena->placed[i].image;

        if ((res = vk->BindImageMemory( fg->device->info.device, image->image, arena->memory, arena->placed[i].at )) ||
            (res = view_make( fg, image->image, arena->placed[i].view, 0, &image->view )))
            return res;
    }
    return VK_SUCCESS;
}

static void arena_free( struct wine_nx_framegen *fg, struct arena *arena )
{
    const struct funcs *vk = &fg->device->vk;
    VkDevice device = fg->device->info.device;
    unsigned int i;

    for (i = 0; i < arena->count; i++)
    {
        vk->DestroyImageView( device, arena->placed[i].image->view, NULL );
        vk->DestroyImage( device, arena->placed[i].image->image, NULL );
    }
    vk->FreeMemory( device, arena->memory, NULL );
}

static VkFormat plain_format( VkFormat format )
{
    return format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM :
           format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM :
           VK_FORMAT_UNDEFINED;
}

static VkFormat light_format( VkFormat format )
{
    return plain_format( format ) == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_B8G8R8A8_SRGB;
}

static VkResult make_images( struct wine_nx_framegen *fg )
{
    const struct wine_nx_framegen_info *info = &fg->info;
    const VkFormat half = VK_FORMAT_R16G16B16A16_SFLOAT, byte = VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t width = info->extent.width, height = info->extent.height, w, h, across, down;
    unsigned int i, l, d, k;
    VkResult res;

    fg->scale_down = width / FG_FINEST > 2.0f ? width / FG_FINEST : 2.0f;
    w = (uint32_t)ceilf( width / fg->scale_down );
    h = (uint32_t)ceilf( height / fg->scale_down );
    for (l = 1; l <= FG_LEVELS; l++, w = (w + 1) / 2, h = (h + 1) / 2)
    {
        fg->size[l][0] = w;
        fg->size[l][1] = h;
        fg->cells[l][0] = (w + 3) / 4;
        fg->cells[l][1] = (h + 3) / 4;
    }
    w = fg->size[1][0];
    h = fg->size[1][1];
    across = (w + 1) / 2;
    down = (h + 1) / 2;
    fg->field[0] = 1.0f / (2 * across * fg->scale_down);
    fg->field[1] = 1.0f / (2 * down * fg->scale_down);

    for (i = 0; i < fg->slot_count; i++)
    {
        struct slot *slot = &fg->slots[i];

        if (fg->from_outside)
        {
            slot->picture.image = info->pictures[i];
            res = view_make( fg, slot->picture.image, plain_format( info->format ), 0, &slot->picture.view );
        }
        else res = image_make( fg, &slot->arena, &slot->picture, info->format, plain_format( info->format ), width, height,
                               info->usage | VK_IMAGE_USAGE_SAMPLED_BIT,
                               info->flags | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, 0 );
        if (res ||
            (res = own_make( fg, &slot->arena, &slot->level[0], byte, w, h )) ||
            (res = own_make( fg, &slot->arena, &slot->level[1], byte, across, down )) ||
            (res = own_make( fg, &slot->arena, &slot->field[0], half, across, down )) ||
            (res = own_make( fg, &slot->arena, &slot->field[1], half, across, down )) ||
            (res = own_make( fg, &slot->arena, &slot->near, VK_FORMAT_R32_SFLOAT, across, down )) ||
            (res = own_make( fg, &slot->arena, &slot->overlay, byte, w, h )) ||
            (res = own_make( fg, &slot->arena, &slot->crowd, byte, (width + 7) / 8, (height + 7) / 8 )))
            return res;
        if ((res = arena_fill( fg, &slot->arena ))) return res;
        if (info->scale_linear && !fg->same_size &&
            (res = view_make( fg, slot->picture.image, light_format( info->format ), VK_IMAGE_USAGE_SAMPLED_BIT,
                              &slot->linear )))
            return res;
    }

    if ((res = own_make( fg, &fg->arena, &fg->state, half, w, h )) ||
        (res = own_make( fg, &fg->arena, &fg->marks[0], byte, w, h )) ||
        (res = own_make( fg, &fg->arena, &fg->marks[1], byte, w, h )) ||
        (res = own_make( fg, &fg->arena, &fg->motion, half, across, down )) ||
        (res = own_make( fg, &fg->arena, &fg->shares, byte, across, down )) ||
        (res = own_make( fg, &fg->arena, &fg->streak, half, across, down )) ||
        (res = own_make( fg, &fg->arena, &fg->reach, half, across, down )))
        return res;
    for (l = 1; l <= FG_LEVELS; l++)
        for (k = 0; k < 2; k++)
        {
            if ((l > 2 && (res = own_make( fg, &fg->arena, &fg->feature[k][l], byte, fg->size[l][0], fg->size[l][1] ))) ||
                (res = own_make( fg, &fg->arena, &fg->patch[l][k], half, fg->cells[l][0], fg->cells[l][1] )))
                return res;
            for (d = 0; d < 2; d++)
                if ((res = own_make( fg, &fg->arena, &fg->grow[l][d][k], half, fg->cells[l][0], fg->cells[l][1] )))
                    return res;
        }
    /* A made frame on its way to the scaler; and at the screen's size only
     * when it is measured for the log. It is read as light through a view of
     * a format no picture can be written in. */
    if ((res = image_make( fg, &fg->arena, &fg->made, byte, byte, width, height,
                           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                           VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, 1 )))
        return res;
    if (!fg->same_size && info->scale_size[1] &&
        (res = own_make( fg, &fg->arena, &fg->between, byte, info->screen.width, info->screen.height )))
        return res;
    if (!fg->same_size &&
        (res = image_make( fg, &fg->arena, &fg->blurred, byte, byte, width, height,
                           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                           VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, 1 )))
        return res;
    if ((res = arena_fill( fg, &fg->arena ))) return res;
    if (info->scale_linear && !fg->same_size &&
        ((res = view_make( fg, fg->made.image, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_USAGE_SAMPLED_BIT, &fg->made_linear )) ||
         (res = view_make( fg, fg->blurred.image, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_USAGE_SAMPLED_BIT, &fg->blurred_linear ))))
        return res;
    return VK_SUCCESS;
}

/* The scaler: win32u's shaders, between the picture and the screen's image. */
static VkResult make_scaler( struct wine_nx_framegen *fg )
{
    const struct funcs *vk = &fg->device->vk;
    const struct wine_nx_framegen_info *info = &fg->info;
    VkDevice device = fg->device->info.device;
    VkDescriptorSetLayoutCreateInfo sets = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkComputePipelineCreateInfo pipeline = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    VkSamplerCreateInfo sampler = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkShaderModuleCreateInfo code = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                 info->scale_lines ? info->scale_lines + sizeof(struct scanlines) : info->scale_push_size };
    VkDescriptorSetLayoutBinding bindings[4];
    VkShaderModule module;
    unsigned int i;
    VkResult res;

    if (fg->same_size) return VK_SUCCESS;
    sampler.magFilter = sampler.minFilter = info->scale_nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = info->scale_border[0] ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = info->scale_border[1] ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    memset( bindings, 0, sizeof(bindings) );
    for (i = 0; i < 4; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorType = i % 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    sets.bindingCount = info->scale_size[1] ? 4 : 2;
    sets.pBindings = bindings;
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &fg->scale_set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    if ((res = vk->CreateSampler( device, &sampler, NULL, &fg->scale_sampler )) ||
        (res = vk->CreateDescriptorSetLayout( device, &sets, NULL, &fg->scale_set_layout )) ||
        (res = vk->CreatePipelineLayout( device, &layout, NULL, &fg->scale_layout )))
        return res;
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.pName = "main";
    pipeline.layout = fg->scale_layout;
    pipeline.basePipelineIndex = -1;
    for (i = 0; i < 2 && info->scale_size[i]; i++)
    {
        code.codeSize = info->scale_size[i];
        code.pCode = info->scale_code[i];
        if ((res = vk->CreateShaderModule( device, &code, NULL, &module ))) return res;
        pipeline.stage.module = module;
        res = vk->CreateComputePipelines( device, VK_NULL_HANDLE, 1, &pipeline, NULL, &fg->scale[i] );
        vk->DestroyShaderModule( device, module, NULL );
        if (res) return res;
    }
    return VK_SUCCESS;
}

static VkResult make_sets( struct wine_nx_framegen *fg )
{
    const struct funcs *vk = &fg->device->vk;
    VkDevice device = fg->device->info.device;
    const uint32_t count = fg->slot_count * FG_WORK_SETS + FG_JOBS * FG_JOB_SETS;
    VkDescriptorPoolSize sizes[3] =
    {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * FG_SAMPLED + FG_JOBS * 2 },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count * FG_STORED + FG_JOBS * 2 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, count * FG_BUFFERS },
    };
    VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    VkDescriptorSetAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    unsigned int i, k;
    VkResult res;

    pool.maxSets = count + FG_JOBS;
    pool.poolSizeCount = 3;
    pool.pPoolSizes = sizes;
    if ((res = vk->CreateDescriptorPool( device, &pool, NULL, &fg->set_pool ))) return res;
    info.descriptorPool = fg->set_pool;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &fg->device->set_layout;
    for (i = 0; i < fg->slot_count; i++)
        for (k = 0; k < FG_WORK_SETS; k++)
            if ((res = vk->AllocateDescriptorSets( device, &info, &fg->slots[i].sets[k].set ))) return res;
    for (i = 0; i < FG_JOBS; i++)
        for (k = 0; k < FG_JOB_SETS; k++)
            if ((res = vk->AllocateDescriptorSets( device, &info, &fg->jobs[i].sets[k].set ))) return res;
    if (fg->same_size) return VK_SUCCESS;
    info.pSetLayouts = &fg->scale_set_layout;
    for (i = 0; i < FG_JOBS; i++)
        if ((res = vk->AllocateDescriptorSets( device, &info, &fg->jobs[i].scale ))) return res;
    return VK_SUCCESS;
}

/* A level's patches of either colour, at most. */
static uint32_t half_of( const struct wine_nx_framegen *fg, unsigned int l )
{
    return (fg->cells[l][0] * fg->cells[l][1] + 1) / 2;
}

/* A buffer the processor sees too, cleared. */
static VkResult make_mapped( struct wine_nx_framegen *fg, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer,
                             VkDeviceMemory *memory, void **mapped )
{
    const struct funcs *vk = &fg->device->vk;
    VkDevice device = fg->device->info.device;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements need;
    VkResult res;

    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if ((res = vk->CreateBuffer( device, &info, NULL, buffer ))) return res;
    vk->GetBufferMemoryRequirements( device, *buffer, &need );
    allocate.allocationSize = need.size;
    allocate.memoryTypeIndex = memory_type( fg->device, need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
    if (allocate.memoryTypeIndex == ~0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if ((res = vk->AllocateMemory( device, &allocate, NULL, memory )) ||
        (res = vk->BindBufferMemory( device, *buffer, *memory, 0 )) ||
        (res = vk->MapMemory( device, *memory, 0, VK_WHOLE_SIZE, 0, mapped )))
        return res;
    memset( *mapped, 0, size );
    return VK_SUCCESS;
}

/* Where the shaders count, a place for each slot, then one for each job, and
 * after those the list of the patches that wait, of the finest level's size,
 * and the camera's motion; and the counter's label, whose size is right for a screen of 720 lines and
 * goes with the screen's. */
static VkResult make_buffers( struct wine_nx_framegen *fg )
{
    const uint32_t lines = fg->info.screen.height;
    void *mapped;
    VkResult res;

    /* 256 bytes: the most Vulkan lets a device want its buffers' places apart. */
    fg->camera_at = (FG_LIST_AT + 4 * sizeof(uint32_t) * half_of( fg, 1 ) + 255) & ~(VkDeviceSize)255;
    if ((res = make_mapped( fg, fg->camera_at + sizeof(struct camera), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                            &fg->counts, &fg->counts_memory, &mapped )))
        return res;
    fg->counts_mapped = mapped;
    fg->camera = (const volatile struct camera *)(fg->counts_mapped + fg->camera_at);
    if ((res = make_mapped( fg, 4 * FRAMEGEN_TEXT_W * FRAMEGEN_TEXT_H, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &fg->note,
                            &fg->note_memory, &mapped )))
        return res;
    fg->note_mapped = mapped;
    fg->label_width = WINE_NX_FPS_W * lines / 720;
    fg->label_height = WINE_NX_FPS_H * lines / 720;
    if (!fg->info.counter || !fg->label_height || 2 * fg->label_width > fg->info.screen.width) return VK_SUCCESS;
    if ((res = make_mapped( fg, 4 * fg->label_width * fg->label_height, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &fg->label,
                            &fg->label_memory, &mapped )))
        return res;
    fg->label_mapped = mapped;
    return VK_SUCCESS;
}

static VkImageMemoryBarrier image_barrier( VkImage image, VkImageLayout from, VkAccessFlags from_access, VkImageLayout to,
                                           VkAccessFlags to_access )
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };

    barrier.srcAccessMask = from_access;
    barrier.dstAccessMask = to_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount = 1;
    return barrier;
}

/* What the passes before have written, the ones after read. */
static void pass_barrier( struct wine_nx_framegen *fg, VkCommandBuffer cmd )
{
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER };

    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    fg->device->vk.CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                                       1, &barrier, 0, NULL, 0, NULL );
}

static VkResult begin( struct wine_nx_framegen *fg, VkCommandBuffer cmd, VkCommandBufferUsageFlags usage )
{
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };

    info.flags = usage;
    return fg->device->vk.BeginCommandBuffer( cmd, &info );
}

static VkResult submit( struct wine_nx_framegen *fg, VkCommandBuffer cmd, VkSemaphore wait, VkSemaphore signal,
                        VkFence fence )
{
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkResult res;

    info.waitSemaphoreCount = wait != VK_NULL_HANDLE;
    info.pWaitSemaphores = &wait;
    info.pWaitDstStageMask = &stage;
    info.commandBufferCount = cmd != NULL;
    info.pCommandBuffers = &cmd;
    info.signalSemaphoreCount = signal != VK_NULL_HANDLE;
    info.pSignalSemaphores = &signal;
    own_work++;
    res = fg->device->vk.QueueSubmit( fg->device->info.queue, 1, &info, fence );
    own_work--;
    return res;
}

/* The command buffers, fences and semaphores; frame generation's own pictures
 * into their layout, empty; and the program's back into the one it left them
 * in, for when it gets them again. Pictures from outside go into the general
 * layout here, before anything is in them, and stay there. */
static VkResult make_commands( struct wine_nx_framegen *fg )
{
    const struct funcs *vk = &fg->device->vk;
    VkDevice device = fg->device->info.device;
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkFenceCreateInfo fence = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkSemaphoreCreateInfo semaphore = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkQueryPoolCreateInfo queries = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    VkImageSubresourceRange whole = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkMemoryBarrier cleared = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    VkClearColorValue nothing;
    VkImageMemoryBarrier barrier;
    VkCommandBuffer cmd;
    unsigned int i, k;
    VkResult res;

    memset( &nothing, 0, sizeof(nothing) );
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = fg->device->info.family;
    if ((res = vk->CreateCommandPool( device, &pool, NULL, &fg->work_pool )) ||
        (res = vk->CreateCommandPool( device, &pool, NULL, &fg->job_pool )))
        return res;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    info.commandPool = fg->work_pool;
    for (i = 0; i < fg->slot_count; i++)
    {
        struct slot *slot = &fg->slots[i];

        if ((res = vk->AllocateCommandBuffers( device, &info, &slot->work )) ||
            (res = vk->AllocateCommandBuffers( device, &info, &slot->restore )) ||
            (res = vk->CreateFence( device, &fence, NULL, &slot->fence )) ||
            (res = begin( fg, slot->restore, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT )))
            return res;
        barrier = image_barrier( slot->picture.image, VK_IMAGE_LAYOUT_GENERAL, 0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0 );
        vk->CmdPipelineBarrier( slot->restore, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                                0, NULL, 0, NULL, 1, &barrier );
        if ((res = vk->EndCommandBuffer( slot->restore ))) return res;
    }
    info.commandPool = fg->job_pool;
    for (i = 0; i < FG_JOBS; i++)
        if ((res = vk->AllocateCommandBuffers( device, &info, &fg->jobs[i].cmd )) ||
            (res = vk->CreateFence( device, &fence, NULL, &fg->jobs[i].fence )) ||
            (res = vk->CreateFence( device, &fence, NULL, &fg->jobs[i].free )) ||
            (res = vk->CreateFence( device, &fence, NULL, &fg->jobs[i].drawn )) ||
            (res = vk->CreateSemaphore( device, &semaphore, NULL, &fg->jobs[i].acquired )))
            return res;
    for (i = 0; i < fg->screen_count; i++)
        if ((res = vk->CreateSemaphore( device, &semaphore, NULL, &fg->screen_done[i] ))) return res;
    if (fg->device->tick)
    {
        queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queries.queryCount = FG_STAMPS * (FG_IMAGES + FG_JOBS);
        if ((res = vk->CreateQueryPool( device, &queries, NULL, &fg->queries ))) return res;
    }

    cmd = fg->jobs[0].cmd;
    if ((res = begin( fg, cmd, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT ))) return res;
    for (i = 0; fg->from_outside && i < fg->slot_count; i++)
    {
        barrier = image_barrier( fg->slots[i].picture.image, VK_IMAGE_LAYOUT_UNDEFINED, 0, VK_IMAGE_LAYOUT_GENERAL, 0 );
        vk->CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                                0, NULL, 0, NULL, 1, &barrier );
    }
    for (i = 0; i <= fg->slot_count; i++)
    {
        struct arena *arena = i < fg->slot_count ? &fg->slots[i].arena : &fg->arena;

        for (k = 0; k < arena->count; k++)
        {
            if (!arena->placed[k].own) continue;
            barrier = image_barrier( arena->placed[k].image->image, VK_IMAGE_LAYOUT_UNDEFINED, 0, VK_IMAGE_LAYOUT_GENERAL,
                                     VK_ACCESS_TRANSFER_WRITE_BIT );
            vk->CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                    0, NULL, 0, NULL, 1, &barrier );
            vk->CmdClearColorImage( cmd, arena->placed[k].image->image, VK_IMAGE_LAYOUT_GENERAL, &nothing, 1, &whole );
        }
    }
    cleared.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    cleared.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vk->CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                            1, &cleared, 0, NULL, 0, NULL );
    if ((res = vk->EndCommandBuffer( cmd ))) return res;
    pthread_mutex_lock( &fg->device->lock );
    res = submit( fg, cmd, VK_NULL_HANDLE, VK_NULL_HANDLE, fg->jobs[0].fence );
    pthread_mutex_unlock( &fg->device->lock );
    if (res) return res;
    if ((res = vk->WaitForFences( device, 1, &fg->jobs[0].fence, VK_TRUE, 5000000000ull ))) return res;
    return vk->ResetFences( device, 1, &fg->jobs[0].fence );
}

/* ------------------------------------------------------------------------- */
/* The passes */

/* A pass over width x height of what it writes (or counts), at rest. */
struct pass
{
    unsigned int which;
    VkImageView sampled[FG_SAMPLED], stored[FG_STORED];
    unsigned int border, exact; /* the bindings, as bits, that have nothing beyond the edges; and whose texels are not mixed */
    int counts, list, camera;   /* the place it counts in, plus one; and whether it has to do with the patches that wait, */
                                /* and with the camera's motion */
    uint32_t width, height;
    const void *push;
    uint32_t push_size;
};

static void run( struct wine_nx_framegen *fg, VkCommandBuffer cmd, struct bound *bound, const struct pass *pass )
{
    const struct funcs *vk = &fg->device->vk;
    VkWriteDescriptorSet writes[FG_SAMPLED + FG_STORED + FG_BUFFERS];
    VkDescriptorImageInfo images[FG_SAMPLED + FG_STORED];
    VkDescriptorBufferInfo counts, list, camera;
    unsigned int i, count = 0;

    memset( writes, 0, sizeof(writes) );
    for (i = 0; i < FG_SAMPLED + FG_STORED; i++)
    {
        const int sampled = i < FG_SAMPLED;
        VkImageView view = sampled ? pass->sampled[i] : pass->stored[i - FG_SAMPLED];
        VkImageView *had = sampled ? &bound->sampled[i] : &bound->stored[i - FG_SAMPLED];

        if (!view || view == *had) continue;
        *had = view;
        images[i].sampler = !sampled ? VK_NULL_HANDLE : pass->exact >> i & 1 ? fg->device->exact :
                            pass->border >> i & 1 ? fg->device->border : fg->device->sampler;
        images[i].imageView = view;
        images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        writes[count].dstBinding = i;
        writes[count].descriptorType = sampled ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[count++].pImageInfo = &images[i];
    }
    if (pass->counts && bound->counts != pass->counts)
    {
        bound->counts = pass->counts;
        counts.buffer = fg->counts;
        counts.offset = (VkDeviceSize)(pass->counts - 1) * FG_COUNTS;
        counts.range = sizeof(struct counts);
        writes[count].dstBinding = FG_SAMPLED + FG_STORED;
        writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[count++].pBufferInfo = &counts;
    }
    if (pass->list && !bound->list)
    {
        bound->list = 1;
        list.buffer = fg->counts;
        list.offset = FG_LIST_AT;
        list.range = VK_WHOLE_SIZE;
        writes[count].dstBinding = FG_SAMPLED + FG_STORED + 1;
        writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[count++].pBufferInfo = &list;
    }
    if (pass->camera && !bound->camera)
    {
        bound->camera = 1;
        camera.buffer = fg->counts;
        camera.offset = fg->camera_at;
        camera.range = sizeof(struct camera);
        writes[count].dstBinding = FG_SAMPLED + FG_STORED + 2;
        writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[count++].pBufferInfo = &camera;
    }
    for (i = 0; i < count; i++)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = bound->set;
        writes[i].descriptorCount = 1;
    }
    if (count) vk->UpdateDescriptorSets( fg->device->info.device, count, writes, 0, NULL );
    vk->CmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fg->device->pipelines[pass->which] );
    vk->CmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fg->device->layout, 0, 1, &bound->set, 0, NULL );
    vk->CmdPushConstants( cmd, fg->device->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pass->push_size, pass->push );
    vk->CmdDispatch( cmd, (pass->width + 7) / 8, (pass->height + passes[pass->which].rows - 1) / passes[pass->which].rows, 1 );
}

#define PUSH(p) .push = &(p), .push_size = sizeof(p)

/* A level of the search, of the picture in slot, which was looked at now or the time before. */
static VkImageView level_view( struct wine_nx_framegen *fg, struct slot *slot, unsigned int now, unsigned int l )
{
    return l <= 2 ? slot->level[l - 1].view : fg->feature[now][l].view;
}

/* The GPU's clock once it is through with what comes before: at first, */
static void stamp_first( struct wine_nx_framegen *fg, VkCommandBuffer cmd, uint32_t query, unsigned int parts )
{
    if (!fg->queries) return;
    fg->device->vk.CmdResetQueryPool( cmd, fg->queries, query, parts + 1 );
    fg->device->vk.CmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, fg->queries, query );
}

/* and after a part. */
static void stamp( struct wine_nx_framegen *fg, VkCommandBuffer cmd, uint32_t query, unsigned int part )
{
    if (fg->queries) fg->device->vk.CmdWriteTimestamp( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, fg->queries, query + 1 + part );
}

/* The one stamp of a frame that is not looked at: that the GPU is done with it. */
static void stamp_last( struct wine_nx_framegen *fg, VkCommandBuffer cmd, uint32_t query )
{
    if (fg->queries) fg->device->vk.CmdResetQueryPool( cmd, fg->queries, query + PARTS, 1 );
    stamp( fg, cmd, query, PARTS - 1 );
}

/* When the GPU was done with so many parts, in ms of its own clock; 0 when it did not say. */
static double stamps_end( struct wine_nx_framegen *fg, uint32_t query, unsigned int parts )
{
    uint64_t time;

    if (!fg->queries || fg->device->vk.GetQueryPoolResults( fg->device->info.device, fg->queries, query + parts, 1,
                                                            sizeof(time), &time, sizeof(time), VK_QUERY_RESULT_64_BIT ))
        return 0.0;
    return time * fg->device->tick;
}

/* The ms each of them took, added to sums; 0 when the GPU did not say. */
static int stamps_read( struct wine_nx_framegen *fg, uint32_t query, unsigned int parts, double *sums )
{
    uint64_t times[FG_STAMPS];
    unsigned int i;

    if (!fg->queries || fg->device->vk.GetQueryPoolResults( fg->device->info.device, fg->queries, query, parts + 1,
                                                            sizeof(times), times, sizeof(times[0]), VK_QUERY_RESULT_64_BIT ))
        return 0;
    for (i = 0; i < parts; i++) if (times[i + 1] < times[i]) return 0;
    for (i = 0; i < parts; i++) sums[i] += (times[i + 1] - times[i]) * fg->device->tick;
    return times[parts] > times[0];
}

/* What the frame in slot shows, for the ones to come: what keeps its place on
 * the screen, and the levels the search goes through. */
static struct bound *record_features( struct wine_nx_framegen *fg, struct slot *slot, struct bound *set, uint32_t query )
{
    const uint32_t width = fg->info.extent.width, height = fg->info.extent.height, *one = fg->size[1];
    const unsigned int now = fg->seen & 1;
    const float rate = 1.0f / (fg->seen + 1);
    struct { float size[2], frame[2], scale, rate; } marks =
        { { one[0], one[1] }, { width, height }, fg->scale_down, rate > 1.0f / 16 ? rate : 1.0f / 16 };
    struct { float size[2], enough; } overlay = { { one[0], one[1] }, fg->seen >= FG_KNOWN };
    struct { float size[2], frame[2]; } crowd = { { (width + 7) / 8, (height + 7) / 8 }, { width, height } };
    struct { float size[2]; } finest = { { one[0], one[1] } };
    struct { float size[2], from[2]; } level;
    struct pass pass;
    unsigned int l;

    pass = (struct pass){ .which = PASS_MARKS, .sampled = { slot->picture.view },
                          .stored = { fg->state.view, fg->marks[now].view }, .width = one[0], .height = one[1], PUSH(marks) };
    run( fg, slot->work, set++, &pass );
    pass_barrier( fg, slot->work );
    stamp( fg, slot->work, query, PART_MARKS );
    pass = (struct pass){ .which = PASS_OVERLAY, .sampled = { fg->marks[now].view, fg->marks[!now].view },
                          .stored = { slot->overlay.view }, .width = one[0], .height = one[1], PUSH(overlay) };
    run( fg, slot->work, set++, &pass );
    pass_barrier( fg, slot->work );
    stamp( fg, slot->work, query, PART_OVERLAY );
    pass = (struct pass){ .which = PASS_CROWD, .sampled = { slot->overlay.view }, .stored = { slot->crowd.view },
                          .width = (width + 7) / 8, .height = (height + 7) / 8, PUSH(crowd) };
    run( fg, slot->work, set++, &pass );
    pass = (struct pass){ .which = PASS_FEATURE1, .sampled = { fg->marks[now].view, slot->overlay.view },
                          .stored = { slot->level[0].view }, .width = one[0], .height = one[1], PUSH(finest) };
    run( fg, slot->work, set++, &pass );
    pass_barrier( fg, slot->work );
    stamp( fg, slot->work, query, PART_FINEST );
    for (l = 2; l <= FG_LEVELS; l++)
    {
        level.size[0] = fg->size[l][0];
        level.size[1] = fg->size[l][1];
        level.from[0] = fg->size[l - 1][0];
        level.from[1] = fg->size[l - 1][1];
        pass = (struct pass){ .which = PASS_FEATURE, .border = 1,
                              .sampled = { level_view( fg, slot, now, l - 1 ) }, .stored = { level_view( fg, slot, now, l ) },
                              .width = fg->size[l][0], .height = fg->size[l][1], PUSH(level) };
        run( fg, slot->work, set++, &pass );
        pass_barrier( fg, slot->work );
    }
    stamp( fg, slot->work, query, PART_LEVELS );
    return set;
}

/* How near the things in the frame in slot are, out of the depth buffer it was
 * drawn with, or out of the frame itself (gl_depth.h). The buffer stays in the
 * layout the program has it in, which the driver makes nothing of. */
static struct bound *record_nearness( struct wine_nx_framegen *fg, struct slot *slot,
                                      const struct wine_nx_framegen_depth *depth, struct bound *set )
{
    const uint32_t across = (fg->size[1][0] + 1) / 2, down = (fg->size[1][1] + 1) / 2;
    VkMemoryBarrier drawn = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    struct { float from[2], step[2], inside, turned, values, far_plane; } push =
        { { depth->from[0], depth->from[1] }, { depth->size[0] * 2.0f * fg->scale_down / fg->info.extent.width,
                                                depth->size[1] * 2.0f * fg->scale_down / fg->info.extent.height },
          depth->inside, depth->turned, depth->values, depth->far_plane };
    struct pass pass = { .which = PASS_NEARNESS, .sampled = { depth->view }, .stored = { slot->near.view }, .exact = !depth->inside,
                         .width = across, .height = down, PUSH(push) };

    drawn.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    drawn.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    if (depth->image) fg->device->vk.CmdPipelineBarrier( slot->work, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                       0, 1, &drawn, 0, NULL, 0, NULL );
    set->sampled[0] = VK_NULL_HANDLE;       /* another buffer's view may have the same name */
    run( fg, slot->work, set++, &pass );
    return set;
}

/* How the picture in slot came of the one in before, and the other way: from
 * the coarsest level to the finest, patches of it, then a field. */
static void record_motion( struct wine_nx_framegen *fg, struct slot *slot, struct slot *before, const struct timing *timing,
                           struct bound *set, uint32_t query )
{
    const float width = fg->info.extent.width, height = fg->info.extent.height;
    const unsigned int now = fg->seen & 1;
    struct { float texel[2], pixel[2], frame[2], cells[2], field[2], coarse[2], scale, above, history, way, turn, pace; } patch;
    struct { int32_t size[2]; float scale; } whole;
    struct { float cells[2], scale; uint32_t which, from[2]; } slope;
    struct { float texel[2], pixel[2], cell[2], beside[2], scale; uint32_t which, from; } chess;
    struct { float size[2], cells[2], field[2], scale, history, way, camera; } dense;
    struct { float cells[2], frame[2], scale, again; } camera =
        { { fg->cells[1][0], fg->cells[1][1] }, { width, height }, fg->scale_down, timing->history };
    struct { float cells[2], field[2], scale, history; } judge;
    /* Known once things went as far as in one patch of sixteen by a pixel. */
    struct { float enough, lean; } time = { fg->cells[1][0] * fg->cells[1][1] / 16, timing->lean };
    const int counts = (int)(slot - fg->slots) + 1;
    VkImageView level[2];           /* of the one before, and of this one */
    unsigned int l, d, i;
    struct pass pass;

    memset( &patch, 0, sizeof(patch) );
    patch.frame[0] = width;
    patch.frame[1] = height;
    patch.field[0] = judge.field[0] = dense.field[0] = fg->field[0];
    patch.field[1] = judge.field[1] = dense.field[1] = fg->field[1];
    patch.history = judge.history = dense.history = timing->history;
    patch.pace = timing->pace;
    patch.turn = fg->seen % 1024;
    for (l = FG_LEVELS; l; l--)
    {
        const float scale = fg->scale_down * (1 << (l - 1));
        const uint32_t *size = fg->size[l], *cells = fg->cells[l];
        const uint32_t half = half_of( fg, l );
        const int top = l == FG_LEVELS;

        level[0] = level_view( fg, before, !now, l );
        level[1] = level_view( fg, slot, now, l );
        /* what one of the level's, and one of the frame's, is of its width and height */
        patch.texel[0] = chess.texel[0] = 1.0f / size[0];
        patch.texel[1] = chess.texel[1] = 1.0f / size[1];
        patch.pixel[0] = chess.pixel[0] = 1.0f / (size[0] * scale);
        patch.pixel[1] = chess.pixel[1] = 1.0f / (size[1] * scale);
        patch.cells[0] = slope.cells[0] = cells[0];
        patch.cells[1] = slope.cells[1] = cells[1];
        patch.scale = slope.scale = chess.scale = scale;
        chess.cell[0] = 1.0f / cells[0];
        chess.cell[1] = 1.0f / cells[1];
        patch.above = !top;
        patch.coarse[0] = top ? 1.0f : 1.0f / (fg->cells[l + 1][0] * 8 * scale);
        patch.coarse[1] = top ? 1.0f : 1.0f / (fg->cells[l + 1][1] * 8 * scale);
        if (top)
        {
            whole.size[0] = size[0];
            whole.size[1] = size[1];
            whole.scale = scale;
            pass = (struct pass){ .which = PASS_WHOLE, .sampled = { level[0], level[1] }, .counts = counts,
                                  .width = 1, .height = 1, PUSH(whole) };
            run( fg, slot->work, set++, &pass );
            pass_barrier( fg, slot->work );
        }
        for (d = 0; d < 2; d++)
        {
            patch.way = d ? -1.0f : 1.0f;
            pass = (struct pass){ .which = top ? PASS_FIRST : l == 2 || l == 3 ? PASS_GUESS : PASS_PATCH, .border = 3,
                                  .counts = top ? counts : 0,
                                  .stored = { fg->patch[l][d].view, fg->grow[l][d][0].view },
                                  .sampled = { level[d], level[!d], top ? level[d] : fg->patch[l + 1][d].view,
                                               top ? level[d] : fg->grow[l + 1][d][1].view,
                                               top ? level[d] : fg->patch[l + 1][!d].view, before->field[1].view },
                                  .width = cells[0], .height = cells[1], PUSH(patch) };
            run( fg, slot->work, set++, &pass );
        }
        pass_barrier( fg, slot->work );
        if (l == 1) stamp( fg, slot->work, query, PART_PATCH );
        /* The lists of either way and colour, one after the other; every level's take the places of the one's above. */
        for (d = 0; d < 2; d++)
        {
            slope.which = 4 * (l - 1) + 2 * d;
            slope.from[0] = 2 * d * half;
            slope.from[1] = (2 * d + 1) * half;
            pass = (struct pass){ .which = PASS_SLOPE, .sampled = { fg->patch[l][d].view, fg->grow[l][d][0].view },
                                  .stored = { fg->grow[l][d][1].view }, .counts = counts, .list = 1,
                                  .width = cells[0], .height = cells[1], PUSH(slope) };
            run( fg, slot->work, set++, &pass );
        }
        pass_barrier( fg, slot->work );
        if (l == 1) stamp( fg, slot->work, query, PART_SLOPE );
        /* What is found goes where it was. As many groups as there could be work for: those without any end at once. */
        for (i = 0; i < FG_ROUNDS(l); i++)
        {
            chess.beside[0] = i < 2 ? 2.0f : 1.0f;      /* a knight's move away first, then next to each other */
            chess.beside[1] = i < 2 ? 1.0f : 0.0f;
            for (d = 0; d < 2; d++)
            {
                chess.which = 4 * (l - 1) + 2 * d + (i & 1);
                chess.from = (2 * d + (i & 1)) * half;
                pass = (struct pass){ .which = PASS_CHESS, .border = 3, .exact = 12,
                                      .sampled = { level[d], level[!d], fg->patch[l][d].view, fg->grow[l][d][1].view },
                                      .stored = { fg->patch[l][d].view, fg->grow[l][d][1].view }, .counts = counts, .list = 1,
                                      .width = half, .height = 1, PUSH(chess) };
                run( fg, slot->work, set + d, &pass );
            }
            pass_barrier( fg, slot->work );
        }
        set += 2;
        stamp( fg, slot->work, query, l == 1 ? PART_CHESS : PART_COARSE + FG_LEVELS - l );
    }
    dense.size[0] = fg->size[1][0];
    dense.size[1] = fg->size[1][1];
    judge.cells[0] = dense.cells[0] = fg->cells[1][0];
    judge.cells[1] = dense.cells[1] = fg->cells[1][1];
    judge.scale = dense.scale = fg->scale_down;
    pass = (struct pass){ .which = PASS_JUDGE, .sampled = { fg->patch[1][0].view, before->field[1].view }, .counts = counts,
                          .width = fg->cells[1][0], .height = fg->cells[1][1], PUSH(judge) };
    run( fg, slot->work, set++, &pass );
    dense.camera = before->has_near && slot->has_near;
    if (dense.camera)
    {
        /* at the same time: the one has all of the picture to do, the other so many rounds in one group */
        pass = (struct pass){ .which = PASS_CAMERA, .exact = 3,
                              .sampled = { fg->patch[1][0].view, before->near.view, slot->near.view },
                              .camera = 1, .width = 1, .height = 1, PUSH(camera) };
        run( fg, slot->work, set++, &pass );
    }
    pass_barrier( fg, slot->work );
    stamp( fg, slot->work, query, PART_JUDGE );
    pass = (struct pass){ .which = PASS_PACE, .counts = counts, .width = 1, .height = 1, PUSH(time) };
    run( fg, slot->work, set++, &pass );
    pass_barrier( fg, slot->work );
    stamp( fg, slot->work, query, PART_PACE );
    for (d = 0; d < 2; d++)
    {
        dense.way = d ? -1.0f : 1.0f;
        pass = (struct pass){ .which = PASS_DENSE, .stored = { slot->field[d].view }, .border = 2, .exact = 1 << 6,
                              .sampled = { level[d], level[!d], fg->patch[1][d].view, fg->grow[1][d][1].view,
                                           before->field[1].view, d ? slot->near.view : before->near.view,
                                           d ? before->near.view : slot->near.view },
                              .counts = counts, .camera = 1, .width = (fg->size[1][0] + 1) / 2, .height = (fg->size[1][1] + 1) / 2,
                              PUSH(dense) };
        run( fg, slot->work, set++, &pass );
    }
}

/* What is done on the program's queue once it has drawn the picture in slot. */
static VkResult record_work( struct wine_nx_framegen *fg, struct slot *slot, int features, int motion,
                             const struct timing *timing, const struct wine_nx_framegen_depth *depth )
{
    const struct funcs *vk = &fg->device->vk;
    const uint32_t query = FG_STAMPS * (uint32_t)(slot - fg->slots);
    VkMemoryBarrier after = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    VkImageMemoryBarrier barrier;
    struct counts counts = { 0 };
    struct bound *set = slot->sets;
    unsigned int i;
    VkResult res;

    if ((res = begin( fg, slot->work, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT ))) return res;
    /* The semaphores the program presents with are waited for by every stage.
     * What another driver wrote into a picture from outside is there with its
     * semaphore as well, but this one's caches do not know of it. */
    barrier = image_barrier( slot->picture.image, fg->from_outside ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                             fg->from_outside ? VK_ACCESS_MEMORY_WRITE_BIT : 0, VK_IMAGE_LAYOUT_GENERAL,
                             VK_ACCESS_SHADER_READ_BIT );
    vk->CmdPipelineBarrier( slot->work, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                            0, NULL, 0, NULL, 1, &barrier );
    slot->timed = features;
    if (features)
    {
        stamp_first( fg, slot->work, query, PARTS );
        slot->has_near = depth != NULL;
        /* the state and the marks of the frame before, written on this queue */
        pass_barrier( fg, slot->work );
        /* while the marks are made, which have nothing to do with it */
        if (depth) set = record_nearness( fg, slot, depth, set );
        set = record_features( fg, slot, set, query );
        if (motion)
        {
            counts.pace = timing->pace;
            memcpy( fg->counts_mapped + (slot - fg->slots) * FG_COUNTS, &counts, sizeof(counts) );
            record_motion( fg, slot, &fg->slots[fg->last], timing, set, query );
        }
        else for (i = PART_COARSE; i < PART_FIELDS; i++) stamp( fg, slot->work, query, i );
        /* The program's next frame goes over the depth buffer that was read. */
        after.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
        vk->CmdPipelineBarrier( slot->work, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                (depth && depth->image ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) |
                                VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, NULL, 0, NULL );
        stamp( fg, slot->work, query, PART_FIELDS );
    }
    else stamp_last( fg, slot->work, query );
    return vk->EndCommandBuffer( slot->work );
}

/* ------------------------------------------------------------------------- */
/* The program's calls */

/* Under fg->lock: nothing goes on. The program is told its swapchain is out of
 * date, and makes another. */
static void fail_locked( struct wine_nx_framegen *fg, const char *what, VkResult res )
{
    if (fg->failed) return;
    fg->failed = res;
    /* The screen's own reasons: it was resized, or another took it. */
    if (res != VK_ERROR_OUT_OF_DATE_KHR && res != VK_ERROR_SURFACE_LOST_KHR) fg->device->refused++;
    trace( "[FRAMEGEN] ended for this swapchain: %s answered %d%s", what, (int)res,
           fg->device->refused >= FG_REFUSED ? "; not tried again on this device" : "" );
    pthread_cond_broadcast( &fg->freed );
}

static void fail( struct wine_nx_framegen *fg, const char *what, VkResult res )
{
    pthread_mutex_lock( &fg->lock );
    fail_locked( fg, what, res );
    pthread_mutex_unlock( &fg->lock );
}

/* Whether the program is held to the screen's rate, or half of it. */
static int held_to( const struct wine_nx_framegen *fg )
{
    int mode = __atomic_load_n( &wine_nx_framegen, __ATOMIC_RELAXED );

    /* Nor is there any use in motion looked for in frames that are not shown. */
    return mode == WINE_NX_FRAMEGEN_LOCKED ? 2 : wine_nx_framegen_wanted() || fg->info.vsync ? 1 : 0;
}

/* Whether the program's frames begin as late as they are still in time. */
static int late_as_can_be(void)
{
    return !&wine_nx_low_latency || __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED );
}

/* Under fg->lock: the program's thread goes on at that time, with another
 * frame. Which beginning that is, by the count of them. */
static uint64_t begin_frame( struct wine_nx_framegen *fg, double at )
{
    struct beginning *begun = &fg->begun[fg->begun_count % FG_BEGUN];

    begun->at = at;
    begun->turn = held_to( fg ) ? fg->turns.turn : 0.0;
    begun->moved = fg->turns.moved;
    return fg->begun_count++;
}

/* Under fg->lock: that one, NULL when it is not known. */
static const struct beginning *beginning( const struct wine_nx_framegen *fg, int64_t which )
{
    const int64_t count = (int64_t)fg->begun_count;

    return which >= 0 && which < count && count - which <= FG_BEGUN ? &fg->begun[which % FG_BEGUN] : NULL;
}

/* Under fg->lock: when that was, 0 for one that is not known. */
static double begun_at( const struct wine_nx_framegen *fg, int64_t which )
{
    const struct beginning *begun = beginning( fg, which );

    return begun ? begun->at : 0.0;
}

/* Under fg->lock: the beginning a frame is from that is handed over now. The
 * two are counted side by side, as a driver's thread may hand a frame over
 * before the program has begun the next, or when it is two further. A swap that
 * presents nothing, or a present nobody asked for a turn after, and from then
 * on they are one apart: the beginning would be one that has not been yet, or
 * there are always some after it that are nobody's. framegen_world.h, which
 * looks at the ones beside it too, finds the right one of those that are left. */
static int64_t begun_by( struct wine_nx_framegen *fg, uint64_t number, double now )
{
    const int64_t last = (int64_t)fg->begun_count - 1;
    int64_t own = fg->begun_first + (int64_t)number - 1;

    if (own > last || last - own > FG_BEHIND) own = last;
    while (own >= 0 && last - own < FG_BEHIND && begun_at( fg, own ) > now) own--;
    if (!fg->begun_seen++ || last - own < fg->begun_least) fg->begun_least = (unsigned int)(last - own);
    if (fg->begun_seen == FG_COUNTED)
    {
        if (fg->begun_least > 1) own += fg->begun_least - 1;
        fg->begun_seen = 0;
    }
    fg->begun_first = own - (int64_t)number + 1;
    return own;
}

/* Under fg->lock: a picture's stamp says it was done at that time of the GPU's
 * clock, and it was seen to be at that of the processor's, which is later by
 * what it takes to hear of it, or by more. */
static void clocks_apart( struct wine_nx_framegen *fg, double gpu, double seen )
{
    const double offset = seen - gpu;

    if (!(fg->offsets % FG_OFFSETS))
    {
        fg->offset[1] = fg->offsets ? fg->offset[0] : offset;
        fg->offset[0] = offset;
    }
    else if (offset < fg->offset[0]) fg->offset[0] = offset;
    if (++fg->offsets == 2 * FG_OFFSETS) fg->offsets = FG_OFFSETS;
}

/* Under fg->lock: which of the program's frames the GPU is done with, and since
 * when; in order, so the first that it is not done with ends it. */
static void look_at_gpu( struct wine_nx_framegen *fg )
{
    const struct beginning *begun;
    unsigned int i;
    VkResult res;

    for (i = 0; i < fg->frame_count; i++)
    {
        struct frame *frame = &fg->frames[i];

        if (frame->over) continue;
        if ((res = fg->device->vk.GetFenceStatus( fg->device->info.device, fg->slots[frame->slot].fence )) == VK_NOT_READY) return;
        if (res)
        {
            fail_locked( fg, "a frame's fence", res );
            return;
        }
        frame->over = 1;
        if (!fg->offsets || !(frame->done = stamps_end( fg, FG_STAMPS * frame->slot, PARTS ))) continue;
        frame->done += fg->offset[0] < fg->offset[1] ? fg->offset[0] : fg->offset[1];
        if (frame->done < frame->at || frame->done > wine_nx_framegen_now() + 1.0)
        {
            /* The two clocks are not as far apart as they were: the console was asleep. */
            frame->done = 0.0;
            fg->offsets = 0;
            framegen_turn_unknown( &fg->turns );
            continue;
        }
        framegen_turn_done( &fg->turns, frame->at, frame->done );
        if ((begun = beginning( fg, frame->begun )) && begun->turn)
            framegen_turn_ready( &fg->turns, frame->done - begun->turn, fg->period );
    }
}

/* Under fg->lock: until when the program's next frame has to wait for the GPU,
 * now or earlier when it need not. The program has drawn so many frames. at: the
 * slot of the one the GPU is at, NULL without one. */
static double gpu_turn( struct wine_nx_framegen *fg, double now, int64_t drawn, struct slot **at )
{
    double handed[FG_IMAGES + 1], until;
    unsigned int i, left = 0;

    look_at_gpu( fg );
    *at = NULL;
    for (i = 0; i < fg->frame_count; i++)
    {
        if (fg->frames[i].over) continue;
        if (!left) *at = &fg->slots[fg->frames[i].slot];
        handed[left++] = fg->frames[i].at;
    }
    if (framegen_turn_under_way( &fg->turns, drawn, (int64_t)fg->numbers )) handed[left++] = now;
    until = framegen_turn_gpu( &fg->turns, now, handed, left );
    return left > FG_AHEAD ? now + FG_HOLD : until;
}

/* Under fg->lock, which it lets go of meanwhile: the program's thread waits for
 * its next frame's turn. ahead: nothing else keeps it from getting ahead of the
 * GPU, as DXVK and wined3d do, whose own frame is still to come. */
static void take_turn( struct wine_nx_framegen *fg, int ahead )
{
    const struct funcs *vk = &fg->device->vk;
    const int64_t drawn = (int64_t)fg->begun_count;
    const double asked = wine_nx_framegen_now(), limit = asked + FG_HOLD;
    double now = asked, turn, until, gpu;
    struct slot *slot = NULL;
    uint64_t which;
    int held = 0;

    framegen_turn_asked( &fg->turns, asked );
    turn = framegen_turn_next( &fg->turns, asked, fg->vsync, fg->period, held_to( fg ), late_as_can_be(), fg->making, fg->looks );
    which = begin_frame( fg, turn );
    fg->watching++;
    for (;;)
    {
        until = turn;
        if (ahead && late_as_can_be() && !fg->failed && !fg->halted)
        {
            if ((gpu = gpu_turn( fg, now, drawn, &slot )) > limit) gpu = limit;
            if (gpu > until) until = gpu;
        }
        if (until <= now || wine_nx_framegen_stopped()) break;
        held = until > turn;
        if (held && !slot)
        {
            /* The frame is on its way from a driver's thread. */
            wait_for( &fg->freed, &fg->lock, until - now < 1.0 ? until - now : 1.0 );
        }
        else if (held)
        {
            slot->watched++;
            pthread_mutex_unlock( &fg->lock );
            vk->WaitForFences( fg->device->info.device, 1, &slot->fence, VK_TRUE, (uint64_t)((until - now) * 1000000.0) );
            pthread_mutex_lock( &fg->lock );
            if (!--slot->watched && slot->state == SLOT_FREE) pthread_cond_broadcast( &fg->freed );
        }
        else
        {
            pthread_mutex_unlock( &fg->lock );
            sleep_for( until - now );
            pthread_mutex_lock( &fg->lock );
        }
        now = wine_nx_framegen_now();
    }
    /* When it does go on, which is later than it was let to while its core has
     * something else to do. */
    if (now > turn) fg->begun[which % FG_BEGUN].at = now;
    fg->stats.turns++;
    if (held)
    {
        fg->stats.holds++;
        fg->stats.hold += now - turn;
    }
    framegen_turn_goes( &fg->turns, now, held );
    if (!--fg->watching) pthread_cond_broadcast( &fg->freed );
}

uint32_t wine_nx_framegen_images( const struct wine_nx_framegen *fg, VkImage images[WINE_NX_FRAMEGEN_IMAGES] )
{
    unsigned int i;

    for (i = 0; images && i < fg->slot_count; i++) images[i] = fg->slots[i].picture.image;
    return fg->slot_count;
}

/* Under fg->lock: the slot free the longest, slot_count without one. A program
 * held to the screen's rate waits while enough of its frames do. */
static unsigned int free_slot( struct wine_nx_framegen *fg )
{
    unsigned int i, best = fg->slot_count, waiting = 0;

    if (!fg->making && held_to( fg ))
    {
        for (i = 0; i < fg->frame_count; i++) waiting += fg->frames[i].number > fg->shown;
        if (waiting >= FG_WAITING) return best;
    }
    for (i = 0; i < fg->slot_count; i++)
        if (fg->slots[i].state == SLOT_FREE && !fg->slots[i].watched &&
            (best == fg->slot_count || fg->slots[i].freed < fg->slots[best].freed))
            best = i;
    return best;
}

VkResult wine_nx_framegen_acquire( struct wine_nx_framegen *fg, uint64_t timeout, VkSemaphore semaphore, VkFence fence,
                                   uint32_t *image )
{
    double until = timeout == UINT64_MAX ? 0.0 : wine_nx_framegen_now() + timeout / 1000000.0, left = 100.0;
    unsigned int slot;
    VkCommandBuffer cmd;
    VkResult res;

    if (wine_nx_framegen_stopped()) return VK_ERROR_OUT_OF_DATE_KHR;
    pthread_mutex_lock( &fg->lock );
    for (;;)
    {
        if (fg->failed || fg->halted || wine_nx_framegen_stopped())
        {
            pthread_mutex_unlock( &fg->lock );
            return VK_ERROR_OUT_OF_DATE_KHR;
        }
        if ((slot = free_slot( fg )) < fg->slot_count) break;
        if (timeout != UINT64_MAX && (left = until - wine_nx_framegen_now()) <= 0.0)
        {
            pthread_mutex_unlock( &fg->lock );
            return timeout ? VK_TIMEOUT : VK_NOT_READY;
        }
        fg->waiting++;
        wait_for( &fg->freed, &fg->lock, left < 100.0 ? left : 100.0 );
        fg->waiting--;
    }
    fg->slots[slot].state = SLOT_PROGRAM;
    cmd = fg->slots[slot].shown_before && !fg->from_outside ? fg->slots[slot].restore : NULL;
    fg->slots[slot].shown_before = 0;           /* once: the program may give it back as it is */
    pthread_mutex_unlock( &fg->lock );
    *image = slot;
    /* What read the picture is done with it, or the slot were not free. */
    if (!cmd && !semaphore && !fence) return VK_SUCCESS;

    pthread_mutex_lock( &fg->device->lock );
    res = submit( fg, cmd, VK_NULL_HANDLE, semaphore, fence );
    pthread_mutex_unlock( &fg->device->lock );
    if (!res) return VK_SUCCESS;
    fail( fg, "vkQueueSubmit for an image", res );
    return VK_ERROR_OUT_OF_DATE_KHR;
}

void wine_nx_framegen_set_vsync( struct wine_nx_framegen *fg, int vsync )
{
    if (wine_nx_framegen_stopped()) return;
    pthread_mutex_lock( &fg->lock );
    fg->info.vsync = vsync;
    pthread_mutex_unlock( &fg->lock );
}

void wine_nx_framegen_release( struct wine_nx_framegen *fg, uint32_t count, const uint32_t *images )
{
    uint32_t i;

    if (wine_nx_framegen_stopped()) return;
    pthread_mutex_lock( &fg->lock );
    for (i = 0; i < count; i++)
    {
        if (images[i] >= fg->slot_count || fg->slots[images[i]].state != SLOT_PROGRAM) continue;
        fg->slots[images[i]].state = SLOT_FREE;
        fg->slots[images[i]].freed = ++fg->frees;
    }
    pthread_cond_broadcast( &fg->freed );
    pthread_mutex_unlock( &fg->lock );
}

/* Waits for the program's semaphores with cmd, or with nothing, on its queue. */
static VkResult submit_waiting( struct wine_nx_framegen *fg, VkQueue queue, uint32_t wait_count, const VkSemaphore *waits,
                                VkCommandBuffer cmd, VkFence fence )
{
    VkPipelineStageFlags few[16], *stages = few;
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkResult res;
    uint32_t i;

    if (wait_count > sizeof(few) / sizeof(few[0]) && !(stages = malloc( wait_count * sizeof(*stages) )))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (i = 0; i < wait_count; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    info.waitSemaphoreCount = wait_count;
    info.pWaitSemaphores = waits;
    info.pWaitDstStageMask = stages;
    info.commandBufferCount = cmd != NULL;
    info.pCommandBuffers = &cmd;
    /* For pictures from outside queue is not the program's either. */
    own_work += fg->from_outside;
    res = fg->device->vk.QueueSubmit( queue, 1, &info, fence );
    own_work -= fg->from_outside;
    if (stages != few) free( stages );
    return res;
}

/* One more that took so many ms. */
static void spread_add( unsigned int *spread, double ms )
{
    spread[!(ms > 0.0) ? 0 : ms < FG_SPREAD - 1 ? (unsigned int)(ms + 0.5) : FG_SPREAD - 1]++;
}

/* The ms that this part of them took at most. */
static unsigned int spread_part( const unsigned int *spread, double part )
{
    unsigned int i, all = 0, sum = 0;

    for (i = 0; i < FG_SPREAD; i++) all += spread[i];
    for (i = 0; i < FG_SPREAD - 1; i++) if ((sum += spread[i]) >= part * all) break;
    return i;
}

VkResult wine_nx_framegen_present( struct wine_nx_framegen *fg, VkQueue queue, uint32_t image, uint32_t wait_count,
                                   const VkSemaphore *waits, VkFence fence )
{
    const struct funcs *vk = &fg->device->vk;
    double at = wine_nx_framegen_now(), stamp, apart, begun, before;
    int mode = __atomic_load_n( &wine_nx_framegen, __ATOMIC_RELAXED ), making, looking, motion, known, switched = 0;
    struct timing timing = { .pace = 1.0f };
    struct wine_nx_framegen_depth depth;
    int near = 0, with_depth, viewed;
    double interval, period;
    struct slot *slot;
    struct frame *frame;
    VkResult res;

    if (wine_nx_framegen_stopped())
    {
        submit_waiting( fg, queue, wait_count, waits, NULL, fence );
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    pthread_mutex_lock( &fg->lock );
    if (fg->failed || fg->halted || image >= fg->slot_count || fg->slots[image].state != SLOT_PROGRAM ||
        fg->frame_count == FG_IMAGES)
    {
        pthread_mutex_unlock( &fg->lock );
        submit_waiting( fg, queue, wait_count, waits, NULL, fence );
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    slot = &fg->slots[image];
    stamp = framegen_pace_frame( &fg->pace, at );
    making = framegen_pace_making( &fg->pace, fg->period );
    if (mode == WINE_NX_FRAMEGEN_LOCKED) making = 1;
    if (mode == WINE_NX_FRAMEGEN_OFF) making = 0;
    if (making != fg->making)
    {
        fg->making = making;
        fg->pace.running = 0;
        framegen_turn_switched( &fg->turns );
        fg->stats.switched++;
        switched = 1;
    }
    /* Motion blur goes on where the program is as fast as the screen: the
     * picture would change its looks at each switch. And it does with frame
     * generation off. */
    viewed = !__atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED ) ? 0 :
             __atomic_load_n( &wine_nx_framegen_depth_adjusts[WINE_NX_DEPTH_VIEW], __ATOMIC_RELAXED );
    __atomic_store_n( &fg->viewed, viewed, __ATOMIC_RELAXED );
    looking = making || viewed || __atomic_load_n( &wine_nx_framegen_blur, __ATOMIC_RELAXED );
    if (looking != fg->looking)
    {
        /* From here on the search has what it needs of each frame, or does
         * without: what it kept is from another time. */
        fg->looking = looking;
        fg->seen = 0;
    }
    interval = fg->pace.interval;
    period = fg->period;
    if (fg->pace.frames == 1)
    {
        /* After a pause: nothing between the two. */
        fg->seen = 0;
        framegen_ahead_forget( &fg->ahead );
    }
    fg->steps = framegen_pace_steps( &fg->pace, fg->period, held_to( fg ) );
    motion = looking && fg->seen;
    known = fg->seen >= FG_KNOWN;
    apart = stamp - fg->last_stamp;
    if (motion && fg->have_motion && fg->last_apart > 0.0)
    {
        timing.history = 1;
        timing.pace = (float)(apart / fg->last_apart);
        timing.pace = timing.pace < 0.5f ? 0.5f : timing.pace > 2.0f ? 2.0f : timing.pace;
        timing.lean = (float)framegen_world_lean( &fg->world );
        /* Not from another scene, if that is known by now. */
        if (fg->frame_count && fg->frames[fg->frame_count - 1].ready && fg->frames[fg->frame_count - 1].cut) timing.history = 0;
    }
    pthread_mutex_unlock( &fg->lock );
    if (switched)
        trace( "[FRAMEGEN] %s: %.1f ms a frame, %.2f ms a refresh", making ? "frames are made" : "the program's frames as they come",
               interval, period );

    with_depth = looking && __atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED );
    if (with_depth && fg->from_outside)
    {
        with_depth = 0;
        if ((near = wine_nx_framegen_depth_was_written()))
        {
            depth = (struct wine_nx_framegen_depth){ .view = slot->picture.view, .inside = 1, .size = { 1.0f, 1.0f } };
            wine_nx_framegen_depth_adjusted( &depth );
        }
    }
    else if (with_depth)
        near = wine_nx_framegen_depth_begin( fg->device->info.device, fg->info.extent.width, fg->info.extent.height,
                                             fg->camera->moves < FG_MOVES ? -1 : fg->camera->sure > 0.5f, &depth );
    if (near && depth.another) fg->slots[fg->last].has_near = 0;    /* out of another one */
    res = record_work( fg, slot, looking, motion, &timing, near ? &depth : NULL );
    if (!res) res = vk->ResetFences( fg->device->info.device, 1, &slot->fence );
    if (!res) res = submit_waiting( fg, queue, wait_count, waits, slot->work, slot->fence );
    if (with_depth) wine_nx_framegen_depth_end( near && !res ? slot->fence : VK_NULL_HANDLE );
    if (res)
    {
        submit_waiting( fg, queue, wait_count, waits, NULL, fence );
        fail( fg, "the work for a frame", res );
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    if (fence) vk->QueueSubmit( queue, 0, NULL, fence );
    fg->last = image;
    fg->last_stamp = stamp;
    fg->last_apart = motion ? apart : 0.0;
    fg->have_motion = motion;
    if (looking) fg->seen++;

    pthread_mutex_lock( &fg->lock );
    slot->state = SLOT_QUEUED;
    slot->shown_before = 1;
    frame = &fg->frames[fg->frame_count++];
    memset( frame, 0, sizeof(*frame) );
    frame->slot = image;
    frame->number = ++fg->numbers;
    frame->at = at;
    frame->stamp = stamp;
    frame->begun = begun_by( fg, frame->number, at );
    frame->motion = motion;
    frame->pair = motion && !switched;
    frame->known = known;
    begun = begun_at( fg, frame->begun );
    before = begun_at( fg, frame->begun - 1 );
    if (fg->stats.frames++) spread_add( fg->stats.gaps, at - fg->last_at );
    if (begun && before) spread_add( fg->stats.begun, begun - before );
    fg->last_at = at;
    fg->second_frames++;
    /* The program's thread may wait for this one to be here (take_turn). */
    if (fg->watching) pthread_cond_broadcast( &fg->freed );
    /* A program Direct3D does not hold at its present is held at this one. */
    if (at - fg->hooked > 250.0)
    {
        take_turn( fg, 1 );
        fg->begun_unasked = fg->begun_count;
    }
    pthread_mutex_unlock( &fg->lock );
    return VK_SUCCESS;
}

/* ------------------------------------------------------------------------- */
/* The pacing thread */

/* How unlike the one before a frame is: the parts of it that fit nothing there,
 * and of neighbours that go different ways. In racing games at 30 frames a
 * second the two come to 0.22 at most, at 15 to 0.44; from one track to another
 * to 0.90 and more. */
#define FG_CUT      0.5f        /* and from here on it shows another scene */

static float unlike( const struct counts *counts, unsigned int cells )
{
    if (counts->known * 20 <= cells || !counts->pairs) return 0.0f;
    return (float)counts->bad / counts->known + (float)counts->rough / counts->pairs;
}

/* Whether each refresh shows the game's world as evenly as can be, frames of the
 * game's or not. Locked is half of the ones and half of the others. */
static int adaptive( void )
{
    return __atomic_load_n( &wine_nx_framegen, __ATOMIC_RELAXED ) == WINE_NX_FRAMEGEN_ADAPTIVE;
}

/* Under fg->lock: the moment a frame shows of the program's world, now that the
 * search has said how much further things went in it, if it could. */
static void place_frame( struct wine_nx_framegen *fg, struct frame *frame, int told, double further )
{
    struct lately *lately = &fg->lately[fg->lately_count++ % FG_LATELY];
    const int64_t first = frame->begun - (int64_t)frame->number + 1;
    double begun[FRAMEGEN_WORLD_BEGUN], apart = fg->world.moment;
    unsigned int i;

    if (fg->world.frames && llabs( first - fg->begun_placed ) < FG_BEGUN)
        framegen_world_recount( &fg->world, (int)(first - fg->begun_placed) );
    fg->begun_placed = first;
    for (i = 0; i < FRAMEGEN_WORLD_BEGUN; i++) begun[i] = begun_at( fg, frame->begun + 1 - i );
    frame->stamp = framegen_world_frame( &fg->world, frame->at, frame->stamp, begun, told, further, adaptive() );
    fg->stats.by[fg->world.kind ? FRAMEGEN_WORLD_CLOCKS : fg->world.clock]++;

    apart = frame->stamp - apart;
    if (fg->steps && fabs( apart - fg->steps * fg->period ) < FG_EVEN * apart)
        fg->evenly += fg->evenly < 2 * FRAMEGEN_PACE_SETTLED;
    else fg->evenly = fg->evenly > FRAMEGEN_PACE_SETTLED ? fg->evenly - FRAMEGEN_PACE_SETTLED : 0;

    /* 0 for the first, and after one that is not known. */
    lately->handed = (float)(fg->lately_at ? frame->at - fg->lately_at : 0.0);
    lately->begun = (float)(fg->lately_begun && begun[1] ? begun[1] - fg->lately_begun : 0.0);
    lately->given = (float)(fg->lately_at ? apart : 0.0);
    lately->further = told ? (float)further : NAN;
    lately->by = fg->world.kind ? FRAMEGEN_WORLD_CLOCKS : (int)fg->world.clock;
    fg->lately_at = frame->at;
    fg->lately_begun = begun[1];
}

/* Under fg->lock: the frames the GPU is done with, and what it says of them. */
static unsigned int look_at_frames( struct wine_nx_framegen *fg )
{
    unsigned int i, k, all = fg->cells[1][0] * fg->cells[1][1];
    const struct counts *counted;
    struct counts counts;
    struct slot *slot;
    float apart;
    int told;

    look_at_gpu( fg );
    for (i = 0; i < fg->frame_count && fg->frames[i].over; i++)
    {
        struct frame *frame = &fg->frames[i];

        if (frame->ready) continue;
        slot = &fg->slots[frame->slot];
        frame->ready = 1;
        told = 0;
        if (frame->motion)
        {
            counted = (const struct counts *)(fg->counts_mapped + frame->slot * FG_COUNTS);
            memcpy( &counts, counted, offsetof(struct counts, ratios) );
            for (k = 0; k < 4; k++) fg->stats.again += counted->waiting[k] / (2.0 * all);
            apart = unlike( &counts, all );
            frame->cut = apart > FG_CUT;
            told = !frame->cut && counts.told && counts.apart < FG_APART;
            fg->stats.cuts += frame->cut;
            if (frame->cut) fg->stats.unlike += apart;
            else if (apart > fg->stats.alike) fg->stats.alike = apart;
            fg->stats.seen++;
            fg->stats.told += told;
            /* The latest there is of it, which can be of the frame after. */
            fg->stats.near += slot->has_near;
            if (slot->has_near && fg->camera->sure > 0.5f && fg->camera->all)
            {
                fg->stats.camera++;
                fg->stats.fit += (double)fg->camera->fit / fg->camera->all;
            }
        }
        if (fg->making) place_frame( fg, frame, told, told ? counts.further : 0.0 );
        frame->apart = frame->stamp - fg->ready_stamp;
        fg->ready_stamp = frame->stamp;
        if (slot->timed) fg->stats.works += stamps_read( fg, FG_STAMPS * frame->slot, PARTS, fg->stats.work );
    }
    return i;
}

/* What a refresh shows. */
struct choice
{
    unsigned int earlier, later;    /* slots */
    uint64_t number;
    double t;                       /* 0: the earlier one itself */
    double moment;                  /* of the program's world */
    float smear;                    /* the part of the way between two frames it is looked at for, 0 without motion blur */
    int next;                       /* the slot of the frame after one shown as it is, if it was searched; or -1 */
};

/* How many of the screen's refreshes a picture is looked at for. */
static double blur_refreshes( int blur )
{
    return blur == WINE_NX_FRAMEGEN_BLUR_STRONG ? 2.0 : 0.5 * blur;
}

/* Under fg->lock: motion blur of a picture made between frame and the one
 * before it, or of frame itself. As if the screen's own refresh were the time
 * it is looked at, or half of it, or twice that: how fast the program is makes no difference
 * then, nor whether the picture is made or not. */
static float smear( const struct wine_nx_framegen *fg, const struct frame *frame, double apart )
{
    const int blur = __atomic_load_n( &wine_nx_framegen_blur, __ATOMIC_RELAXED );
    const double part = blur_refreshes( blur ) * fg->period;

    if (!blur || !fg->looking || !frame->motion || frame->cut || !frame->known || apart < 1.0) return 0.0f;
    return (float)(part < apart ? part / apart : 1.0);
}

/* Under fg->lock: what the refresh at vsync shows; 0 when that is what is on
 * the screen already, or nothing yet. */
static int choose( struct wine_nx_framegen *fg, double vsync, struct choice *choice )
{
    unsigned int ready = look_at_frames( fg ), i, k, from;
    double stamps[FG_IMAGES], moment, t = 0.0, now = wine_nx_framegen_now(), begun, next;

    if (fabs( now - vsync ) < fg->period) fg->looks += (fg->looked++ < 8 ? 0.5 : 0.1) * (now - vsync - fg->looks);
    if (!ready || fg->failed) return 0;
    if (fg->making)
    {
        for (i = 0; i < ready; i++) stamps[i] = fg->frames[i].stamp;
        moment = framegen_pace_refresh( &fg->pace, vsync, fg->period, stamps[ready - 1] );
        /* The program waits for a slot, and the GPU has nothing of its to do:
         * only the frames kept for later hold it. */
        if (fg->waiting && ready == fg->frame_count && ready > 2 && moment < stamps[1])
        {
            moment = framegen_pace_hurry( &fg->pace, stamps[1] );
            fg->stats.hurried++;
        }
        /* A program may keep to whole refreshes and its world not. */
        i = framegen_pace_pick( stamps, ready, moment, adaptive() && fg->evenly < FRAMEGEN_PACE_SETTLED ? 0 : fg->steps, &t );
        if (t > 0.0 && (!fg->frames[i + 1].pair || fg->frames[i + 1].cut))
        {
            /* Nothing to make it from: the nearer one. */
            if (t >= 0.5) i++;
            t = 0.0;
        }
        fg->stats.behind += vsync - fg->frames[i].at - (t > 0.0 ? t * (fg->frames[i + 1].at - fg->frames[i].at) : 0.0);
    }
    else
    {
        /* As they come: the first not shown yet, or a later one when more of
         * them wait than are let to; without VSync the latest. */
        for (i = 0; i + 1 < ready && fg->frames[i].number <= fg->shown; i++) {}
        if (!held_to( fg )) i = ready - 1;
        while (i + 1 < ready && fg->frame_count - i > FG_WAITING + 1) i++;
        fg->stats.behind += vsync - fg->frames[i].at;
        if (fg->frames[i].number > fg->shown && fg->frames[i].done && beginning( fg, fg->frames[i].begun ))
            framegen_turn_waited( &fg->turns, now - fg->frames[i].done, beginning( fg, fg->frames[i].begun )->moved );
    }
    fg->stats.refreshes++;
    begun = begun_at( fg, fg->frames[i].begun );
    next = t > 0.0 ? begun_at( fg, fg->frames[i + 1].begun ) : begun;
    if (begun && next)
    {
        fg->stats.behind_begun += vsync - begun - t * (next - begun);
        fg->stats.behinds++;
    }
    /* The ones before it have been shown, or never will be. */
    for (k = 0; k < i; k++)
    {
        fg->slots[fg->frames[k].slot].state = SLOT_FREE;
        fg->slots[fg->frames[k].slot].freed = ++fg->frees;
    }
    if (i)
    {
        for (from = i, k = 0; from < fg->frame_count; from++, k++) fg->frames[k] = fg->frames[from];
        fg->frame_count -= i;
        pthread_cond_broadcast( &fg->freed );
    }
    choice->earlier = fg->frames[0].slot;
    choice->later = t > 0.0 ? fg->frames[1].slot : choice->earlier;
    choice->number = fg->frames[0].number;
    choice->t = t;
    choice->moment = fg->frames[0].stamp + (t > 0.0 ? t * (fg->frames[1].stamp - fg->frames[0].stamp) : 0.0);
    choice->smear = t > 0.0 ? smear( fg, &fg->frames[1], fg->frames[1].stamp - fg->frames[0].stamp ) :
                              smear( fg, &fg->frames[0], fg->frames[0].apart );
    choice->next = !(t > 0.0) && i + 1 < ready && fg->frames[1].pair && !fg->frames[1].cut ? (int)fg->frames[1].slot : -1;
    if (choice->number < fg->shown || (choice->number == fg->shown && t <= fg->shown_t))
    {
        fg->stats.held++;
        framegen_turn_nothing( &fg->turns );
        return 0;
    }
    return 1;
}

extern int wine_nx_scanlines __attribute__((weak));         /* win32u's (vulkan.c) */
extern int wine_nx_film_grain __attribute__((weak));
extern int wine_nx_vignette __attribute__((weak));
extern int wine_nx_round_corners __attribute__((weak));

/* The scanlines, the grain and the screen's edges a picture gets as it is written into the screen's image, all 0
 * for none. */
static struct scanlines screen_lines( struct wine_nx_framegen *fg )
{
    const int setting = &wine_nx_scanlines ? __atomic_load_n( &wine_nx_scanlines, __ATOMIC_RELAXED ) : 0;
    const int grain = &wine_nx_film_grain ? __atomic_load_n( &wine_nx_film_grain, __ATOMIC_RELAXED ) : 0;
    const int vignette = &wine_nx_vignette ? __atomic_load_n( &wine_nx_vignette, __ATOMIC_RELAXED ) : 0;
    const int corners = &wine_nx_round_corners ? __atomic_load_n( &wine_nx_round_corners, __ATOMIC_RELAXED ) : 0;
    struct scanlines lines;

    scanlines_for( setting, fg->info.screen.height, 0, &lines );
    if (screen_edges_for( vignette, corners, fg->info.screen.width, fg->info.screen.height, &lines ) &&
        fg->edged != (vignette | corners << 4))
        trace( "[FRAMEGEN] vignette of %d pixels and corners of %d in the pictures as they are written", (int)lines.reach,
               (int)lines.radius );
    fg->edged = vignette | corners << 4;
    film_grain_for( grain, fg->grain_turn++, &lines );
    if (grain != fg->grained)
    {
        fg->grained = grain;
        if (grain) trace( "[FRAMEGEN] film grain in the pictures as they are written, strength %d", grain );
    }
    if (setting != fg->lined)
    {
        fg->lined = setting;
        if (lines.period) trace( "[FRAMEGEN] scanlines in the pictures as they are written, %ux%u: a dark line every %d, %d %% "
                                 "as bright", fg->info.screen.width, fg->info.screen.height, (int)lines.period,
                                 (int)(lines.dark * 100.0f + 0.5f) );
    }
    return lines;
}

static void scale_picture( struct wine_nx_framegen *fg, struct job *job, VkImageView picture, VkImageView screen,
                           const struct scanlines *lines )
{
    const struct funcs *vk = &fg->device->vk;
    const uint32_t across = (fg->info.screen.width + 7) / 8, down = (fg->info.screen.height + 7) / 8;
    VkDescriptorImageInfo images[4] =
    {
        { fg->scale_sampler, picture, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, screen, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, fg->between.view, VK_IMAGE_LAYOUT_GENERAL },
        { fg->scale_sampler, fg->between.view, VK_IMAGE_LAYOUT_GENERAL },
    };
    VkWriteDescriptorSet writes[4];
    unsigned int i;

    memset( writes, 0, sizeof(writes) );
    for (i = 0; i < 4; i++)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = job->scale;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i % 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    vk->UpdateDescriptorSets( fg->device->info.device, fg->scale[1] ? 4 : 2, writes, 0, NULL );
    vk->CmdBindDescriptorSets( job->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fg->scale_layout, 0, 1, &job->scale, 0, NULL );
    vk->CmdPushConstants( job->cmd, fg->scale_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, fg->info.scale_push_size,
                          fg->info.scale_push );
    if (fg->info.scale_live)
    {
        float live;

        __atomic_load( fg->info.scale_live, &live, __ATOMIC_RELAXED );
        vk->CmdPushConstants( job->cmd, fg->scale_layout, VK_SHADER_STAGE_COMPUTE_BIT, fg->info.scale_live_at, sizeof(live), &live );
    }
    if (fg->info.scale_lines)
        vk->CmdPushConstants( job->cmd, fg->scale_layout, VK_SHADER_STAGE_COMPUTE_BIT, fg->info.scale_lines, sizeof(*lines), lines );
    vk->CmdBindPipeline( job->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fg->scale[0] );
    vk->CmdDispatch( job->cmd, fg->info.scale_groups[0], fg->info.scale_groups[1], 1 );
    if (!fg->scale[1]) return;
    pass_barrier( fg, job->cmd );
    vk->CmdBindPipeline( job->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fg->scale[1] );
    vk->CmdDispatch( job->cmd, across, down, 1 );
}

/* A line of text over it: the counter's label in the corner that DXVK's own
 * is not in, or the view's in that one. */
static void put_line( struct wine_nx_framegen *fg, VkCommandBuffer cmd, uint32_t image, VkBuffer line, uint32_t width,
                      uint32_t height, uint32_t across, int left )
{
    const struct funcs *vk = &fg->device->vk;
    const uint32_t margin = 8 * fg->info.screen.height / 720;
    VkBufferImageCopy copy = { .bufferRowLength = width };

    if (across + margin > fg->info.screen.width) across = fg->info.screen.width - margin;
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageOffset.x = left ? margin : fg->info.screen.width - margin - across;
    copy.imageOffset.y = left ? fg->info.screen.height - margin - height : margin;
    copy.imageExtent.width = across;
    copy.imageExtent.height = height;
    copy.imageExtent.depth = 1;
    vk->CmdCopyBufferToImage( cmd, line, fg->screen[image], VK_IMAGE_LAYOUT_GENERAL, 1, &copy );
}

static void put_lines( struct wine_nx_framegen *fg, VkCommandBuffer cmd, uint32_t image, int note )
{
    VkImageMemoryBarrier barrier;

    barrier = image_barrier( fg->screen[image], VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                             VK_ACCESS_TRANSFER_WRITE_BIT );
    fg->device->vk.CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                                       NULL, 1, &barrier );
    if (fg->label_across) put_line( fg, cmd, image, fg->label, fg->label_width, fg->label_height, fg->label_across, 0 );
    if (note) put_line( fg, cmd, image, fg->note, FRAMEGEN_TEXT_W, FRAMEGEN_TEXT_H, fg->note_across, 1 );
}

/* The picture for a refresh into the screen's image. */
static VkResult record_picture( struct wine_nx_framegen *fg, struct job *job, const struct choice *choice, uint32_t image )
{
    const struct funcs *vk = &fg->device->vk;
    const uint32_t width = fg->info.extent.width, height = fg->info.extent.height;
    const uint32_t across = (fg->size[1][0] + 1) / 2, down = (fg->size[1][1] + 1) / 2;
    const uint32_t query = FG_STAMPS * (FG_IMAGES + (uint32_t)(job - fg->jobs));
    struct slot *earlier = &fg->slots[choice->earlier], *later = &fg->slots[choice->later];
    /* From pixels to the search's second level. A texel of it looks at the next to its right and below too (feature.comp):
     * what it says is so of a place a third of one further on. */
    const float open[2] = { 1.0f / (fg->size[2][0] * 2 * fg->scale_down), 1.0f / (fg->size[2][1] * 2 * fg->scale_down) };
    const float back[2] = { -1.0f / (3 * fg->size[2][0]), -1.0f / (3 * fg->size[2][1]) };
    struct { float size[2], frame[2], field[2], light[2], open[2], open_from[2], t; } choose =
        { { across, down }, { width, height }, { fg->field[0], fg->field[1] },
          { 1.0f / (fg->size[1][0] * fg->scale_down), 1.0f / (fg->size[1][1] * fg->scale_down) },
          { open[0], open[1] }, { back[0], back[1] }, (float)choice->t };
    /* The pass that writes the screen's image has the lines. */
    const struct scanlines lines = screen_lines( fg ), none = { 0 };
    /* Here a place is a pixel's number, half a pixel before its middle. */
    struct { float px[2], cell[2], cells[2], open[2], open_from[2]; int32_t frame[2]; float t, late, unused[2]; struct scanlines lines; } mix =
        { { 1.0f / width, 1.0f / height }, { (float)across / width, (float)down / height }, { across, down },
          { open[0], open[1] }, { back[0] + 0.5f * open[0], back[1] + 0.5f * open[1] }, { width, height },
          (float)choice->t, (float)choice->t - 0.5f, { 0 }, none };
    struct { float size[2], share, most, made; } streak = { { across, down }, choice->smear,
        FG_SMEAR * width * (float)fmax( blur_refreshes( __atomic_load_n( &wine_nx_framegen_blur, __ATOMIC_RELAXED ) ), 1.0 ), choice->t > 0.0 };
    struct { float size[2], px[2]; } reach = { { across, down }, { 1.0f / width, 1.0f / height } };
    struct { float px[2]; int32_t frame[2]; struct scanlines lines; } blur =
        { { 1.0f / width, 1.0f / height }, { width, height }, fg->same_size ? lines : none };
    struct { float size[2], unused[2]; struct scanlines lines; } copy = { { width, height }, { 0 }, lines };
    struct { float size[2]; } check = { { width / 8, height / 8 } };
    VkImageView plain = earlier->picture.view, light = earlier->linear;
    const int viewed = __atomic_load_n( &fg->viewed, __ATOMIC_RELAXED ), note = viewed && fg->note_across, label = fg->label_across || note;
    struct slot *of = choice->t > 0.0 ? later : earlier;
    struct { float size[2], mode, there, far_plane; } view = { { fg->info.screen.width, fg->info.screen.height }, viewed, 0.0f, 0.0f };
    VkMemoryBarrier seen = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    VkImageMemoryBarrier barrier;
    struct pass pass;
    unsigned int i;
    int direct;
    VkResult res;

    job->checked = choice->t > 0.0 && wine_nx_framegen_now() - fg->checked_at > FG_CHECK;
    direct = fg->same_size && choice->t > 0.0 && !job->checked && !(choice->smear > 0.0f);
    if (direct) mix.lines = lines;
    if ((res = begin( fg, job->cmd, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT ))) return res;
    /* What the program's queue wrote is seen here (its fence has said that it
     * is there), and the picture made last has been read. */
    seen.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    seen.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    barrier = image_barrier( fg->screen[image], VK_IMAGE_LAYOUT_UNDEFINED, 0, VK_IMAGE_LAYOUT_GENERAL,
                             VK_ACCESS_SHADER_WRITE_BIT );
    vk->CmdPipelineBarrier( job->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                            1, &seen, 0, NULL, 1, &barrier );
    stamp_first( fg, job->cmd, query, PICTURE_PARTS );
    job->timed = 1;
    if (choice->t > 0.0)
    {
        pass = (struct pass){ .which = PASS_CHOOSE, .stored = { fg->motion.view, fg->shares.view }, .border = 3,
                              .sampled = { earlier->level[0].view, later->level[0].view, later->field[0].view,
                                           later->field[1].view, earlier->level[1].view, later->level[1].view,
                                           later->overlay.view, later->crowd.view },
                              .width = across, .height = down, PUSH(choose) };
        run( fg, job->cmd, &job->sets[0], &pass );
        pass_barrier( fg, job->cmd );
        stamp( fg, job->cmd, query, PART_CHOOSE );
        pass = (struct pass){ .which = PASS_MIX, .stored = { direct ? fg->screen_view[image] : fg->made.view },
                              .sampled = { earlier->picture.view, later->picture.view, fg->motion.view, fg->shares.view,
                                           earlier->level[1].view, later->level[1].view, later->overlay.view },
                              .width = width, .height = height, PUSH(mix) };
        run( fg, job->cmd, &job->sets[1], &pass );
        if (!direct) pass_barrier( fg, job->cmd );
        stamp( fg, job->cmd, query, PART_MIX );
        plain = fg->made.view;
        light = fg->made_linear;
        if (job->checked)
        {
            fg->checked_at = wine_nx_framegen_now();
            memset( fg->counts_mapped + (FG_IMAGES + (job - fg->jobs)) * FG_COUNTS, 0, sizeof(struct sums) );
            pass = (struct pass){ .which = PASS_CHECK, .sampled = { fg->made.view, earlier->picture.view, later->picture.view },
                                  .counts = FG_IMAGES + (int)(job - fg->jobs) + 1, .width = width / 8, .height = height / 8,
                                  PUSH(check) };
            run( fg, job->cmd, &job->sets[2], &pass );
        }
    }
    else for (i = PART_CHOOSE; i <= PART_MIX; i++) stamp( fg, job->cmd, query, i );
    if (choice->smear > 0.0f)
    {
        /* One of the program's own has a next one, whose field from here on
         * says more; or none yet, and how it came to here is all there is. */
        const int made = choice->t > 0.0;
        const VkImageView on = made ? later->field[0].view : choice->next < 0 ? later->field[1].view :
                               fg->slots[choice->next].field[0].view;

        pass = (struct pass){ .which = PASS_STREAK, .stored = { fg->streak.view },
                              .sampled = { fg->motion.view, on, later->field[1].view, later->overlay.view, later->crowd.view },
                              .width = across, .height = down, PUSH(streak) };
        run( fg, job->cmd, &job->sets[4], &pass );
        pass_barrier( fg, job->cmd );
        stamp( fg, job->cmd, query, PART_STREAK );
        pass = (struct pass){ .which = PASS_REACH, .stored = { fg->reach.view }, .sampled = { fg->streak.view },
                              .width = across, .height = down, PUSH(reach) };
        run( fg, job->cmd, &job->sets[5], &pass );
        pass_barrier( fg, job->cmd );
        stamp( fg, job->cmd, query, PART_REACH );
        pass = (struct pass){ .which = PASS_BLUR, .sampled = { plain, fg->reach.view },
                              .stored = { fg->same_size ? fg->screen_view[image] : fg->blurred.view },
                              .width = width, .height = height, PUSH(blur) };
        run( fg, job->cmd, &job->sets[6], &pass );
        if (!fg->same_size) pass_barrier( fg, job->cmd );
        plain = fg->blurred.view;
        light = fg->blurred_linear;
        direct = fg->same_size;
    }
    else for (i = PART_STREAK; i < PART_BLUR; i++) stamp( fg, job->cmd, query, i );
    stamp( fg, job->cmd, query, PART_BLUR );
    if (fg->same_size && !direct)
    {
        pass = (struct pass){ .which = PASS_COPY, .sampled = { plain }, .stored = { fg->screen_view[image] },
                              .width = width, .height = height, PUSH(copy) };
        run( fg, job->cmd, &job->sets[3], &pass );
    }
    else if (!fg->same_size) scale_picture( fg, job, fg->info.scale_linear ? light : plain, fg->screen_view[image], &lines );
    stamp( fg, job->cmd, query, PART_SHOW );
    if (viewed)
    {
        const int far_plane = __atomic_load_n( &wine_nx_framegen_depth_adjusts[WINE_NX_DEPTH_FAR], __ATOMIC_RELAXED );

        view.there = of->has_near;
        view.far_plane = far_plane > 1 ? far_plane : 1000;
        pass_barrier( fg, job->cmd );
        pass = (struct pass){ .which = PASS_VIEW, .sampled = { of->picture.view, of->near.view, of->field[1].view }, .exact = 6,
                              .stored = { fg->screen_view[image] }, .width = fg->info.screen.width,
                              .height = fg->info.screen.height, PUSH(view) };
        run( fg, job->cmd, &job->sets[7], &pass );
    }
    if (label) put_lines( fg, job->cmd, image, note );
    seen.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    barrier = image_barrier( fg->screen[image], VK_IMAGE_LAYOUT_GENERAL,
                             label ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT,
                             VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0 );
    vk->CmdPipelineBarrier( job->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | (label ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0),
                            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | (job->checked ? VK_PIPELINE_STAGE_HOST_BIT : 0), 0,
                            job->checked, &seen, 0, NULL, 1, &barrier );
    return vk->EndCommandBuffer( job->cmd );
}

/* The refresh at vsync, begun at woke. */
static void refresh( struct wine_nx_framegen *fg, double vsync, double woke )
{
    const struct funcs *vk = &fg->device->vk;
    VkDevice device = fg->device->info.device;
    VkPresentInfoKHR present = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    struct job *job = &fg->jobs[fg->job_count % FG_JOBS];
    const VkFence fences[3] = { job->free, job->fence, job->drawn };
    const char *what = "the screen's next image";
    struct choice choice;
    VkSemaphore done;
    double ended, back = 0.0, made = 0.0, end = 0.0, picture[PICTURE_PARTS] = { 0.0 };
    struct sums sums;
    uint32_t image;
    VkResult res = VK_SUCCESS;
    int show = 1, kept, busy = 0, timed = 0;
    uint32_t waits = 2;
    unsigned int i;

    /* While the screen has one more of its images under way, the one for this
     * picture comes back at its refresh: what goes into it is chosen then, of
     * newer frames than there are now. */
    if (!take( fg, &fg->lock )) return;
    if (!(kept = fg->ahead.stuck > 0)) show = choose( fg, vsync, &choice );
    pthread_mutex_unlock( &fg->lock );
    if (!show) return;

    if (!fg->has_image)
        res = vk->AcquireNextImageKHR( device, fg->info.swapchain, (uint64_t)(0.5 * fg->period * 1000000.0), job->acquired,
                                       job->free, &fg->image );
    if (res == VK_TIMEOUT || res == VK_NOT_READY)
    {
        if (!take( fg, &fg->lock )) return;
        fg->stats.skipped++;
        pthread_mutex_unlock( &fg->lock );
        return;
    }
    if (res >= VK_SUCCESS && (busy = vk->GetFenceStatus( device, job->free ) == VK_NOT_READY))
    {
        /* The screen still has it, and may have until this very refresh. */
        if (!take( fg, &fg->lock )) return;
        if ((fg->has_image = framegen_ahead_let_go( &fg->ahead, vsync )))
        {
            fg->stats.let_go++;
            if (fg->making) framegen_pace_slip( &fg->pace, fg->period );
        }
        pthread_mutex_unlock( &fg->lock );
        if (fg->has_image) return;
        if (kept) vk->WaitForFences( device, 1, &job->free, VK_TRUE, (uint64_t)(1.5 * fg->period * 1000000.0) );
    }
    if (kept && res >= VK_SUCCESS)
    {
        if (!take( fg, &fg->lock )) return;
        /* Nothing new for it: the image is for the next one. */
        fg->has_image = !choose( fg, vsync, &choice );
        pthread_mutex_unlock( &fg->lock );
        if (fg->has_image) return;
    }
    fg->has_image = 0;
    image = fg->image;
    if (res >= VK_SUCCESS)
    {
        fg->job_count++;
        what = "a picture for the screen";
        res = record_picture( fg, job, &choice, image );
    }
    if (!res)
    {
        if (!take( fg, &fg->device->lock )) return;
        res = submit( fg, job->cmd, job->acquired, fg->screen_done[image], job->fence );
        pthread_mutex_unlock( &fg->device->lock );
    }
    if (!res)
    {
        done = fg->screen_done[image];
        if (fg->info.overlay) done = fg->info.overlay( fg->info.context, fg->device->info.queue, image, done );
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &done;
        present.swapchainCount = 1;
        present.pSwapchains = &fg->info.swapchain;
        present.pImageIndices = &image;
        what = "vkQueuePresentKHR to the screen";
        if (!take( fg, &fg->device->lock )) return;
        res = vk->QueuePresentKHR( fg->device->info.queue, &present );
        /* What goes over the picture is the GPU's work of its own, and the
         * screen waits for that too. Behind the game's it can take as long
         * as the picture: left out, all were begun too late with scanlines. */
        if (res >= VK_SUCCESS && done != fg->screen_done[image])
        {
            VkResult drawn = submit( fg, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, job->drawn );

            if (drawn) res = drawn;
            else waits = 3;
        }
        pthread_mutex_unlock( &fg->device->lock );
        if (res >= VK_SUCCESS)
        {
            what = "a picture's fence";
            /* One after the other, for the log. */
            res = vk->WaitForFences( device, 1, &fences[0], VK_TRUE, 1000000000ull );
            back = wine_nx_framegen_now();
            if (!res) res = vk->WaitForFences( device, 1, &fences[1], VK_TRUE, 1000000000ull );
            made = wine_nx_framegen_now();
            if (!res && waits > 2) res = vk->WaitForFences( device, 1, &fences[2], VK_TRUE, 1000000000ull );
        }
        if (!res) res = vk->ResetFences( device, waits, fences );
    }
    ended = wine_nx_framegen_now();
    if (!res && job->timed)
    {
        const uint32_t query = FG_STAMPS * (FG_IMAGES + (uint32_t)(job - fg->jobs));

        timed = stamps_read( fg, query, PICTURE_PARTS, picture );
        end = stamps_end( fg, query, PICTURE_PARTS );
    }

    if (!take( fg, &fg->lock )) return;
    if (res)
    {
        fail_locked( fg, what, res );
        pthread_mutex_unlock( &fg->lock );
        return;
    }
    if (end) clocks_apart( fg, end, made );
    if (fg->shown) spread_add( fg->stats.steps, choice.moment - fg->shown_moment );
    fg->shown = choice.number;
    /* One fewer waits (free_slot). Told only when a picture is chosen, which is
     * before this, the program found as many as before and slept on for a refresh. */
    pthread_cond_broadcast( &fg->freed );
    fg->shown_t = choice.t;
    fg->shown_moment = choice.moment;
    framegen_ahead_done( &fg->ahead, busy ? back : woke, ended, vsync, fg->period, busy );
    if (choice.t > 0.0) fg->stats.made++;
    else fg->stats.own++;
    fg->stats.late += !busy && ended > vsync;
    if (busy)
    {
        fg->stats.busy++;
        fg->stats.back += back - vsync;
    }
    else
    {
        fg->stats.latency += ended - woke;
        fg->stats.over += ended - made;
        if (ended - woke > fg->stats.longest) fg->stats.longest = ended - woke;
    }
    if (timed)
    {
        for (i = 0; i < PICTURE_PARTS; i++) fg->stats.picture[i] += picture[i];
        fg->stats.pictures++;
        fg->stats.pictures_made += choice.t > 0.0;
        fg->stats.pictures_blurred += choice.smear > 0.0f;
    }
    if (job->checked)
    {
        memcpy( &sums, fg->counts_mapped + (FG_IMAGES + (job - fg->jobs)) * FG_COUNTS, sizeof(sums) );
        fg->stats.earlier += sums.earlier;
        fg->stats.later += sums.later;
        fg->stats.apart += sums.apart;
        fg->stats.light += sums.light;
        fg->stats.checks++;
    }
    fg->second_shown++;
    fg->second_made += choice.t > 0.0;
    pthread_mutex_unlock( &fg->lock );
}

/* What the counter's label says: the program's frames a second and those shown,
 * the one number when they are the same. No picture is being made now. */
static void draw_label( struct wine_nx_framegen *fg, unsigned int rate, unsigned int shown )
{
    const uint32_t width = fg->label_width, height = fg->label_height;
    uint32_t drawn[WINE_NX_FPS_W * WINE_NX_FPS_H], x, y, color;

    if (!fg->label_mapped || (rate == fg->label_rate && shown == fg->label_shown)) return;
    fg->label_rate = rate;
    fg->label_shown = shown;
    fg->label_across = rate ? wine_nx_fps_draw( rate, shown, drawn ) * width / WINE_NX_FPS_W : 0;
    if (!rate) return;
    for (y = 0; y < height; y++)
    {
        for (x = 0; x < width; x++)
        {
            /* Red and blue change places for the screen, and its box, which is
             * copied and not blended, is black. */
            color = drawn[y * WINE_NX_FPS_H / height * WINE_NX_FPS_W + x * WINE_NX_FPS_W / width];
            fg->label_mapped[y * width + x] = 0xff000000 | (color & 0xff) << 16 | (color & 0xff00) | (color >> 16 & 0xff);
        }
    }
}

/* And the view's line: which buffer it is, and what comes out of it. */
static void draw_note( struct wine_nx_framegen *fg )
{
    char text[128];
    size_t len;

    if (!__atomic_load_n( &fg->viewed, __ATOMIC_RELAXED )) return;
    if (!fg->from_outside) wine_nx_framegen_depth_label( text, sizeof(text) );
    else snprintf( text, sizeof(text), "%s", fg->slots[fg->last].has_near ? "DEPTH OF THE WINDOW" : "NO DEPTH BUFFER" );
    len = strlen( text );
    if (fg->slots[fg->last].has_near)
    {
        if (fg->camera->moves < FG_MOVES) snprintf( text + len, sizeof(text) - len, ", NOTHING MOVES" );
        else if (fg->camera->sure > 0.5f && fg->camera->all)
            snprintf( text + len, sizeof(text) - len, ", FITS %u%%", 100 * fg->camera->fit / fg->camera->all );
        else snprintf( text + len, sizeof(text) - len, ", DOES NOT FIT" );
    }
    fg->note_across = framegen_text_draw( text, fg->note_mapped );
}

/* A second is over, in which the program had so many frames. */
static void count_rates( struct wine_nx_framegen *fg, double now, unsigned int frames )
{
    const double seconds = (now - fg->second) / 1000.0;
    const unsigned int shown = (unsigned int)(fg->second_shown / seconds + 0.5);

    __atomic_store_n( &shown_rate, shown, __ATOMIC_RELAXED );
    draw_label( fg, (unsigned int)(frames / seconds + 0.5), fg->second_made ? shown : 0 );
    draw_note( fg );
    fg->second = now;
    fg->second_shown = fg->second_made = 0;
}

static void *pacing_thread( void *arg )
{
    struct wine_nx_framegen *fg = arg;
    double served = 0.0, now, vsync, period, lead, at;
    unsigned int frames;
    int failed, over;

#ifdef __SWITCH__
    /* Ahead of the program's threads, as the screen does not wait: it has a
     * few tenths of a millisecond to do at each refresh. */
    svcSetThreadPriority( CUR_THREAD_HANDLE, 0x24 );
    svcSetThreadCoreMask( CUR_THREAD_HANDLE, 2, 7 );
#endif
    own_work = 1;               /* all it does is */
    while (!__atomic_load_n( &fg->stop, __ATOMIC_ACQUIRE ))
    {
        now = wine_nx_framegen_now();
        if (!fg->info.clock || !fg->info.clock( fg->info.context, &vsync, &period ) || period < 4.0 || period > 50.0)
        {
            /* Refreshes nobody tells of: 60 a second, by the clock. The
             * screen's swapchain is one that waits, then, and says so. */
            period = 1000.0 / 60.0;
            vsync = floor( now / period ) * period;
        }
        if (!take( fg, &fg->lock )) break;
        fg->vsync = vsync;
        if (fabs( period - fg->period ) > 0.02 * period) framegen_turn_restart( &fg->turns );
        fg->period = period;
        lead = fg->ahead.lead;
        failed = fg->failed != VK_SUCCESS;
        frames = fg->second_frames;
        if ((over = now - fg->second >= 1000.0)) fg->second_frames = 0;
        pthread_mutex_unlock( &fg->lock );
        if (over) count_rates( fg, now, frames );
        /* The next refresh there is time for, if half of what is set aside. */
        at = vsync + ceil( (now + 0.5 * lead - vsync) / period ) * period;
        if (at < served + 0.5 * period) at += period;
        sleep_for( at - lead - now );
        served = at;
        if (failed || __atomic_load_n( &fg->stop, __ATOMIC_ACQUIRE )) continue;
        refresh( fg, at, now > at - lead ? now : at - lead );
    }
    __atomic_store_n( &fg->ended, 1, __ATOMIC_RELEASE );
    return NULL;
}

static int start_thread( struct wine_nx_framegen *fg )
{
    pthread_attr_t attr;
    int ret;

    pthread_attr_init( &attr );
    /* What is drawn over the frames has its shaders compiled on this thread,
     * and Mesa recurses deeply doing it. */
    pthread_attr_setstacksize( &attr, 1024 * 1024 );
#ifdef __SWITCH__
    carafe_native_thread_name = "framegen";
#endif
    ret = pthread_create( &fg->thread, &attr, pacing_thread, fg );
#ifdef __SWITCH__
    carafe_native_thread_name = NULL;
#endif
    pthread_attr_destroy( &attr );
    if (ret) return 0;
    __atomic_store_n( &fg->started, 1, __ATOMIC_RELEASE );
    return 1;
}

/* Joined, so that its stack goes back to the heap; bounded, as a thread stuck
 * in the driver must not keep the program from closing. */
static void stop_thread( struct wine_nx_framegen *fg )
{
    int i;

    __atomic_store_n( &fg->stop, 1, __ATOMIC_RELEASE );
    if (!__atomic_exchange_n( &fg->started, 0, __ATOMIC_ACQ_REL )) return;
    for (i = 0; i < 6000 && !__atomic_load_n( &fg->ended, __ATOMIC_ACQUIRE ); i++) sleep_for( 0.5 );
    if (__atomic_load_n( &fg->ended, __ATOMIC_ACQUIRE )) pthread_join( fg->thread, NULL );
    else trace( "[FRAMEGEN] its thread did not end; its stack stays lent out" );
}

/* ------------------------------------------------------------------------- */
/* The swapchain */

VkResult wine_nx_framegen_create( struct wine_nx_framegen_device *device, const struct wine_nx_framegen_info *info,
                                  struct wine_nx_framegen **ret )
{
    struct wine_nx_framegen *fg;
    const struct funcs *vk = &device->vk;
    unsigned int i;
    VkResult res;

    *ret = NULL;
    if (device->refused >= FG_REFUSED || !plain_format( info->format ) || info->extent.width < 64 || info->extent.height < 64 ||
        (info->pictures && (info->picture_count < FG_LEAST || info->picture_count > FG_IMAGES)) || wine_nx_framegen_stopped())
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!(fg = calloc( 1, sizeof(*fg) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    fg->device = device;
    fg->info = *info;
    fg->same_size = info->extent.width == info->screen.width && info->extent.height == info->screen.height;
    /* Two round the moment shown, one or two after them that wait or are not
     * done yet, and those the program draws in. */
    fg->from_outside = info->pictures != NULL;
    fg->slot_count = fg->from_outside ? info->picture_count : info->images + 4 > 7 ? info->images + 4 : 7;
    if (fg->slot_count > FG_IMAGES) fg->slot_count = FG_IMAGES;
    fg->period = 1000.0 / 60.0;
    framegen_ahead_restart( &fg->ahead );
    fg->hooked = -1000.0;
    fg->begun_first = -1;       /* the first is from before anything was known of the program */
    fg->stats.since = fg->second = wine_nx_framegen_now();
    fg->checked_at = fg->second - FG_CHECK;
    pthread_mutex_init( &fg->lock, NULL );
    pthread_cond_init( &fg->freed, NULL );

    fg->screen_count = FG_SCREEN;
    res = vk->GetSwapchainImagesKHR( device->info.device, info->swapchain, &fg->screen_count, fg->screen );
    if (res == VK_INCOMPLETE) res = VK_ERROR_FEATURE_NOT_PRESENT;
    for (i = 0; !res && i < fg->screen_count; i++)
        res = view_make( fg, fg->screen[i], VK_FORMAT_B8G8R8A8_UNORM, 0, &fg->screen_view[i] );
    if (!res) res = make_pipelines( device );
    if (!res) res = make_images( fg );
    if (!res) res = make_scaler( fg );
    if (!res) res = make_sets( fg );
    if (!res) res = make_buffers( fg );
    if (!res) res = make_commands( fg );
    if (!res && !start_thread( fg )) res = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (res)
    {
        device->refused++;
        trace( "[FRAMEGEN] not for this swapchain: Vulkan answered %d", (int)res );
        wine_nx_framegen_destroy( fg );
        return res;
    }
    pthread_mutex_lock( &live_lock );
    fg->next = live;
    live = fg;
    fg->counted = 1;
    __atomic_add_fetch( &active, 1, __ATOMIC_RELAXED );
    pthread_mutex_unlock( &live_lock );
    fg->info.pictures = NULL;       /* the caller's */
    if (wine_nx_framegen_stopped()) stop_thread( fg );      /* which may have missed it */
    trace( "[FRAMEGEN] %s: the program draws %ux%u into %u images of its own, shown on a screen of %ux%u%s; motion is "
           "looked for at %ux%u", wine_nx_framegen == WINE_NX_FRAMEGEN_LOCKED ? "locked to half the screen's rate" :
           wine_nx_framegen ? "adaptive" : "off for now", info->extent.width, info->extent.height, fg->slot_count,
           info->screen.width, info->screen.height, fg->same_size ? "" : info->scale_size[1] ? " (two scaling passes)" : " (scaled)",
           fg->size[1][0], fg->size[1][1] );
    *ret = fg;
    return VK_SUCCESS;
}

void wine_nx_framegen_halt( struct wine_nx_framegen *fg )
{
    const struct funcs *vk;
    unsigned int i;

    if (!fg || wine_nx_framegen_stopped()) return;
    vk = &fg->device->vk;
    pthread_mutex_lock( &fg->lock );
    if (fg->halted)
    {
        pthread_mutex_unlock( &fg->lock );
        return;
    }
    fg->halted = 1;
    pthread_cond_broadcast( &fg->freed );
    pthread_mutex_unlock( &fg->lock );
    stop_thread( fg );
    /* An image kept for the refresh that does not come any more. */
    if (fg->has_image)
        vk->WaitForFences( fg->device->info.device, 1, &fg->jobs[fg->job_count % FG_JOBS].free, VK_TRUE, 100000000ull );
    if (fg->counted && !__atomic_sub_fetch( &active, 1, __ATOMIC_RELAXED )) __atomic_store_n( &shown_rate, 0, __ATOMIC_RELAXED );
    pthread_mutex_lock( &fg->device->lock );
    vk->QueueWaitIdle( fg->device->info.queue );
    pthread_mutex_unlock( &fg->device->lock );
    for (i = 0; i < fg->screen_count; i++)
    {
        vk->DestroyImageView( fg->device->info.device, fg->screen_view[i], NULL );
        fg->screen_view[i] = VK_NULL_HANDLE;
    }
}

void wine_nx_framegen_destroy( struct wine_nx_framegen *fg )
{
    const struct funcs *vk;
    struct wine_nx_framegen **link;
    VkDevice device;
    unsigned int i;

    if (!fg || wine_nx_framegen_stopped()) return;
    vk = &fg->device->vk;
    device = fg->device->info.device;
    pthread_mutex_lock( &live_lock );
    for (link = &live; *link && *link != fg; link = &(*link)->next) {}
    if (*link) *link = fg->next;
    pthread_mutex_unlock( &live_lock );
    wine_nx_framegen_halt( fg );
    /* Direct3D's present or OpenGL's swap may wait for its turn meanwhile. */
    pthread_mutex_lock( &fg->lock );
    for (i = 0; i < 200 && fg->watching; i++) wait_for( &fg->freed, &fg->lock, 5.0 );
    pthread_mutex_unlock( &fg->lock );
    /* The work on the program's own queue. */
    for (i = 0; i < fg->frame_count; i++)
        vk->WaitForFences( device, 1, &fg->slots[fg->frames[i].slot].fence, VK_TRUE, 1000000000ull );
    wine_nx_framegen_depth_forget( device );

    vk->DestroyBuffer( device, fg->counts, NULL );
    vk->FreeMemory( device, fg->counts_memory, NULL );
    vk->DestroyBuffer( device, fg->note, NULL );
    vk->FreeMemory( device, fg->note_memory, NULL );
    vk->DestroyBuffer( device, fg->label, NULL );
    vk->FreeMemory( device, fg->label_memory, NULL );
    vk->DestroyQueryPool( device, fg->queries, NULL );
    vk->DestroyDescriptorPool( device, fg->set_pool, NULL );
    vk->DestroyCommandPool( device, fg->work_pool, NULL );
    vk->DestroyCommandPool( device, fg->job_pool, NULL );
    for (i = 0; i < FG_JOBS; i++)
    {
        vk->DestroyFence( device, fg->jobs[i].fence, NULL );
        vk->DestroyFence( device, fg->jobs[i].free, NULL );
        vk->DestroyFence( device, fg->jobs[i].drawn, NULL );
        vk->DestroySemaphore( device, fg->jobs[i].acquired, NULL );
    }
    for (i = 0; i < FG_SCREEN; i++) vk->DestroySemaphore( device, fg->screen_done[i], NULL );
    for (i = 0; i < 2; i++) vk->DestroyPipeline( device, fg->scale[i], NULL );
    vk->DestroyPipelineLayout( device, fg->scale_layout, NULL );
    vk->DestroyDescriptorSetLayout( device, fg->scale_set_layout, NULL );
    vk->DestroySampler( device, fg->scale_sampler, NULL );
    vk->DestroyImageView( device, fg->made_linear, NULL );
    vk->DestroyImageView( device, fg->blurred_linear, NULL );
    arena_free( fg, &fg->arena );
    for (i = 0; i < fg->slot_count; i++)
    {
        vk->DestroyFence( device, fg->slots[i].fence, NULL );
        vk->DestroyImageView( device, fg->slots[i].linear, NULL );
        if (fg->from_outside) vk->DestroyImageView( device, fg->slots[i].picture.view, NULL );
        arena_free( fg, &fg->slots[i].arena );
    }
    pthread_cond_destroy( &fg->freed );
    pthread_mutex_destroy( &fg->lock );
    free( fg );
}

/* ------------------------------------------------------------------------- */
/* The runtime's side */

void wine_nx_framegen_configure( int mode )
{
    __atomic_store_n( &wine_nx_framegen, mode == WINE_NX_FRAMEGEN_LOCKED || mode == WINE_NX_FRAMEGEN_ADAPTIVE ?
                      mode : WINE_NX_FRAMEGEN_OFF, __ATOMIC_RELAXED );
}

void wine_nx_framegen_blur_configure( int strength )
{
    __atomic_store_n( &wine_nx_framegen_blur, strength < 0 || strength > WINE_NX_FRAMEGEN_BLUR_STRONG ? 0 : strength,
                      __ATOMIC_RELAXED );
}

int wine_nx_framegen_wanted( void )
{
    return __atomic_load_n( &wine_nx_framegen, __ATOMIC_RELAXED ) || __atomic_load_n( &wine_nx_framegen_blur, __ATOMIC_RELAXED );
}

int wine_nx_framegen_active( void )
{
    return __atomic_load_n( &active, __ATOMIC_RELAXED ) && !wine_nx_framegen_stopped();
}

unsigned int wine_nx_framegen_shown( void )
{
    return __atomic_load_n( &shown_rate, __ATOMIC_RELAXED );
}

int wine_nx_framegen_turn( int direct3d )
{
    struct wine_nx_framegen *fg;
    int ret = 0;

    if (!wine_nx_framegen_active()) return 0;
    pthread_mutex_lock( &live_lock );
    /* The one the program presents to, if it has more: the newest. */
    if ((fg = live)) pthread_mutex_lock( &fg->lock );
    pthread_mutex_unlock( &live_lock );
    if (!fg) return 0;
    if (!fg->failed && !fg->halted)
    {
        fg->hooked = wine_nx_framegen_now();
        /* The present before this did not know that it would be asked. */
        if (fg->begun_unasked && fg->begun_count == fg->begun_unasked) fg->begun_count--;
        fg->begun_unasked = 0;
        take_turn( fg, !direct3d );
        ret = 1;
    }
    pthread_mutex_unlock( &fg->lock );
    return ret;
}

/* More of a text, as far as there is room for it. */
static void __attribute__((format(printf, 4, 5))) add( char *text, size_t size, int *used, const char *format, ... )
{
    va_list args;
    int more;

    if (*used < 0 || (size_t)*used >= size) return;
    va_start( args, format );
    more = vsnprintf( text + *used, size - *used, format, args );
    va_end( args );
    *used = more < 0 ? more : *used + more;
}

static double sum_of( const double *parts, unsigned int first, unsigned int last )
{
    double sum = 0.0;

    while (first <= last) sum += parts[first++];
    return sum;
}

int wine_nx_framegen_report( char *line, size_t size )
{
    static const char *const modes[] = { "off", "locked", "adaptive" };
    static const char *const beginnings[] = { "the next was", "they were", "the one before was", "the second before was" };
    static const char *const told_by[] = { "h", "n", "b", "p", "q", "l", "t" };
    struct wine_nx_framegen *fg;
    struct framegen_ahead ahead;
    struct framegen_turn turns;
    struct stats stats;
    struct lately lately[FG_LATELY];
    double now = wine_nx_framegen_now(), seconds, period, looks, *work = stats.work, *picture = stats.picture, all, each, off[3];
    unsigned int making, pixels, outside, at_once, late, count, kind, best = 1, i;
    char buffer[600];
    int used = 0;

    pthread_mutex_lock( &live_lock );
    if (!(fg = live))
    {
        pthread_mutex_unlock( &live_lock );
        return 0;
    }
    pthread_mutex_lock( &fg->lock );
    stats = fg->stats;
    memset( &fg->stats, 0, sizeof(fg->stats) );
    fg->stats.since = now;
    turns = fg->turns;
    looks = fg->looks;
    ahead = fg->ahead;
    memset( fg->ahead.late, 0, sizeof(fg->ahead.late) );
    memset( fg->ahead.slipped, 0, sizeof(fg->ahead.slipped) );
    for (i = 2; i <= FRAMEGEN_WORLD_BEGUN; i++) if (fg->world.clocks[i].cost < fg->world.clocks[best].cost) best = i;
    off[0] = sqrt( fg->world.clocks[0].off );
    off[1] = sqrt( fg->world.clocks[best].off );
    off[2] = sqrt( framegen_world_likely( &fg->world, &kind )->off );
    count = fg->lately_count < FG_LATELY ? fg->lately_count : FG_LATELY;
    for (i = 0; i < count; i++) lately[i] = fg->lately[(fg->lately_count - count + i) % FG_LATELY];
    fg->lately_count = 0;
    period = fg->period;
    making = fg->making;
    pixels = (fg->info.extent.width / 8) * (fg->info.extent.height / 8);
    outside = fg->from_outside;
    pthread_mutex_unlock( &fg->lock );
    pthread_mutex_unlock( &live_lock );
    seconds = (now - stats.since) / 1000.0;
    if (!stats.frames || seconds < 0.1) return 0;

    at_once = stats.made + stats.own - stats.busy;
    for (i = late = 0; i < FRAMEGEN_AHEAD_PARTS; i++) late += ahead.late[i];
    add( line, size, &used, "[FRAMEGEN] %s, %s: %.1f of the program's frames a second shown as %.1f (%.1f made, %.1f its own), "
         "%u refreshes held, %u cuts, %u late, %u skipped; %.1f ms behind, begun %.1f ms ahead of a refresh every %.2f ms, done "
         "after %.1f, %.1f at most", modes[__atomic_load_n( &wine_nx_framegen, __ATOMIC_RELAXED )],
         making ? "making frames" : "none made now", stats.frames / seconds, (stats.made + stats.own) / seconds,
         stats.made / seconds, stats.own / seconds, stats.held, stats.cuts, stats.late, stats.skipped,
         stats.refreshes ? stats.behind / stats.refreshes : 0.0, ahead.lead, period, at_once ? stats.latency / at_once : 0.0,
         stats.longest );
    if (at_once && stats.over / at_once >= 0.05)
        add( line, size, &used, " (%.1f of it for what goes over the picture)", stats.over / at_once );
    if (stats.cuts)
        add( line, size, &used, "; the cuts were %.2f unlike the frame before, the other frames %.2f at most",
             stats.unlike / stats.cuts, stats.alike );
    if (stats.frames > 1 && stats.made + stats.own > 1)
        add( line, size, &used, "; its frames came %u, %u and %u ms apart, begun %u, %u and %u, and a picture showed its world "
             "%u, %u and %u ms on from the one before (a 20th at most, half, a 20th at least)",
             spread_part( stats.gaps, 0.05 ), spread_part( stats.gaps, 0.5 ), spread_part( stats.gaps, 0.95 ),
             spread_part( stats.begun, 0.05 ), spread_part( stats.begun, 0.5 ), spread_part( stats.begun, 0.95 ),
             spread_part( stats.steps, 0.05 ), spread_part( stats.steps, 0.5 ), spread_part( stats.steps, 0.95 ) );
    if (stats.busy)
        add( line, size, &used, "; %u were shown evenly a refresh later, as the screen had the image until %.1f ms after "
             "theirs, and %u refreshes went without a picture for that", stats.busy, stats.back / stats.busy, stats.let_go );
    if (late)
        add( line, size, &used, "; late by quarters of a refresh %u+%u+%u+%u+%u, and it kept its images after %u+%u+%u+%u+%u",
             ahead.late[0], ahead.late[1], ahead.late[2], ahead.late[3], ahead.late[4],
             ahead.slipped[0], ahead.slipped[1], ahead.slipped[2], ahead.slipped[3], ahead.slipped[4] );
    if (stats.hurried)
        add( line, size, &used, "; the program waited for a picture and was let go on %u times", stats.hurried );
    if (stats.switched) add( line, size, &used, "; from made frames to its own, or back, %u times", stats.switched );
    if (stats.behinds && stats.turns)
    {
        add( line, size, &used, "\n[FRAMEGEN] turns%s: %.1f ms from when the program begins a frame to the refresh it is for; it takes "
             "%.1f to draw one, the GPU %.1f; %u of %u were held for the GPU, %.1f ms on average, and begun %.1f early for it",
             late_as_can_be() ? "" : " (low latency off)", stats.behind_begun / stats.behinds,
             turns.spents ? framegen_turn_spends( &turns ) : 0.0, turns.each, stats.holds, stats.turns,
             stats.holds ? stats.hold / stats.holds : 0.0, FRAMEGEN_TURN_EARLY + turns.early );
        if (making && turns.turn && turns.readies >= FRAMEGEN_TURN_KNOWN)
            add( line, size, &used, "; all but the slowest are ready %.1f ms before they are looked for",
                 framegen_turn_wrap( looks - framegen_turn_takes( &turns, period ) - turns.phase, period ) );
        add( line, size, &used, "; %.1f ms later than they were at first", turns.moved );
    }

    /* The log cuts a line off after a thousand characters. */
    all = sum_of( picture, 0, PART_SHOW ) / (stats.pictures ? stats.pictures : 1);
    for (i = 0; i < PARTS; i++) work[i] /= stats.works ? stats.works : 1;
    for (i = 0; i < PICTURE_PARTS; i++)
    {
        const unsigned int of = i <= PART_MIX ? stats.pictures_made : i <= PART_BLUR ? stats.pictures_blurred : stats.pictures;

        picture[i] /= of ? of : 1;
    }
    if (stats.works || stats.pictures)
        add( line, size, &used, "\n[FRAMEGEN] the GPU's %.2f ms a frame (%.2f to look at it, %.2f + %.2f to search, %.2f for the "
             "fields; %.0f%% of the patches done again) and %.2f a picture (%.2f + %.2f to make one, %.2f to show it)",
             sum_of( work, 0, PART_FIELDS ), sum_of( work, 0, PART_LEVELS ), sum_of( work, PART_COARSE, PART_PATCH - 1 ),
             sum_of( work, PART_PATCH, PART_CHESS ), sum_of( work, PART_JUDGE, PART_FIELDS ),
             stats.seen ? 100.0 * stats.again / stats.seen : 0.0, all, picture[PART_CHOOSE], picture[PART_MIX], picture[PART_SHOW] );
    if (stats.pictures_blurred)
        add( line, size, &used, ", %.2f of motion blur in %u%% of them", sum_of( picture, PART_STREAK, PART_BLUR ),
             100 * stats.pictures_blurred / stats.pictures );
    if (stats.checks && pixels)
    {
        each = 3.0 * pixels * stats.checks;
        add( line, size, &used, "%s a made one is %.1f of 255 from the one before and %.1f from the one after, they %.1f apart, "
             "brightness %.0f", stats.works || stats.pictures ? ";" : "\n[FRAMEGEN]", stats.earlier / each, stats.later / each,
             stats.apart / each, stats.light / each );
    }
    if (stats.works)
    {
        add( line, size, &used, "\n[FRAMEGEN] its parts in microseconds: marks %.0f, overlay %.0f, levels %.0f + %.0f, search",
             1000 * work[PART_MARKS], 1000 * work[PART_OVERLAY], 1000 * work[PART_FINEST], 1000 * work[PART_LEVELS] );
        for (i = PART_COARSE; i < PART_PATCH; i++) add( line, size, &used, " %.0f +", 1000 * work[i] );
        add( line, size, &used, " (%.0f + %.0f + %.0f), judge %.0f, pace %.0f, fields %.0f", 1000 * work[PART_PATCH],
             1000 * work[PART_SLOPE], 1000 * work[PART_CHESS], 1000 * work[PART_JUDGE], 1000 * work[PART_PACE],
             1000 * work[PART_FIELDS] );
        if (stats.pictures_blurred)
            add( line, size, &used, ", blur %.0f + %.0f + %.0f", 1000 * picture[PART_STREAK], 1000 * picture[PART_REACH],
                 1000 * picture[PART_BLUR] );
    }
    if (__atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED ) && stats.seen)
    {
        if (outside) snprintf( buffer, sizeof(buffer), "%s", stats.near ? "OpenGL's window's" : "none that could be had" );
        else wine_nx_framegen_depth_report( buffer, sizeof(buffer) );
        add( line, size, &used, "\n[FRAMEGEN] the game's depth buffer: %s; it was there for %u of %u frames, the camera's motion came out "
             "of it for %u, and %.0f%% of the picture's parts went as that says", buffer, stats.near, stats.seen, stats.camera,
             stats.camera ? 100.0 * stats.fit / stats.camera : 0.0 );
    }
    if (stats.told)
        add( line, size, &used, "\n[FRAMEGEN] how far things went, seen in %u of %u frames, is %.2f off when they were handed "
             "over, %.2f off when %s begun and %.2f off tics of %.2f ms, as log2; the frames' moments are from the hand-over for "
             "%u, from beginnings for %u+%u+%u+%u, a limit of 30 a second for %u and tics for %u",
             stats.told, stats.seen, off[0], off[1], beginnings[best - 1], off[2], framegen_tics_long( kind ),
             stats.by[0], stats.by[1], stats.by[2], stats.by[3], stats.by[4], stats.by[5], stats.by[FRAMEGEN_WORLD_CLOCKS] );
    /* The latest of them one by one, for who wants to know how the game keeps
     * its time: ms after the one before as they were handed over, begun and
     * shown, what told that, and how much further things went, as log2. */
    for (i = 0; i < count && count > 1; i++)
    {
        if (!(i % FG_LINE)) add( line, size, &used, "\n[FRAMEGEN] frames handed over/begun/shown:" );
        add( line, size, &used, " %.1f/%.1f/%.1f/%s", lately[i].handed, lately[i].begun, lately[i].given, told_by[lately[i].by] );
        if (!isnan( lately[i].further )) add( line, size, &used, "%+.2f", lately[i].further );
    }
    return used;
}

void wine_nx_framegen_stop( void )
{
    struct wine_nx_framegen *fg;
    int i;

    __atomic_store_n( &stopped, 1, __ATOMIC_SEQ_CST );
    /* The program's threads are gone, and may have left with it held. */
    for (i = 0; i < 200 && pthread_mutex_trylock( &live_lock ); i++) sleep_for( 1.0 );
    for (fg = live; fg; fg = fg->next)
    {
        stop_thread( fg );
        /* Mesa's thread, if it waits for a picture. */
        pthread_cond_broadcast( &fg->freed );
    }
    if (i < 200) pthread_mutex_unlock( &live_lock );
}

int wine_nx_framegen_stopped( void )
{
    return __atomic_load_n( &stopped, __ATOMIC_ACQUIRE );
}
