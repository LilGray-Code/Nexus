#include "nexus/app.h"

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_CHUNK_FRAMES 1024U
#define AUDIO_AMPLITUDE 4500

static int16_t tone_a[AUDIO_CHUNK_FRAMES * NEXUS_APP_AUDIO_CHANNELS];
static int16_t tone_b[AUDIO_CHUNK_FRAMES * NEXUS_APP_AUDIO_CHANNELS];
static struct nexus_app_audio_mix_stream sources[2];

static bool escape_pressed(void) {
    struct nexus_app_input_event event;
    while (nexus_app_input_poll(&event) > 0) {
        if (event.type == NEXUS_APP_INPUT_KEYBOARD &&
            (event.scancode & 0x7FU) == 0x01U &&
            (event.scancode & NEXUS_APP_KEY_RELEASE) == 0U)
            return true;
    }
    return false;
}

static void make_tone(int16_t *samples, uint32_t *phase, uint32_t frequency,
                      int16_t amplitude) {
    for (uint32_t frame = 0U; frame < AUDIO_CHUNK_FRAMES; ++frame) {
        const int16_t sample = *phase < (NEXUS_APP_AUDIO_SAMPLE_RATE_HZ / 2U)
            ? amplitude : (int16_t)-amplitude;
        samples[frame * 2U] = sample;
        samples[frame * 2U + 1U] = sample;
        *phase += frequency;
        if (*phase >= NEXUS_APP_AUDIO_SAMPLE_RATE_HZ)
            *phase -= NEXUS_APP_AUDIO_SAMPLE_RATE_HZ;
    }
}

void _start(void) {
    if (nexus_app_abi_version() != NEXUS_APP_ABI_VERSION)
        nexus_app_exit(2U);

    static const char welcome[] =
        "Nexus audio mixer demo: 440 Hz + 660 Hz stereo sources. "
        "Press Escape to exit.\n";
    (void)nexus_app_write(1U, welcome, sizeof(welcome) - 1U);

    uint32_t phase_a = 0U;
    uint32_t phase_b = 0U;
    for (;;) {
        if (escape_pressed()) nexus_app_exit(0U);

        make_tone(tone_a, &phase_a, 440U, AUDIO_AMPLITUDE);
        make_tone(tone_b, &phase_b, 660U, AUDIO_AMPLITUDE / 2);

        uint32_t queued_frames = 0U;
        while (queued_frames < AUDIO_CHUNK_FRAMES) {
            if (escape_pressed()) nexus_app_exit(0U);
            const uint32_t remaining = AUDIO_CHUNK_FRAMES - queued_frames;
            sources[0] = (struct nexus_app_audio_mix_stream){
                .interleaved_s16_stereo = &tone_a[(size_t)queued_frames * 2U],
                .frame_count = remaining,
                .gain_left_q15 = NEXUS_APP_AUDIO_GAIN_Q15_ONE,
                .gain_right_q15 = 20000U
            };
            sources[1] = (struct nexus_app_audio_mix_stream){
                .interleaved_s16_stereo = &tone_b[(size_t)queued_frames * 2U],
                .frame_count = remaining,
                .gain_left_q15 = 16000U,
                .gain_right_q15 = NEXUS_APP_AUDIO_GAIN_Q15_ONE
            };

            const int64_t result = nexus_app_audio_mix_write_48k_s16_stereo(
                sources, 2U, remaining);
            if (result > 0) {
                queued_frames += (uint32_t)result;
            } else if (result == -NEXUS_APP_EAGAIN) {
                /* Retry only the unaccepted tail; do not duplicate audio. */
                (void)nexus_app_sleep_ticks(1U);
            } else if (result == -NEXUS_APP_ENODEV) {
                static const char missing[] =
                    "No supported AC97 audio device is ready.\n";
                (void)nexus_app_write(1U, missing, sizeof(missing) - 1U);
                nexus_app_exit(3U);
            } else {
                static const char failed[] =
                    "Audio mixing/stream queue failed.\n";
                (void)nexus_app_write(1U, failed, sizeof(failed) - 1U);
                nexus_app_exit(4U);
            }
        }
        (void)nexus_app_sleep_ticks(1U);
    }
}
