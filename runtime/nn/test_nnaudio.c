/* A test of the sound of the guest.
 *
 * The test uses the functions of nn::audio through their mangled names, the way the
 * game does. The ARM64 code of the game is never used: the samples are a sine the
 * test makes itself, so the mixer's result can be checked exactly.
 *
 * Two paths are checked:
 *   - AudioOut: the test appends a buffer and the runtime gives it back, played.
 *   - AudioRenderer: a voice with a wave buffer goes through a sub mix and a final
 *     mix into a device sink; the captured samples must be the sine at the volume
 *     the test asked for.
 *
 * The capture is the host backend's, so no sound card is needed (OTW_AUDIO_NULL).
 *
 * Build and run it with tools/sdk/test_nnaudio.py
 */
#include "nn_stub.h"
#include "nnaudio.h"
#include "../audio/audio.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the parts of nn::audio the test calls, with the names the game uses */
void _ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE(void *parameter);
int  _ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE(
     void *audio_out, const void *parameter);
int  _ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE(void *audio_out);
int  _ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE(const void *audio_out);
uint32_t _ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE(const void *audio_out);
int  _ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE(const void *audio_out);
void _ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvmm(
     void *buffer, void *data, size_t capacity, size_t size);
void *_ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE(
     const void *buffer);
int  _ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE(
     void *audio_out, void *buffer);
void *_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE(void *audio_out);
int64_t _ZN2nn5audio28GetAudioOutPlayedSampleCountEPKNS0_8AudioOutE(const void *audio_out);

void _ZN2nn5audio32InitializeAudioRendererParameterEPNS0_22AudioRendererParameterE(
     void *parameter);
uint64_t _ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE(
     const void *parameter);
int  _ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm(
     uint64_t *handle, void *event, const void *parameter, void *work, size_t size);
int  _ZN2nn5audio18StartAudioRendererENS0_19AudioRendererHandleE(uint64_t handle);
int  _ZN2nn5audio17StopAudioRendererENS0_19AudioRendererHandleE(uint64_t handle);
int  _ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE(uint64_t handle);
int  _ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE(uint64_t handle);
void _ZN2nn5audio29InitializeAudioRendererConfigEPNS0_19AudioRendererConfigERKNS0_22AudioRendererParameterEPvm(
     void *config, const void *parameter, void *work, size_t size);

int  _ZN2nn5audio17AcquireMemoryPoolEPNS0_19AudioRendererConfigEPNS0_14MemoryPoolTypeEPvm(
     void *config, void *pool, void *memory, size_t size);
int  _ZN2nn5audio20IsMemoryPoolAttachedEPKNS0_14MemoryPoolTypeE(const void *pool);
int  _ZN2nn5audio15AcquireFinalMixEPNS0_19AudioRendererConfigEPNS0_12FinalMixTypeEi(
     void *config, void *final_mix, int count);
int  _ZN2nn5audio13AcquireSubMixEPNS0_19AudioRendererConfigEPNS0_10SubMixTypeEii(
     void *config, void *sub_mix, int node, int count);
void _ZN2nn5audio15SetSubMixVolumeEPNS0_10SubMixTypeEf(void *sub_mix, float volume);
int  _ZN2nn5audio16AcquireVoiceSlotEPNS0_19AudioRendererConfigEPNS0_9VoiceTypeEiiNS0_12SampleFormatEiPKvm(
     void *config, void *voice, int node, int rate, int format, int channels,
     const void *work, size_t size);
void _ZN2nn5audio19SetVoiceDestinationEPNS0_19AudioRendererConfigEPNS0_9VoiceTypeEPNS0_10SubMixTypeE(
     void *config, void *voice, void *destination);
void _ZN2nn5audio14SetVoiceVolumeEPNS0_9VoiceTypeEf(void *voice, float volume);
void _ZN2nn5audio16AppendWaveBufferEPNS0_9VoiceTypeEPKNS0_10WaveBufferE(
     void *voice, const void *wave_buffer);
void _ZN2nn5audio17SetVoicePlayStateEPNS0_9VoiceTypeENS1_9PlayStateE(void *voice,
                                                                    int state);
int  _ZN2nn5audio17GetVoicePlayStateEPKNS0_9VoiceTypeE(const void *voice);
void *_ZN2nn5audio21GetReleasedWaveBufferEPNS0_9VoiceTypeE(void *voice);
int64_t _ZN2nn5audio25GetVoicePlayedSampleCountEPKNS0_9VoiceTypeE(const void *voice);
void _ZN2nn5audio13AddDeviceSinkEPNS0_19AudioRendererConfigEPNS0_14DeviceSinkTypeEPNS0_12FinalMixTypeEPKaiPKc(
     void *config, void *sink, void *final_mix, const signed char *channels, int count,
     const char *device);

#define FRAMES 4800
#define RATE 48000

static int failures = 0;

static void check(const char *what, int good)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    if (!good)
        failures++;
}

static void make_sine(int16_t *out, int frames, double frequency, double amplitude)
{
    for (int i = 0; i < frames; i++)
        out[i] = (int16_t)(sin(2.0 * 3.141592653589793 * frequency * i / RATE) *
                           amplitude * 32767.0);
}

/* the biggest sample of the capture */
static int capture_peak(size_t frames)
{
    const int16_t *samples = audio_host_capture_samples();
    int peak = 0;
    if (!samples)
        return 0;
    for (size_t i = 0; i < frames * 2; i++) {
        int value = samples[i] < 0 ? -samples[i] : samples[i];
        if (value > peak)
            peak = value;
    }
    return peak;
}

/* how many times the left channel goes from nothing to something */
static int capture_cycles(size_t frames)
{
    const int16_t *samples = audio_host_capture_samples();
    int count = 0;
    int was_positive = 0;
    if (!samples)
        return 0;
    for (size_t i = 0; i < frames; i++) {
        int positive = samples[i * 2] > 0;
        if (positive && !was_positive)
            count++;
        was_positive = positive;
    }
    return count;
}

static void wave_buffer(uint8_t *buffer, const void *data, size_t bytes, size_t frames)
{
    memset(buffer, 0, 0x28);
    uint64_t value;
    value = (uint64_t)(uintptr_t)data;
    memcpy(buffer + 0x08, &value, 8);
    value = bytes;
    memcpy(buffer + 0x10, &value, 8);
    value = 0;
    memcpy(buffer + 0x18, &value, 8);
    value = frames;
    memcpy(buffer + 0x20, &value, 8);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!getenv("OTW_AUDIO_NULL")) {
        printf("the test needs OTW_AUDIO_NULL=1 so it does not depend on a device\n");
        return 1;
    }

    static int16_t sine[FRAMES];
    make_sine(sine, FRAMES, 480.0, 0.5);

    /* ---- AudioOut: the guest's own buffer is played and given back ---- */
    printf("AudioOut\n");

    uint8_t out_parameter[0x20];
    memset(out_parameter, 0xcc, sizeof out_parameter);
    _ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE(out_parameter);

    uint32_t rate;
    uint16_t channels;
    memcpy(&rate, out_parameter, 4);
    memcpy(&channels, out_parameter + 4, 2);
    printf("  the parameter: %u Hz, %u channels\n", rate, channels);
    check("the parameter starts at 48 kHz", rate == 48000);
    check("the parameter starts at stereo", channels == 2);

    uint8_t audio_out[0x100];
    memset(audio_out, 0, sizeof audio_out);
    check("the AudioOut opens",
          _ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE(
              audio_out, out_parameter) == 0);
    check("the sample rate reads back",
          _ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE(audio_out) == 48000);
    check("the channel count reads back",
          _ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE(audio_out) == 2);
    check("the format is PCM 16",
          _ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE(audio_out) ==
              NNAUDIO_FORMAT_PCM16);

    /* the capture is started after the open, because opening the device resets it */
    audio_host_capture_begin(FRAMES);

    static int16_t out_samples[480 * 2];
    for (int i = 0; i < 480; i++) {
        out_samples[i * 2] = sine[i];
        out_samples[i * 2 + 1] = sine[i];
    }
    uint8_t out_buffer[0x28];
    _ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvmm(
        out_buffer, out_samples, sizeof out_samples, sizeof out_samples);
    check("the data pointer reads back",
          _ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE(out_buffer) ==
              (void *)out_samples);
    _ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE(audio_out);
    check("the buffer is appended",
          _ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE(
              audio_out, out_buffer) != 0);
    check("the buffer was played", audio_host_capture_frames() == 480);
    check("what was played is the sine", capture_peak(480) > 15000);
    check("the guest got its buffer back",
          _ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE(audio_out) ==
              out_buffer);
    check("the played samples are counted",
          _ZN2nn5audio28GetAudioOutPlayedSampleCountEPKNS0_8AudioOutE(audio_out) == 480);

    /* ---- AudioRenderer: voice -> sub mix -> final mix -> device sink ---- */
    printf("AudioRenderer\n");
    audio_host_capture_begin(FRAMES);

    uint8_t renderer_parameter[0x40];
    memset(renderer_parameter, 0, sizeof renderer_parameter);
    _ZN2nn5audio32InitializeAudioRendererParameterEPNS0_22AudioRendererParameterE(
        renderer_parameter);
    uint32_t render_rate = 48000, render_frames = 240;
    memcpy(renderer_parameter, &render_rate, 4);
    memcpy(renderer_parameter + 4, &render_frames, 4);

    uint64_t work_size =
        _ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE(
            renderer_parameter);
    printf("  the work buffer: %llu bytes\n", (unsigned long long)work_size);
    check("the work buffer size is given", work_size > 0);

    uint64_t handle = 0;
    check("the renderer opens",
          _ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm(
              &handle, NULL, renderer_parameter, NULL, 0) == 0);
    check("the handle is filled in", handle != 0);

    uint8_t config[0x2000];
    uint8_t pool[0x100], final_mix[0x100], sub_mix[0x100], voice[0x100], sink[0x100];
    memset(config, 0, sizeof config);
    memset(pool, 0, sizeof pool);
    memset(final_mix, 0, sizeof final_mix);
    memset(sub_mix, 0, sizeof sub_mix);
    memset(voice, 0, sizeof voice);
    memset(sink, 0, sizeof sink);

    _ZN2nn5audio29InitializeAudioRendererConfigEPNS0_19AudioRendererConfigERKNS0_22AudioRendererParameterEPvm(
        config, renderer_parameter, NULL, 0);
    check("the memory pool is acquired",
          _ZN2nn5audio17AcquireMemoryPoolEPNS0_19AudioRendererConfigEPNS0_14MemoryPoolTypeEPvm(
              config, pool, NULL, 0) == 0);
    check("the pool says it is attached",
          _ZN2nn5audio20IsMemoryPoolAttachedEPKNS0_14MemoryPoolTypeE(pool) != 0);
    _ZN2nn5audio15AcquireFinalMixEPNS0_19AudioRendererConfigEPNS0_12FinalMixTypeEi(
        config, final_mix, 2);
    _ZN2nn5audio13AcquireSubMixEPNS0_19AudioRendererConfigEPNS0_10SubMixTypeEii(
        config, sub_mix, 1, 1);
    check("the voice slot is acquired",
          _ZN2nn5audio16AcquireVoiceSlotEPNS0_19AudioRendererConfigEPNS0_9VoiceTypeEiiNS0_12SampleFormatEiPKvm(
              config, voice, 2, 48000, NNAUDIO_FORMAT_PCM16, 1, NULL, 0) == 0);
    _ZN2nn5audio19SetVoiceDestinationEPNS0_19AudioRendererConfigEPNS0_9VoiceTypeEPNS0_10SubMixTypeE(
        config, voice, sub_mix);
    _ZN2nn5audio14SetVoiceVolumeEPNS0_9VoiceTypeEf(voice, 1.0f);
    _ZN2nn5audio15SetSubMixVolumeEPNS0_10SubMixTypeEf(sub_mix, 1.0f);

    uint8_t wave[0x28];
    wave_buffer(wave, sine, sizeof(int16_t) * FRAMES, FRAMES);
    _ZN2nn5audio16AppendWaveBufferEPNS0_9VoiceTypeEPKNS0_10WaveBufferE(voice, wave);
    _ZN2nn5audio17SetVoicePlayStateEPNS0_9VoiceTypeENS1_9PlayStateE(voice,
                                                                    NNAUDIO_VOICE_PLAYING);
    _ZN2nn5audio13AddDeviceSinkEPNS0_19AudioRendererConfigEPNS0_14DeviceSinkTypeEPNS0_12FinalMixTypeEPKaiPKc(
        config, sink, final_mix, NULL, 0, "AudioTvOutput");
    check("the renderer starts",
          _ZN2nn5audio18StartAudioRendererENS0_19AudioRendererHandleE(handle) == 0);

    for (int i = 0; i < FRAMES / 240; i++)
        _ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE(handle);

    printf("  rendered %llu frames\n", (unsigned long long)nnaudio_frames_rendered());
    check("the frames were rendered", audio_host_capture_frames() == FRAMES);
    int peak = capture_peak(FRAMES);
    int cycles = capture_cycles(FRAMES);
    printf("  the capture: peak %d, %d cycles in %.2f s\n", peak, cycles,
           (double)FRAMES / RATE);
    check("the mixer produced the sine", peak > 15800 && peak < 16800);
    check("the frequency is 480 Hz", cycles >= 45 && cycles <= 51);
    check("the voice finished",
          _ZN2nn5audio17GetVoicePlayStateEPKNS0_9VoiceTypeE(voice) ==
              NNAUDIO_VOICE_FINISHED);
    check("the wave buffer came back",
          _ZN2nn5audio21GetReleasedWaveBufferEPNS0_9VoiceTypeE(voice) == (void *)wave);
    check("the voice counted its samples",
          _ZN2nn5audio25GetVoicePlayedSampleCountEPKNS0_9VoiceTypeE(voice) >= FRAMES);

    /* the sub mix volume is part of the mix */
    audio_host_capture_begin(FRAMES);
    wave_buffer(wave, sine, sizeof(int16_t) * FRAMES, FRAMES);
    _ZN2nn5audio16AppendWaveBufferEPNS0_9VoiceTypeEPKNS0_10WaveBufferE(voice, wave);
    _ZN2nn5audio17SetVoicePlayStateEPNS0_9VoiceTypeENS1_9PlayStateE(voice,
                                                                    NNAUDIO_VOICE_PLAYING);
    _ZN2nn5audio15SetSubMixVolumeEPNS0_10SubMixTypeEf(sub_mix, 0.5f);
    for (int i = 0; i < FRAMES / 240; i++)
        _ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE(handle);
    int half = capture_peak(FRAMES);
    printf("  half volume: peak %d\n", half);
    check("half a sub mix is half the peak", peak > 0 && half > peak * 45 / 100 &&
                                                 half < peak * 55 / 100);

    /* ADPCM is not decoded, and the report says so */
    uint32_t before = nn_stub_report_count();
    uint8_t adpcm_voice[0x100];
    memset(adpcm_voice, 0, sizeof adpcm_voice);
    _ZN2nn5audio16AcquireVoiceSlotEPNS0_19AudioRendererConfigEPNS0_9VoiceTypeEiiNS0_12SampleFormatEiPKvm(
        config, adpcm_voice, 3, 48000, NNAUDIO_FORMAT_ADPCM, 1, NULL, 0);
    check("an ADPCM voice is reported", nn_stub_report_count() > before);

    _ZN2nn5audio17StopAudioRendererENS0_19AudioRendererHandleE(handle);
    _ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE(handle);

    /* closes the device and writes the WAV header, so the file is complete */
    nnaudio_shutdown();

    printf("\n%d failures\n", failures);
    return failures ? 1 : 0;
}
