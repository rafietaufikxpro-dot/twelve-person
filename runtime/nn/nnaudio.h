/* The sound of the guest: the part of nn::audio the game uses (SDK 11.4.2).
 *
 * The game has two ways to make sound and this file has both:
 *
 *   AudioOut          raw output buffers: the guest mixes them itself and appends
 *                     them; the runtime plays them and gives them back, the way the
 *                     console's device does.
 *   AudioRenderer     the SDK's mixer: the guest builds a tree of voices, sub mixes,
 *                     final mixes and a device sink, appends wave buffers to the
 *                     voices, and the runtime renders the tree.
 *
 * The mixer here is ours, not the console's: PCM 8/16/24/32 and float voices are
 * mixed to stereo, with the voice volume, the sub mix volume, the pitch (as a
 * resampling step) and the destinations honoured. Reverb, delay, aux send/return,
 * circular buffer sinks, the biquad filter and ADPCM are not there; they are
 * reported through nn_stub_report the first time the game asks for them, so a
 * missing piece is noticed instead of silently changing the sound.
 *
 * What the guest passes in is memory the SDK's own types describe. The layouts used
 * here are written down with the functions that read them; where the SDK's layout is
 * not public the runtime reads the fields it needs defensively and falls back to the
 * whole buffer.
 */
#ifndef NNAUDIO_H
#define NNAUDIO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* nn::audio::SampleFormat */
enum {
    NNAUDIO_FORMAT_INVALID = 0,
    NNAUDIO_FORMAT_PCM8 = 1,
    NNAUDIO_FORMAT_PCM16 = 2,
    NNAUDIO_FORMAT_PCM24 = 3,
    NNAUDIO_FORMAT_PCM32 = 4,
    NNAUDIO_FORMAT_FLOAT = 5,
    NNAUDIO_FORMAT_ADPCM = 6,
};

/* nn::audio::VoiceType::PlayState (Nintendo Switch SDK values) */
enum {
    NNAUDIO_VOICE_PLAYING  = 0, /* PlayState_Play */
    NNAUDIO_VOICE_STOPPED  = 1, /* PlayState_Stop */
    NNAUDIO_VOICE_PAUSED   = 2, /* PlayState_Pause */
    NNAUDIO_VOICE_FINISHED = 1, /* Treat finished as stopped */
    NNAUDIO_VOICE_DROPPED  = 3,
    NNAUDIO_VOICE_INVALID  = -1,
};

/* The runtime is started and stopped. */
void nnaudio_init(void);
void nnaudio_shutdown(void);

/* What the mixer has done, for tests and for the report. */
uint64_t nnaudio_frames_rendered(void);
uint32_t nnaudio_voices_playing(void);

/* ---- AudioOut ---- */

/* AudioOutParameter: u32 sampleRate at +0, u16 channelCount at +4, u16 reserved.
   The default is 48 kHz stereo, the console's own default. */
void nnaudio_initialize_audio_out_parameter(void *parameter);
int  nnaudio_open_default_audio_out(void *audio_out, const void *parameter);
int  nnaudio_close_audio_out(void *audio_out);
int  nnaudio_start_audio_out(void *audio_out);
int  nnaudio_stop_audio_out(void *audio_out);
void nnaudio_set_audio_out_volume(void *audio_out, float volume);
uint32_t nnaudio_get_audio_out_sample_rate(const void *audio_out);
uint32_t nnaudio_get_audio_out_channel_count(const void *audio_out);
int  nnaudio_get_audio_out_sample_format(const void *audio_out);
int64_t nnaudio_get_audio_out_played_sample_count(const void *audio_out);

/* AudioOutBuffer: +0x00 next, +0x08 data, +0x10 capacity, +0x18 data size,
   +0x20 data offset (the same order the public SDK headers have). */
void  nnaudio_set_audio_out_buffer_info(void *buffer, void *data, size_t capacity,
                                        size_t size);
void *nnaudio_get_audio_out_buffer_data_pointer(const void *buffer);
size_t nnaudio_get_audio_out_buffer_data_size(const void *buffer);
int  nnaudio_append_audio_out_buffer(void *audio_out, void *buffer);
void *nnaudio_get_released_audio_out_buffer(void *audio_out);

/* ---- AudioRenderer ---- */

/* AudioRendererParameter: the SDK does not publish the order of its fields, so only
   the two this runtime needs are read, and only when they hold a plausible value:
   u32 sampleRate at +0 and u32 sampleCount at +4. Everything else is opaque. */
void  nnaudio_initialize_renderer_parameter(void *parameter);
int   nnaudio_is_valid_renderer_parameter(const void *parameter);
/* The two fields the runtime uses: the rate and the frames of one render. A value
   that is not plausible is replaced by the console's 48 kHz / 240 frames. */
void  nnaudio_renderer_parameter_rate(const void *parameter, uint32_t *rate,
                                      uint32_t *sample_count);
uint64_t nnaudio_renderer_work_buffer_size(const void *parameter);
uint64_t nnaudio_renderer_config_work_buffer_size(const void *parameter);

int  nnaudio_open_renderer(uint64_t *handle, void *event, const void *parameter,
                           void *work_buffer, size_t work_size);
int  nnaudio_close_renderer(uint64_t handle);
int  nnaudio_start_renderer(uint64_t handle);
int  nnaudio_stop_renderer(uint64_t handle);
int  nnaudio_execute_rendering(uint64_t handle);
int  nnaudio_request_update(uint64_t handle, const void *config);
int  nnaudio_wait_renderer_event(int64_t timeout_ns);
int64_t nnaudio_elapsed_frames(const void *config);

void nnaudio_initialize_renderer_config(void *config, const void *parameter,
                                        void *work_buffer, size_t work_size);

/* Memory pool: the memory the mixer's structures live in on the console. Here the
   pool is only remembered, because the runtime's own structures are on the host. */
int  nnaudio_acquire_memory_pool(void *config, void *pool, void *memory, size_t size);
int  nnaudio_release_memory_pool(void *config, void *pool);
int  nnaudio_get_memory_pool_state(const void *pool);
int  nnaudio_is_memory_pool_attached(const void *pool);
int  nnaudio_request_attach_memory_pool(void *pool);
int  nnaudio_request_detach_memory_pool(void *pool);

/* A voice slot: sampleRate, channelCount, format, priority and ADPCM work buffer. */
int  nnaudio_acquire_voice_slot(void *config, void *voice, int sample_rate,
                                int channel_count, int format, int priority,
                                const void *work, size_t work_size);
int  nnaudio_release_voice_slot(void *config, void *voice);
int  nnaudio_append_wave_buffer(void *voice, const void *wave_buffer);
void *nnaudio_get_released_wave_buffer(void *voice);
int  nnaudio_get_voice_play_state(const void *voice);
void nnaudio_set_voice_play_state(void *voice, int state);
int64_t nnaudio_get_voice_played_sample_count(const void *voice);
void nnaudio_set_voice_volume(void *voice, float volume);
void nnaudio_set_voice_pitch(void *voice, float pitch);
void nnaudio_set_voice_priority(void *voice, int priority);
void nnaudio_set_voice_destination(void *config, void *voice, void *destination);
void nnaudio_set_voice_mix_volume(void *voice, void *destination, float volume,
                                  int input_index, int output_index);
void nnaudio_set_voice_src_quality(void *voice, int quality);
void nnaudio_set_voice_biquad_filter(void *voice, int index, const void *parameter);
int  nnaudio_is_voice_valid(const void *voice);
int  nnaudio_is_voice_dropped(const void *voice);
int  nnaudio_get_voice_node_id(const void *voice);

/* Sub mixes and final mixes. */
int  nnaudio_acquire_sub_mix(void *config, void *sub_mix, int node_id, int count);
int  nnaudio_release_sub_mix(void *config, void *sub_mix);
void nnaudio_set_sub_mix_volume(void *sub_mix, float volume);
void nnaudio_set_sub_mix_destination(void *config, void *sub_mix, void *destination);
void nnaudio_set_sub_mix_mix_volume(void *sub_mix, void *destination, float volume,
                                    int input_index, int output_index);
int  nnaudio_get_sub_mix_node_id(const void *sub_mix);

int  nnaudio_acquire_final_mix(void *config, void *final_mix, int count);
int  nnaudio_release_final_mix(void *config, void *final_mix);

/* The sink that hands the final mix to the device. */
void nnaudio_add_device_sink(void *config, void *sink, void *final_mix,
                             const char *device_name);
int  nnaudio_get_sink_node_id(const void *sink);
void nnaudio_set_down_mix_parameter(void *sink, const void *parameter);
void nnaudio_set_down_mix_parameter_enabled(void *sink, int enabled);

/* ---- the device the console has ---- */
int  nnaudio_acquire_device_notification(void *event);
int  nnaudio_get_active_device_name(void *name);
int  nnaudio_get_active_device_channel_count(void);
int  nnaudio_list_device_name(void *name, int index);
float nnaudio_get_device_output_volume(const void *name);
void nnaudio_set_device_output_volume(const void *name, float volume);
int  nnaudio_get_sample_byte_size(int format);

#ifdef __cplusplus
}
#endif

#endif /* NNAUDIO_H */
