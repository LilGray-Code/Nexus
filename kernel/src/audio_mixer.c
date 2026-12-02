#include "audio_mixer.h"

#include <limits.h>

static int64_t scale_sample_q15(int16_t sample, uint16_t gain) {
    const int64_t product = (int64_t)sample * (int64_t)gain;
    if (product >= 0)
        return (product + (NEXUS_AUDIO_GAIN_Q15_ONE / 2U)) /
               NEXUS_AUDIO_GAIN_Q15_ONE;
    return -(((-product) + (NEXUS_AUDIO_GAIN_Q15_ONE / 2U)) /
             NEXUS_AUDIO_GAIN_Q15_ONE);
}

static int16_t saturate_s16(int64_t sample) {
    if (sample > INT16_MAX) return INT16_MAX;
    if (sample < INT16_MIN) return INT16_MIN;
    return (int16_t)sample;
}

bool nexus_audio_mix_s16_stereo(
    const struct nexus_audio_mix_stream *streams, size_t stream_count,
    int16_t *output, uint32_t output_frames) {
    if (output == NULL || output_frames == 0U ||
        output_frames > NEXUS_AUDIO_MIX_MAX_FRAMES ||
        stream_count > NEXUS_AUDIO_MIX_MAX_STREAMS ||
        (stream_count != 0U && streams == NULL)) return false;

    for (size_t stream = 0U; stream < stream_count; ++stream) {
        if (streams[stream].frame_count > NEXUS_AUDIO_MIX_MAX_FRAMES ||
            streams[stream].gain_left_q15 > NEXUS_AUDIO_GAIN_Q15_ONE ||
            streams[stream].gain_right_q15 > NEXUS_AUDIO_GAIN_Q15_ONE ||
            (streams[stream].frame_count != 0U &&
             streams[stream].interleaved_s16_stereo == NULL))
            return false;
    }

    for (uint32_t frame = 0U; frame < output_frames; ++frame) {
        int64_t left = 0;
        int64_t right = 0;
        for (size_t stream = 0U; stream < stream_count; ++stream) {
            const struct nexus_audio_mix_stream *input = &streams[stream];
            if (frame >= input->frame_count) continue;
            const int16_t sample_left =
                input->interleaved_s16_stereo[(size_t)frame * 2U];
            const int16_t sample_right =
                input->interleaved_s16_stereo[(size_t)frame * 2U + 1U];
            left += scale_sample_q15(sample_left, input->gain_left_q15);
            right += scale_sample_q15(sample_right, input->gain_right_q15);
        }
        output[(size_t)frame * 2U] = saturate_s16(left);
        output[(size_t)frame * 2U + 1U] = saturate_s16(right);
    }
    return true;
}
