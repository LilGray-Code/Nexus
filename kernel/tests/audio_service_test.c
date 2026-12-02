#include "audio_service.h"
#include "ac97.h"
#include "audio_mixer.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static bool device_ready;
static enum nexus_ac97_submit_result next_submit_result;
static uint32_t submit_attempts;
static uint32_t successful_submissions;
static uint32_t last_output_frames;
static int16_t last_output[NEXUS_AUDIO_SERVICE_BLOCK_FRAMES * 2U];

bool ac97_is_ready(void) { return device_ready; }

enum nexus_ac97_submit_result ac97_write_pcm_mixed_s16_stereo_48k(
    const struct nexus_audio_mix_stream *streams, size_t stream_count,
    uint32_t sample_frames) {
    ++submit_attempts;
    if (!device_ready) return NEXUS_AC97_SUBMIT_NOT_READY;
    if (next_submit_result != NEXUS_AC97_SUBMIT_OK)
        return next_submit_result;
    if (!nexus_audio_mix_s16_stereo(
            streams, stream_count, last_output, sample_frames))
        return NEXUS_AC97_SUBMIT_INVALID;
    last_output_frames = sample_frames;
    ++successful_submissions;
    return NEXUS_AC97_SUBMIT_OK;
}

static void reset_mock(void) {
    device_ready = false;
    next_submit_result = NEXUS_AC97_SUBMIT_OK;
    submit_attempts = 0U;
    successful_submissions = 0U;
    last_output_frames = 0U;
    for (size_t i = 0U; i < sizeof(last_output) / sizeof(last_output[0]); ++i)
        last_output[i] = 0;
    nexus_audio_service_init();
}

static void test_device_readiness_and_stream_capacity(void) {
    reset_mock();
    uint32_t id = 0U;
    assert(!nexus_audio_service_ready());
    assert(!nexus_audio_stream_open(1U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                    NEXUS_AUDIO_GAIN_Q15_ONE, &id));

    device_ready = true;
    nexus_audio_service_init();
    assert(nexus_audio_service_ready());

    uint32_t ids[NEXUS_AUDIO_SERVICE_MAX_STREAMS];
    for (uint32_t i = 0U; i < NEXUS_AUDIO_SERVICE_MAX_STREAMS; ++i) {
        assert(nexus_audio_stream_open(
            i + 1U, NEXUS_AUDIO_GAIN_Q15_ONE,
            NEXUS_AUDIO_GAIN_Q15_ONE, &ids[i]));
        assert(ids[i] != 0U);
        for (uint32_t j = 0U; j < i; ++j) assert(ids[i] != ids[j]);
    }
    assert(!nexus_audio_stream_open(99U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                    NEXUS_AUDIO_GAIN_Q15_ONE, &id));
    for (size_t i = 0U; i < NEXUS_AUDIO_SERVICE_MAX_STREAMS; ++i)
        assert(nexus_audio_stream_close(ids[i]));
    assert(!nexus_audio_stream_close(ids[0]));
}

static void test_per_stream_gains_and_independent_mixing(void) {
    reset_mock();
    device_ready = true;
    nexus_audio_service_init();

    uint32_t first_id = 0U, second_id = 0U;
    assert(nexus_audio_stream_open(10U, 16384U,
                                   NEXUS_AUDIO_GAIN_Q15_ONE, &first_id));
    assert(nexus_audio_stream_open(20U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                   16384U, &second_id));

    const int16_t first[] = {
        1000, -1000, 1000, -1000, 1000, -1000, 1000, -1000
    };
    const int16_t second[] = {
        2000, 2000, 2000, 2000, 2000, 2000, 2000, 2000
    };
    assert(nexus_audio_stream_write(first_id, first, 4U) == 4U);
    assert(nexus_audio_stream_write(second_id, second, 4U) == 4U);
    assert(nexus_audio_service_poll());
    assert(submit_attempts == 1U && successful_submissions == 1U);
    assert(last_output_frames == NEXUS_AUDIO_SERVICE_BLOCK_FRAMES);
    for (size_t frame = 0U; frame < 4U; ++frame) {
        assert(last_output[frame * 2U] == 2500);
        assert(last_output[frame * 2U + 1U] == 0);
    }
    for (size_t frame = 4U; frame < NEXUS_AUDIO_SERVICE_BLOCK_FRAMES; ++frame) {
        assert(last_output[frame * 2U] == 0);
        assert(last_output[frame * 2U + 1U] == 0);
    }

    struct nexus_audio_stream_status status;
    assert(nexus_audio_stream_get_status(first_id, &status));
    assert(status.owner_id == 10U && status.queued_frames == 0U);
    assert(status.gain_left_q15 == 16384U);
    assert(nexus_audio_stream_get_status(second_id, &status));
    assert(status.owner_id == 20U && status.queued_frames == 0U);
    assert(status.gain_right_q15 == 16384U);
}

static void test_busy_device_preserves_queue_until_retry(void) {
    reset_mock();
    device_ready = true;
    nexus_audio_service_init();
    uint32_t id = 0U;
    assert(nexus_audio_stream_open(1U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                  NEXUS_AUDIO_GAIN_Q15_ONE, &id));
    const int16_t samples[] = {100, -100, 200, -200, 300, -300};
    assert(nexus_audio_stream_write(id, samples, 3U) == 3U);

    next_submit_result = NEXUS_AC97_SUBMIT_BUSY;
    assert(!nexus_audio_service_poll());
    struct nexus_audio_stream_status status;
    assert(nexus_audio_stream_get_status(id, &status));
    assert(status.queued_frames == 3U);
    assert(successful_submissions == 0U);

    next_submit_result = NEXUS_AC97_SUBMIT_OK;
    assert(nexus_audio_service_poll());
    assert(nexus_audio_stream_get_status(id, &status));
    assert(status.queued_frames == 0U);
    assert(last_output[0] == 100 && last_output[1] == -100);
    assert(last_output[2] == 200 && last_output[3] == -200);
    assert(last_output[4] == 300 && last_output[5] == -300);
}

static void test_pause_and_resume(void) {
    reset_mock();
    device_ready = true;
    nexus_audio_service_init();
    uint32_t id = 0U;
    assert(nexus_audio_stream_open(5U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                  NEXUS_AUDIO_GAIN_Q15_ONE, &id));
    const int16_t samples[] = {777, -777, 888, -888};
    const int16_t additional[] = {999, -999};
    assert(nexus_audio_stream_write(id, samples, 2U) == 2U);
    assert(nexus_audio_stream_set_paused(id, true));
    assert(nexus_audio_stream_write(id, additional, 1U) == 1U);
    assert(!nexus_audio_service_poll());

    struct nexus_audio_stream_status status;
    assert(nexus_audio_stream_get_status(id, &status));
    assert(status.paused && status.queued_frames == 3U);
    assert(nexus_audio_stream_set_paused(id, false));
    assert(nexus_audio_service_poll());
    assert(nexus_audio_stream_get_status(id, &status));
    assert(!status.paused && status.queued_frames == 0U);
    assert(last_output[0] == 777 && last_output[1] == -777);
    assert(last_output[2] == 888 && last_output[3] == -888);
    assert(last_output[4] == 999 && last_output[5] == -999);
}

static void test_process_exit_drains_final_audio_tail(void) {
    reset_mock();
    device_ready = true;
    nexus_audio_service_init();
    uint32_t id = 0U;
    assert(nexus_audio_stream_open(77U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                  NEXUS_AUDIO_GAIN_Q15_ONE, &id));
    const int16_t tail[] = {1234, -1234, 2345, -2345};
    assert(nexus_audio_stream_write(id, tail, 2U) == 2U);
    assert(nexus_audio_stream_close(id));

    struct nexus_audio_stream_status status;
    assert(nexus_audio_stream_get_status(id, &status));
    assert(status.closing && status.queued_frames == 2U);
    assert(nexus_audio_stream_write(id, tail, 2U) == 0U);
    assert(!nexus_audio_stream_set_gain(
        id, NEXUS_AUDIO_GAIN_Q15_ONE, NEXUS_AUDIO_GAIN_Q15_ONE));

    assert(nexus_audio_service_poll());
    assert(last_output[0] == 1234 && last_output[1] == -1234);
    assert(last_output[2] == 2345 && last_output[3] == -2345);
    assert(!nexus_audio_stream_get_status(id, &status));
}

static void test_ring_wrap_partial_writes_and_backpressure(void) {
    static int16_t initial[NEXUS_AUDIO_SERVICE_RING_FRAMES * 2U];
    static int16_t appended[2000U * 2U];
    for (size_t i = 0U; i < NEXUS_AUDIO_SERVICE_RING_FRAMES; ++i) {
        initial[i * 2U] = 30000;
        initial[i * 2U + 1U] = -30000;
    }
    for (size_t i = 0U; i < 2000U; ++i) {
        appended[i * 2U] = 1000;
        appended[i * 2U + 1U] = -1000;
    }

    reset_mock();
    device_ready = true;
    nexus_audio_service_init();
    uint32_t id = 0U;
    assert(nexus_audio_stream_open(42U, NEXUS_AUDIO_GAIN_Q15_ONE,
                                   NEXUS_AUDIO_GAIN_Q15_ONE, &id));
    assert(nexus_audio_stream_write(
        id, initial, NEXUS_AUDIO_SERVICE_RING_FRAMES) ==
        NEXUS_AUDIO_SERVICE_RING_FRAMES);
    assert(nexus_audio_stream_write(id, appended, 1U) == 0U);

    /* Advance the ring head to frame 3072 while its tail wraps to frame zero. */
    for (uint32_t i = 0U; i < 3U; ++i) assert(nexus_audio_service_poll());
    assert(last_output[0] == 30000 && last_output[1] == -30000);

    assert(nexus_audio_stream_write(id, appended, 2000U) == 2000U);
    struct nexus_audio_stream_status status;
    assert(nexus_audio_stream_get_status(id, &status));
    assert(status.queued_frames == 3024U);

    assert(nexus_audio_service_poll());
    assert(last_output[0] == 30000 && last_output[1] == -30000);
    assert(nexus_audio_service_poll());
    assert(last_output[0] == 1000 && last_output[1] == -1000);
    assert(nexus_audio_stream_get_status(id, &status));
    assert(status.queued_frames == 976U);
}

int main(void) {
    test_device_readiness_and_stream_capacity();
    test_per_stream_gains_and_independent_mixing();
    test_busy_device_preserves_queue_until_retry();
    test_pause_and_resume();
    test_process_exit_drains_final_audio_tail();
    test_ring_wrap_partial_writes_and_backpressure();
    puts("NEXUS PER-APPLICATION AUDIO STREAM SERVICE TESTS PASSED");
    return 0;
}
