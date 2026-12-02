#ifndef NEXUS_AUDIO_MIXER_H
#define NEXUS_AUDIO_MIXER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_AUDIO_MIX_MAX_STREAMS 8U
#define NEXUS_AUDIO_MIX_MAX_FRAMES 1024U
#define NEXUS_AUDIO_GAIN_Q15_ONE 32768U

/*
 * One already-decoded 48 kHz interleaved S16 stereo input.
 * Gains are independent per channel, from silence (0) to unity (32768).
 * Frames beyond frame_count are treated as silence.
 */
struct nexus_audio_mix_stream {
    const int16_t *interleaved_s16_stereo;
    uint32_t frame_count;
    uint16_t gain_left_q15;
    uint16_t gain_right_q15;
};

/*
 * Mix at most eight S16 stereo streams into one bounded output block.
 * Output is summed in a wider integer type and saturated to int16_t.
 * No allocation, floating-point instructions, resampling, or hidden state.
 */
bool nexus_audio_mix_s16_stereo(
    const struct nexus_audio_mix_stream *streams, size_t stream_count,
    int16_t *output_interleaved_s16_stereo, uint32_t output_frames);

#endif
