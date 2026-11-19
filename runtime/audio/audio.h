/* The sound of the guest, sent to the host's speakers.
 *
 * This is the backend of item 10 of the roadmap: one place that owns the output
 * device, so the rest of the runtime only gives it samples. The samples are always
 * 16-bit signed and interleaved; the device is opened as stereo at the rate the
 * guest asks for, and other channel counts are mixed down here.
 *
 * When there is no device (headless test, OTW_AUDIO_NULL=1, or SDL failed to open
 * one) the samples are still counted and captured, so a test can look at exactly
 * what the guest's mixer produced. OTW_AUDIO_WAV=<file> writes the same samples to
 * a WAV file, which is how the sound can be checked by ear.
 */
#ifndef AUDIO_HOST_H
#define AUDIO_HOST_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opens the device at the given rate. 0 is success; the device is opened as stereo
   whatever channel count the guest uses, because the mix-down happens in
   audio_host_write_s16. A second open with the same rate reuses the device. */
int  audio_host_open(uint32_t sample_rate, uint32_t channels);
void audio_host_close(void);
int  audio_host_is_open(void);
int  audio_host_has_device(void);

/* The samples of the guest's mixer: interleaved, 16-bit signed, in the channel count
   the device was opened with (1, 2, 4, 6 or 8; anything else becomes stereo). */
void audio_host_write_s16(const int16_t *samples, uint32_t frame_count);

/* The volume of the output, 0.0 to 1.0. It is applied when the samples are written,
   so it can change during a frame. */
void  audio_host_set_volume(float volume);
float audio_host_get_volume(void);

/* How many frames have been given to the device since the open. */
uint64_t audio_host_frames_submitted(void);

/* How many times the device ran out of samples. */
uint64_t audio_host_underruns(void);

/* The frames in the device's queue that have not been played yet. It is 0 without a
   device, and the guest's mixer uses it as back pressure. */
uint64_t audio_host_queued_frames(void);

/* The frames written since the last begin, kept in memory. This is for tests: it
   holds the first max_frames frames and drops the rest. */
void            audio_host_capture_begin(size_t max_frames);
size_t          audio_host_capture_frames(void);
const int16_t  *audio_host_capture_samples(void);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_HOST_H */
