/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Automatic refresh rate: in handheld mode the panel's refresh rate follows
 * the game's frame rate, in steps of 5 Hz from 45 Hz on an OLED (40 Hz on the
 * other models) to 60 Hz. A game at 50 frames a second is then shown at 50 Hz,
 * each frame for one refresh, where at 60 Hz every fifth frame would stay on
 * the screen twice, about ten jumps a second. The panel cannot change its rate
 * with every frame as a variable refresh screen does: SaltyNX sets it (the
 * runtime's bridge, saltynx.c, asks with command 11, as for FPSLocker's
 * display sync), and an OLED is a little darker at a lower rate, so the rate
 * changes seldom:
 * - Down soon: a game under the rate for a second gets the highest step it
 *   keeps up with (47 frames a second: 45 Hz).
 * - Up only with room: at the rate, the game's own time for a frame (outside
 *   the waits for the screen, winnx_opengl.c's for OpenGL and wined3d) says
 *   how far it could go; with 8% to spare, after two seconds, it goes there.
 *   Where that time is not measured (DXVK, Vulkan), one step is tried after
 *   five seconds at the rate.
 * - A step up the game does not keep up with is undone, and from then on
 *   steps go one at a time. Where the game's own time was measured, that
 *   rate is not tried again for five minutes unless the game has become
 *   lighter (its own time a tenth shorter): a game whose GPU is the slower
 *   part has room by its own time that its GPU does not give. Where it was
 *   not, it is tried again after 30 seconds, twice as long each time, up to
 *   five minutes. A step down holds for ten seconds at least.
 * - Under the lowest step, a rate twice or three times the game's shows every
 *   frame evenly (30 frames a second at 60 Hz) and is taken; otherwise the
 *   lowest.
 * - A load or a pause (under 15 frames a second) decides nothing.
 * Pure, so tests/refresh_auto.c runs it on a computer. Times in milliseconds.
 */
#ifndef WINE_NX_REFRESH_AUTO_H
#define WINE_NX_REFRESH_AUTO_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REFRESH_AUTO_STEP          5
#define REFRESH_AUTO_HIGH          60
#define REFRESH_AUTO_LOW_OLED      45
#define REFRESH_AUTO_LOW_LCD       40
/* After a change: the second of frames the rate is counted over is the new
 * rate's by then. */
#define REFRESH_AUTO_SETTLE_MS     1500
/* Under the rate this long: a lower one. */
#define REFRESH_AUTO_DOWN_MS       1000
/* At the rate with room measured for more this long: up. */
#define REFRESH_AUTO_UP_MS         2000
/* At the rate with nothing measured this long: one step tried. */
#define REFRESH_AUTO_PROBE_MS      5000
/* No step up within this of a step down. */
#define REFRESH_AUTO_DWELL_MS      10000
/* A step up undone within this was one too many. */
#define REFRESH_AUTO_FAILED_MS     20000
/* A rate undone, not measured, not tried for this; twice as long each time,
 * up to, which is also how long one measured is not tried. */
#define REFRESH_AUTO_BACKOFF_MS    30000
#define REFRESH_AUTO_BACKOFF_MOST_MS 300000
/* Below: a load, a menu at its own pace or a pause; nothing decided. */
#define REFRESH_AUTO_SLOW_FPS      15.0f
/* Frames a second under the rate that are still at it. */
#define REFRESH_AUTO_TOLERANCE     1.5f
/* Of a frame at the higher rate, the most the game's own time may take: 92%. */
#define REFRESH_AUTO_ROOM_PERCENT  92

struct refresh_auto
{
    int low;              /* the lowest rate: 45 on an OLED, 40 on the other models */
    int rate;             /* the rate it wants; 0 before the first look */
    int changed_ever;     /* it changed the rate, */
    int64_t changed;      /* last then */
    int raised_from;      /* the rate before its last step up, while that may be undone; 0 none */
    int is_below;         /* the game is under the rate, */
    int64_t below;        /* since then */
    int is_capped;        /* it is at the rate, a step up allowed, */
    int64_t capped;       /* since then */
    unsigned int work_most; /* the most of the game's own time for a frame since then, us; 0 not measured */
    unsigned int raised_work; /* work_most at that step up; 0 not measured */
    int hold_set;         /* no step up */
    int64_t hold;         /* before this */
    int ceiling;          /* a rate undone, not tried */
    int64_t ceiling_until;/* before this, */
    unsigned int ceiling_work; /* unless the game's own time is a tenth under this; 0 not measured */
    int64_t backoff;      /* how long the next rate undone, not measured, is not tried */
    int stepwise;         /* a step up was undone: one step at a time from here */
    unsigned int changes, undone;  /* counted */
    char why[128];        /* what the last change was for */
};

static inline void refresh_auto_init( struct refresh_auto *ra, int low )
{
    memset( ra, 0, sizeof(*ra) );
    ra->low = low == REFRESH_AUTO_LOW_LCD ? REFRESH_AUTO_LOW_LCD : REFRESH_AUTO_LOW_OLED;
    ra->backoff = REFRESH_AUTO_BACKOFF_MS;
}

/* The steps between low and 60 Hz, a rate rounded down to one. */
static inline int refresh_auto_step( int low, int rate )
{
    rate -= rate % REFRESH_AUTO_STEP;
    return rate < low ? low : rate > REFRESH_AUTO_HIGH ? REFRESH_AUTO_HIGH : rate;
}

/* The rate for a game at fps, which it keeps up with: the highest step at or
 * under it (half a frame a second given for the count); under the lowest, a
 * step twice or three times it (within 3%), as 60 Hz for 30 frames a second,
 * else the lowest. */
static inline int refresh_auto_fit( int low, float fps )
{
    int rate, k;

    if (fps >= (float)low - 0.5f) return refresh_auto_step( low, (int)(fps + 0.5f) );
    for (rate = REFRESH_AUTO_HIGH; rate >= low; rate -= REFRESH_AUTO_STEP)
        for (k = 2; k <= 3; k++)
        {
            float off = (float)rate - (float)k * fps;

            if (off < 0) off = -off;
            if (off * 100.0f <= 3.0f * (float)rate) return rate;
        }
    return low;
}

/* Whether a game whose own time for a frame is at most work us has room for
 * rate: within REFRESH_AUTO_ROOM_PERCENT of its frame. */
static inline int refresh_auto_room( unsigned int work, int rate )
{
    return work && (uint64_t)work * (uint64_t)rate * 100u <= (uint64_t)REFRESH_AUTO_ROOM_PERCENT * 1000000u;
}

/* Forgets what it was waiting for (the game left handheld mode, FPSLocker
 * took over, the setting went off); the next look starts from the panel. */
static inline void refresh_auto_reset( struct refresh_auto *ra )
{
    refresh_auto_init( ra, ra->low );
}

/* A look, ten times a second: at now, the game showed fps frames a second over
 * the last second, the panel runs at panel Hz (0 not known), and the game's
 * own time for a frame is work us (0 not measured). The rate it wants is
 * ra->rate; returns 1 when that changed now, with ra->why saying why. */
static inline int refresh_auto_tick( struct refresh_auto *ra, int64_t now, float fps, int panel, unsigned int work )
{
    int shown, want, up;

    if (!ra->rate) ra->rate = panel ? refresh_auto_step( ra->low, panel ) : REFRESH_AUTO_HIGH;
    /* The rate in effect: the panel's, until it has followed. */
    shown = panel >= ra->low && panel <= REFRESH_AUTO_HIGH ? panel : ra->rate;
    if (ra->changed_ever && now - ra->changed < REFRESH_AUTO_SETTLE_MS) return 0;
    if (ra->raised_from && now - ra->changed >= REFRESH_AUTO_FAILED_MS)
    {
        /* The step up held. */
        if (ra->ceiling && ra->rate >= ra->ceiling) ra->ceiling = 0;
        ra->raised_from = 0;
        ra->backoff = REFRESH_AUTO_BACKOFF_MS;
        ra->stepwise = 0;
    }
    if (fps < REFRESH_AUTO_SLOW_FPS)
    {
        ra->is_below = ra->is_capped = 0;
        ra->work_most = 0;
        return 0;
    }
    if (fps < (float)shown - REFRESH_AUTO_TOLERANCE)
    {
        /* Under the rate: frames stay on the screen twice now and then. */
        ra->is_capped = 0;
        ra->work_most = 0;
        want = refresh_auto_fit( ra->low, fps );
        if (want == ra->rate)
        {
            /* Already there, or asked for (the lowest step, or the panel
             * still to follow). */
            ra->is_below = 0;
            return 0;
        }
        if (!ra->is_below)
        {
            ra->is_below = 1;
            ra->below = now;
        }
        if (now - ra->below < REFRESH_AUTO_DOWN_MS) return 0;
        if (want < ra->rate && ra->raised_from)
        {
            /* The step up was too much: back, and that rate not tried for a
             * while. */
            int64_t wait = ra->raised_work ? REFRESH_AUTO_BACKOFF_MOST_MS : ra->backoff;

            snprintf( ra->why, sizeof(ra->why), "the game did not keep up with %d Hz (%.1f FPS); %d Hz not tried "
                      "for %d s%s", ra->rate, fps, ra->rate, (int)(wait / 1000),
                      ra->raised_work ? " unless the game gets lighter" : "" );
            ra->ceiling = ra->rate;
            ra->ceiling_until = now + wait;
            ra->ceiling_work = ra->raised_work;
            if (!ra->raised_work)
                ra->backoff = ra->backoff * 2 < REFRESH_AUTO_BACKOFF_MOST_MS ? ra->backoff * 2
                                                                             : REFRESH_AUTO_BACKOFF_MOST_MS;
            ra->stepwise = 1;
            ra->undone++;
        }
        else if (want > fps + 0.5f)
            snprintf( ra->why, sizeof(ra->why), "the game at %.1f FPS, each frame for %d refreshes", fps,
                      (int)((float)want / fps + 0.5f) );
        else snprintf( ra->why, sizeof(ra->why), "the game at %.1f FPS", fps );
        if (want < ra->rate && (!ra->hold_set || ra->hold < now + REFRESH_AUTO_DWELL_MS))
        {
            ra->hold_set = 1;
            ra->hold = now + REFRESH_AUTO_DWELL_MS;
        }
        ra->raised_from = 0;
        ra->rate = want;
        ra->changed_ever = 1;
        ra->changed = now;
        ra->is_below = 0;
        ra->changes++;
        return 1;
    }
    /* At the rate. */
    ra->is_below = 0;
    if (shown != ra->rate) ra->rate = shown;
    if (shown >= REFRESH_AUTO_HIGH || (ra->hold_set && now < ra->hold))
    {
        ra->is_capped = 0;
        ra->work_most = 0;
        return 0;
    }
    if (!ra->is_capped)
    {
        ra->is_capped = 1;
        ra->capped = now;
        ra->work_most = 0;
    }
    if (work > ra->work_most) ra->work_most = work;
    up = 0;
    if (ra->work_most)
    {
        /* The game's own time says how far it could go. */
        if (now - ra->capped < REFRESH_AUTO_UP_MS) return 0;
        for (want = REFRESH_AUTO_HIGH; want > shown; want -= REFRESH_AUTO_STEP)
            if (refresh_auto_room( ra->work_most, want ))
            {
                up = want;
                break;
            }
        if (!up)
        {
            /* No room: watched again from here, so a while of it later counts. */
            ra->capped = now;
            ra->work_most = work;
            return 0;
        }
        if (ra->stepwise && up > shown + REFRESH_AUTO_STEP) up = shown + REFRESH_AUTO_STEP;
    }
    else
    {
        /* Nothing says how far: one step tried. */
        if (now - ra->capped < REFRESH_AUTO_PROBE_MS) return 0;
        up = shown + REFRESH_AUTO_STEP;
    }
    /* Not a rate undone, for a while, unless the game became lighter. */
    if (ra->ceiling && now < ra->ceiling_until && up >= ra->ceiling &&
        !(ra->work_most && ra->ceiling_work && (uint64_t)ra->work_most * 10u <= (uint64_t)ra->ceiling_work * 9u))
    {
        up = ra->ceiling - REFRESH_AUTO_STEP;
        if (up <= shown)
        {
            ra->capped = now;
            ra->work_most = work;
            return 0;
        }
    }
    if (ra->work_most)
        snprintf( ra->why, sizeof(ra->why), "room for %d Hz: the game's own time a frame at most %.1f ms", up,
                  ra->work_most / 1000.0 );
    else
        snprintf( ra->why, sizeof(ra->why), "trying %d Hz: the game kept up with %d Hz for %d s, its own time a "
                  "frame not measured", up, shown, REFRESH_AUTO_PROBE_MS / 1000 );
    ra->raised_work = ra->work_most;
    ra->raised_from = shown;
    ra->rate = up;
    ra->changed_ever = 1;
    ra->changed = now;
    ra->is_capped = 0;
    ra->work_most = 0;
    ra->changes++;
    return 1;
}

#endif /* WINE_NX_REFRESH_AUTO_H */
