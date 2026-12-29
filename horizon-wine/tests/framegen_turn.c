/* When a program's next frame may begin while its frames go through frame
 * generation (source/framegen_turn.h). Each part on its own first; then all of
 * it, with a program, the thread of its driver, the GPU, the pictures' thread
 * and a 60 Hz panel in memory, as source/framegen.c has them. The games are
 * those of the logs: one whose GPU just keeps up with the screen and that was
 * slower once, for a quarter of a second; one whose GPU does not keep up; some
 * held to 30 frames a second; one whose frames are shown as they come; and
 * some that are as fast as the processor lets them. With the turns moving what
 * the player does shows sooner in the first few, and none of them has fewer
 * frames or shows more of them twice.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
 *      -I source tests/framegen_turn.c -o /tmp/framegen_turn -lm
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framegen_pace.h"
#include "framegen_turn.h"

#define PERIOD (1000.0 / 59.94)

static unsigned int seed;

/* 0 to 1, the same each run. */
static double rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0xffff) / 65535.0;
}

/* About -1 to 1, mostly near 0. */
static double noise(void)
{
    return (rnd() + rnd() + rnd() + rnd() - 2.0) * 0.86;
}

static int near( double a, double b, double by )
{
    return fabs( a - b ) <= by;
}

/* ------------------------------------------------------------------------- */
/* Each part */

static void test_spends(void)
{
    struct framegen_turn t;
    double now = 1000.0;
    unsigned int i;

    framegen_turn_restart( &t );
    assert( framegen_turn_spends( &t ) == FRAMEGEN_TURN_PAUSE );   /* not known: nothing is held for it */
    /* The first time it is asked nobody knows when that frame was begun. */
    framegen_turn_asked( &t, now );
    assert( !t.spents );
    for (i = 0; i < 3 * FRAMEGEN_TURN_SPENT; i++)
    {
        framegen_turn_goes( &t, now, 0 );
        now += i % 32 == 7 ? 25.0 : 9.0 + 0.01 * (i % 10);
        framegen_turn_asked( &t, now );
        now += 3.0;
    }
    /* Two of the last 64 took 25: that is no reason to begin all so early. */
    assert( near( framegen_turn_spends( &t ), 9.09, 0.001 ) );
    /* It has loaded something: what was before does not count. */
    framegen_turn_goes( &t, now, 0 );
    framegen_turn_asked( &t, now + 2.0 * FRAMEGEN_TURN_PAUSE );
    assert( !t.spents );
}

static void test_under_way(void)
{
    struct framegen_turn t;
    int64_t drawn, off = 0;
    unsigned int i, said = 0;

    /* It hands its frames over itself. */
    framegen_turn_restart( &t );
    for (drawn = 1; drawn < 300; drawn++) assert( !framegen_turn_under_way( &t, drawn, drawn ) );
    /* A thread of its driver's does: the latest is on its way when the program
     * asks for the next one's turn, and not a little later. */
    for (; drawn < 600; drawn++)
    {
        assert( framegen_turn_under_way( &t, drawn, drawn - 1 ) == 1 );
        assert( framegen_turn_under_way( &t, drawn, drawn ) == 0 );
    }
    /* A frame that is never shown leaves the two one apart: only for a while
     * is one taken to be on its way that is not. */
    for (off = 1, i = 0; i < 4 * FRAMEGEN_TURN_COUNTED; i++, drawn++)
    {
        said += framegen_turn_under_way( &t, drawn + off, drawn );
        if (i > 2 * FRAMEGEN_TURN_COUNTED) assert( !framegen_turn_under_way( &t, drawn + off, drawn ) );
    }
    assert( said && said <= 2 * FRAMEGEN_TURN_COUNTED );
    /* And one that is shown twice is known at once. */
    assert( !framegen_turn_under_way( &t, drawn + 1, drawn + 1 ) && framegen_turn_under_way( &t, drawn + 2, drawn + 1 ) );
}

static void test_gpu(void)
{
    struct framegen_turn t;
    double handed[3], now = 0.0, early;
    unsigned int i;

    framegen_turn_restart( &t );
    handed[0] = 5.0;
    assert( framegen_turn_gpu( &t, 6.0, handed, 1 ) == 6.0 );      /* nothing is known of the GPU */
    /* It takes 10 ms for each, whether it waited for the frame or that for it. */
    for (i = 0; i < 40; i++, now += 10.0) framegen_turn_done( &t, i % 2 ? now - 4.0 : now, now + 10.0 );
    assert( near( t.each, 10.0, 1e-9 ) && t.done == now );
    for (i = 0; i < FRAMEGEN_TURN_SPENT; i++)
    {
        framegen_turn_goes( &t, i * 20.0, 0 );
        framegen_turn_asked( &t, i * 20.0 + 6.0 );
    }
    /* It has nothing left to do. */
    assert( framegen_turn_gpu( &t, now, handed, 0 ) == now );
    /* It has two: the next is to arrive as it is done with them. */
    handed[0] = now - 2.0;
    handed[1] = now + 1.0;
    assert( near( framegen_turn_gpu( &t, now + 1.0, handed, 2 ), now + 20.0 - 6.0 - FRAMEGEN_TURN_EARLY, 1e-9 ) );
    /* It is out of work before that one comes. */
    handed[0] = now + 7.0;
    assert( near( framegen_turn_gpu( &t, now + 7.0, handed, 1 ), now + 17.0 - 6.0 - FRAMEGEN_TURN_EARLY, 1e-9 ) );
    /* It takes longer than ever before for the first. */
    handed[0] = now;
    handed[1] = now + 1.0;
    assert( near( framegen_turn_gpu( &t, now + 50.0, handed, 2 ), now + 60.0 - 6.0 - FRAMEGEN_TURN_EARLY, 1e-9 ) );
    /* The program is slower than the GPU: it is never held. */
    for (i = 0; i < FRAMEGEN_TURN_SPENT; i++)
    {
        framegen_turn_goes( &t, i * 20.0, 0 );
        framegen_turn_asked( &t, i * 20.0 + 16.0 );
    }
    handed[0] = now;
    assert( framegen_turn_gpu( &t, now, handed, 1 ) < now );

    /* It had nothing to do, and the program had not been held for it. */
    framegen_turn_done( &t, now + 3.0, now + 13.0 );
    now += 13.0;
    assert( t.early == 0.0 );
    /* It had been: the next ones begin earlier, by as much, but not by a lot at once. */
    framegen_turn_goes( &t, now, 1 );
    framegen_turn_done( &t, now + 1.0, now + 11.0 );
    now += 11.0;
    assert( near( t.early, 1.0, 1e-9 ) );
    early = framegen_turn_gpu( &t, now, handed, 1 );
    framegen_turn_done( &t, now + 30.0, now + 40.0 );
    now += 40.0;
    handed[0] = now;
    assert( near( t.early, 0.99 + FRAMEGEN_TURN_LEARN, 1e-9 ) && framegen_turn_gpu( &t, now, handed, 1 ) < early + 40.0 );
    /* What it waits for does not keep growing, and goes again. */
    for (i = 0; i < 40; i++, now += 40.0)
    {
        framegen_turn_goes( &t, now, 1 );
        framegen_turn_done( &t, now + 30.0, now + 40.0 );
    }
    assert( t.early == FRAMEGEN_TURN_EARLIEST );
    for (i = 0; i < 400; i++, now += 10.0) framegen_turn_done( &t, now, now + 10.0 );
    assert( t.early < 1.0 );
    /* The clocks have moved apart. */
    framegen_turn_unknown( &t );
    assert( framegen_turn_gpu( &t, now, handed, 1 ) == now );
}

/* Turns of a program held to every stride-th refresh, for whose frames it is
 * looked at -4 ms from a refresh on, and that are ready so long after a turn. */
static double turns( struct framegen_turn *t, double *now, unsigned int frames, int stride, int making, double takes, double off )
{
    double at = *now, vsync, before = t->phase, by;
    unsigned int i;

    for (i = 0; i < frames; i++)
    {
        vsync = PERIOD * floor( *now / PERIOD );
        at = framegen_turn_next( t, *now, vsync, PERIOD, stride, 1, making, -4.0 );
        assert( at >= *now && at < *now + (stride + 0.6) * PERIOD );
        by = framegen_turn_wrap( t->phase - before, PERIOD );
        if (i) assert( by <= (making ? FRAMEGEN_TURN_ANEW : FRAMEGEN_TURN_LATER) + 1e-6 && by >= -FRAMEGEN_TURN_ANEW - 1e-6 );
        before = t->phase;
        framegen_turn_goes( t, at, 0 );
        framegen_turn_ready( t, takes + off * noise(), PERIOD );
        *now = at + 6.0;
        framegen_turn_asked( t, *now );
    }
    return at;
}

static void test_screen(void)
{
    struct framegen_turn t;
    double now, at, vsync, phase;
    unsigned int from, i;

    /* Wherever in a refresh the first one began, they get to where the frames
     * are ready just before they are looked for, and stay there. */
    for (from = 0; from < 16; from++)
    {
        framegen_turn_restart( &t );
        now = 1000.0 * PERIOD + from;
        turns( &t, &now, 60, from % 2 ? 2 : 1, 1, 21.0, 0.0 );
        assert( near( framegen_turn_wrap( t.phase + 21.0 + 4.0 + FRAMEGEN_TURN_MARGIN, PERIOD ), 0.0, 0.01 ) );
        phase = t.phase;
        turns( &t, &now, 100, from % 2 ? 2 : 1, 1, 21.0, 0.0 );
        assert( near( framegen_turn_wrap( t.phase - phase, PERIOD ), 0.0, 0.01 ) );
        /* Some take longer than others: nearly all are in time. */
        turns( &t, &now, 600, from % 2 ? 2 : 1, 1, 21.0, 1.5 );
        phase = framegen_turn_wrap( t.phase + 21.0 + 4.0 + FRAMEGEN_TURN_MARGIN, PERIOD );
        assert( phase < -0.5 && phase > -2.0 );
    }
    /* They are not asked to move. */
    framegen_turn_restart( &t );
    now = 1000.0 * PERIOD + 3.0;
    for (i = 0; i < 100; i++)
    {
        at = framegen_turn_next( &t, now, PERIOD * floor( now / PERIOD ), PERIOD, 1, 0, 1, -4.0 );
        assert( near( framegen_turn_wrap( at - 3.0, PERIOD ), 0.0, 1e-6 ) );
        framegen_turn_ready( &t, 21.0, PERIOD );
        now = at + 6.0;
    }
    /* A frame that is a little late leaves the next one that much less. */
    vsync = PERIOD * floor( now / PERIOD );
    at = framegen_turn_next( &t, now, vsync, PERIOD, 1, 0, 1, -4.0 );
    now = at + 1.3 * PERIOD;
    vsync = PERIOD * floor( now / PERIOD );
    assert( framegen_turn_next( &t, now, vsync, PERIOD, 1, 0, 1, -4.0 ) == now );
    now += 0.2 * PERIOD;
    vsync = PERIOD * floor( now / PERIOD );
    at = framegen_turn_next( &t, now, vsync, PERIOD, 1, 0, 1, -4.0 );
    assert( near( framegen_turn_wrap( at - 3.0, PERIOD ), 0.0, 1e-6 ) && at < now + PERIOD );
    /* One that is much too late begins a new row there. */
    now = at + 1.9 * PERIOD;
    vsync = PERIOD * floor( now / PERIOD );
    assert( framegen_turn_next( &t, now, vsync, PERIOD, 1, 0, 1, -4.0 ) == now && near( t.phase, now - vsync, 1e-6 ) &&
            t.quick == FRAMEGEN_TURN_QUICK );
    /* A program that is not held, and a screen nobody knows of. */
    assert( framegen_turn_next( &t, now + 1.0, vsync, PERIOD, 0, 1, 1, -4.0 ) == now + 1.0 );
    assert( framegen_turn_next( &t, now + 1.0, vsync, 0.0, 1, 1, 1, -4.0 ) == now + 1.0 );
}

/* A frame of a program whose frames are shown as they come, one at each
 * refresh: it takes so long for one, and the one that is shown meanwhile had
 * waited so long. */
static void as_they_come( struct framegen_turn *t, double *now, double takes, double waited )
{
    framegen_turn_asked( t, *now );
    *now = framegen_turn_next( t, *now, PERIOD * floor( *now / PERIOD ), PERIOD, 1, 1, 0, -4.0 );
    framegen_turn_goes( t, *now, 0 );
    framegen_turn_waited( t, waited, t->moved );
    *now += takes;
}

static void test_waits(void)
{
    struct framegen_turn t;
    double now, moved, waited;
    unsigned int i;

    /* The one that waits least waits 7 ms: they begin that much later, but for
     * a little, and a little at a time. */
    framegen_turn_restart( &t );
    now = 1000.0 * PERIOD + 2.0;
    for (i = 0; i < 400; i++)
    {
        waited = 7.0 + 3.0 * rnd() - t.moved;
        assert( waited > 0.9 );
        moved = t.moved;
        as_they_come( &t, &now, 6.0, waited );
        assert( t.moved >= moved && t.moved <= moved + FRAMEGEN_TURN_LATER );
        if (i < FRAMEGEN_TURN_WAITS) assert( t.moved == 0.0 );
    }
    assert( near( t.moved, 7.0 - FRAMEGEN_TURN_MARGIN, 0.2 ) );
    /* After one that was nearly late they do not move for as long as it counts. */
    framegen_turn_waited( &t, 0.4, t.moved );
    for (i = 0, moved = t.moved; i < FRAMEGEN_TURN_WAITS * (FRAMEGEN_TURN_TIMES - 1); i++) as_they_come( &t, &now, 6.0, 9.0 );
    assert( t.moved == moved );
    for (i = 0; i < 3 * FRAMEGEN_TURN_WAITS; i++) as_they_come( &t, &now, 6.0, 9.0 - (t.moved - moved) );
    assert( near( t.moved, moved + 8.0, 0.2 ) );
    /* Nor after one that a refresh had to go without. */
    framegen_turn_nothing( &t );
    for (i = 0, moved = t.moved; i < FRAMEGEN_TURN_WAITS * (FRAMEGEN_TURN_TIMES - 1); i++) as_they_come( &t, &now, 6.0, 9.0 );
    assert( t.moved == moved && !t.nothing );
    for (i = 0; i < 3 * FRAMEGEN_TURN_WAITS; i++) framegen_turn_waited( &t, 9.0, t.moved );
    assert( framegen_turn_later( &t ) == FRAMEGEN_TURN_LATER );
    /* Nor for a program that is as fast as it can be. */
    for (i = 0, moved = t.moved; i < 200; i++) as_they_come( &t, &now, 1.02 * PERIOD, 14.0 );
    assert( t.moved <= moved + FRAMEGEN_TURN_SLOWEST * FRAMEGEN_TURN_LATER );
    /* What is known of it is not, once others are made between them, or no more. */
    framegen_turn_switched( &t );
    assert( framegen_turn_later( &t ) == 0.0 );
}

/* ------------------------------------------------------------------------- */
/* All of it */

#define STEP        0.05        /* ms */
#define FRAMES      3000
#define REFRESHES   3000
#define KEPT        7           /* pictures the program has to draw in */

struct game
{
    const char *name;
    int making;                 /* 0 its frames as they come, 1 locked to half the screen's rate, 2 adaptive */
    double cpu, cpu_varies;     /* what a frame takes the program, in ms, */
    double driver;              /* the thread of its driver after it, */
    double gpu, gpu_varies;     /* and the GPU, with the search */
    double picture;             /* a picture takes it */
    double hiccups;             /* so many of the frames take 20 to 45 ms longer */
    double slow;                /* from that second on the GPU takes 25 ms longer for a frame, for a quarter of one */
    /* What is asked of it: ms less from its beginning to the screen, and refreshes held in ten seconds at most. */
    double sooner, held;
};

struct result { double fps, latency, held; };

struct frame
{
    double turn, began, moved, handed, left, done, stamp;
};

static struct result play( const struct game *g, int moves, double seconds )
{
    enum { HELD, WANTS, DRAWS };                        /* the program */
    enum { SLEEPS, WAITS, CHOOSES, MAKES, DONE };       /* the pictures' thread */
    static struct frame f[FRAMES];
    static double handing[FRAMES], shows[REFRESHES];        /* the program's moment that each refresh shows */
    struct framegen_pace pace;
    struct framegen_ahead ahead;
    struct framegen_turn t;
    struct result ret = { 0 };
    double now, vsync, until, h[KEPT + 1], cpu_drifts = 0.0, gpu_drifts = 0.0;
    int state = HELD, drawn = 0, handed = 0, first = 0, making = g->making != 0, steps = 1, i;
    double go = 5.0, asked = 0.0, ends = 0.0;
    /* the GPU: 0 the program's frames, 1 the pictures */
    double slice = 0.0, changes = 0.0, left = 0.0, from = 0.0;
    int at_work = 0, done = 0, wanted = 0;
    /* the pictures' thread and the screen */
    double wake, at = PERIOD, looks = -5.0, woke = 0.0, back = 0.0, done_at = 0.0, part = 0.0, shown_part = 0.0, screen[4] = { 0 };
    int thread = SLEEPS, busy = 0, kept = 0, has_image = 0, shown = -1, chosen = 0, looked = 0, queued = 0;

    memset( f, 0, sizeof(f) );
    for (i = 0; i < REFRESHES; i++) shows[i] = -1.0;
    framegen_pace_restart( &pace );
    framegen_ahead_restart( &ahead );
    framegen_turn_restart( &t );
    wake = at - ahead.lead;
    for (now = 0.0; now < seconds * 1000.0 && drawn < FRAMES - 2; now += STEP)
    {
        vsync = floor( now / PERIOD ) * PERIOD;

        /* The program: held till its turn, waits for a picture to draw in, draws. */
        if (state == HELD)
        {
            until = go;
            if (moves && drawn)
            {
                unsigned int count = 0;

                for (i = done; i < handed; i++) h[count++] = f[i].handed;
                if (framegen_turn_under_way( &t, drawn, handed )) h[count++] = now;
                until = framegen_turn_gpu( &t, now, h, count );
                if (count > 2) until = now + 1.0;
                if (until < go) until = go;
            }
            if (now >= until)
            {
                framegen_turn_goes( &t, now, now > go + STEP && now > asked + STEP );
                f[drawn].turn = t.turn;
                f[drawn].began = now;
                f[drawn].moved = t.moved;
                state = WANTS;
            }
        }
        if (state == WANTS)
        {
            int waiting = 0;

            for (i = first; i < handed; i++) waiting += i > shown;
            if (drawn - first + 1 < KEPT && (g->making || waiting < 3))
            {
                cpu_drifts = 0.98 * cpu_drifts + 0.12 * noise() * g->cpu_varies;
                ends = now + fmax( 2.0, g->cpu + cpu_drifts + 0.8 * g->cpu_varies * noise() );
                if (rnd() < g->hiccups) ends += 20.0 + 25.0 * rnd();
                state = DRAWS;
            }
        }
        else if (state == DRAWS && now >= ends)
        {
            handing[drawn] = now + g->driver * (0.7 + 0.6 * rnd());
            if (drawn && handing[drawn] < handing[drawn - 1] + 0.2) handing[drawn] = handing[drawn - 1] + 0.2;
            drawn++;
            asked = now;
            framegen_turn_asked( &t, now );
            go = framegen_turn_next( &t, now, vsync, PERIOD, g->making == 1 ? 2 : 1, moves, making, looks );
            state = HELD;
        }

        /* Its driver's thread. */
        if (handed < drawn && now >= handing[handed])
        {
            struct frame *n = &f[handed++];
            const int before = making;

            n->handed = now;
            gpu_drifts = 0.98 * gpu_drifts + 0.12 * noise() * g->gpu_varies;
            n->left = fmax( 1.0, g->gpu + gpu_drifts + 0.8 * g->gpu_varies * noise() );
            if (g->slow && now > g->slow * 1000.0 && now < g->slow * 1000.0 + 250.0) n->left += 25.0;
            n->stamp = framegen_pace_frame( &pace, now );
            making = framegen_pace_making( &pace, PERIOD );
            if (g->making < 2) making = g->making;
            if (before != making)
            {
                pace.running = 0;
                framegen_turn_switched( &t );
            }
            steps = framegen_pace_steps( &pace, PERIOD, g->making == 1 ? 2 : 1 );
        }

        /* The GPU: two channels take turns of some two ms. */
        if (changes > 0.0) changes -= STEP;
        else
        {
            const int frames = done < handed, pictures = wanted && now >= from;

            if (at_work ? frames && (!pictures || slice <= 0.0) : pictures && (!frames || slice <= 0.0))
            {
                at_work = !at_work;
                changes = STEP;
                slice = 2.0;
            }
            else if (slice <= 0.0) slice = 2.0;
            if (changes > 0.0) {}
            else if (!at_work && frames)
            {
                slice -= STEP;
                if ((f[done].left -= STEP) <= 0.0)
                {
                    f[done].done = now;
                    framegen_turn_done( &t, f[done].handed, now );
                    framegen_turn_ready( &t, now - f[done].turn, PERIOD );
                    done++;
                }
            }
            else if (at_work && pictures)
            {
                slice -= STEP;
                if ((left -= STEP) <= 0.0)
                {
                    wanted = 0;
                    done_at = now;
                }
            }
        }

        /* The pictures' thread (refresh() in framegen.c): it sleeps until it is
         * time, waits for the screen's image, and then for the GPU. */
        if (thread == SLEEPS && now >= wake)
        {
            woke = now;
            kept = ahead.stuck > 0;
            back = queued < 3 ? 0.0 : screen[(queued - 2) % 4];
            busy = !has_image && back > now;
            thread = CHOOSES;
            if (busy && kept)
            {
                thread = WAITS;
                if ((has_image = framegen_ahead_let_go( &ahead, at )))
                {
                    if (making) framegen_pace_slip( &pace, PERIOD );
                    thread = DONE;
                }
            }
        }
        if (thread == WAITS && now >= back + 0.1) thread = CHOOSES;
        if (thread == CHOOSES)
        {
            double stamps[KEPT], moment;
            int ready = 0, choice = 0, show;

            while (first + ready < done) ready++;
            looks += (looked++ < 8 ? 0.5 : 0.1) * (now - at - looks);
            part = 0.0;
            if (ready && making)
            {
                for (i = 0; i < ready; i++) stamps[i] = f[first + i].stamp;
                moment = framegen_pace_refresh( &pace, at, PERIOD, stamps[ready - 1] );
                if (state == WANTS && ready == handed - first && ready > 2 && moment < stamps[1])
                    moment = framegen_pace_hurry( &pace, stamps[1] );
                choice = (int)framegen_pace_pick( stamps, ready, moment, steps, &part );
            }
            else if (ready)
            {
                while (choice + 1 < ready && first + choice <= shown) choice++;
                while (choice + 1 < ready && handed - first - choice > 4) choice++;
                if (first + choice > shown) framegen_turn_waited( &t, now - f[first + choice].done, f[first + choice].moved );
                else framegen_turn_nothing( &t );
            }
            first += choice;
            show = ready && (first > shown || (first == shown && part > shown_part));
            thread = DONE;
            if (kept) has_image = !show;        /* it has one by now, for the next */
            if (show)
            {
                has_image = 0;
                chosen = first;
                left = g->picture * (0.95 + 0.1 * rnd());
                from = (busy ? fmax( back, now ) : now) + 0.3;
                wanted = 1;
                done_at = 0.0;
                thread = MAKES;
            }
        }
        if (thread == MAKES && done_at)
        {
            double on = at + (now > at ? 2.0 : 1.0) * PERIOD;       /* a late one a refresh later */

            if (queued) on = fmax( on, screen[(queued - 1) % 4] + PERIOD );
            screen[queued++ % 4] = on;
            i = (int)(on / PERIOD + 0.5);
            if (i < REFRESHES) shows[i] = f[chosen].began + part * (f[chosen + (part > 0.0)].began - f[chosen].began);
            shown = chosen;
            shown_part = part;
            framegen_ahead_done( &ahead, busy ? back : woke, now, at, PERIOD, busy );
            thread = DONE;
        }
        if (thread == DONE)
        {
            const double served = at;

            vsync = floor( now / PERIOD ) * PERIOD;
            at = vsync + ceil( (now + 0.5 * ahead.lead - vsync) / PERIOD ) * PERIOD;
            if (at < served + 0.5 * PERIOD) at += PERIOD;
            wake = at - ahead.lead + 0.05 + 0.1 * rnd();
            thread = SLEEPS;
        }
    }

    /* From when the program had begun what a refresh shows until then, and the
     * refreshes that show the one before's; but for the first four seconds. */
    {
        double before = -1.0, sum = 0.0;
        unsigned int count = 0, held = 0;

        for (i = 0; i < (int)(now / PERIOD) - 2 && i < REFRESHES; i++)
        {
            const double moment = shows[i] < 0.0 ? before : shows[i];

            if (i * PERIOD > 4000.0 && before >= 0.0)
            {
                count++;
                held += moment - before < 0.1 * PERIOD;
                sum += i * PERIOD - moment;
            }
            before = moment;
        }
        ret.latency = sum / count;
        ret.held = held * 10000.0 / (count * PERIOD);
        ret.fps = handed * 1000.0 / now;
    }
    return ret;
}

static void test_games(void)
{
    static const struct game games[] =
    {
        { "Prey, once slow",            2,  9.5, 1.0, 1.5, 13.8, 0.4, 1.9, 0.0,   10.0, 25.0,  0.5 },
        { "Prey, too much for the GPU", 2, 10.0, 1.0, 1.5, 17.0, 0.8, 1.9, 0.002,  0.0, 40.0, -3.0 },
        { "Prey, 30 a second",          1, 13.0, 1.5, 2.0, 19.0, 1.2, 1.6, 0.002,  0.0,  0.0,  1.5 },
        { "Doom 3, 30 a second",        1, 15.0, 2.0, 2.0, 11.0, 1.0, 1.6, 0.002,  0.0,  3.0,  2.5 },
        { "Anachronox",                 0,  9.5, 1.2, 1.5,  9.5, 0.6, 1.3, 0.0003, 0.0,  3.0,  1.0 },
        { "Anachronox, a busy GPU",     0,  9.5, 1.2, 1.5, 13.0, 0.7, 1.3, 0.0003, 0.0,  8.0,  1.0 },
        { "Anachronox, uneven",         0, 10.5, 1.5, 1.5, 11.0, 0.8, 1.3, 0.006,  0.0, -2.0,  1.5 },
        { "the processor's 57",         2, 17.5, 1.5, 1.5,  8.0, 0.7, 1.9, 0.001,  0.0, -2.0,  1.5 },
        { "the processor's 59",         0, 16.4, 1.5, 1.5,  8.0, 0.7, 1.3, 0.001,  0.0, -2.0,  1.5 },
        { "the processor's 29",         1, 34.0, 2.5, 1.5,  8.0, 0.7, 1.9, 0.001,  0.0, -2.0,  1.5 },
    };
    const unsigned int runs = 3;
    struct result with, without, one;
    unsigned int i, k;

    for (i = 0; i < sizeof(games) / sizeof(games[0]); i++)
    {
        memset( &with, 0, sizeof(with) );
        memset( &without, 0, sizeof(without) );
        for (k = 0; k < 2 * runs; k++)
        {
            struct result *sum = k % 2 ? &with : &without;

            seed = 5 + 7919 * (k / 2);
            one = play( &games[i], k % 2, 36.0 );
            sum->fps += one.fps / runs;
            sum->latency += one.latency / runs;
            sum->held += one.held / runs;
        }
        printf( "%-27s %5.1f frames a second, %5.1f ms behind, %4.1f refreshes held in 10 s; without %5.1f, %5.1f, %4.1f\n",
                games[i].name, with.fps, with.latency, with.held, without.fps, without.latency, without.held );
        assert( with.fps > 0.985 * without.fps );       /* chance alone makes a percent */
        assert( with.latency < without.latency - games[i].sooner );
        assert( with.held < without.held + games[i].held );
    }
}

int main(void)
{
    setvbuf( stdout, NULL, _IOLBF, 0 );
    test_spends();
    test_under_way();
    test_gpu();
    test_screen();
    test_waits();
    test_games();
    return 0;
}
