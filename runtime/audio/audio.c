/* The host output device, on top of SDL3 (item 10 of the roadmap).
 *
 * The guest's mixer works with 16-bit signed samples, so that is what the device is
 * opened with. A device that is not there is not an error: the samples are counted
 * and captured anyway, which keeps the guest's timing identical and lets the tests
 * check the mix without a sound card.
 *
 * Environment:
 *   OTW_AUDIO_NULL=1        do not open a device (samples are still counted)
 *   OTW_AUDIO_WAV=<file>    write everything that is played to a WAV file
 *   OTW_AUDIO_VOLUME=<0-100> starting volume
 */
#include "audio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#define MAX_CHANNELS 8

static int g_open;
static int g_device_open;
static uint32_t g_rate = 48000;
static uint32_t g_channels = 2;
static float g_volume = 1.0f;
static uint64_t g_frames;
static uint64_t g_underruns;
static SDL_AudioStream *g_stream;

/* the capture of the tests: stereo, the first max_frames frames */
static int16_t *g_capture;
static size_t g_capture_capacity;
static size_t g_capture_frames;

/* the WAV file: the header is written at the end, when the size is known */
static FILE *g_wav;
static uint64_t g_wav_frames;

static int16_t saturate(int v)
{
    if (v > 32767)
        return 32767;
    if (v < -32768)
        return -32768;
    return (int16_t)v;
}

/* Mixes the frame down to stereo, because that is what the device and the capture
   hold. Channel order for 6 channels is FL FR FC LFE RL RR, as the console has. */
static void to_stereo(const int16_t *in, uint32_t frames, int16_t *out)
{
    for (uint32_t i = 0; i < frames; i++) {
        int l, r;
        const int16_t *p = in + (size_t)i * g_channels;
        switch (g_channels) {
        case 1:
            l = r = p[0];
            break;
        case 6:
            l = p[0] + (int)(0.707f * p[2]) + (int)(0.251f * p[3]) + (int)(0.707f * p[4]);
            r = p[1] + (int)(0.707f * p[2]) + (int)(0.251f * p[3]) + (int)(0.707f * p[5]);
            break;
        case 8: /* FL FR FC LFE RL RR SL SR */
            l = p[0] + (int)(0.707f * p[2]) + (int)(0.251f * p[3]) + (int)(0.707f * p[4]) +
                (int)(0.5f * p[6]);
            r = p[1] + (int)(0.707f * p[2]) + (int)(0.251f * p[3]) + (int)(0.707f * p[5]) +
                (int)(0.5f * p[7]);
            break;
        default:
            l = p[0];
            r = p[1];
            break;
        }
        out[i * 2 + 0] = saturate((int)(l * g_volume));
        out[i * 2 + 1] = saturate((int)(r * g_volume));
    }
}

static void wav_header(void)
{
    unsigned char h[44];
    uint32_t data = (uint32_t)(g_wav_frames * 4);
    uint32_t riff = data + 36;
    uint32_t rate = g_rate;
    uint32_t byte_rate = rate * 4;
    uint16_t format = 1, channels = 2, align = 4, bits = 16;
    uint32_t fmt_size = 16;

    memcpy(h, "RIFF", 4);
    memcpy(h + 4, &riff, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    memcpy(h + 16, &fmt_size, 4);
    memcpy(h + 20, &format, 2);
    memcpy(h + 22, &channels, 2);
    memcpy(h + 24, &rate, 4);
    memcpy(h + 28, &byte_rate, 4);
    memcpy(h + 32, &align, 2);
    memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data, 4);

    fseek(g_wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, g_wav);
    fflush(g_wav);
}

int audio_host_open(uint32_t sample_rate, uint32_t channels)
{
    if (g_open && g_rate == sample_rate && g_channels == channels)
        return 0;

    audio_host_close();

    g_rate = sample_rate ? sample_rate : 48000;
    if (channels == 0)
        channels = 2;
    if (channels > MAX_CHANNELS)
        channels = 2;
    g_channels = channels;
    g_frames = 0;
    g_underruns = 0;
    g_volume = 1.0f;

    const char *volume = getenv("OTW_AUDIO_VOLUME");
    if (volume) {
        int percent = atoi(volume);
        if (percent < 0)
            percent = 0;
        if (percent > 100)
            percent = 100;
        g_volume = percent / 100.0f;
    }

    /* the WAV file is opened here, so the header can be written on close */
    const char *wav = getenv("OTW_AUDIO_WAV");
    if (wav && *wav) {
        g_wav = fopen(wav, "wb");
        g_wav_frames = 0;
        if (g_wav) {
            unsigned char zero[44] = {0};
            fwrite(zero, 1, sizeof zero, g_wav);
        }
    }

    g_device_open = 0;
    if (!getenv("OTW_AUDIO_NULL")) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            fprintf(stderr, "nn::audio: SDL audio did not start: %s\n", SDL_GetError());
        } else {
            SDL_AudioSpec spec;
            spec.format = SDL_AUDIO_S16;
            spec.channels = 2;
            spec.freq = (int)g_rate;
            g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
                                                 NULL, NULL);
            if (!g_stream) {
                fprintf(stderr, "nn::audio: no output device: %s\n", SDL_GetError());
            } else {
                SDL_ResumeAudioStreamDevice(g_stream);
                g_device_open = 1;
            }
        }
    }

    g_open = 1;
    return 0;
}

void audio_host_close(void)
{
    if (g_wav) {
        wav_header();
        fclose(g_wav);
        g_wav = NULL;
    }
    if (g_stream) {
        SDL_DestroyAudioStream(g_stream);
        g_stream = NULL;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    g_device_open = 0;
    g_open = 0;
    free(g_capture);
    g_capture = NULL;
    g_capture_capacity = 0;
    g_capture_frames = 0;
}

int audio_host_is_open(void) { return g_open; }
int audio_host_has_device(void) { return g_device_open; }

void audio_host_write_s16(const int16_t *samples, uint32_t frame_count)
{
    if (!g_open || !samples || frame_count == 0)
        return;

    static int16_t stereo[4096 * 2];
    uint32_t done = 0;
    while (done < frame_count) {
        uint32_t n = frame_count - done;
        if (n > 4096)
            n = 4096;
        const int16_t *part = samples + (size_t)done * g_channels;
        to_stereo(part, n, stereo);
        done += n;

        if (g_wav) {
            fwrite(stereo, 4, n, g_wav);
            g_wav_frames += n;
        }
        if (g_capture && g_capture_frames < g_capture_capacity) {
            size_t room = g_capture_capacity - g_capture_frames;
            size_t take = n < room ? n : room;
            memcpy(g_capture + g_capture_frames * 2, stereo, take * 4);
            g_capture_frames += take;
        }
        if (g_stream) {
            /* a stream with nothing queued means the device asked for samples and
               there were none: the guest's mixer is behind */
            if (SDL_GetAudioStreamQueued(g_stream) <= 0)
                g_underruns++;
            SDL_PutAudioStreamData(g_stream, stereo, (int)(n * 4));
        }
        g_frames += n;
    }
}

void audio_host_set_volume(float volume)
{
    if (volume < 0.0f)
        volume = 0.0f;
    if (volume > 1.0f)
        volume = 1.0f;
    g_volume = volume;
}

float audio_host_get_volume(void) { return g_volume; }

uint64_t audio_host_frames_submitted(void) { return g_frames; }
uint64_t audio_host_underruns(void) { return g_underruns; }

uint64_t audio_host_queued_frames(void)
{
    if (!g_stream)
        return 0;
    int queued = SDL_GetAudioStreamQueued(g_stream);
    return queued > 0 ? (uint64_t)(queued / 4) : 0;
}

void audio_host_capture_begin(size_t max_frames)
{
    free(g_capture);
    g_capture = NULL;
    g_capture_capacity = max_frames;
    g_capture_frames = 0;
    if (max_frames)
        g_capture = (int16_t *)calloc(max_frames * 2, sizeof(int16_t));
}

size_t audio_host_capture_frames(void) { return g_capture_frames; }

const int16_t *audio_host_capture_samples(void) { return g_capture; }
