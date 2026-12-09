/* Exercise the real backend with an audout ownership simulator. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <pthread.h>
#include <unistd.h>
#include "../source/audio_unix.c"

static AudioOutBuffer *queued[NX_BUFFERS];
static unsigned int queued_count, ready;
static BOOL host_started;
static AudioTarget simulated_audio_target = AudioTarget_Invalid;
Result audoutInitialize(void) { return 0; }
void audoutExit(void) { queued_count = ready = 0; host_started = FALSE; }
static unsigned int audctl_opens, audctl_closes;
static BOOL audctl_refused;
Result audctlInitialize(void) { audctl_opens++; return audctl_refused ? 1 : 0; }
void audctlExit(void) { audctl_closes++; }
Result audctlGetActiveOutputTarget(AudioTarget *target) { *target = simulated_audio_target; return 0; }
Result audoutStartAudioOut(void) { host_started = TRUE; return 0; }
Result audoutStopAudioOut(void) { host_started = FALSE; return 0; }
Result audoutAppendAudioOutBuffer(AudioOutBuffer *b)
{
    unsigned int i;
    assert(queued_count < NX_BUFFERS);
    assert(!((UINT_PTR)b->buffer & 0xfff));
    assert(b->data_size <= b->buffer_size);
    for (i = 0; i < queued_count; i++) assert(queued[i] != b);
    queued[queued_count++] = b;
    return 0;
}
Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer **b, u32 *count)
{
    *count = 0; *b = NULL;
    if (ready && queued_count)
    {
        unsigned int i;
        *b = queued[0]; *count = 1;
        for (i = 0; i + 1 < queued_count; i++) queued[i] = queued[i + 1];
        queued_count--; ready--;
    }
    return 0;
}
void armDCacheFlush(void *p, size_t size) { (void)p; (void)size; }
Result svcSetThreadPriority(Handle h, u32 priority) { (void)h; (void)priority; return 0; }
void *memalign(size_t alignment, size_t size)
{ void *p = NULL; if (posix_memalign(&p, alignment, size)) return NULL; return p; }
NTSTATUS WINAPI NtAllocateVirtualMemory(HANDLE proc, void **p, ULONG_PTR bits, SIZE_T *size, ULONG type, ULONG prot)
{
    (void)proc; (void)type; (void)prot;
    assert(bits == 0xffffffff00000000ULL);
    *p = calloc(1, *size); return *p ? 0 : STATUS_NO_MEMORY;
}
NTSTATUS WINAPI NtFreeVirtualMemory(HANDLE proc, void **p, SIZE_T *size, ULONG type)
{ (void)proc; (void)size; (void)type; free(*p); *p = NULL; return 0; }
NTSTATUS WINAPI NtSetEvent(HANDLE event, LONG *state) { (void)event; (void)state; return 0; }
NTSTATUS WINAPI NtWaitForSingleObject(HANDLE h, BOOLEAN alert, const LARGE_INTEGER *time)
{ (void)h; (void)alert; (void)time; return 0; }
NTSTATUS WINAPI NtClose(HANDLE h) { (void)h; return 0; }
static unsigned int timer_delays;
NTSTATUS WINAPI NtDelayExecution(BOOLEAN alert, const LARGE_INTEGER *time)
{ (void)alert; (void)time; __atomic_add_fetch(&timer_delays, 1, __ATOMIC_RELAXED); usleep(100); return 0; }
NTSTATUS WINAPI NtQueryPerformanceCounter(LARGE_INTEGER *n, LARGE_INTEGER *f)
{ n->QuadPart = 10000000; if (f) f->QuadPart = 10000000; return 0; }
NTSTATUS WINAPI PsCreateSystemThread(PHANDLE handle, ULONG access, POBJECT_ATTRIBUTES attrs,
                                    HANDLE process, PCLIENT_ID client, PRTL_THREAD_START_ROUTINE start, PVOID arg)
{ (void)access; (void)attrs; (void)process; (void)client; (void)start; (void)arg; *handle = (HANDLE)1; return 0; }
void WINAPI RtlInitUnicodeString(PUNICODE_STRING string, PCWSTR source)
{ string->Buffer = (WCHAR *)source; string->Length = string->MaximumLength = 0; }
NTSTATUS WINAPI NtSetInformationThread(HANDLE thread, THREADINFOCLASS info, LPCVOID data, ULONG size)
{ (void)thread; (void)info; (void)data; (void)size; return 0; }

static WAVEFORMATEXTENSIBLE channel_format(unsigned int channels, DWORD mask, unsigned int bits)
{
    WAVEFORMATEXTENSIBLE fmt = {0};
    fmt.Format = (WAVEFORMATEX){WAVE_FORMAT_EXTENSIBLE, channels, NX_RATE,
        NX_RATE * channels * bits / 8, channels * bits / 8, bits, 22};
    fmt.Samples.wValidBitsPerSample = bits;
    fmt.dwChannelMask = mask;
    fmt.SubFormat = bits == 32 ? nx_subtype_float : nx_subtype_pcm;
    return fmt;
}

static void test_channel_layout(unsigned int channels, DWORD mask, const float weights[][2])
{
    WAVEFORMATEXTENSIBLE fmt = channel_format(channels, mask, 32);
    stream_handle handle = 0;
    UINT32 count = 0;
    BYTE *data;
    struct create_stream_params create = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED,
        .duration=300000, .fmt=&fmt.Format, .channel_count=&count, .stream=&handle,
        .flags=AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM};
    struct get_render_buffer_params get = {.frames=channels + 2, .data=&data};
    struct release_render_buffer_params put = {.written_frames=channels + 2};
    struct start_params start;
    struct set_event_handle_params event = {.event=(HANDLE)1};
    struct release_stream_params release;
    struct set_volumes_params volume;
    float vols[NX_MAX_CHANNELS], session[NX_MAX_CHANNELS];
    float totals[2] = {0};
    struct nx_audio_stream *s;
    short *out;
    unsigned int i, c;

    nx_create_stream(&create);
    assert(create.result == S_OK && count == channels && handle);
    s = nx_stream(handle);
    get.stream = put.stream = start.stream = event.stream = release.stream = handle;
    nx_set_event_handle(&event); assert(event.result == S_OK);
    nx_get_render_buffer(&get); assert(get.result == S_OK);
    memset(data, 0, get.frames * fmt.Format.nBlockAlign);
    for (c = 0; c < channels; c++)
    {
        ((float *)data)[c * channels + c] = 1;
        ((float *)data)[channels * channels + c] = 1;
        ((float *)data)[(channels + 1) * channels + c] = -1;
        totals[0] += weights[c][0]; totals[1] += weights[c][1];
        vols[c] = session[c] = 1;
    }
    nx_release_render_buffer(&put); assert(put.result == S_OK);
    nx_start(&start); assert(start.result == S_OK && queued_count == 1);
    out = queued[0]->buffer;
    for (c = 0; c < channels; c++) for (i = 0; i < 2; i++)
        assert(abs(out[c * 2 + i] - (int)(weights[c][i] * 32767)) <= 2);
    for (i = 0; i < 2; i++)
    {
        assert(abs(out[channels * 2 + i] - (int)(totals[i] * 32767)) <= 2);
        assert(abs(out[(channels + 1) * 2 + i] + (int)(totals[i] * 32767)) <= 2);
    }
    ready = 1; nx_pump(); assert(!s->held && !queued_count);

    get.frames = put.written_frames = 1;
    for (c = 0; c < channels; c++)
    {
        nx_get_render_buffer(&get); assert(get.result == S_OK);
        memset(data, 0, fmt.Format.nBlockAlign);
        ((float *)data)[c] = 1;
        nx_release_render_buffer(&put); assert(put.result == S_OK);
        /* Changes after submission must affect queued audio exactly once. */
        vols[c] = .5f; session[c] = .5f;
        volume = (struct set_volumes_params){handle, .5f, vols, session};
        nx_set_volumes(&volume);
        nx_pump(); assert(queued_count == 1);
        out = queued[0]->buffer;
        for (i = 0; i < 2; i++)
            assert(abs(out[i] - (int)(weights[c][i] * 32767 * .125f)) <= 2);
        ready = 1; nx_pump();
        vols[c] = session[c] = 1;
        volume.master_volume = 1; nx_set_volumes(&volume);
    }
    put.flags = AUDCLNT_BUFFERFLAGS_SILENT;
    s->read = s->capacity - 1;
    get.frames = put.written_frames = 2;
    nx_get_render_buffer(&get); assert(get.result == S_OK);
    memset(data, 0xff, get.frames * fmt.Format.nBlockAlign);
    nx_release_render_buffer(&put); assert(put.result == S_OK);
    nx_pump(); assert(queued_count == 1);
    out = queued[0]->buffer;
    assert(!out[0] && !out[1] && !out[2] && !out[3]);
    ready = 1; nx_pump(); assert(!s->held && s->read == 1);
    nx_release_stream(&release); assert(release.result == S_OK && !active && !queued_count);
}

static void test_multichannel(void)
{
    const float root = .70710678f, scale = 1 + root * 2 + .5f;
    const float surround[][2] = {{1/scale,0}, {0,1/scale}, {root/scale,root/scale},
        {.5f/scale,.5f/scale}, {root/scale,0}, {0,root/scale}};
    const float quad[][2] = {{1/(1+root),0}, {0,1/(1+root)}, {root/(1+root),0}, {0,root/(1+root)}};
    const float stereo[][2] = {{1,0}, {0,1}};
    const float mono[][2] = {{1,1}};
    const float seven_scale = scale + root;
    const float seven[][2] = {{1/seven_scale,0}, {0,1/seven_scale}, {root/seven_scale,root/seven_scale},
        {.5f/seven_scale,.5f/seven_scale}, {root/seven_scale,0}, {0,root/seven_scale},
        {root/seven_scale,0}, {0,root/seven_scale}};
    const float left_center[][2] = {{1/(1+root),0}, {root/(1+root),root/(1+root)}};
    WAVEFORMATEXTENSIBLE fmt = channel_format(6, 0x3f, 32);
    struct is_format_supported_params supported = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED, .fmt_in=&fmt.Format};

    test_channel_layout(1, SPEAKER_FRONT_CENTER, mono);
    test_channel_layout(2, 3, stereo);
    test_channel_layout(4, 0x33, quad);
    test_channel_layout(6, 0x3f, surround);
    test_channel_layout(6, 0x60f, surround);
    test_channel_layout(8, 0x63f, seven);
    test_channel_layout(2, SPEAKER_FRONT_LEFT | SPEAKER_FRONT_CENTER, left_center);
    nx_is_format_supported(&supported); assert(supported.result == S_OK);
    supported.share = AUDCLNT_SHAREMODE_EXCLUSIVE;
    nx_is_format_supported(&supported); assert(supported.result == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED);
    supported.share = AUDCLNT_SHAREMODE_SHARED;
    fmt.dwChannelMask = 0;
    nx_is_format_supported(&supported); assert(supported.result == AUDCLNT_E_UNSUPPORTED_FORMAT);
    fmt.dwChannelMask = 0x8000003f;
    assert(!nx_format(&fmt.Format));
    fmt = channel_format(9, 0x1ff, 32); assert(!nx_format(&fmt.Format));
    fmt = channel_format(6, 0x3f, 32);
    fmt.Format.cbSize = 0; assert(!nx_format(&fmt.Format));
    fmt.Format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT; assert(!nx_format(&fmt.Format));
}

static void test_pcm_channels(void)
{
    static const BYTE samples[][4] = {{0,0,0,0}, {0,0xc0,0,0}, {0,0,0xc0,0}, {0,0,0,0xc0}};
    static const short expected[] = {-32768, -16384, -16384, -16384};
    unsigned int bits, c;
    for (bits = 8; bits <= 32; bits += 8)
    {
        WAVEFORMATEXTENSIBLE fmt = channel_format(6, 0x3f, bits);
        stream_handle handle;
        UINT32 channels;
        BYTE *data;
        struct create_stream_params create = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED,
            .duration=300000, .fmt=&fmt.Format, .channel_count=&channels, .stream=&handle};
        struct get_render_buffer_params get = {.frames=1, .data=&data};
        struct release_render_buffer_params put = {.written_frames=1};
        struct release_stream_params release;
        fmt.SubFormat = nx_subtype_pcm;
        nx_create_stream(&create); assert(create.result == S_OK && channels == 6);
        get.stream = put.stream = release.stream = handle;
        nx_get_render_buffer(&get); assert(get.result == S_OK);
        for (c = 0; c < 6; c++) memcpy(data + c * bits / 8, samples[bits / 8 - 1], bits / 8);
        nx_release_render_buffer(&put); assert(put.result == S_OK);
        for (c = 0; c < 6; c++) assert(((short *)nx_stream(handle)->ring)[c] == expected[bits / 8 - 1]);
        nx_release_stream(&release); assert(release.result == S_OK);
    }
}

static void test_headphone_crossfeed(void)
{
    int original[] = {16000, 0, 0, 0, 0, 0, 0, 0};
    int disabled[sizeof(original) / sizeof(original[0])];
    int first[4], second[4], together[8], gated[8];
    float split_state[2], together_state[2] = {0};

    memcpy(disabled, original, sizeof(original));
    crossfeed_lowpass[0] = 1234;
    crossfeed_lowpass[1] = -5678;
    headphone_crossfeed = FALSE;
    nx_headphone_process(disabled, 4);
    assert(!memcmp(disabled, original, sizeof(original)));
    assert(crossfeed_lowpass[0] == 1234 && crossfeed_lowpass[1] == -5678);

    headphone_crossfeed = TRUE;
    memset(crossfeed_lowpass, 0, sizeof(crossfeed_lowpass));
    memcpy(first, original, sizeof(first));
    memcpy(second, original + 4, sizeof(second));
    memcpy(together, original, sizeof(original));
    memcpy(gated, original, sizeof(original));
    nx_crossfeed_process(first, 2, crossfeed_lowpass);
    nx_crossfeed_process(second, 2, crossfeed_lowpass);  /* history carries into the next chunk */
    memcpy(split_state, crossfeed_lowpass, sizeof(split_state));
    nx_crossfeed_process(together, 4, together_state);
    memset(crossfeed_lowpass, 0, sizeof(crossfeed_lowpass));
    nx_headphone_process(gated, 4);
    assert(!memcmp(gated, together, sizeof(gated)));
    assert(!memcmp(first, together, sizeof(first)));
    assert(!memcmp(second, together + 4, sizeof(second)));
    assert(first[1] > 0 && first[1] > first[3] && first[3] > second[1] && second[1] > second[3]);
    assert(!memcmp(split_state, together_state, sizeof(split_state)));
    memcpy(crossfeed_lowpass, split_state, sizeof(crossfeed_lowpass));
    headphone_crossfeed = FALSE;
}

/* What the crossfeed does to what a listener hears: the middle untouched,
 * a side's low frequencies 4.5 dB down in the other ear, its high ones
 * kept on its side. */
static void test_crossfeed_response(void)
{
    static int mono[4800 * 2], tone[4800 * 2];
    float state[2] = {0};
    char text[64];
    unsigned int i;
    double left, right, level;

    /* Centred material of any kind comes out exactly as it went in. */
    for (i = 0; i < 4800; i++)
        mono[i * 2] = mono[i * 2 + 1] = (int)(12000 * sin(i * 0.013) + 9000 * sin(i * 1.7) + (i % 7) * 300 - 900);
    memcpy(tone, mono, sizeof(tone));
    nx_crossfeed_process(tone, 4800, state);
    assert(!memcmp(tone, mono, sizeof(tone)));

    /* A low tone (100 Hz) hard left: the right ear hears it 4 to 5 dB below
     * the left, once the filter has settled. */
    memset(state, 0, sizeof(state));
    for (i = 0; i < 4800; i++)
    {
        tone[i * 2] = (int)(16000 * sin(2 * M_PI * 100 * i / NX_RATE));
        tone[i * 2 + 1] = 0;
    }
    nx_crossfeed_process(tone, 4800, state);
    for (i = 2400, left = right = 0; i < 4800; i++)
    {
        left += (double)tone[i * 2] * tone[i * 2];
        right += (double)tone[i * 2 + 1] * tone[i * 2 + 1];
    }
    level = 10 * log10(left / right);
    assert(level > 4.0 && level < 5.5);

    /* A high one (12 kHz) hard left stays on the left: the right ear gets
     * next to nothing of it, the left nearly all. */
    memset(state, 0, sizeof(state));
    for (i = 0; i < 4800; i++)
    {
        tone[i * 2] = (int)(16000 * sin(2 * M_PI * 12000 * i / NX_RATE));
        tone[i * 2 + 1] = 0;
    }
    nx_crossfeed_process(tone, 4800, state);
    for (i = 2400, left = right = 0; i < 4800; i++)
    {
        left += (double)tone[i * 2] * tone[i * 2];
        right += (double)tone[i * 2 + 1] * tone[i * 2 + 1];
    }
    assert(10 * log10(left / right) > 25);
    assert(left > 0.97 * 0.97 * 2400 * 16000.0 * 16000 / 2);

    /* The runtime's line says the crossfeed went over the sound, once. */
    wine_nx_audio_describe(text, sizeof(text));
    assert(!strcmp(text, " audio_fx=crossfeed"));
    wine_nx_audio_describe(text, sizeof(text));
    assert(!strcmp(text, ""));
}

static void test_handheld_speaker_clarity(void)
{
    int original[] = {16000, 0, 0, 0, 0, 0, 0, 0};
    int first[4], second[4], together[8], tone[1024 * 2], peaks[] = {50000, -50000};
    float together_bass[2], together_presence[2];
    float crossfeed_before[2] = {1234, -5678};
    unsigned int i;

    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    memcpy(crossfeed_lowpass, crossfeed_before, sizeof(crossfeed_before));
    headphone_crossfeed = FALSE;
    handheld_speaker_clarity = FALSE;
    memcpy(first, original, sizeof(first));
    nx_audio_process(first, 2);
    assert(!memcmp(first, original, sizeof(first)));

    /* Split calls must keep filter history, and the speaker profile wins if
     * both environment settings were enabled in an older config file. */
    headphone_crossfeed = TRUE;
    handheld_speaker_clarity = TRUE;
    memcpy(first, original, sizeof(first));
    memcpy(second, original + 4, sizeof(second));
    memcpy(together, original, sizeof(original));
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    nx_audio_process(first, 2);
    nx_audio_process(second, 2);
    memcpy(together_bass, speaker_bass_lowpass, sizeof(together_bass));
    memcpy(together_presence, speaker_presence_lowpass, sizeof(together_presence));
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    nx_audio_process(together, 4);
    assert(!memcmp(first, together, sizeof(first)));
    assert(!memcmp(second, together + 4, sizeof(second)));
    assert(!memcmp(together_bass, speaker_bass_lowpass, sizeof(together_bass)));
    assert(!memcmp(together_presence, speaker_presence_lowpass, sizeof(together_presence)));
    assert(!memcmp(crossfeed_lowpass, crossfeed_before, sizeof(crossfeed_before)));

    /* A steady low tone is reduced; alternating upper detail is gently lifted. */
    for (i = 0; i < 1024; i++) tone[i * 2] = tone[i * 2 + 1] = 10000;
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    nx_speaker_process(tone, 1024);
    assert(tone[1023 * 2] > 8100 && tone[1023 * 2] < 8300);
    for (i = 0; i < 1024; i++) tone[i * 2] = tone[i * 2 + 1] = i & 1 ? -10000 : 10000;
    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    nx_speaker_process(tone, 1024);
    assert(abs(tone[1023 * 2]) > 10000);

    memset(speaker_bass_lowpass, 0, sizeof(speaker_bass_lowpass));
    memset(speaker_presence_lowpass, 0, sizeof(speaker_presence_lowpass));
    nx_speaker_process(peaks, 1);
    assert(peaks[0] > 30000 && peaks[0] <= 32767);
    assert(peaks[1] < -30000 && peaks[1] >= -32767);
    headphone_crossfeed = FALSE;
    handheld_speaker_clarity = FALSE;
}

/* audctl that will not open is asked again after a while, not on every
 * check; once open it is closed when the program ends. */
static void test_audctl_session(void)
{
    unsigned int i, opens;

    automatic_audio_profile = TRUE;
    audctl_initialized = FALSE;
    active_audio_target = AudioTarget_Invalid;
    target_poll_pumps = 0;
    audctl_refused = TRUE;
    opens = audctl_opens;
    nx_poll_audio_target();
    assert(audctl_opens == opens + 1 && !audctl_initialized);
    for (i = 0; i < NX_TARGET_RETRY_PUMPS; i++) nx_poll_audio_target();
    assert(audctl_opens == opens + 1);
    nx_poll_audio_target();
    assert(audctl_opens == opens + 2);
    audctl_refused = FALSE;
    target_poll_pumps = 0;
    simulated_audio_target = AudioTarget_Speaker;
    nx_poll_audio_target();
    assert(audctl_opens == opens + 3 && audctl_initialized && active_audio_target == AudioTarget_Speaker);
    nx_audctl_release();
    assert(audctl_closes == 1 && !audctl_initialized);
    nx_audctl_release();
    assert(audctl_closes == 1);
    automatic_audio_profile = FALSE;
    active_audio_target = AudioTarget_Invalid;
    simulated_audio_target = AudioTarget_Invalid;
}

/* Chosen while the game runs (the settings menu): each profile, and back. */
static void test_profile_set(void)
{
    int mix[] = {16000, 0};

    audctl_initialized = FALSE;
    wine_nx_audio_profile_set(3);
    assert(processing_configured && handheld_speaker_clarity && !headphone_crossfeed && !automatic_audio_profile);
    nx_audio_process(mix, 1);
    assert(mix[0] > 16000 && mix[1] == 0);
    wine_nx_audio_profile_set(2);
    assert(headphone_crossfeed && !handheld_speaker_clarity && !automatic_audio_profile);
    mix[0] = 16000; mix[1] = 0;
    nx_audio_process(mix, 1);
    assert(mix[1] > 0 && mix[0] < 16000);
    wine_nx_audio_profile_set(1);
    assert(automatic_audio_profile && !headphone_crossfeed && audctl_initialized &&
           active_audio_target == AudioTarget_Invalid && !target_poll_pumps);
    wine_nx_audio_profile_set(0);
    assert(!automatic_audio_profile && !headphone_crossfeed && !handheld_speaker_clarity);
    mix[0] = 16000; mix[1] = 0;
    nx_audio_process(mix, 1);
    assert(mix[0] == 16000 && mix[1] == 0);
}

static void test_automatic_audio_profile(void)
{
    int mix[] = {16000, 0};

    automatic_audio_profile = TRUE;
    headphone_crossfeed = handheld_speaker_clarity = FALSE;
    audctl_initialized = TRUE;
    active_audio_target = AudioTarget_Invalid;
    target_poll_pumps = 0;
    simulated_audio_target = AudioTarget_Speaker;
    nx_poll_audio_target();
    assert(active_audio_target == AudioTarget_Speaker);
    nx_audio_process(mix, 1);
    assert(mix[0] > 16000 && mix[1] == 0);

    simulated_audio_target = AudioTarget_Headphone;
    target_poll_pumps = 0;
    nx_poll_audio_target();
    assert(active_audio_target == AudioTarget_Headphone);
    mix[0] = 16000; mix[1] = 0;
    nx_audio_process(mix, 1);
    assert(mix[1] > 0);

    {
        char text[64];
        wine_nx_audio_describe(text, sizeof(text));
        assert(!strcmp(text, " audio_out=headphones audio_fx=crossfeed"));
    }

    simulated_audio_target = AudioTarget_Bluetooth;
    target_poll_pumps = 0;
    nx_poll_audio_target();
    assert(active_audio_target == AudioTarget_Bluetooth);
    mix[0] = 16000; mix[1] = 0;
    nx_audio_process(mix, 1);
    assert(mix[1] > 0);

    simulated_audio_target = AudioTarget_Tv;
    target_poll_pumps = 0;
    nx_poll_audio_target();
    assert(active_audio_target == AudioTarget_Tv);
    mix[0] = 16000; mix[1] = 0;
    nx_audio_process(mix, 1);
    assert(mix[0] == 16000 && mix[1] == 0);
    {
        char text[64];
        wine_nx_audio_describe(text, sizeof(text));   /* the Bluetooth one */
        wine_nx_audio_describe(text, sizeof(text));
        assert(!strcmp(text, " audio_out=tv"));
    }
    automatic_audio_profile = FALSE;
}

static void make_stream(WAVEFORMATEX *fmt, stream_handle *handle)
{
    UINT32 channels;
    struct create_stream_params create = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED,
        .duration=2000000, .fmt=fmt, .channel_count=&channels, .stream=handle};
    nx_create_stream(&create); assert(create.result == S_OK && *handle);
}

static void write_frames(stream_handle handle, const BYTE *frames, unsigned int count, unsigned int frame_bytes)
{
    BYTE *data;
    struct get_render_buffer_params get = {.stream=handle, .frames=count, .data=&data};
    struct release_render_buffer_params put = {.stream=handle, .written_frames=count};
    nx_get_render_buffer(&get); assert(get.result == S_OK);
    memcpy(data, frames, count * frame_bytes);
    nx_release_render_buffer(&put); assert(put.result == S_OK);
}

/* 44.1 kHz is interpolated, not picked from the nearest frame: a 1 kHz tone
 * comes out within a few steps of the true curve one source frame late, the
 * same however the client splits its writes. */
static void test_resampling(void)
{
    static short tone[4410];
    static const unsigned int splits[] = {441, 1, 37, 100, 441, 3, 882, 2505};
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 1, 44100, 88200, 2, 16, 0};
    WAVEFORMATEX wide = {WAVE_FORMAT_PCM, 2, 96000, 384000, 4, 16, 0};
    struct release_stream_params release;
    stream_handle whole = 0, pieces = 0, fast = 0;
    struct nx_audio_stream *a, *b, *c;
    unsigned int i, done, worst = 0;
    short frames[8][2];

    for (i = 0; i < 4410; i++) tone[i] = (short)lrint(16000 * sin(2 * M_PI * 1000 * i / 44100.0));
    make_stream(&fmt, &whole);
    make_stream(&fmt, &pieces);
    a = nx_stream(whole); b = nx_stream(pieces);
    write_frames(whole, (BYTE *)tone, 4410, 2);
    for (i = done = 0; i < sizeof(splits) / sizeof(splits[0]); done += splits[i++])
        write_frames(pieces, (BYTE *)(tone + done), splits[i], 2);
    assert(done == 4410 && a->held == 4800 && b->held == 4800 && a->converted == b->converted);
    assert(!memcmp(a->ring, b->ring, 4800 * 2 * sizeof(short)));
    for (i = 0; i < 4800; i++)
    {
        const short *out = (const short *)a->ring + i * 2;
        double at = i * 44100.0 / NX_RATE - 1;
        int want = at < 0 ? 0 : (int)lrint(16000 * sin(2 * M_PI * 1000 * at / 44100.0));
        unsigned int error = abs(out[0] - want);
        assert(out[0] == out[1]);
        if (at >= 0 && error > worst) worst = error;
    }
    assert(worst < 50);  /* the nearest frame was up to ~1100 off */
    release.stream = whole; nx_release_stream(&release); assert(release.result == S_OK);
    release.stream = pieces; nx_release_stream(&release); assert(release.result == S_OK);

    /* Faster sources keep every second frame, the history carried across writes. */
    for (i = 0; i < 8; i++) frames[i][0] = frames[i][1] = (short)(i * 100 + 100);
    make_stream(&wide, &fast);
    c = nx_stream(fast);
    write_frames(fast, (BYTE *)frames, 3, 4);
    write_frames(fast, (BYTE *)frames[3], 5, 4);
    assert(c->held == 4);
    assert(((short *)c->ring)[0] == 0 && ((short *)c->ring)[2] == 200 &&
           ((short *)c->ring)[4] == 400 && ((short *)c->ring)[6] == 600);
    release.stream = fast; nx_release_stream(&release); assert(release.result == S_OK && !active);
}

/* The client is woken once a period or when frames were taken, not on every
 * pump; every pump while nothing of it is queued. */
static void test_event_cadence(void)
{
    struct nx_audio_stream s = {0};
    unsigned int i, wakes;

    for (i = 0; i < 4; i++) assert(nx_stream_wants_event(&s));
    s.submitted = NX_CHUNK;
    for (i = wakes = 0; i < 20; i++) wakes += nx_stream_wants_event(&s);
    assert(wakes == 20 / NX_EVENT_PUMPS);
    s.released = TRUE;
    assert(nx_stream_wants_event(&s) && !s.released);
    assert(!nx_stream_wants_event(&s));
    s.released = TRUE;
    assert(nx_stream_wants_event(&s));
    assert(!nx_stream_wants_event(&s) && nx_stream_wants_event(&s));
}

static void *run_timer(void *arg) { nx_timer_loop(arg); return NULL; }

/* Nothing playing, the timer sleeps instead of pumping 200 times a second; a
 * start wakes it, and so does the end. */
static void test_timer_idle(void)
{
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    short frames[NX_CHUNK][2] = {{0}};
    struct release_stream_params release;
    struct start_params start;
    struct stop_params stop;
    stream_handle handle = 0;
    pthread_t timer;
    unsigned int before;

    make_stream(&fmt, &handle);
    assert(!output_running);
    __atomic_store_n(&timer_delays, 0, __ATOMIC_RELAXED);
    assert(!pthread_create(&timer, NULL, run_timer, NULL));
    usleep(20000);
    assert(!__atomic_load_n(&timer_delays, __ATOMIC_RELAXED));
    write_frames(handle, (BYTE *)frames, NX_CHUNK, 4);
    start.stream = handle; nx_start(&start); assert(start.result == S_OK && output_running);
    for (before = 0; before < 2000 && __atomic_load_n(&timer_delays, __ATOMIC_RELAXED) < 3; before++) usleep(1000);
    assert(__atomic_load_n(&timer_delays, __ATOMIC_RELAXED) >= 3);
    stop.stream = handle; nx_stop(&stop); assert(stop.result == S_OK && !output_running);
    usleep(5000);
    before = __atomic_load_n(&timer_delays, __ATOMIC_RELAXED);
    usleep(20000);
    assert(__atomic_load_n(&timer_delays, __ATOMIC_RELAXED) <= before + 1);
    pthread_mutex_lock(&audio_lock);
    audio_quit = TRUE;
    pthread_cond_broadcast(&audio_cond);
    pthread_mutex_unlock(&audio_lock);
    assert(!pthread_join(timer, NULL));
    pthread_mutex_lock(&audio_lock);
    audio_quit = FALSE;
    pthread_mutex_unlock(&audio_lock);
    release.stream = handle; nx_release_stream(&release); assert(release.result == S_OK && !active);
}

int main(void)
{
    struct test_connect_params connect = {0};
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM,2,48000,192000,4,16,0};
    stream_handle handle = 0;
    UINT32 channels = 0;
    struct create_stream_params create = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED,
        .duration=400000, .fmt=&fmt, .channel_count=&channels, .stream=&handle};
    const unsigned int total = (NX_BUFFERS + 1) * NX_CHUNK;
    BYTE *data = NULL;
    struct get_render_buffer_params get = {.frames=total, .data=&data};
    struct release_render_buffer_params put = {.written_frames=total};
    struct start_params startp;
    struct stop_params stopp;
    struct reset_params resetp;
    struct release_stream_params release;
    struct nx_audio_stream *s;
    unsigned int i, cycles, before;
    BOOL wrapped = FALSE;
    assert(!setenv("WINE_NX_HEADPHONE_CROSSFEED", "0", 1));
    assert(!setenv("WINE_NX_HANDHELD_SPEAKER_CLARITY", "0", 1));
    assert(!setenv("WINE_NX_AUDIO_AUTO_PROFILE", "0", 1));
    wine_nx_audio_unix_funcs[test_connect](&connect); assert(connect.priority == Priority_Preferred);
    assert(!headphone_crossfeed && !handheld_speaker_clarity);
    wine_nx_audio_unix_funcs[create_stream](&create); assert(create.result == S_OK && channels == 2 && handle);
    s = nx_stream(handle);
    get.stream = put.stream = handle;
    wine_nx_audio_unix_funcs[get_render_buffer](&get);
    assert(get.result == S_OK && data && (UINT_PTR)data > 0xffffffffu);
    for (i = 0; i < total; i++) { ((short *)data)[i*2] = i; ((short *)data)[i*2+1] = -i; }
    nx_release_render_buffer(&put); assert(put.result == S_OK && s->held == total);
    startp.stream = handle; nx_start(&startp);
    /* Only what audout can hold goes out; the rest stays owned by the ring. */
    assert(startp.result == S_OK && host_started && queued_count == NX_BUFFERS);
    assert(s->held == total && s->submitted == NX_BUFFERS * NX_CHUNK && !s->played);
    assert(((short *)queued[0]->buffer)[2] == 1);
    assert(((short *)queued[1]->buffer)[0] == NX_CHUNK);
    nx_pump(); assert(s->held == total && !s->played);
    ready = 1; nx_pump();
    assert(s->held == total - NX_CHUNK && s->played == NX_CHUNK && queued_count == NX_BUFFERS);
    assert(((short *)queued[NX_BUFFERS - 1]->buffer)[0] == (short)(NX_BUFFERS * NX_CHUNK));
    ready = NX_BUFFERS; nx_pump();
    assert(!s->held && s->played == total && !queued_count);
    /* Cross the ring boundary, preserving order and silence. */
    put.flags = AUDCLNT_BUFFERFLAGS_SILENT;
    for (cycles = 0; cycles < 2 * s->capacity / NX_CHUNK; cycles++)
    {
        before = s->read;
        get.frames = put.written_frames = NX_CHUNK;
        nx_get_render_buffer(&get); assert(get.result == S_OK);
        nx_release_render_buffer(&put); assert(put.result == S_OK);
        nx_pump(); assert(queued_count == 1);
        for (i = 0; i < NX_CHUNK; i++) assert(((short *)queued[0]->buffer)[i*2] == 0);
        ready = 1; nx_pump();
        if (s->read < before) wrapped = TRUE;
    }
    assert(wrapped);
    resetp.stream = handle; nx_reset(&resetp); assert(resetp.result == AUDCLNT_E_NOT_STOPPED);
    stopp.stream = handle; nx_stop(&stopp); assert(stopp.result == S_OK && !host_started);
    nx_reset(&resetp); assert(resetp.result == S_OK && !s->held && !s->played && !queued_count);
    get.frames = s->capacity + 1; nx_get_render_buffer(&get); assert(get.result == AUDCLNT_E_BUFFER_TOO_LARGE);
    get.frames = 1; nx_get_render_buffer(&get); assert(get.result == S_OK);
    nx_get_render_buffer(&get); assert(get.result == AUDCLNT_E_OUT_OF_ORDER);
    put.written_frames = 2; nx_release_render_buffer(&put); assert(put.result == AUDCLNT_E_INVALID_SIZE);
    nx_reset(&resetp); assert(resetp.result == AUDCLNT_E_BUFFER_OPERATION_PENDING);
    put.written_frames = 0; nx_release_render_buffer(&put); assert(put.result == S_OK);
    release.stream = handle; nx_release_stream(&release);
    assert(release.result == S_OK && !active && !queued_count);
    /* Common application format: mono 44.1 kHz float is converted to the
     * Switch's stereo 48 kHz signed-16 stream. */
    {
        WAVEFORMATEX converted = {WAVE_FORMAT_IEEE_FLOAT, 1, 44100, 176400, 4, 32, 0};
        struct create_stream_params converted_create = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED,
            .duration=400000, .fmt=&converted, .channel_count=&channels, .stream=&handle};
        float *source;
        nx_create_stream(&converted_create);
        assert(converted_create.result == S_OK && handle);
        get.stream = put.stream = handle; get.frames = put.written_frames = 441;
        nx_get_render_buffer(&get); assert(get.result == S_OK);
        source = (float *)data;
        for (i = 0; i < 441; i++) source[i] = i == 0 ? 0.5f : 0.0f;
        nx_release_render_buffer(&put); assert(put.result == S_OK && nx_stream(handle)->held == 480);
        release.stream = handle; nx_release_stream(&release);
        assert(release.result == S_OK);
    }
    /* Shared clients may select float without changing the mix format's valid bits. */
    {
        WAVEFORMATEXTENSIBLE mix, ds;
        struct get_mix_format_params mixp = {.flow=eRender, .fmt=&mix};
        struct is_format_supported_params supported = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED, .fmt_in=&ds.Format};
        struct create_stream_params ds_create = {.flow=eRender, .share=AUDCLNT_SHAREMODE_SHARED,
            .flags=AUDCLNT_STREAMFLAGS_NOPERSIST | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
            .duration=800000, .fmt=&ds.Format, .channel_count=&channels, .stream=&handle};
        float *source;
        nx_get_mix_format(&mixp);
        assert(mixp.result == S_OK && mix.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE);
        assert(mix.Format.nChannels == 2 && mix.dwChannelMask == 0x3);
        assert(mix.Format.wBitsPerSample == 32 && mix.Samples.wValidBitsPerSample == 32);
        assert(mix.Format.nBlockAlign == 8 && mix.Format.nAvgBytesPerSec == NX_RATE * 8);
        assert(!memcmp(&mix.SubFormat, &nx_subtype_float, sizeof(GUID)));
        assert(nx_format(&mix.Format));
        ds = mix;
        ds.SubFormat = nx_subtype_float;
        ds.Format.wBitsPerSample = 32;
        ds.Format.nBlockAlign = ds.Format.nChannels * ds.Format.wBitsPerSample / 8;
        ds.Format.nAvgBytesPerSec = ds.Format.nSamplesPerSec * ds.Format.nBlockAlign;
        assert(ds.Format.cbSize == sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX));
        assert(ds.Samples.wValidBitsPerSample == ds.Format.wBitsPerSample);
        nx_is_format_supported(&supported); assert(supported.result == S_OK);
        nx_create_stream(&ds_create); assert(ds_create.result == S_OK && handle);
        assert(nx_stream(handle)->source_tag == WAVE_FORMAT_IEEE_FLOAT);
        get.stream = put.stream = handle; get.frames = put.written_frames = 480;
        put.flags = 0;  /* the ring-wrap loop above left AUDCLNT_BUFFERFLAGS_SILENT set */
        nx_get_render_buffer(&get); assert(get.result == S_OK);
        source = (float *)data;
        for (i = 0; i < 960; i++) source[i] = i == 0 ? 0.5f : 0.0f;
        nx_release_render_buffer(&put); assert(put.result == S_OK && nx_stream(handle)->held == 480);
        /* float, not read as 32-bit PCM */
        assert(((short *)nx_stream(handle)->ring)[0] == 16383 && ((short *)nx_stream(handle)->ring)[1] == 0);
        release.stream = handle; nx_release_stream(&release);
        assert(release.result == S_OK);
    }
    {
        BYTE endpoint_buffer[256];
        struct get_endpoint_ids_params endpoints =
        {
            .flow = eRender, .endpoints = (struct endpoint *)endpoint_buffer,
            .size = sizeof(endpoint_buffer)
        };
        WCHAR driver[8] = {0xcccc};
        UINT err = 0xcccc;
        BOOL quit = FALSE;
        struct notify_context notify = {.send_notify = TRUE};
        struct midi_init_params midi_init_params = {.err = &err};
        struct midi_out_message_params midi_out = {.msg = MODM_GETNUMDEVS, .err = &err, .notify = &notify};
        struct midi_in_message_params midi_in = {.msg = MIDM_OPEN, .err = &err, .notify = &notify};
        struct midi_notify_wait_params midi_wait = {.quit = &quit, .notify = &notify};
        struct aux_message_params aux = {.msg = AUXDM_GETNUMDEVS, .err = &err};

        assert((UINT_PTR)&endpoints > 0xffffffffu && (UINT_PTR)endpoint_buffer > 0xffffffffu);
        wine_nx_audio_unix_funcs[get_endpoint_ids](&endpoints);
        assert(endpoints.result == S_OK && endpoints.num == 1 && endpoints.size <= sizeof(endpoint_buffer));
        wine_nx_audio_unix_funcs[midi_get_driver](driver);
        assert(!driver[0]);
        wine_nx_audio_unix_funcs[midi_init](&midi_init_params);
        assert(!err);
        wine_nx_audio_unix_funcs[midi_out_message](&midi_out);
        assert(!err && !notify.send_notify);
        notify.send_notify = TRUE;
        wine_nx_audio_unix_funcs[midi_in_message](&midi_in);
        assert(err == MMSYSERR_BADDEVICEID && !notify.send_notify);
        notify.send_notify = TRUE;
        wine_nx_audio_unix_funcs[midi_notify_wait](&midi_wait);
        assert(quit && !notify.send_notify);
        wine_nx_audio_unix_funcs[aux_message](&aux);
        assert(!err);
        aux.msg = AUXDM_GETDEVCAPS;
        wine_nx_audio_unix_funcs[aux_message](&aux);
        assert(err == MMSYSERR_BADDEVICEID);
    }
    {
        stream_handle a = 0, b = 0;
        struct create_stream_params first = create, second = create;
        struct nx_audio_stream *stream_a, *stream_b;
        first.stream = &a;
        second.stream = &b;
        nx_create_stream(&first);
        nx_create_stream(&second);
        assert(first.result == S_OK && second.result == S_OK && a && b);
        stream_a = nx_stream(a);
        stream_b = nx_stream(b);
        startp.stream = a; nx_start(&startp); assert(startp.result == S_OK);
        startp.stream = b; nx_start(&startp); assert(startp.result == S_OK);
        for (i = 0; i < 2; i++)
        {
            get.stream = put.stream = i ? b : a;
            get.frames = put.written_frames = NX_CHUNK;
            nx_get_render_buffer(&get); assert(get.result == S_OK);
            for (unsigned int j = 0; j < NX_CHUNK * 2; j++) ((short *)data)[j] = 20000;
            nx_release_render_buffer(&put); assert(put.result == S_OK);
        }
        nx_pump();
        assert(queued_count == 1 && ((short *)queued[0]->buffer)[0] == 32767);
        stopp.stream = a; nx_stop(&stopp); assert(stopp.result == S_OK && host_started);
        ready = 1; nx_pump();
        assert(!stream_a->held && !stream_b->held && stream_a->played == NX_CHUNK);
        release.stream = a; nx_release_stream(&release);
        assert(release.result == S_OK && active == stream_b && host_started);
        get.stream = put.stream = b;
        nx_get_render_buffer(&get); assert(get.result == S_OK);
        for (i = 0; i < NX_CHUNK * 2; i++) ((short *)data)[i] = -1000;
        nx_release_render_buffer(&put); assert(put.result == S_OK);
        nx_pump();
        assert(queued_count == 1 && ((short *)queued[0]->buffer)[0] == -1000);
        release.stream = b; nx_release_stream(&release);
        assert(release.result == S_OK && !active && !host_started && !queued_count);
    }
    test_multichannel();
    test_resampling();
    test_event_cadence();
    test_timer_idle();
    test_pcm_channels();
    test_headphone_crossfeed();
    test_crossfeed_response();
    test_handheld_speaker_clarity();
    test_audctl_session();
    test_profile_set();
    test_automatic_audio_profile();
    assert(!setenv("WINE_NX_HEADPHONE_CROSSFEED", "1", 1));
    assert(!setenv("WINE_NX_HANDHELD_SPEAKER_CLARITY", "1", 1));
    assert(!setenv("WINE_NX_AUDIO_AUTO_PROFILE", "1", 1));
    processing_configured = FALSE;
    wine_nx_audio_unix_funcs[test_connect](&connect);
    assert(connect.priority == Priority_Preferred && !headphone_crossfeed && !handheld_speaker_clarity && automatic_audio_profile);
    test_automatic_audio_profile();
    puts("Audio backend: playback, automatic speaker/wired/Bluetooth headphone profiles, manual voicing, channel volumes, formats, interpolated resampling, period events and an idle timer passed");
    return 0;
}
