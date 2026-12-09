/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Native audout backend behind the packaged winenxaudio.drv PE module.
 * Shared render clients mixed to stereo 48 kHz signed 16-bit PCM. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <pthread.h>
#include <switch.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "mmsystem.h"
#include "mmddk.h"
#include "wine/unixlib.h"
#include "../../dlls/mmdevapi/unixlib.h"

#define NX_RATE 48000
#define NX_CHUNK 480
/* Buffers held by audout at once: the cushion that covers scheduling delays,
 * NX_BUFFERS * NX_CHUNK frames (40 ms) between the mixer and silence. Two of
 * them (20 ms) broke up when a frame of the game overran its slice. */
#define NX_BUFFERS 4
#define NX_MAX_CHANNELS 8
/* Headphone crossfeed after Bauer, as bs2b's default does it: each ear also
 * hears the other channel below about 700 Hz, through a first-order
 * low-pass, as it would from a pair of speakers in front, and the same
 * low-passed share of its own channel is taken from it. A sound panned hard
 * to one side reaches the other ear 4.5 dB down at low frequencies, and its
 * high frequencies stay on its side, where the head would shade them;
 * anything in the middle (left = right) comes out exactly as it went in,
 * with its level and its treble. The earlier blend (a quarter of the other
 * channel below 1 kHz, three quarters of its own at every frequency) set
 * the low frequencies apart by 9.5 dB and dulled the treble of everything,
 * the side little and the middle as much: switched on in a game it was
 * hardly to be told from off. */
#define NX_CROSSFEED_FEED 0.37f     /* (1 - 0.37) / 0.37: 4.5 dB */
#define NX_CROSSFEED_ALPHA 0.0876f  /* 1 - exp(-2 pi 700 / 48000) */
/* Gentle handheld-speaker voicing: attenuate deep bass and lift upper detail
 * slightly. Filter histories persist across the 10 ms output chunks. */
#define NX_SPEAKER_BASS_ALPHA 0.013f
#define NX_SPEAKER_PRESENCE_ALPHA 0.22f
#define NX_SPEAKER_BASS_CUT 0.18f
#define NX_SPEAKER_PRESENCE_GAIN 0.10f
#define NX_SPEAKER_LIMIT 30000.0f
#define NX_SPEAKER_LIMIT_RANGE (32767.0f - NX_SPEAKER_LIMIT)
/* nx_pump runs about every 5 ms; checking 20 times keeps route changes quick
 * without making an IPC request for every audio buffer. A service that would
 * not open is asked again after about two seconds, not every 100 ms. */
#define NX_TARGET_POLL_PUMPS 20
#define NX_TARGET_RETRY_PUMPS 400
/* A client's event is set once a device period (10 ms, two pumps) as on
 * Windows, and at the pump that freed some of its frames: a wake between
 * finds the same padding and nothing to write. */
#define NX_EVENT_PUMPS 2
struct nx_audio_stream
{
    struct nx_audio_stream *next;
    BYTE *ring, *scratch;
    unsigned int capacity, held, submitted, read, locked;
    UINT64 played, written, converted;
    unsigned int frames[NX_BUFFERS];
    float volume[NX_MAX_CHANNELS], matrix[NX_MAX_CHANNELS][2];
    HANDLE event;
    DWORD flags;
    unsigned int source_rate, source_channels, source_bits, source_tag, source_frame_bytes;
    unsigned int scratch_bytes, ring_channels, quiet_pumps;
    short history[NX_MAX_CHANNELS];  /* the last source frame written, for resampling */
    BOOL running, failed, direct_stereo, released;
};
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t audio_cond = PTHREAD_COND_INITIALIZER;
static struct nx_audio_stream *active;
static AudioOutBuffer output[NX_BUFFERS];
static unsigned int output_frames[NX_BUFFERS];
static HANDLE audio_thread;
static BOOL audio_quit, audio_closing, output_running;
static BOOL initialized;
static BOOL headphone_crossfeed, handheld_speaker_clarity, automatic_audio_profile, processing_configured;
static BOOL audctl_initialized;
static AudioTarget active_audio_target = AudioTarget_Invalid;
static unsigned int target_poll_pumps;
static float crossfeed_lowpass[2];
static float speaker_bass_lowpass[2], speaker_presence_lowpass[2];
static struct nx_audio_stream *nx_stream(stream_handle handle) { return (void *)(UINT_PTR)handle; }

/* The programs of a card run one after another in the loader's one process
 * (the launcher, a game on either runtime, the error screen), and a service a
 * program leaves open stays open in it (runtime.c, the floating keyboard's
 * font): every game started would leave an audctl session behind until the
 * service had none to give. Closed when the program ends; skipped if the
 * audio thread still holds the lock, as the font's is. */
static void nx_audctl_release(void)
{
    if (pthread_mutex_trylock(&audio_lock)) return;
    if (audctl_initialized) audctlExit();
    audctl_initialized = FALSE;
    pthread_mutex_unlock(&audio_lock);
}

static BOOL nx_audctl_open(void)
{
    static BOOL registered;

    if (audctl_initialized) return TRUE;
    if (R_FAILED(audctlInitialize())) return FALSE;
    audctl_initialized = TRUE;
    if (!registered)
    {
        registered = TRUE;
        atexit(nx_audctl_release);
    }
    return TRUE;
}

static NTSTATUS nx_not_implemented(void *args) { (void)args; return STATUS_NOT_IMPLEMENTED; }
static NTSTATUS nx_process_attach(void *args) { (void)args; return STATUS_SUCCESS; }
static NTSTATUS nx_test_connect(void *args)
{
    struct test_connect_params *p = args;
    pthread_mutex_lock(&audio_lock);
    if (!processing_configured)
    {
        const char *headphones = getenv("WINE_NX_HEADPHONE_CROSSFEED");
        const char *speakers = getenv("WINE_NX_HANDHELD_SPEAKER_CLARITY");
        const char *automatic = getenv("WINE_NX_AUDIO_AUTO_PROFILE");
        headphone_crossfeed = headphones && !strcmp(headphones, "1");
        handheld_speaker_clarity = speakers && !strcmp(speakers, "1");
        automatic_audio_profile = automatic && !strcmp(automatic, "1");
        if (automatic_audio_profile || handheld_speaker_clarity) headphone_crossfeed = FALSE;
        if (automatic_audio_profile)
        {
            handheld_speaker_clarity = FALSE;
            nx_audctl_open();
            active_audio_target = AudioTarget_Invalid;
            target_poll_pumps = 0;
        }
        processing_configured = TRUE;
    }
    if (!initialized && R_SUCCEEDED(audoutInitialize())) initialized = TRUE;
    p->priority = initialized ? Priority_Preferred : Priority_Unavailable;
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_endpoint_ids(void *args)
{
    struct get_endpoint_ids_params *p = args;
    static const WCHAR name[] = {'N','i','n','t','e','n','d','o',' ','S','w','i','t','c','h',0};
    static const char device[] = "audout";
    unsigned int size = sizeof(struct endpoint) + sizeof(name) + sizeof(device);
    p->num = p->flow == eRender ? 1 : 0;
    p->default_idx = 0;
    if (!p->num) { p->size = 0; p->result = S_OK; return STATUS_SUCCESS; }
    if (p->size < size) p->result = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    else
    {
        p->endpoints[0].name = sizeof(struct endpoint);
        p->endpoints[0].device = sizeof(struct endpoint) + sizeof(name);
        memcpy((BYTE *)p->endpoints + p->endpoints[0].name, name, sizeof(name));
        memcpy((BYTE *)p->endpoints + p->endpoints[0].device, device, sizeof(device));
        p->result = S_OK;
    }
    p->size = size;
    return STATUS_SUCCESS;
}
static const GUID nx_subtype_pcm = {1,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
static const GUID nx_subtype_float = {3,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
/* The sample coding: WAVE_FORMAT_PCM or WAVE_FORMAT_IEEE_FLOAT, looking through
 * WAVE_FORMAT_EXTENSIBLE to its subtype, or 0 for anything else. DirectSound
 * mixes in 32-bit float and asks for it as EXTENSIBLE. */
static unsigned int nx_format_tag(const WAVEFORMATEX *f)
{
    const WAVEFORMATEXTENSIBLE *e = (const WAVEFORMATEXTENSIBLE *)f;
    if (f->wFormatTag == WAVE_FORMAT_PCM || f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return f->wFormatTag;
    if (f->wFormatTag != WAVE_FORMAT_EXTENSIBLE || f->cbSize < 22) return 0;
    if (!memcmp(&e->SubFormat, &nx_subtype_pcm, sizeof(GUID))) return WAVE_FORMAT_PCM;
    if (!memcmp(&e->SubFormat, &nx_subtype_float, sizeof(GUID))) return WAVE_FORMAT_IEEE_FLOAT;
    return 0;
}
static DWORD nx_channel_mask(const WAVEFORMATEX *f)
{
    DWORD mask = 0;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
        mask = ((const WAVEFORMATEXTENSIBLE *)f)->dwChannelMask;
    if (!mask && f->nChannels <= 2)
        mask = f->nChannels == 1 ? SPEAKER_FRONT_CENTER : SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return mask;
}
static BOOL nx_format(const WAVEFORMATEX *f)
{
    unsigned int tag;
    DWORD mask;
    if (!f || !f->nSamplesPerSec || f->nChannels < 1 || f->nChannels > NX_MAX_CHANNELS) return FALSE;
    if (!(tag = nx_format_tag(f))) return FALSE;
    if (f->nChannels > 2 && f->wFormatTag != WAVE_FORMAT_EXTENSIBLE) return FALSE;
    mask = nx_channel_mask(f);
    if (!mask || (mask & ~0x3ffffu)) return FALSE;
    if (tag == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample != 32) return FALSE;
    return (f->wBitsPerSample == 8 || f->wBitsPerSample == 16 || f->wBitsPerSample == 24 || f->wBitsPerSample == 32) &&
        f->nBlockAlign == f->nChannels * (f->wBitsPerSample / 8) &&
        f->nAvgBytesPerSec == f->nSamplesPerSec * f->nBlockAlign;
}
static void nx_init_matrix(struct nx_audio_stream *s, DWORD mask)
{
    static const float speakers[][2] =
    {
        {1, 0}, {0, 1}, {.70710678f, .70710678f}, {.5f, .5f},
        {.70710678f, 0}, {0, .70710678f}, {.70710678f, 0}, {0, .70710678f},
        {.5f, .5f}, {.70710678f, 0}, {0, .70710678f}, {.5f, .5f},
        {.70710678f, 0}, {.5f, .5f}, {0, .70710678f},
        {.70710678f, 0}, {.5f, .5f}, {0, .70710678f}
    };
    unsigned int c = 0, bit;
    float left = 0, right = 0, scale;

    s->direct_stereo = (s->source_channels == 1 && mask == SPEAKER_FRONT_CENTER) ||
                      (s->source_channels == 2 && mask == (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT));
    for (bit = 0; bit < ARRAY_SIZE(speakers) && c < s->source_channels; bit++) if (mask & (1u << bit))
    {
        s->matrix[c][0] = speakers[bit][0];
        s->matrix[c][1] = speakers[bit][1];
        left += speakers[bit][0];
        right += speakers[bit][1];
        c++;
    }
    /* Reserve headroom for correlated channels without changing the balance. */
    scale = max(1.0f, max(left, right));
    for (c = 0; c < s->source_channels; c++)
    {
        s->matrix[c][0] /= scale;
        s->matrix[c][1] /= scale;
        s->volume[c] = 1.0f;
    }
}
static NTSTATUS nx_is_format_supported(void *args)
{
    struct is_format_supported_params *p = args;
    p->result = p->flow == eRender && nx_format(p->fmt_in) ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (p->share != AUDCLNT_SHAREMODE_SHARED) p->result = AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_mix_format(void *args)
{
    struct get_mix_format_params *p = args;
    memset(p->fmt, 0, sizeof(*p->fmt));
    p->fmt->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    p->fmt->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    p->fmt->Format.nChannels = 2;
    p->fmt->Format.nSamplesPerSec = NX_RATE;
    p->fmt->Format.nAvgBytesPerSec = NX_RATE * 8;
    p->fmt->Format.nBlockAlign = 8;
    p->fmt->Format.wBitsPerSample = 32;
    p->fmt->Samples.wValidBitsPerSample = 32;
    p->fmt->dwChannelMask = 0x3;  /* SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT */
    p->fmt->SubFormat = nx_subtype_float;
    p->result = p->flow == eRender ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_device_period(void *args)
{
    struct get_device_period_params *p = args;
    if (p->def_period) *p->def_period = 100000;
    if (p->min_period) *p->min_period = 100000;
    p->result = S_OK;
    return STATUS_SUCCESS;
}
static void nx_free(struct nx_audio_stream *s)
{
    SIZE_T size = 0;
    if (s->scratch) NtFreeVirtualMemory(GetCurrentProcess(), (void **)&s->scratch, &size, MEM_RELEASE);
    free(s->ring);
    free(s);
}
static NTSTATUS nx_create_stream(void *args)
{
    struct create_stream_params *p = args;
    struct nx_audio_stream *s;
    SIZE_T bytes;
    unsigned int i;
    p->result = AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (p->flow != eRender || !nx_format(p->fmt)) return STATUS_SUCCESS;
    p->result = AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    if (p->share != AUDCLNT_SHAREMODE_SHARED) return STATUS_SUCCESS;
    p->result = E_INVALIDARG;
    if (p->flags & AUDCLNT_STREAMFLAGS_RATEADJUST) return STATUS_SUCCESS;
    if (p->duration < 0 || p->duration > 20000000) return STATUS_SUCCESS;
    pthread_mutex_lock(&audio_lock);
    while (audio_closing) pthread_cond_wait(&audio_cond, &audio_lock);
    p->result = AUDCLNT_E_DEVICE_INVALIDATED;
    if (!initialized) goto done;
    p->result = E_OUTOFMEMORY;
    if (!(s = calloc(1, sizeof(*s)))) goto done;
    s->capacity = (p->duration * NX_RATE + 9999999) / 10000000;
    if (s->capacity < 2 * NX_BUFFERS * NX_CHUNK) s->capacity = 2 * NX_BUFFERS * NX_CHUNK;
    s->source_rate = p->fmt->nSamplesPerSec;
    s->source_channels = p->fmt->nChannels;
    s->source_bits = p->fmt->wBitsPerSample;
    s->source_tag = nx_format_tag(p->fmt);
    s->source_frame_bytes = p->fmt->nBlockAlign;
    s->ring_channels = max(2, s->source_channels);
    nx_init_matrix(s, nx_channel_mask(p->fmt));
    /* In 64 bits: two seconds at 48 kHz is already 96000 * 48000, past 32. */
    s->scratch_bytes = ((UINT64)s->capacity * s->source_rate / NX_RATE + 2) * s->source_frame_bytes;
    s->ring = malloc(s->capacity * s->ring_channels * sizeof(short));
    bytes = s->scratch_bytes;
    /* Buffers exposed to a 32-bit client must reside below 4 GB. */
    if (!s->ring || NtAllocateVirtualMemory(GetCurrentProcess(), (void **)&s->scratch,
                                            0xffffffff00000000ULL, &bytes,
                                            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
    { nx_free(s); goto done; }
    for (i = 0; i < NX_BUFFERS; i++) if (!output[i].buffer)
    {
        output[i].buffer = memalign(0x1000, 0x1000);
        output[i].buffer_size = 0x1000;
        if (!output[i].buffer) { nx_free(s); goto done; }
    }
    s->flags = p->flags;
    s->next = active;
    active = s;
    *p->stream = (UINT_PTR)s;
    *p->channel_count = s->source_channels;
    p->result = S_OK;
done:
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
unsigned int wine_nx_audio_underruns;

static BOOL nx_any_running(void)
{
    struct nx_audio_stream *s;
    for (s = active; s; s = s->next) if (s->running) return TRUE;
    return FALSE;
}

static void nx_reopen_output(void)
{
    struct nx_audio_stream *s;
    if (output_running) audoutStopAudioOut();
    audoutExit();
    initialized = R_SUCCEEDED(audoutInitialize());
    output_running = FALSE;
    memset(output_frames, 0, sizeof(output_frames));
    memset(crossfeed_lowpass, 0, sizeof(crossfeed_lowpass));
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    active_audio_target = AudioTarget_Invalid;
    target_poll_pumps = 0;
    for (s = active; s; s = s->next)
    {
        memset(s->frames, 0, sizeof(s->frames));
        s->submitted = 0;
        s->failed = !initialized;
    }
}

static short nx_sample(int value)
{
    if (value > 32767) return 32767;
    if (value < -32768) return -32768;
    return value;
}

/* Frames each profile's effect went over, for the runtime's [PROGRESS] line
 * (wine_nx_audio_describe): a profile that is chosen but never reaches the
 * sound shows there. */
static unsigned int crossfeed_frames, speaker_frames;

/* The low-pass history is deliberately outside the chunk loop: audio callbacks
 * hand us 10 ms at a time, but a headphone crossfeed must not restart at each
 * callback. What one ear gains of the other's low frequencies it gives up of
 * its own, so the middle of the picture keeps its level exactly. */
static void nx_crossfeed_process(int *mix, unsigned int frames, float state[2])
{
    unsigned int i;

    for (i = 0; i < frames; i++)
    {
        float left = mix[i * 2], right = mix[i * 2 + 1], difference;

        state[0] += NX_CROSSFEED_ALPHA * (left - state[0]);
        state[1] += NX_CROSSFEED_ALPHA * (right - state[1]);
        difference = NX_CROSSFEED_FEED * (state[1] - state[0]);
        mix[i * 2] = (int)(left + difference);
        mix[i * 2 + 1] = (int)(right - difference);
    }
    __atomic_fetch_add(&crossfeed_frames, frames, __ATOMIC_RELAXED);
}

static void nx_headphone_process(int *mix, unsigned int frames)
{
    if (headphone_crossfeed) nx_crossfeed_process(mix, frames, crossfeed_lowpass);
}

/* Small handheld speakers cannot reproduce deep bass cleanly. A gentle low
 * cut frees headroom while the high-pass side of a low shelf adds a little
 * upper detail for dialogue. A soft knee keeps that small lift from making
 * overloaded peaks harsher; ordinary levels are left untouched by the knee. */
static int nx_speaker_limit(float sample)
{
    float magnitude = sample < 0 ? -sample : sample;

    if (magnitude > NX_SPEAKER_LIMIT)
    {
        float over = magnitude - NX_SPEAKER_LIMIT;
        magnitude = NX_SPEAKER_LIMIT + over * NX_SPEAKER_LIMIT_RANGE /
                    (over + NX_SPEAKER_LIMIT_RANGE);
    }
    if (magnitude > 32767.0f) magnitude = 32767.0f;
    return sample < 0 ? -(int)magnitude : (int)magnitude;
}

static void nx_speaker_process(int *mix, unsigned int frames)
{
    unsigned int i, channel;

    for (i = 0; i < frames; i++) for (channel = 0; channel < 2; channel++)
    {
        float sample = mix[i * 2 + channel];

        speaker_bass_lowpass[channel] += NX_SPEAKER_BASS_ALPHA *
                                         (sample - speaker_bass_lowpass[channel]);
        speaker_presence_lowpass[channel] += NX_SPEAKER_PRESENCE_ALPHA *
                                             (sample - speaker_presence_lowpass[channel]);
        sample -= NX_SPEAKER_BASS_CUT * speaker_bass_lowpass[channel];
        sample += NX_SPEAKER_PRESENCE_GAIN *
                  ((float)mix[i * 2 + channel] - speaker_presence_lowpass[channel]);
        mix[i * 2 + channel] = nx_speaker_limit(sample);
    }
    __atomic_fetch_add(&speaker_frames, frames, __ATOMIC_RELAXED);
}

/* For the runtime's [PROGRESS] line: the effect the sound went through since
 * the last call, and in the automatic profile the output it was chosen by.
 * Nothing when the sound went out as it came. */
void wine_nx_audio_describe(char *buffer, size_t size)
{
    static const char *const targets[] = { "unknown", "speaker", "headphones", "tv", "usb", "bluetooth" };
    static unsigned int last_crossfeed, last_speaker;
    unsigned int crossfeed = __atomic_load_n(&crossfeed_frames, __ATOMIC_RELAXED);
    unsigned int speaker = __atomic_load_n(&speaker_frames, __ATOMIC_RELAXED);
    unsigned int target = __atomic_load_n(&active_audio_target, __ATOMIC_RELAXED);
    const char *effect = crossfeed != last_crossfeed ? "crossfeed" : speaker != last_speaker ? "speakers" : NULL;
    int len = 0;

    if (!size) return;
    buffer[0] = 0;
    last_crossfeed = crossfeed;
    last_speaker = speaker;
    if (__atomic_load_n(&automatic_audio_profile, __ATOMIC_RELAXED))
        len = snprintf(buffer, size, " audio_out=%s", target < ARRAY_SIZE(targets) ? targets[target] : "other");
    if (effect && len >= 0 && (size_t)len < size) snprintf(buffer + len, size - len, " audio_fx=%s", effect);
}

/* The program's audio profile chosen while it runs (runtime.c, from the
 * settings menu over the game): 0 neutral, 1 automatic by the output, 2
 * headphones with crossfeed, 3 the handheld's speakers. It replaces what the
 * environment said, from the next 10 ms of sound on; the filters start
 * again from silence so the change makes no click. */
void wine_nx_audio_profile_set(int profile)
{
    pthread_mutex_lock(&audio_lock);
    processing_configured = TRUE;
    automatic_audio_profile = profile == 1;
    headphone_crossfeed = profile == 2;
    handheld_speaker_clarity = profile == 3;
    if (automatic_audio_profile) nx_audctl_open();
    active_audio_target = AudioTarget_Invalid;
    target_poll_pumps = 0;
    memset(crossfeed_lowpass, 0, sizeof(crossfeed_lowpass));
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    pthread_mutex_unlock(&audio_lock);
}

static void nx_poll_audio_target(void)
{
    AudioTarget target = AudioTarget_Invalid;

    if (!automatic_audio_profile) return;
    if (!audctl_initialized)
    {
        if (target_poll_pumps)
        {
            target_poll_pumps--;
            return;
        }
        target_poll_pumps = NX_TARGET_RETRY_PUMPS;
        if (nx_audctl_open()) target_poll_pumps = 0;
    }
    if (audctl_initialized)
    {
        if (target_poll_pumps)
        {
            target_poll_pumps--;
            return;
        }
        target_poll_pumps = NX_TARGET_POLL_PUMPS;
        if (R_FAILED(audctlGetActiveOutputTarget(&target))) target = AudioTarget_Invalid;
    }
    if (target == active_audio_target) return;
    active_audio_target = target;
    memset(crossfeed_lowpass, 0, sizeof(crossfeed_lowpass));
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
}

static void nx_audio_process(int *mix, unsigned int frames)
{
    if (automatic_audio_profile)
    {
        if (active_audio_target == AudioTarget_Speaker) nx_speaker_process(mix, frames);
        else if (active_audio_target == AudioTarget_Headphone || active_audio_target == AudioTarget_Bluetooth)
            nx_crossfeed_process(mix, frames, crossfeed_lowpass);
        return;
    }
    /* The profiles are mutually exclusive. Prefer speakers if both settings
     * are present in an older or manually edited settings file. */
    if (handheld_speaker_clarity) nx_speaker_process(mix, frames);
    else nx_headphone_process(mix, frames);
}

static void nx_pump(void)
{
    AudioOutBuffer *released;
    struct nx_audio_stream *s;
    u32 count;
    unsigned int i, j, frames, pending;
    int mix[NX_CHUNK * 2];
    nx_poll_audio_target();
    if (R_FAILED(audoutGetReleasedAudioOutBuffer(&released, &count))) goto failed;
    while (count && released)
    {
        for (i = 0; i < NX_BUFFERS; i++) if (released == &output[i])
        {
            output_frames[i] = 0;
            for (s = active; s; s = s->next) if (s->frames[i])
            {
                frames = s->frames[i];
                s->held -= frames;
                s->submitted -= frames;
                s->played += frames;
                s->read = (s->read + frames) % s->capacity;
                s->frames[i] = 0;
                s->released = TRUE;
            }
            break;
        }
        if (R_FAILED(audoutGetReleasedAudioOutBuffer(&released, &count))) goto failed;
    }
    if (output_running)
    {
        BOOL queued = FALSE;
        for (i = 0; i < NX_BUFFERS; i++) if (output_frames[i]) { queued = TRUE; break; }
        if (!queued) for (s = active; s; s = s->next)
        {
            if (s->running && s->played && s->held > s->submitted)
            { wine_nx_audio_underruns++; break; }
        }
    }
    for (i = 0; i < NX_BUFFERS; i++) if (!output_frames[i])
    {
        frames = 0;
        for (s = active; s; s = s->next) if (s->running)
        {
            pending = s->held - s->submitted;
            if (pending > frames) frames = pending;
        }
        if (!frames) break;
        if (frames > NX_CHUNK) frames = NX_CHUNK;
        memset(mix, 0, frames * 2 * sizeof(mix[0]));
        for (s = active; s; s = s->next) if (s->running)
        {
            pending = s->held - s->submitted;
            if (pending > frames) pending = frames;
            s->frames[i] = pending;
            for (j = 0; j < pending; j++)
            {
                const short *src = (const short *)s->ring +
                    ((s->read + s->submitted + j) % s->capacity) * s->ring_channels;
                if (s->direct_stereo)
                {
                    mix[j * 2] += src[0] * s->volume[0];
                    mix[j * 2 + 1] += src[1] * s->volume[s->source_channels > 1];
                }
                else
                {
                    float left = 0, right = 0;
                    for (unsigned int c = 0; c < s->source_channels; c++)
                    {
                        float sample = src[c] * s->volume[c];
                        left += sample * s->matrix[c][0];
                        right += sample * s->matrix[c][1];
                    }
                    mix[j * 2] += (int)left;
                    mix[j * 2 + 1] += (int)right;
                }
            }
        }
        nx_audio_process(mix, frames);
        for (j = 0; j < frames * 2; j++) ((short *)output[i].buffer)[j] = nx_sample(mix[j]);
        output[i].data_size = frames * 4;
        armDCacheFlush(output[i].buffer, output[i].data_size);
        if (R_FAILED(audoutAppendAudioOutBuffer(&output[i])))
        {
            for (s = active; s; s = s->next) s->frames[i] = 0;
            goto failed;
        }
        output_frames[i] = frames;
        for (s = active; s; s = s->next) s->submitted += s->frames[i];
    }
    return;
failed:
    for (s = active; s; s = s->next) s->failed = TRUE;
}
/* Whether a stream's client is woken after this pump: when the device took
 * some of its frames, at least once a period, and every pump while none of
 * its frames are queued (it has not written yet, or ran dry), since no
 * release will then come to wake it. */
static BOOL nx_stream_wants_event(struct nx_audio_stream *s)
{
    BOOL wake = s->released || !s->submitted || s->quiet_pumps + 1 >= NX_EVENT_PUMPS;
    s->released = FALSE;
    s->quiet_pumps = wake ? 0 : s->quiet_pumps + 1;
    return wake;
}
static void nx_timer_loop(void *args)
{
    struct nx_audio_stream *s;
    LARGE_INTEGER delay;

    (void)args;
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x38);
    delay.QuadPart = -50000;
    for (;;)
    {
        pthread_mutex_lock(&audio_lock);
        /* Nothing plays: sleep until a stream starts, not 200 times a second. */
        while (!output_running && !audio_quit) pthread_cond_wait(&audio_cond, &audio_lock);
        if (audio_quit) { pthread_mutex_unlock(&audio_lock); break; }
        nx_pump();
        for (s = active; s; s = s->next)
            if (nx_stream_wants_event(s) && s->running && s->event) NtSetEvent(s->event, NULL);
        pthread_mutex_unlock(&audio_lock);
        NtDelayExecution(FALSE, &delay);
    }
}
static NTSTATUS nx_release_stream(void *args)
{
    struct release_stream_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    struct nx_audio_stream **cursor;
    HANDLE thread = NULL;
    unsigned int i;
    BOOL last;
    pthread_mutex_lock(&audio_lock);
    for (cursor = &active; *cursor && *cursor != s; cursor = &(*cursor)->next) {}
    if (*cursor == s) *cursor = s->next;
    s->running = FALSE;
    last = !active;
    if (last)
    {
        audio_closing = audio_quit = TRUE;
        thread = audio_thread;
        pthread_cond_broadcast(&audio_cond);  /* the timer may be waiting for a start */
    }
    else
    {
        if (!nx_any_running() && output_running) nx_reopen_output();
        nx_free(s);
    }
    pthread_mutex_unlock(&audio_lock);
    if (!last) { p->result = S_OK; return STATUS_SUCCESS; }
    if (thread) { NtWaitForSingleObject(thread, FALSE, NULL); NtClose(thread); }
    pthread_mutex_lock(&audio_lock);
    nx_reopen_output();
    /* Keep audctl open: a game can close and later reopen its audio stream. */
    for (i = 0; i < NX_BUFFERS; i++) { free(output[i].buffer); memset(&output[i], 0, sizeof(output[i])); }
    nx_free(s);
    audio_thread = NULL;
    audio_quit = audio_closing = FALSE;
    pthread_cond_broadcast(&audio_cond);
    pthread_mutex_unlock(&audio_lock);
    p->result = S_OK;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_start(void *args)
{
    static const WCHAR name[] = {'a','u','d','o','u','t',0};
    struct start_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    if (s->running) p->result = AUDCLNT_E_NOT_STOPPED;
    else if (s->failed || !initialized) p->result = AUDCLNT_E_DEVICE_INVALIDATED;
    else if ((s->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !s->event) p->result = AUDCLNT_E_EVENTHANDLE_NOT_SET;
    else
    {
        if (!audio_thread && create_unix_thread(&audio_thread, name, nx_timer_loop, NULL))
        {
            p->result = AUDCLNT_E_DEVICE_INVALIDATED;
            pthread_mutex_unlock(&audio_lock);
            return STATUS_SUCCESS;
        }
        s->running = TRUE;
        nx_pump();
        if (!output_running)
        {
            if (!s->failed && R_SUCCEEDED(audoutStartAudioOut()))
            {
                output_running = TRUE;
                pthread_cond_broadcast(&audio_cond);
            }
            else s->failed = TRUE;
        }
        p->result = s->failed ? AUDCLNT_E_DEVICE_INVALIDATED : S_OK;
        if (FAILED(p->result)) s->running = FALSE;
    }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_stop(void *args)
{
    struct stop_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    p->result = s->running ? S_OK : S_FALSE;
    s->running = FALSE;
    if (!nx_any_running() && output_running) nx_reopen_output();
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_reset(void *args)
{
    struct reset_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    p->result = AUDCLNT_E_NOT_STOPPED;
    if (!s->running)
    {
        if (s->locked) p->result = AUDCLNT_E_BUFFER_OPERATION_PENDING;
        else
        {
            s->read = s->held = s->submitted = 0;
            memset(s->frames, 0, sizeof(s->frames));
            memset(s->history, 0, sizeof(s->history));
            s->played = s->written = s->converted = 0;
            p->result = initialized ? S_OK : AUDCLNT_E_DEVICE_INVALIDATED;
        }
    }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static unsigned int nx_source_capacity(const struct nx_audio_stream *s)
{
    return (UINT64)(s->capacity - 1) * s->source_rate / NX_RATE;
}
static UINT64 nx_converted_frames(const struct nx_audio_stream *s, UINT64 written)
{
    return (written * NX_RATE + s->source_rate - 1) / s->source_rate;
}
static UINT64 nx_played_source_frames(const struct nx_audio_stream *s)
{
    UINT64 played = (s->played * s->source_rate + NX_RATE - 1) / NX_RATE;
    return played < s->written ? played : s->written;
}
static unsigned int nx_source_padding(const struct nx_audio_stream *s)
{
    unsigned int padding = ((UINT64)s->held * s->source_rate + NX_RATE - 1) / NX_RATE;
    unsigned int capacity = nx_source_capacity(s);
    return padding < capacity ? padding : capacity;
}
static unsigned int nx_source_free(const struct nx_audio_stream *s)
{
    unsigned int capacity = nx_source_capacity(s), padding = nx_source_padding(s);
    return padding < capacity ? capacity - padding : 0;
}
static NTSTATUS nx_get_render_buffer(void *args)
{
    struct get_render_buffer_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    if (s->locked) p->result = AUDCLNT_E_OUT_OF_ORDER;
    else if (s->failed) p->result = AUDCLNT_E_DEVICE_INVALIDATED;
    else if (p->frames > nx_source_free(s)) p->result = AUDCLNT_E_BUFFER_TOO_LARGE;
    else { s->locked = p->frames; *p->data = p->frames ? s->scratch : NULL; p->result = S_OK; }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
/* One frame of the client's format as the ring's signed 16-bit samples;
 * mono is doubled into the right channel. */
static void nx_decode_frame(const struct nx_audio_stream *s, const BYTE *src, short *dst)
{
    unsigned int c;
    for (c = 0; c < s->source_channels; c++)
    {
        int sample;
        if (s->source_tag == WAVE_FORMAT_IEEE_FLOAT)
        {
            float value; memcpy(&value, src + c * (s->source_bits / 8), sizeof(value));
            if (value != value) value = 0;
            if (value > 1.0f) value = 1.0f;
            if (value < -1.0f) value = -1.0f;
            sample = (int)(value * 32767.0f);
        }
        else if (s->source_bits == 8) sample = ((int)src[c] - 128) * 256;
        else if (s->source_bits == 16) { short value; memcpy(&value, src + c * 2, 2); sample = value; }
        else if (s->source_bits == 24) { sample = (short)(src[c*3+1] | (src[c*3+2] << 8)); }
        else { int value; memcpy(&value, src + c * 4, 4); sample = value >> 16; }
        dst[c] = sample;
    }
    if (s->source_channels == 1) dst[1] = dst[0];
}
static NTSTATUS nx_release_render_buffer(void *args)
{
    struct release_render_buffer_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    unsigned int i;
    pthread_mutex_lock(&audio_lock);
    if (p->flags & ~AUDCLNT_BUFFERFLAGS_SILENT) p->result = E_INVALIDARG;
    else if (p->written_frames && !s->locked) p->result = AUDCLNT_E_OUT_OF_ORDER;
    else if (p->written_frames > s->locked) p->result = AUDCLNT_E_INVALID_SIZE;
    else
    {
        UINT64 converted = nx_converted_frames(s, s->written + p->written_frames);
        unsigned int out_frames = converted - s->converted;
        if (out_frames > s->capacity - s->held)
        {
            s->locked = 0;
            p->result = AUDCLNT_E_BUFFER_TOO_LARGE;
            goto release_done;
        }
        if (p->flags & AUDCLNT_BUFFERFLAGS_SILENT)
        {
            for (i = 0; i < out_frames; i++)
                memset((short *)s->ring + ((s->read + s->held + i) % s->capacity) * s->ring_channels,
                       0, s->ring_channels * sizeof(short));
            memset(s->history, 0, sizeof(s->history));
        }
        else if (s->source_rate == NX_RATE)
        {
            for (i = 0; i < out_frames; i++)
                nx_decode_frame(s, s->scratch + i * s->source_frame_bytes,
                                (short *)s->ring + ((s->read + s->held + i) % s->capacity) * s->ring_channels);
        }
        else
        {
            /* Linear interpolation, one source frame behind so a frame never
             * waits for the next buffer: out frame k sits at k * rate / 48000
             * source frames, between frames p - 1 and p. Picking the nearest
             * frame instead put audible grit on 44.1 and 22.05 kHz sound. */
            short prev[NX_MAX_CHANNELS], cur[NX_MAX_CHANNELS];
            unsigned int have = ~0u, c;
            for (i = 0; i < out_frames; i++)
            {
                short *dst = (short *)s->ring + ((s->read + s->held + i) % s->capacity) * s->ring_channels;
                UINT64 pos = (s->converted + i) * s->source_rate;
                unsigned int frame = pos / NX_RATE - s->written, frac = pos % NX_RATE;
                if (frame != have)
                {
                    if (have != ~0u && frame == have + 1) memcpy(prev, cur, sizeof(prev));
                    else if (frame) nx_decode_frame(s, s->scratch + (frame - 1) * s->source_frame_bytes, prev);
                    else memcpy(prev, s->history, sizeof(prev));
                    nx_decode_frame(s, s->scratch + frame * s->source_frame_bytes, cur);
                    have = frame;
                }
                for (c = 0; c < s->source_channels; c++)
                    dst[c] = prev[c] + (int)((INT64)(cur[c] - prev[c]) * frac / NX_RATE);
                if (s->source_channels == 1) dst[1] = dst[0];
            }
        }
        if (p->written_frames && !(p->flags & AUDCLNT_BUFFERFLAGS_SILENT))
        {
            short last[NX_MAX_CHANNELS];
            nx_decode_frame(s, s->scratch + (p->written_frames - 1) * s->source_frame_bytes, last);
            memcpy(s->history, last, s->source_channels * sizeof(short));
        }
        s->held += out_frames;
        s->written += p->written_frames;
        s->converted = converted;
        s->locked = 0;
        p->result = S_OK;
    }
release_done:
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
#define NX_QUERY(name, member, value) \
static NTSTATUS nx_##name(void *args) { struct name##_params *p = args; \
struct nx_audio_stream *s = nx_stream(p->stream); (void)s; pthread_mutex_lock(&audio_lock); \
*p->member = (value); p->result = S_OK; pthread_mutex_unlock(&audio_lock); return STATUS_SUCCESS; }
NX_QUERY(get_buffer_size, frames, nx_source_capacity(s))
NX_QUERY(get_latency, latency, (REFERENCE_TIME)NX_BUFFERS * NX_CHUNK * 10000000 / NX_RATE)
NX_QUERY(get_current_padding, padding, nx_source_padding(s))
NX_QUERY(get_next_packet_size, frames, 0)
NX_QUERY(get_frequency, freq, s->source_rate)
static NTSTATUS nx_get_position(void *args)
{
    struct get_position_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    LARGE_INTEGER now;
    if (p->device) { p->result = E_NOTIMPL; return STATUS_SUCCESS; }
    pthread_mutex_lock(&audio_lock);
    *p->pos = nx_played_source_frames(s);
    NtQueryPerformanceCounter(&now, NULL);
    if (p->qpctime) *p->qpctime = now.QuadPart;
    p->result = S_OK;
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_set_volumes(void *args)
{
    struct set_volumes_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    unsigned int i;
    pthread_mutex_lock(&audio_lock);
    for (i = 0; i < s->source_channels; i++)
    {
        float v = p->master_volume * p->volumes[i] * p->session_volumes[i];
        s->volume[i] = v >= 0 && v <= 1 ? v : 0;
    }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_set_event_handle(void *args)
{
    struct set_event_handle_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    if (!(s->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK)) p->result = AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED;
    else if (s->event) p->result = HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    else { s->event = p->event; p->result = S_OK; }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_is_started(void *args)
{
    struct is_started_params *p = args;
    pthread_mutex_lock(&audio_lock);
    p->result = nx_stream(p->stream)->running ? S_OK : S_FALSE;
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_prop_value(void *args)
{ ((struct get_prop_value_params *)args)->result = E_NOTIMPL; return STATUS_SUCCESS; }
static NTSTATUS nx_get_capture_buffer(void *args)
{ ((struct get_capture_buffer_params *)args)->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }
static NTSTATUS nx_release_capture_buffer(void *args)
{ ((struct release_capture_buffer_params *)args)->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }

static NTSTATUS nx_midi_get_driver(void *args) { *(WCHAR *)args = 0; return STATUS_SUCCESS; }
static NTSTATUS nx_midi_init(void *args)
{
    struct midi_init_params *p = args;
    *p->err = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_midi_release(void *args) { (void)args; return STATUS_SUCCESS; }
static void nx_midi_message_result(UINT msg, UINT *err, struct notify_context *notify, UINT get_num_devs)
{
    *err = msg == get_num_devs ? 0 : MMSYSERR_BADDEVICEID;
    if (notify) notify->send_notify = FALSE;
}
static NTSTATUS nx_midi_out_message(void *args)
{
    struct midi_out_message_params *p = args;
    nx_midi_message_result(p->msg, p->err, p->notify, MODM_GETNUMDEVS);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_midi_in_message(void *args)
{
    struct midi_in_message_params *p = args;
    nx_midi_message_result(p->msg, p->err, p->notify, MIDM_GETNUMDEVS);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_midi_wait(void *args)
{
    struct midi_notify_wait_params *p = args;
    *p->quit = TRUE;
    if (p->notify) p->notify->send_notify = FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_aux_message(void *args)
{
    struct aux_message_params *p = args;
    *p->err = p->msg == AUXDM_GETNUMDEVS || p->msg == DRVM_INIT || p->msg == DRVM_EXIT ?
              0 : MMSYSERR_BADDEVICEID;
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_audio_unix_funcs[] =
{
    nx_process_attach, nx_not_implemented, nx_process_attach, nx_process_attach, nx_get_endpoint_ids,
    nx_create_stream, nx_release_stream, nx_start, nx_stop, nx_reset,
    nx_get_render_buffer, nx_release_render_buffer, nx_get_capture_buffer,
    nx_release_capture_buffer, nx_is_format_supported, nx_not_implemented,
    nx_get_mix_format, nx_get_device_period, nx_get_buffer_size, nx_get_latency,
    nx_get_current_padding, nx_get_next_packet_size, nx_get_frequency, nx_get_position,
    nx_set_volumes, nx_set_event_handle, nx_not_implemented, nx_test_connect, nx_is_started,
    nx_get_prop_value, nx_midi_get_driver, nx_midi_init, nx_midi_release,
    nx_midi_out_message, nx_midi_in_message, nx_midi_wait, nx_aux_message
};
C_ASSERT(ARRAY_SIZE(wine_nx_audio_unix_funcs) == funcs_count);
const unsigned int wine_nx_audio_unix_count = ARRAY_SIZE(wine_nx_audio_unix_funcs);

/* WoW64 thunks adapted from dlls/wineoss.drv/oss.c, LGPL-2.1-or-later,
 * Copyright 2021 Jacek Caban; 2021-2022 Huw Davies. */
typedef UINT PTR32;

static NTSTATUS nx_wow64_test_connect(void *args)
{
    struct
    {
        PTR32 name;
        enum driver_priority priority;
    } *params32 = args;
    struct test_connect_params params =
    {
        .name = ULongToPtr(params32->name),
    };
    nx_test_connect(&params);
    params32->priority = params.priority;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_endpoint_ids(void *args)
{
    struct
    {
        EDataFlow flow;
        PTR32 endpoints;
        unsigned int size;
        HRESULT result;
        unsigned int num;
        unsigned int default_idx;
    } *params32 = args;
    struct get_endpoint_ids_params params =
    {
        .flow = params32->flow,
        .endpoints = ULongToPtr(params32->endpoints),
        .size = params32->size
    };
    nx_get_endpoint_ids(&params);
    params32->size = params.size;
    params32->result = params.result;
    params32->num = params.num;
    params32->default_idx = params.default_idx;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_create_stream(void *args)
{
    struct
    {
        PTR32 name;
        PTR32 device;
        EDataFlow flow;
        AUDCLNT_SHAREMODE share;
        UINT flags;
        REFERENCE_TIME duration;
        REFERENCE_TIME period;
        PTR32 fmt;
        HRESULT result;
        PTR32 channel_count;
        PTR32 stream;
    } *params32 = args;
    struct create_stream_params params =
    {
        .name = ULongToPtr(params32->name),
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .share = params32->share,
        .flags = params32->flags,
        .duration = params32->duration,
        .period = params32->period,
        .fmt = ULongToPtr(params32->fmt),
        .channel_count = ULongToPtr(params32->channel_count),
        .stream = ULongToPtr(params32->stream)
    };
    nx_create_stream(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_release_stream(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
    } *params32 = args;
    struct release_stream_params params =
    {
        .stream = params32->stream,
    };
    nx_release_stream(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_render_buffer(void *args)
{
    struct
    {
        stream_handle stream;
        UINT32 frames;
        HRESULT result;
        PTR32 data;
    } *params32 = args;
    BYTE *data = NULL;
    struct get_render_buffer_params params =
    {
        .stream = params32->stream,
        .frames = params32->frames,
        .data = &data
    };
    nx_get_render_buffer(&params);
    params32->result = params.result;
    *(unsigned int *)ULongToPtr(params32->data) = PtrToUlong(data);
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_capture_buffer(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 data;
        PTR32 frames;
        PTR32 flags;
        PTR32 devpos;
        PTR32 qpcpos;
    } *params32 = args;
    BYTE *data = NULL;
    struct get_capture_buffer_params params =
    {
        .stream = params32->stream,
        .data = &data,
        .frames = ULongToPtr(params32->frames),
        .flags = ULongToPtr(params32->flags),
        .devpos = ULongToPtr(params32->devpos),
        .qpcpos = ULongToPtr(params32->qpcpos)
    };
    nx_get_capture_buffer(&params);
    params32->result = params.result;
    *(unsigned int *)ULongToPtr(params32->data) = PtrToUlong(data);
    return STATUS_SUCCESS;
};

static NTSTATUS nx_wow64_is_format_supported(void *args)
{
    struct
    {
        PTR32 device;
        EDataFlow flow;
        AUDCLNT_SHAREMODE share;
        PTR32 fmt_in;
        HRESULT result;
    } *params32 = args;
    struct is_format_supported_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .share = params32->share,
        .fmt_in = ULongToPtr(params32->fmt_in),
    };
    nx_is_format_supported(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_mix_format(void *args)
{
    struct
    {
        PTR32 device;
        EDataFlow flow;
        PTR32 fmt;
        HRESULT result;
    } *params32 = args;
    struct get_mix_format_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .fmt = ULongToPtr(params32->fmt)
    };
    nx_get_mix_format(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_device_period(void *args)
{
    struct
    {
        PTR32 device;
        EDataFlow flow;
        HRESULT result;
        PTR32 def_period;
        PTR32 min_period;
    } *params32 = args;
    struct get_device_period_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .def_period = ULongToPtr(params32->def_period),
        .min_period = ULongToPtr(params32->min_period),
    };
    nx_get_device_period(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_buffer_size(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 frames;
    } *params32 = args;
    struct get_buffer_size_params params =
    {
        .stream = params32->stream,
        .frames = ULongToPtr(params32->frames)
    };
    nx_get_buffer_size(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_latency(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 latency;
    } *params32 = args;
    struct get_latency_params params =
    {
        .stream = params32->stream,
        .latency = ULongToPtr(params32->latency)
    };
    nx_get_latency(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_current_padding(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 padding;
    } *params32 = args;
    struct get_current_padding_params params =
    {
        .stream = params32->stream,
        .padding = ULongToPtr(params32->padding)
    };
    nx_get_current_padding(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_next_packet_size(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 frames;
    } *params32 = args;
    struct get_next_packet_size_params params =
    {
        .stream = params32->stream,
        .frames = ULongToPtr(params32->frames)
    };
    nx_get_next_packet_size(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_frequency(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 freq;
    } *params32 = args;
    struct get_frequency_params params =
    {
        .stream = params32->stream,
        .freq = ULongToPtr(params32->freq)
    };
    nx_get_frequency(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_position(void *args)
{
    struct
    {
        stream_handle stream;
        BOOL device;
        HRESULT result;
        PTR32 pos;
        PTR32 qpctime;
    } *params32 = args;
    struct get_position_params params =
    {
        .stream = params32->stream,
        .device = params32->device,
        .pos = ULongToPtr(params32->pos),
        .qpctime = ULongToPtr(params32->qpctime)
    };
    nx_get_position(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_set_volumes(void *args)
{
    struct
    {
        stream_handle stream;
        float master_volume;
        PTR32 volumes;
        PTR32 session_volumes;
    } *params32 = args;
    struct set_volumes_params params =
    {
        .stream = params32->stream,
        .master_volume = params32->master_volume,
        .volumes = ULongToPtr(params32->volumes),
        .session_volumes = ULongToPtr(params32->session_volumes),
    };
    return nx_set_volumes(&params);
}

static NTSTATUS nx_wow64_set_event_handle(void *args)
{
    struct
    {
        stream_handle stream;
        PTR32 event;
        HRESULT result;
    } *params32 = args;
    struct set_event_handle_params params =
    {
        .stream = params32->stream,
        .event = ULongToHandle(params32->event)
    };

    nx_set_event_handle(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_prop_value(void *args)
{
    struct propvariant32
    {
        WORD vt;
        WORD pad1, pad2, pad3;
        union
        {
            ULONG ulVal;
            PTR32 ptr;
            ULARGE_INTEGER uhVal;
        };
    } *value32;
    struct
    {
        PTR32 device;
        EDataFlow flow;
        PTR32 guid;
        PTR32 prop;
        HRESULT result;
        PTR32 value;
        PTR32 buffer; /* caller allocated buffer to hold value's strings */
        PTR32 buffer_size;
    } *params32 = args;
    PROPVARIANT value;
    struct get_prop_value_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .guid = ULongToPtr(params32->guid),
        .prop = ULongToPtr(params32->prop),
        .value = &value,
        .buffer = ULongToPtr(params32->buffer),
        .buffer_size = ULongToPtr(params32->buffer_size)
    };
    nx_get_prop_value(&params);
    params32->result = params.result;
    if (SUCCEEDED(params.result))
    {
        value32 = UlongToPtr(params32->value);
        value32->vt = value.vt;
        switch (value.vt)
        {
        case VT_UI4:
            value32->ulVal = value.ulVal;
            break;
        case VT_LPWSTR:
            value32->ptr = params32->buffer;
            break;
        default:
            break;
        }
    }
    return STATUS_SUCCESS;
}

/* MIDI/aux enumeration must report zero devices, not leave output fields
 * untouched when winmm probes the selected driver. */
static NTSTATUS nx_wow64_midi_init(void *args)
{ *(UINT *)ULongToPtr(*(PTR32 *)args) = 0; return STATUS_SUCCESS; }
static NTSTATUS nx_wow64_midi_message(void *args)
{
    struct { UINT dev, msg; PTR32 user, p1, p2, err, notify; } *p = args;
    *(UINT *)ULongToPtr(p->err) = (p->msg == MODM_GETNUMDEVS || p->msg == MIDM_GETNUMDEVS) ? 0 : MMSYSERR_BADDEVICEID;
    if (p->notify) *(BOOL *)ULongToPtr(p->notify) = FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_wow64_midi_wait(void *args)
{
    struct { PTR32 quit, notify; } *p = args;
    *(BOOL *)ULongToPtr(p->quit) = TRUE;
    *(BOOL *)ULongToPtr(p->notify) = FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_wow64_aux_message(void *args)
{
    struct { UINT dev, msg; PTR32 user, p1, p2, err; } *p = args;
    *(UINT *)ULongToPtr(p->err) = p->msg == AUXDM_GETNUMDEVS || p->msg == DRVM_INIT ||
        p->msg == DRVM_EXIT ? 0 : MMSYSERR_BADDEVICEID;
    return STATUS_SUCCESS;
}
const unixlib_entry_t wine_nx_audio_wow64_unix_funcs[] =
{
    nx_process_attach, nx_not_implemented, nx_process_attach, nx_process_attach, nx_wow64_get_endpoint_ids,
    nx_wow64_create_stream, nx_wow64_release_stream, nx_start, nx_stop, nx_reset,
    nx_wow64_get_render_buffer, nx_release_render_buffer, nx_wow64_get_capture_buffer,
    nx_release_capture_buffer, nx_wow64_is_format_supported, nx_not_implemented,
    nx_wow64_get_mix_format, nx_wow64_get_device_period, nx_wow64_get_buffer_size,
    nx_wow64_get_latency, nx_wow64_get_current_padding, nx_wow64_get_next_packet_size,
    nx_wow64_get_frequency, nx_wow64_get_position, nx_wow64_set_volumes,
    nx_wow64_set_event_handle, nx_not_implemented, nx_wow64_test_connect, nx_is_started,
    nx_wow64_get_prop_value, nx_midi_get_driver, nx_wow64_midi_init, nx_midi_release,
    nx_wow64_midi_message, nx_wow64_midi_message, nx_wow64_midi_wait, nx_wow64_aux_message
};
C_ASSERT(ARRAY_SIZE(wine_nx_audio_wow64_unix_funcs) == funcs_count);
const unsigned int wine_nx_audio_wow64_unix_count = ARRAY_SIZE(wine_nx_audio_wow64_unix_funcs);
