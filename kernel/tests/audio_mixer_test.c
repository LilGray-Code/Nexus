#include "audio_mixer.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void test_empty_mix_is_silence(void) {
    int16_t output[8U];
    for (size_t i = 0U; i < 8U; ++i) output[i] = 1234;
    assert(nexus_audio_mix_s16_stereo(NULL, 0U, output, 4U));
    for (size_t i = 0U; i < 8U; ++i) assert(output[i] == 0);
}

static void test_single_stream_unity_and_channel_gain(void) {
    const int16_t input[] = {1000, -1000, 2000, -2000};
    int16_t output[4U] = {0};
    const struct nexus_audio_mix_stream streams[] = {
        { input, 2U, NEXUS_AUDIO_GAIN_Q15_ONE, 16384U }
    };
    assert(nexus_audio_mix_s16_stereo(streams, 1U, output, 2U));
    assert(output[0] == 1000 && output[1] == -500);
    assert(output[2] == 2000 && output[3] == -1000);
}

static void test_multiple_streams_sum_and_zero_padding(void) {
    const int16_t first[] = {1000, -1000, 2000, -2000, 3000, -3000};
    const int16_t second[] = {400, 600};
    const struct nexus_audio_mix_stream streams[] = {
        { first, 3U, NEXUS_AUDIO_GAIN_Q15_ONE,
          NEXUS_AUDIO_GAIN_Q15_ONE },
        { second, 1U, NEXUS_AUDIO_GAIN_Q15_ONE,
          NEXUS_AUDIO_GAIN_Q15_ONE }
    };
    int16_t output[6U] = {0};
    assert(nexus_audio_mix_s16_stereo(streams, 2U, output, 3U));
    assert(output[0] == 1400 && output[1] == -400);
    assert(output[2] == 2000 && output[3] == -2000);
    assert(output[4] == 3000 && output[5] == -3000);
}

static void test_saturation_and_negative_rounding(void) {
    const int16_t loud[] = {30000, -30000};
    const int16_t loud2[] = {30000, -30000};
    const int16_t quiet[] = {-1, 1};
    const struct nexus_audio_mix_stream streams[] = {
        { loud, 1U, NEXUS_AUDIO_GAIN_Q15_ONE,
          NEXUS_AUDIO_GAIN_Q15_ONE },
        { loud2, 1U, NEXUS_AUDIO_GAIN_Q15_ONE,
          NEXUS_AUDIO_GAIN_Q15_ONE },
        { quiet, 1U, 16384U, 16384U }
    };
    int16_t output[2U] = {0};
    assert(nexus_audio_mix_s16_stereo(streams, 3U, output, 1U));
    assert(output[0] == INT16_MAX);
    assert(output[1] == INT16_MIN);
}

static void test_invalid_bounds_and_inputs_fail_closed(void) {
    const int16_t sample[] = {1, 1};
    struct nexus_audio_mix_stream streams[9U] = {0};
    int16_t output[4U] = {0};
    assert(!nexus_audio_mix_s16_stereo(NULL, 1U, output, 1U));
    assert(!nexus_audio_mix_s16_stereo(streams, 9U, output, 1U));
    assert(!nexus_audio_mix_s16_stereo(streams, 0U, output, 0U));
    assert(!nexus_audio_mix_s16_stereo(
        streams, 0U, output, NEXUS_AUDIO_MIX_MAX_FRAMES + 1U));

    streams[0] = (struct nexus_audio_mix_stream){
        .interleaved_s16_stereo = NULL,
        .frame_count = 1U,
        .gain_left_q15 = NEXUS_AUDIO_GAIN_Q15_ONE,
        .gain_right_q15 = NEXUS_AUDIO_GAIN_Q15_ONE
    };
    assert(!nexus_audio_mix_s16_stereo(streams, 1U, output, 1U));
    streams[0].interleaved_s16_stereo = sample;
    streams[0].gain_left_q15 = NEXUS_AUDIO_GAIN_Q15_ONE + 1U;
    assert(!nexus_audio_mix_s16_stereo(streams, 1U, output, 1U));
}

int main(void) {
    test_empty_mix_is_silence();
    test_single_stream_unity_and_channel_gain();
    test_multiple_streams_sum_and_zero_padding();
    test_saturation_and_negative_rounding();
    test_invalid_bounds_and_inputs_fail_closed();
    puts("NEXUS S16 STEREO AUDIO MIXER TESTS PASSED");
    return 0;
}
