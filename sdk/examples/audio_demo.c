#include "nexus/app.h"

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_CHUNK_FRAMES 1024U
#define AUDIO_AMPLITUDE 10000

static int16_t tone_440[AUDIO_CHUNK_FRAMES * NEXUS_APP_AUDIO_CHANNELS];
static int16_t tone_660[AUDIO_CHUNK_FRAMES * NEXUS_APP_AUDIO_CHANNELS];

static void make_tone(int16_t *destination, uint32_t *phase,
                      uint32_t frequency) {
    for (uint32_t frame = 0U; frame < AUDIO_CHUNK_FRAMES; ++frame) {
        /* Square-wave source: integer-only and independent of the other tone. */
        const int16_t sample = *phase < (NEXUS_APP_AUDIO_SAMPLE_RATE_HZ / 2U)
            ? AUDIO_AMPLITUDE : -AUDIO_AMPLITUDE;
        destination[frame * 2U] = sample;
        destination[frame * 2U + 1U] = sample;
        *phase += frequency;
        if (*phase >= NEXUS_APP_AUDIO_SAMPLE_RATE_HZ)
            *phase -= NEXUS_APP_AUDIO_SAMPLE_RATE_HZ;
    }
}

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

void _start(void) {
    if (nexus_app_abi_version() != NEXUS_APP_ABI_VERSION)
        nexus_app_exit(2U);

    static const char welcome[] =
        "Nexus audio mix demo: 440 Hz + 660 Hz stereo sources. Press Escape to exit.\n";
    (void)nexus_app_write(1U, welcome, sizeof(welcome) - 1U);

    uint32_t phase_440 = 0U;
    uint32_t phase_660 = 0U;
    const struct nexus_app_audio_mix_stream streams[2] = {
        {
            .interleaved_s16_stereo = tone_440,
            .frame_count = AUDIO_CHUNK_FRAMES,
            .gain_left_q15 = 16384U,
            .gain_right_q15 = 16384U
        },
        {
            .interleaved_s16_stereo = tone_660,
            .frame_count = AUDIO_CHUNK_FRAMES,
            .gain_left_q15 = 8192U,
            .gain_right_q15 = 8192U
        }
    };

    for (;;) {
        if (escape_pressed()) nexus_app_exit(0U);
        make_tone(tone_440, &phase_440, 440U);
        make_tone(tone_660, &phase_660, 660U);
        const int64_t result = nexus_app_audio_mix_write_48k_s16_stereo(
            streams, 2U, AUDIO_CHUNK_FRAMES);
        if (result == 0 || result == -NEXUS_APP_EAGAIN) {
            /* The single AC97 DMA block is either queued or still playing. */
            (void)nexus_app_sleep_ticks(1U);
        } else if (result == -NEXUS_APP_ENODEV) {
            static const char missing[] =
                "No supported AC97 audio device is ready.\n";
            (void)nexus_app_write(1U, missing, sizeof(missing) - 1U);
            nexus_app_exit(3U);
        } else {
            static const char failed[] =
                "Audio mix submission failed.\n";
            (void)nexus_app_write(1U, failed, sizeof(failed) - 1U);
            nexus_app_exit(4U);
        }
    }
}
