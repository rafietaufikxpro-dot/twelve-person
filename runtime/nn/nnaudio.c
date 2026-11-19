/* nn::audio on the host (item 10 of the roadmap, milestone M1).
 *
 * Two ways for the guest to make sound are here:
 *
 *   AudioOut       the guest mixes into buffers it owns and appends them. The runtime
 *                  plays them on the host device and gives the finished buffers back
 *                  through GetReleasedAudioOutBuffer, exactly in the order they were
 *                  appended. Without a renderer sink this is the whole output path.
 *
 *   AudioRenderer  the guest builds a mixer tree (voices -> sub mixes -> final mix ->
 *                  device sink) and the runtime renders it. When a device sink is
 *                  there the renderer is what the speakers hear, so the AudioOut
 *                  buffers are only used for timing: their playback window is the
 *                  frame count the guest gave them, and they are released by that
 *                  clock, not played again (that would play everything twice).
 *
 * The mixer is ours: PCM 8/16/24/32 and float voices, mono or stereo, voice volume,
 * the sub mix volume of the voice's destination, the voice's pitch as a resampling
 * step, and the final mix. The graph is flattened: a sub mix's own destination and
 * nested sub mix mixes are not walked, because the game's tree is one level deep in
 * the places that matter for M1. Reverb, delay, aux, circular buffer sinks and the
 * biquad filter are reported, never silently ignored.
 *
 * The layout of each guest type is written down where it is read. Where the SDK does
 * not publish an order (AudioRendererParameter) only plausible values are taken and
 * the rest is opaque.
 */
#include "nnaudio.h"
#include "nn_stub.h"
#include "../audio/audio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RENDERERS 16
#define MAX_CONFIGS 16
#define MAX_VOICES 512
#define MAX_SUBMIXES 128
#define MAX_FINALMIXES 32
#define MAX_SINKS 32
#define MAX_OUTS 8
#define MAX_OUT_BUFFERS 64
#define MAX_WAVE_BUFFERS 32
#define MAX_RELEASED_WAVES 32
#define MAX_NAME 64

/* AudioOutBuffer, the order of the public SDK headers */
#define BUF_NEXT 0x00
#define BUF_DATA 0x08
#define BUF_CAPACITY 0x10
#define BUF_SIZE 0x18
#define BUF_OFFSET 0x20

/* ---------------------------------------------------------------- small helpers */

static uint64_t rd64(const void *p, size_t offset)
{
    uint64_t value;
    memcpy(&value, (const uint8_t *)p + offset, sizeof value);
    return value;
}

static uint32_t rd32(const void *p, size_t offset)
{
    uint32_t value;
    memcpy(&value, (const uint8_t *)p + offset, sizeof value);
    return value;
}

static uint16_t rd16(const void *p, size_t offset)
{
    uint16_t value;
    memcpy(&value, (const uint8_t *)p + offset, sizeof value);
    return value;
}

static void wr64(void *p, size_t offset, uint64_t value)
{
    memcpy((uint8_t *)p + offset, &value, sizeof value);
}

static void wr32(void *p, size_t offset, uint32_t value)
{
    memcpy((uint8_t *)p + offset, &value, sizeof value);
}

static void wr16(void *p, size_t offset, uint16_t value)
{
    memcpy((uint8_t *)p + offset, &value, sizeof value);
}

static int bytes_per_sample(int format)
{
    switch (format) {
    case NNAUDIO_FORMAT_PCM8:
        return 1;
    case NNAUDIO_FORMAT_PCM16:
        return 2;
    case NNAUDIO_FORMAT_PCM24:
        return 3;
    case NNAUDIO_FORMAT_PCM32:
    case NNAUDIO_FORMAT_FLOAT:
        return 4;
    case NNAUDIO_FORMAT_ADPCM:
        return 1;
    default:
        return 0;
    }
}

static int plausible_rate(uint32_t rate)
{
    return rate >= 8000 && rate <= 192000;
}

/* reports something once, so a piece that is not there is not printed every frame */
static void report_once(const char *what)
{
    static const char *seen[32];
    static int count;
    for (int i = 0; i < count; i++)
        if (seen[i] == what)
            return;
    if (count < 32)
        seen[count++] = what;
    nn_stub_report(what, 0);
}

/* ---------------------------------------------------------------- AudioOut */

typedef struct {
    void *guest;          /* the guest's AudioOutBuffer */
    uint64_t frames;
    uint64_t due;         /* audio_host_frames_submitted() when it has been played */
} OutBuffer;

typedef struct {
    int used;
    void *guest;
    uint32_t rate;
    uint32_t channels;
    int started;
    int64_t played_samples;
    OutBuffer pending[MAX_OUT_BUFFERS];
    int pending_head, pending_count;
    void *released[MAX_OUT_BUFFERS];
    int released_head, released_count;
} Out;

static Out g_outs[MAX_OUTS];

/* There is a device sink in the tree, so the renderer is what the speakers hear and
   the AudioOut buffers are only timing. */
static int has_device_sink(void);

static Out *out_find(const void *guest, int create)
{
    for (int i = 0; i < MAX_OUTS; i++)
        if (g_outs[i].used && g_outs[i].guest == guest)
            return &g_outs[i];
    if (!create)
        return NULL;
    for (int i = 0; i < MAX_OUTS; i++)
        if (!g_outs[i].used) {
            memset(&g_outs[i], 0, sizeof g_outs[i]);
            g_outs[i].used = 1;
            g_outs[i].guest = (void *)guest;
            g_outs[i].rate = 48000;
            g_outs[i].channels = 2;
            return &g_outs[i];
        }
    return NULL;
}

/* Moves the buffers whose playback window is over to the released list. */
static void out_collect(Out *out)
{
    uint64_t now = audio_host_frames_submitted();
    while (out->pending_count > 0) {
        OutBuffer *b = &out->pending[out->pending_head];
        if (now < b->due)
            break;
        if (out->released_count < MAX_OUT_BUFFERS) {
            out->released[(out->released_head + out->released_count) % MAX_OUT_BUFFERS] =
                b->guest;
            out->released_count++;
        }
        out->played_samples += (int64_t)b->frames;
        out->pending_head = (out->pending_head + 1) % MAX_OUT_BUFFERS;
        out->pending_count--;
    }
}

/* Plays guest samples that are not stereo. The host is stereo, the mixer is stereo,
   and an AudioOut with another channel count is converted here. */
static void play_guest_pcm(const uint8_t *data, size_t bytes, uint32_t channels)
{
    static int16_t stereo[4096 * 2];
    if (bytes == 0 || !data)
        return;
    size_t frames = bytes / (2u * channels);
    size_t done = 0;
    while (done < frames) {
        size_t n = frames - done;
        if (n > 4096)
            n = 4096;
        const int16_t *in = (const int16_t *)data + done * channels;
        for (size_t i = 0; i < n; i++) {
            int l, r;
            if (channels == 1) {
                l = r = in[i];
            } else {
                l = in[i * channels];
                r = in[i * channels + 1];
            }
            stereo[i * 2] = (int16_t)l;
            stereo[i * 2 + 1] = (int16_t)r;
        }
        audio_host_write_s16(stereo, (uint32_t)n);
        done += n;
    }
}

void nnaudio_initialize_audio_out_parameter(void *parameter)
{
    if (!parameter)
        return;
    wr32(parameter, 0, 48000);
    wr16(parameter, 4, 2);
    wr16(parameter, 6, 0);
}

int nnaudio_open_default_audio_out(void *audio_out, const void *parameter)
{
    if (!audio_out)
        return -1;

    Out *out = out_find(audio_out, 1);
    if (!out)
        return -1;

    uint32_t rate = parameter ? rd32(parameter, 0) : 0;
    uint32_t channels = parameter ? rd16(parameter, 4) : 0;
    if (!plausible_rate(rate))
        rate = 48000;
    if (channels == 0 || channels > 8)
        channels = 2;

    out->rate = rate;
    out->channels = channels;
    out->started = 0;
    out->played_samples = 0;
    out->pending_head = out->pending_count = 0;
    out->released_head = out->released_count = 0;

    if (!audio_host_is_open())
        audio_host_open(rate, 2);

    printf("nn::audio: OpenDefaultAudioOut: %u Hz, %u channels, %s\n", out->rate,
           out->channels, audio_host_has_device() ? "host device open"
                                                  : "no host device (silent)");
    return 0;
}

int nnaudio_close_audio_out(void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    if (!out)
        return 0;
    out->used = 0;
    return 0;
}

int nnaudio_start_audio_out(void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    if (!out)
        return 0;
    out->started = 1;
    return 0;
}

int nnaudio_stop_audio_out(void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    if (out)
        out->started = 0;
    return 0;
}

void nnaudio_set_audio_out_volume(void *audio_out, float volume)
{
    (void)audio_out;
    audio_host_set_volume(volume);
}

uint32_t nnaudio_get_audio_out_sample_rate(const void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    return out ? out->rate : 48000;
}

uint32_t nnaudio_get_audio_out_channel_count(const void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    return out ? out->channels : 2;
}

int nnaudio_get_audio_out_sample_format(const void *audio_out)
{
    (void)audio_out;
    return NNAUDIO_FORMAT_PCM16;
}

int64_t nnaudio_get_audio_out_played_sample_count(const void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    if (!out)
        return 0;
    out_collect(out);
    return out->played_samples;
}

void nnaudio_set_audio_out_buffer_info(void *buffer, void *data, size_t capacity,
                                       size_t size)
{
    if (!buffer)
        return;
    wr64(buffer, BUF_NEXT, 0);
    wr64(buffer, BUF_DATA, (uint64_t)(uintptr_t)data);
    wr64(buffer, BUF_CAPACITY, capacity);
    wr64(buffer, BUF_SIZE, size);
    wr64(buffer, BUF_OFFSET, 0);
}

void *nnaudio_get_audio_out_buffer_data_pointer(const void *buffer)
{
    return buffer ? (void *)(uintptr_t)rd64(buffer, BUF_DATA) : NULL;
}

size_t nnaudio_get_audio_out_buffer_data_size(const void *buffer)
{
    return buffer ? (size_t)rd64(buffer, BUF_SIZE) : 0;
}

int nnaudio_append_audio_out_buffer(void *audio_out, void *buffer)
{
    Out *out = out_find(audio_out, 0);
    if (!out || !buffer || !out->started)
        return 0;
    if (out->pending_count >= MAX_OUT_BUFFERS)
        return 0;

    const uint8_t *data = (const uint8_t *)(uintptr_t)rd64(buffer, BUF_DATA);
    size_t size = (size_t)rd64(buffer, BUF_SIZE);
    if (size == 0)
        size = (size_t)rd64(buffer, BUF_CAPACITY);
    uint64_t frames = size / (2ull * out->channels);

    /* Playing the buffer here is only right when the guest mixes itself; with a
       renderer sink the audio already went out through the renderer. */
    uint64_t due = audio_host_frames_submitted() + frames;
    if (!has_device_sink()) {
        /* the host's queue is the device: a quarter of a second ahead is as far as
           the guest may run, or the sound would be heard late instead of dropped */
        if (audio_host_queued_frames() > out->rate / 4)
            return 0;
        play_guest_pcm(data, size, out->channels);
        /* it is in the device's queue now, so it is released as soon as the guest
           asks again */
        due = audio_host_frames_submitted();
    }

    OutBuffer *b = &out->pending[(out->pending_head + out->pending_count) % MAX_OUT_BUFFERS];
    b->guest = buffer;
    b->frames = frames;
    b->due = due;
    out->pending_count++;
    return 1;
}

void *nnaudio_get_released_audio_out_buffer(void *audio_out)
{
    Out *out = out_find(audio_out, 0);
    if (!out)
        return NULL;
    out_collect(out);
    if (out->released_count == 0)
        return NULL;
    void *buffer = out->released[out->released_head];
    out->released_head = (out->released_head + 1) % MAX_OUT_BUFFERS;
    out->released_count--;
    return buffer;
}

/* ---------------------------------------------------------------- the mixer tree */

typedef struct {
    int used;
    const void *guest;
    const uint8_t *data;
    size_t frames;        /* frames in this buffer */
    int done;
} Wave;

typedef struct {
    int used;
    void *guest;
    int node_id;
    int sample_rate;
    int format;
    int channels;
    float volume;
    float pitch;
    float mix_volume;
    int priority;
    int play_state;
    int64_t played_samples;
    /* where in the queued waves the voice is; it has to survive a render or the
       wave would start over (and jump in phase) every few hundred frames */
    double position;
    void *destination;
    Wave waves[MAX_WAVE_BUFFERS];
    int wave_head, wave_count;
    const void *released[MAX_RELEASED_WAVES];
    int released_head, released_count;
} Voice;

typedef struct {
    int used;
    void *guest;
    int node_id;
    float volume;
    void *destination;
} SubMix;

typedef struct {
    int used;
    void *guest;
    void *config;
    void *final_mix;
    char device_name[MAX_NAME];
} Sink;

typedef struct {
    int used;
    void *guest;
    void *renderer;
    int64_t elapsed_frames;
} Config;

typedef struct {
    int used;
    uint64_t handle;
    void *event;
    uint32_t rate;
    uint32_t sample_count;
    int started;
    void *config;
    int64_t elapsed_frames;
} Renderer;

static Voice g_voices[MAX_VOICES];
static SubMix g_submixes[MAX_SUBMIXES];
static void *g_finalmixes[MAX_FINALMIXES];
static Sink g_sinks[MAX_SINKS];
static Config g_configs[MAX_CONFIGS];
static Renderer g_renderers[MAX_RENDERERS];

static uint64_t g_rendered_frames;

void nnaudio_init(void)
{
    memset(g_voices, 0, sizeof g_voices);
    memset(g_submixes, 0, sizeof g_submixes);
    memset(g_finalmixes, 0, sizeof g_finalmixes);
    memset(g_sinks, 0, sizeof g_sinks);
    memset(g_configs, 0, sizeof g_configs);
    memset(g_renderers, 0, sizeof g_renderers);
    memset(g_outs, 0, sizeof g_outs);
    g_rendered_frames = 0;
}

void nnaudio_shutdown(void)
{
    audio_host_close();
    nnaudio_init();
}

uint64_t nnaudio_frames_rendered(void) { return g_rendered_frames; }

uint32_t nnaudio_voices_playing(void)
{
    uint32_t count = 0;
    for (int i = 0; i < MAX_VOICES; i++)
        if (g_voices[i].used && g_voices[i].play_state == NNAUDIO_VOICE_PLAYING)
            count++;
    return count;
}

static int has_device_sink(void)
{
    for (int i = 0; i < MAX_SINKS; i++)
        if (g_sinks[i].used)
            return 1;
    return 0;
}

static Voice *voice_find(const void *guest, int create)
{
    for (int i = 0; i < MAX_VOICES; i++)
        if (g_voices[i].used && g_voices[i].guest == guest)
            return &g_voices[i];
    if (!create)
        return NULL;
    for (int i = 0; i < MAX_VOICES; i++)
        if (!g_voices[i].used) {
            memset(&g_voices[i], 0, sizeof g_voices[i]);
            g_voices[i].used = 1;
            g_voices[i].guest = (void *)guest;
            g_voices[i].sample_rate = 48000;
            g_voices[i].format = NNAUDIO_FORMAT_PCM16;
            g_voices[i].channels = 2;
            g_voices[i].volume = 1.0f;
            g_voices[i].pitch = 1.0f;
            g_voices[i].mix_volume = 1.0f;
            g_voices[i].play_state = NNAUDIO_VOICE_PAUSED;
            return &g_voices[i];
        }
    return NULL;
}

static SubMix *submix_find(const void *guest, int create)
{
    for (int i = 0; i < MAX_SUBMIXES; i++)
        if (g_submixes[i].used && g_submixes[i].guest == guest)
            return &g_submixes[i];
    if (!create)
        return NULL;
    for (int i = 0; i < MAX_SUBMIXES; i++)
        if (!g_submixes[i].used) {
            memset(&g_submixes[i], 0, sizeof g_submixes[i]);
            g_submixes[i].used = 1;
            g_submixes[i].guest = (void *)guest;
            g_submixes[i].volume = 1.0f;
            return &g_submixes[i];
        }
    return NULL;
}

static Config *config_find(const void *guest, int create)
{
    for (int i = 0; i < MAX_CONFIGS; i++)
        if (g_configs[i].used && g_configs[i].guest == guest)
            return &g_configs[i];
    if (!create)
        return NULL;
    for (int i = 0; i < MAX_CONFIGS; i++)
        if (!g_configs[i].used) {
            memset(&g_configs[i], 0, sizeof g_configs[i]);
            g_configs[i].used = 1;
            g_configs[i].guest = (void *)guest;
            return &g_configs[i];
        }
    return NULL;
}

static Renderer *renderer_find(uint64_t handle, int create)
{
    for (int i = 0; i < MAX_RENDERERS; i++)
        if (g_renderers[i].used && g_renderers[i].handle == handle)
            return &g_renderers[i];
    if (!create)
        return NULL;
    for (int i = 0; i < MAX_RENDERERS; i++)
        if (!g_renderers[i].used) {
            memset(&g_renderers[i], 0, sizeof g_renderers[i]);
            g_renderers[i].used = 1;
            g_renderers[i].handle = handle;
            g_renderers[i].rate = 48000;
            g_renderers[i].sample_count = 240;
            return &g_renderers[i];
        }
    return NULL;
}

/* Reads a sample of a wave buffer as stereo floats in -1..1. */
static void wave_sample(const Wave *wave, int format, int channels, uint64_t frame,
                        float *left, float *right)
{
    int bps = bytes_per_sample(format);
    size_t frame_bytes = (size_t)bps * (size_t)channels;
    const uint8_t *p = wave->data + frame * frame_bytes;

    float l = 0.0f, r = 0.0f;
    for (int channel = 0; channel < (channels > 2 ? 2 : channels); channel++) {
        const uint8_t *q = p + (size_t)channel * bps;
        float value = 0.0f;
        switch (format) {
        case NNAUDIO_FORMAT_PCM8:
            value = (float)(*(const int8_t *)q) / 128.0f;
            break;
        case NNAUDIO_FORMAT_PCM16: {
            int16_t v;
            memcpy(&v, q, sizeof v);
            value = (float)v / 32768.0f;
            break;
        }
        case NNAUDIO_FORMAT_PCM24: {
            int32_t v = (int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 |
                                  (uint32_t)q[2] << 24) >> 8;
            value = (float)v / 8388608.0f;
            break;
        }
        case NNAUDIO_FORMAT_PCM32: {
            int32_t v;
            memcpy(&v, q, sizeof v);
            value = (float)(v / 2147483648.0);
            break;
        }
        case NNAUDIO_FORMAT_FLOAT: {
            memcpy(&value, q, sizeof value);
            if (value > 1.0f)
                value = 1.0f;
            if (value < -1.0f)
                value = -1.0f;
            break;
        }
        default:
            value = 0.0f;
            break;
        }
        if (channel == 0)
            l = value;
        else
            r = value;
    }
    if (channels == 1)
        r = l;
    *left = l;
    *right = r;
}

/* The gain of everything above a voice: its destination's volume, when the
   destination is a sub mix that is there. */
static float voice_graph_gain(const Voice *voice)
{
    if (!voice->destination)
        return 1.0f;
    SubMix *sub = submix_find(voice->destination, 0);
    if (sub)
        return sub->volume;
    return 1.0f;
}

/* Renders the voices of one renderer into interleaved stereo 16-bit samples. */
/* Drops the waves the position has passed and finishes the voice when none are left.
   It also runs after the last frame of a render, so a voice that ends exactly there is
   released instead of waiting for the next render. */
static void voice_retire_waves(Voice *voice, double *position)
{
    while (voice->wave_count > 0) {
        Wave *wave = &voice->waves[voice->wave_head];
        if (*position < (double)wave->frames)
            break;
        *position -= (double)wave->frames;
        wave->done = 1;
        if (voice->released_count < MAX_RELEASED_WAVES) {
            voice->released[(voice->released_head + voice->released_count) %
                            MAX_RELEASED_WAVES] = wave->guest;
            voice->released_count++;
        }
        voice->wave_head = (voice->wave_head + 1) % MAX_WAVE_BUFFERS;
        voice->wave_count--;
    }
    if (voice->wave_count == 0) {
        voice->play_state = NNAUDIO_VOICE_FINISHED;
        *position = 0.0;
    }
}

static void mix_voices(Renderer *renderer, int16_t *out, uint32_t frames)
{
    float mix[1024 * 2];
    if (frames > 1024)
        frames = 1024;
    memset(mix, 0, sizeof(float) * 2 * frames);

    for (int i = 0; i < MAX_VOICES; i++) {
        Voice *voice = &g_voices[i];
        if (!voice->used || voice->play_state != NNAUDIO_VOICE_PLAYING)
            continue;
        if (!voice->wave_count)
            continue;
        if (bytes_per_sample(voice->format) == 0 || voice->format == NNAUDIO_FORMAT_ADPCM) {
            report_once("nn::audio: ADPCM voices are not decoded");
            continue;
        }

        float gain = voice->volume * voice->mix_volume * voice_graph_gain(voice);
        double step = (double)voice->sample_rate / (double)renderer->rate *
                      (voice->pitch > 0.0f ? voice->pitch : 1.0f);
        double position = voice->position;

        for (uint32_t frame = 0; frame < frames; frame++) {
            voice_retire_waves(voice, &position);
            if (voice->wave_count == 0)
                break;

            Wave *wave = &voice->waves[voice->wave_head];
            uint64_t index = (uint64_t)position;
            if (index >= wave->frames)
                index = wave->frames ? wave->frames - 1 : 0;
            float l, r;
            wave_sample(wave, voice->format, voice->channels, index, &l, &r);
            mix[frame * 2] += l * gain;
            mix[frame * 2 + 1] += r * gain;
            position += step;
            voice->played_samples++;
        }
        voice_retire_waves(voice, &position);
        voice->position = position;
    }

    for (uint32_t frame = 0; frame < frames; frame++) {
        float l = mix[frame * 2], r = mix[frame * 2 + 1];
        l = l > 1.0f ? 1.0f : (l < -1.0f ? -1.0f : l);
        r = r > 1.0f ? 1.0f : (r < -1.0f ? -1.0f : r);
        out[frame * 2] = (int16_t)(l * 32767.0f);
        out[frame * 2 + 1] = (int16_t)(r * 32767.0f);
    }
}

/* ---------------------------------------------------------------- parameter/config */

void nnaudio_initialize_renderer_parameter(void *parameter)
{
    if (!parameter)
        return;
    memset(parameter, 0, 0x20);
    wr32(parameter, 0, 48000);
    wr32(parameter, 4, 240);
}

int nnaudio_is_valid_renderer_parameter(const void *parameter)
{
    if (!parameter)
        return 0;
    return plausible_rate(rd32(parameter, 0));
}

void nnaudio_renderer_parameter_rate(const void *parameter, uint32_t *rate,
                                     uint32_t *sample_count)
{
    uint32_t r = parameter ? rd32(parameter, 0) : 0;
    uint32_t n = parameter ? rd32(parameter, 4) : 0;
    *rate = plausible_rate(r) ? r : 48000;
    *sample_count = (n >= 16 && n <= 1024) ? n : 240;
}

uint64_t nnaudio_renderer_work_buffer_size(const void *parameter)
{
    (void)parameter;
    return 0x100000; /* 1 MB: our mixer needs none of the console's work memory */
}

uint64_t nnaudio_renderer_config_work_buffer_size(const void *parameter)
{
    (void)parameter;
    return 0x100000;
}

int nnaudio_open_renderer(uint64_t *handle, void *event, const void *parameter,
                          void *work_buffer, size_t work_size)
{
    (void)work_buffer;
    (void)work_size;
    if (!handle)
        return -1;

    /* the SDK gives the guest a handle; the runtime's own number is what it uses */
    static uint64_t next_handle = 1;
    uint64_t number = next_handle++;
    Renderer *renderer = renderer_find(number, 1);
    if (!renderer)
        return -1;
    *handle = number;

    nnaudio_renderer_parameter_rate(parameter, &renderer->rate, &renderer->sample_count);
    renderer->event = event;
    renderer->started = 0;
    renderer->elapsed_frames = 0;

    if (!audio_host_is_open())
        audio_host_open(renderer->rate, 2);

    printf("nn::audio: OpenAudioRenderer: %u Hz, %u frames per render, %s\n",
           renderer->rate, renderer->sample_count,
           audio_host_has_device() ? "host device open" : "no host device (silent)");
    return 0;
}

int nnaudio_close_renderer(uint64_t handle)
{
    Renderer *renderer = renderer_find(handle, 0);
    if (!renderer)
        return 0;
    renderer->used = 0;
    return 0;
}

int nnaudio_start_renderer(uint64_t handle)
{
    Renderer *renderer = renderer_find(handle, 0);
    if (!renderer)
        return 0;
    renderer->started = 1;
    return 0;
}

int nnaudio_stop_renderer(uint64_t handle)
{
    Renderer *renderer = renderer_find(handle, 0);
    if (renderer)
        renderer->started = 0;
    return 0;
}

int nnaudio_execute_rendering(uint64_t handle)
{
    Renderer *renderer = renderer_find(handle, 0);
    if (!renderer)
        return 0;
    if (!renderer->started)
        return 0;

    static int16_t out[1024 * 2];
    uint32_t frames = renderer->sample_count;
    if (frames > 1024)
        frames = 1024;
    mix_voices(renderer, out, frames);
    audio_host_write_s16(out, frames);
    renderer->elapsed_frames += frames;
    g_rendered_frames += frames;
    if (renderer->config)
        config_find(renderer->config, 1)->elapsed_frames = renderer->elapsed_frames;
    return 0;
}

int nnaudio_request_update(uint64_t handle, const void *config)
{
    Renderer *renderer = renderer_find(handle, 0);
    if (renderer && config)
        renderer->config = (void *)config;
    return 0;
}

int64_t nnaudio_elapsed_frames(const void *config)
{
    Config *c = config_find(config, 0);
    return c ? c->elapsed_frames : 0;
}

void nnaudio_initialize_renderer_config(void *config, const void *parameter,
                                        void *work_buffer, size_t work_size)
{
    (void)work_buffer;
    (void)work_size;
    Config *c = config_find(config, 1);
    if (!c)
        return;
    (void)parameter;
}

int nnaudio_acquire_memory_pool(void *config, void *pool, void *memory, size_t size)
{
    (void)config;
    if (!pool)
        return -1;
    /* the pool is host memory here; remember that it is attached so the state reads
       back the way the game expects */
    wr32(pool, 0, 1);
    (void)memory;
    (void)size;
    return 0;
}

int nnaudio_release_memory_pool(void *config, void *pool)
{
    (void)config;
    if (pool)
        wr32(pool, 0, 0);
    return 0;
}

int nnaudio_get_memory_pool_state(const void *pool)
{
    return pool ? (int)rd32(pool, 0) : 0;
}

int nnaudio_is_memory_pool_attached(const void *pool)
{
    return pool ? (int)rd32(pool, 0) : 0;
}

int nnaudio_request_attach_memory_pool(void *pool)
{
    if (pool)
        wr32(pool, 0, 1);
    return 0;
}

int nnaudio_request_detach_memory_pool(void *pool)
{
    if (pool)
        wr32(pool, 0, 0);
    return 0;
}

/* ---- voices ---- */

int nnaudio_acquire_voice_slot(void *config, void *voice, int node_id, int sample_rate,
                               int format, int channel_count, const void *work,
                               size_t work_size)
{
    (void)config;
    (void)work;
    (void)work_size;
    Voice *v = voice_find(voice, 1);
    if (!v)
        return -1;
    v->node_id = node_id;
    v->sample_rate = plausible_rate((uint32_t)sample_rate) ? sample_rate : 48000;
    v->format = format;
    v->channels = channel_count >= 1 && channel_count <= 8 ? channel_count : 2;
    v->volume = 1.0f;
    v->pitch = 1.0f;
    v->mix_volume = 1.0f;
    v->play_state = NNAUDIO_VOICE_PAUSED;
    v->wave_head = v->wave_count = 0;
    v->released_head = v->released_count = 0;
    v->played_samples = 0;
    v->position = 0.0;
    if (format == NNAUDIO_FORMAT_ADPCM)
        report_once("nn::audio: ADPCM voices are not decoded");
    return 0;
}

int nnaudio_release_voice_slot(void *config, void *voice)
{
    (void)config;
    Voice *v = voice_find(voice, 0);
    if (v)
        v->used = 0;
    return 0;
}

/* WaveBuffer: +0x00 next, +0x08 buffer, +0x10 bufferSize, +0x18 startSampleIndex,
   +0x20 endSampleIndex. The sample indices are frames; when they are not there or
   out of range the whole buffer is played. */
void nnaudio_append_wave_buffer(void *voice, const void *wave_buffer)
{
    Voice *v = voice_find(voice, 1);
    if (!v || !wave_buffer)
        return;
    if (v->wave_count >= MAX_WAVE_BUFFERS) {
        report_once("nn::audio: too many wave buffers on one voice");
        return;
    }
    if (v->format == NNAUDIO_FORMAT_ADPCM) {
        report_once("nn::audio: ADPCM voices are not decoded");
        return;
    }

    const uint8_t *data = (const uint8_t *)(uintptr_t)rd64(wave_buffer, 0x08);
    uint64_t bytes = rd64(wave_buffer, 0x10);
    uint64_t start = rd64(wave_buffer, 0x18);
    uint64_t end = rd64(wave_buffer, 0x20);
    size_t frame_bytes = (size_t)bytes_per_sample(v->format) * (size_t)v->channels;
    if (!data || bytes == 0 || bytes > (64ull << 20) || frame_bytes == 0) {
        report_once("nn::audio: a wave buffer without a buffer was dropped");
        return;
    }

    uint64_t total = bytes / frame_bytes;
    if (start > total)
        start = total;
    if (end <= start || end > total)
        end = total;

    Wave *wave = &v->waves[(v->wave_head + v->wave_count) % MAX_WAVE_BUFFERS];
    wave->guest = wave_buffer;
    wave->data = data + start * frame_bytes;
    wave->frames = (size_t)(end - start);
    wave->done = 0;
    v->wave_count++;
}

void *nnaudio_get_released_wave_buffer(void *voice)
{
    Voice *v = voice_find(voice, 0);
    if (!v || v->released_count == 0)
        return NULL;
    const void *guest = v->released[v->released_head];
    v->released_head = (v->released_head + 1) % MAX_RELEASED_WAVES;
    v->released_count--;
    return (void *)guest;
}

int nnaudio_get_voice_play_state(const void *voice)
{
    Voice *v = voice_find(voice, 0);
    return v ? v->play_state : NNAUDIO_VOICE_INVALID;
}

void nnaudio_set_voice_play_state(void *voice, int state)
{
    Voice *v = voice_find(voice, 0);
    if (v)
        v->play_state = state;
}

int64_t nnaudio_get_voice_played_sample_count(const void *voice)
{
    Voice *v = voice_find(voice, 0);
    return v ? v->played_samples : 0;
}

void nnaudio_set_voice_volume(void *voice, float volume)
{
    Voice *v = voice_find(voice, 0);
    if (v)
        v->volume = volume < 0.0f ? 0.0f : volume;
}

void nnaudio_set_voice_pitch(void *voice, float pitch)
{
    Voice *v = voice_find(voice, 0);
    if (v)
        v->pitch = pitch > 0.0f ? pitch : 1.0f;
}

void nnaudio_set_voice_priority(void *voice, int priority)
{
    Voice *v = voice_find(voice, 0);
    if (v)
        v->priority = priority;
}

void nnaudio_set_voice_destination(void *config, void *voice, void *destination)
{
    (void)config;
    Voice *v = voice_find(voice, 0);
    if (v)
        v->destination = destination;
}

void nnaudio_set_voice_mix_volume(void *voice, void *destination, float volume,
                                  int input_index, int output_index)
{
    (void)destination;
    (void)input_index;
    (void)output_index;
    Voice *v = voice_find(voice, 0);
    if (v)
        v->mix_volume = volume < 0.0f ? 0.0f : volume;
}

void nnaudio_set_voice_src_quality(void *voice, int quality)
{
    (void)voice;
    (void)quality;
    report_once("nn::audio: the source quality of a voice is not used");
}

void nnaudio_set_voice_biquad_filter(void *voice, int index, const void *parameter)
{
    (void)voice;
    (void)index;
    (void)parameter;
    report_once("nn::audio: the biquad filter of a voice is not applied");
}

int nnaudio_is_voice_valid(const void *voice)
{
    return voice_find(voice, 0) != NULL;
}

int nnaudio_is_voice_dropped(const void *voice)
{
    Voice *v = voice_find(voice, 0);
    return v && v->play_state == NNAUDIO_VOICE_DROPPED;
}

int nnaudio_get_voice_node_id(const void *voice)
{
    Voice *v = voice_find(voice, 0);
    return v ? v->node_id : 0;
}

/* ---- sub mixes and final mixes ---- */

int nnaudio_acquire_sub_mix(void *config, void *sub_mix, int node_id, int count)
{
    (void)config;
    (void)count;
    SubMix *s = submix_find(sub_mix, 1);
    if (!s)
        return -1;
    s->node_id = node_id;
    s->volume = 1.0f;
    return 0;
}

int nnaudio_release_sub_mix(void *config, void *sub_mix)
{
    (void)config;
    SubMix *s = submix_find(sub_mix, 0);
    if (s)
        s->used = 0;
    return 0;
}

void nnaudio_set_sub_mix_volume(void *sub_mix, float volume)
{
    SubMix *s = submix_find(sub_mix, 0);
    if (s)
        s->volume = volume < 0.0f ? 0.0f : volume;
}

void nnaudio_set_sub_mix_destination(void *config, void *sub_mix, void *destination)
{
    (void)config;
    SubMix *s = submix_find(sub_mix, 0);
    if (s)
        s->destination = destination;
}

void nnaudio_set_sub_mix_mix_volume(void *sub_mix, void *destination, float volume,
                                    int input_index, int output_index)
{
    (void)destination;
    (void)input_index;
    (void)output_index;
    SubMix *s = submix_find(sub_mix, 0);
    if (s)
        s->volume = volume < 0.0f ? 0.0f : volume;
}

int nnaudio_get_sub_mix_node_id(const void *sub_mix)
{
    SubMix *s = submix_find(sub_mix, 0);
    return s ? s->node_id : 0;
}

int nnaudio_acquire_final_mix(void *config, void *final_mix, int count)
{
    (void)config;
    (void)count;
    for (int i = 0; i < MAX_FINALMIXES; i++)
        if (!g_finalmixes[i]) {
            g_finalmixes[i] = final_mix;
            return 0;
        }
    return -1;
}

int nnaudio_release_final_mix(void *config, void *final_mix)
{
    (void)config;
    for (int i = 0; i < MAX_FINALMIXES; i++)
        if (g_finalmixes[i] == final_mix)
            g_finalmixes[i] = NULL;
    return 0;
}

/* ---- device sink ---- */

void nnaudio_add_device_sink(void *config, void *sink, void *final_mix,
                             const char *device_name)
{
    for (int i = 0; i < MAX_SINKS; i++)
        if (g_sinks[i].used && g_sinks[i].guest == sink) {
            g_sinks[i].config = config;
            g_sinks[i].final_mix = final_mix;
            return;
        }
    for (int i = 0; i < MAX_SINKS; i++)
        if (!g_sinks[i].used) {
            memset(&g_sinks[i], 0, sizeof g_sinks[i]);
            g_sinks[i].used = 1;
            g_sinks[i].guest = sink;
            g_sinks[i].config = config;
            g_sinks[i].final_mix = final_mix;
            if (device_name) {
                strncpy(g_sinks[i].device_name, device_name, MAX_NAME - 1);
                g_sinks[i].device_name[MAX_NAME - 1] = 0;
            }
            printf("nn::audio: device sink on \"%s\"\n",
                   g_sinks[i].device_name[0] ? g_sinks[i].device_name : "AudioTvOutput");
            return;
        }
    report_once("nn::audio: too many device sinks");
}

int nnaudio_get_sink_node_id(const void *sink)
{
    (void)sink;
    return 0;
}

void nnaudio_set_down_mix_parameter(void *sink, const void *parameter)
{
    (void)sink;
    (void)parameter;
    report_once("nn::audio: the down mix parameter is not applied");
}

void nnaudio_set_down_mix_parameter_enabled(void *sink, int enabled)
{
    (void)sink;
    (void)enabled;
}

/* ---- the console's device ---- */

int nnaudio_acquire_device_notification(void *event)
{
    (void)event;
    return 0;
}

int nnaudio_get_active_device_name(void *name)
{
    if (!name)
        return -1;
    memset(name, 0, 0x100);
    strncpy((char *)name, "AudioTvOutput", 0xff);
    return 0;
}

int nnaudio_get_active_device_channel_count(void) { return 2; }

int nnaudio_list_device_name(void *name, int index)
{
    if (!name || index != 0)
        return -1;
    memset(name, 0, 0x100);
    strncpy((char *)name, "AudioTvOutput", 0xff);
    return 1;
}

float nnaudio_get_device_output_volume(const void *name)
{
    (void)name;
    return audio_host_get_volume();
}

void nnaudio_set_device_output_volume(const void *name, float volume)
{
    (void)name;
    audio_host_set_volume(volume);
}

int nnaudio_get_sample_byte_size(int format) { return bytes_per_sample(format); }
