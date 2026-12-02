#include "audio_service.h"

#include "ac97.h"
#include "audio_mixer.h"

#define AUDIO_SERVICE_RING_MASK (NEXUS_AUDIO_SERVICE_RING_FRAMES - 1U)

_Static_assert((NEXUS_AUDIO_SERVICE_RING_FRAMES &
                (NEXUS_AUDIO_SERVICE_RING_FRAMES - 1U)) == 0U,
               "audio ring frame count must be a power of two");

struct nexus_audio_stream_slot {
    bool active;
    bool paused;
    bool closing;
    uint32_t stream_id;
    uint32_t owner_id;
    uint32_t head;
    uint32_t tail;
    uint32_t queued_frames;
    uint16_t gain_left_q15;
    uint16_t gain_right_q15;
    int16_t samples[NEXUS_AUDIO_SERVICE_RING_FRAMES * 2U];
};

static struct nexus_audio_stream_slot
    streams[NEXUS_AUDIO_SERVICE_MAX_STREAMS];
static int16_t mixed_input[NEXUS_AUDIO_SERVICE_MAX_STREAMS]
                          [NEXUS_AUDIO_SERVICE_BLOCK_FRAMES * 2U];
static struct nexus_audio_mix_stream mix_views[NEXUS_AUDIO_SERVICE_MAX_STREAMS];
static volatile uint32_t audio_service_lock;
static uint32_t next_stream_id = 1U;
static bool audio_service_initialized;

static void audio_lock(void) {
    while (__atomic_exchange_n(&audio_service_lock, 1U, __ATOMIC_ACQUIRE) != 0U)
        __asm__ volatile ("pause");
}

static void audio_unlock(void) {
    __atomic_store_n(&audio_service_lock, 0U, __ATOMIC_RELEASE);
}

static size_t find_stream(uint32_t stream_id) {
    if (stream_id == 0U) return NEXUS_AUDIO_SERVICE_MAX_STREAMS;
    for (size_t i = 0U; i < NEXUS_AUDIO_SERVICE_MAX_STREAMS; ++i)
        if (streams[i].active && streams[i].stream_id == stream_id)
            return i;
    return NEXUS_AUDIO_SERVICE_MAX_STREAMS;
}

static bool stream_id_in_use(uint32_t candidate) {
    return find_stream(candidate) != NEXUS_AUDIO_SERVICE_MAX_STREAMS;
}

static uint32_t allocate_stream_id(void) {
    for (uint32_t attempt = 0U;
         attempt < NEXUS_AUDIO_SERVICE_MAX_STREAMS + 1U; ++attempt) {
        uint32_t candidate = next_stream_id++;
        if (candidate == 0U) {
            candidate = next_stream_id++;
            if (candidate == 0U) continue;
        }
        if (!stream_id_in_use(candidate)) return candidate;
    }
    return 0U;
}

void nexus_audio_service_init(void) {
    audio_lock();
    for (size_t i = 0U; i < NEXUS_AUDIO_SERVICE_MAX_STREAMS; ++i) {
        streams[i].active = false;
        streams[i].paused = false;
        streams[i].closing = false;
        streams[i].stream_id = 0U;
        streams[i].owner_id = 0U;
        streams[i].head = 0U;
        streams[i].tail = 0U;
        streams[i].queued_frames = 0U;
        streams[i].gain_left_q15 = 0U;
        streams[i].gain_right_q15 = 0U;
    }
    next_stream_id = 1U;
    audio_service_initialized = ac97_is_ready();
    audio_unlock();
}

bool nexus_audio_service_ready(void) {
    return audio_service_initialized && ac97_is_ready();
}

bool nexus_audio_stream_open(uint32_t owner_id,
                             uint16_t gain_left_q15,
                             uint16_t gain_right_q15,
                             uint32_t *stream_id) {
    if (stream_id == NULL ||
        gain_left_q15 > NEXUS_AUDIO_GAIN_Q15_ONE ||
        gain_right_q15 > NEXUS_AUDIO_GAIN_Q15_ONE ||
        !nexus_audio_service_ready()) return false;

    audio_lock();
    size_t free_slot = NEXUS_AUDIO_SERVICE_MAX_STREAMS;
    for (size_t i = 0U; i < NEXUS_AUDIO_SERVICE_MAX_STREAMS; ++i) {
        if (!streams[i].active) {
            free_slot = i;
            break;
        }
    }
    const uint32_t id = free_slot == NEXUS_AUDIO_SERVICE_MAX_STREAMS
        ? 0U : allocate_stream_id();
    if (id == 0U) {
        audio_unlock();
        return false;
    }

    struct nexus_audio_stream_slot *stream = &streams[free_slot];
    stream->active = true;
    stream->paused = false;
    stream->closing = false;
    stream->stream_id = id;
    stream->owner_id = owner_id;
    stream->head = 0U;
    stream->tail = 0U;
    stream->queued_frames = 0U;
    stream->gain_left_q15 = gain_left_q15;
    stream->gain_right_q15 = gain_right_q15;
    *stream_id = id;
    audio_unlock();
    return true;
}

uint32_t nexus_audio_stream_write(uint32_t stream_id,
                                  const int16_t *samples,
                                  uint32_t frame_count) {
    if (samples == NULL || frame_count == 0U ||
        !nexus_audio_service_ready()) return 0U;

    audio_lock();
    const size_t slot = find_stream(stream_id);
    if (slot == NEXUS_AUDIO_SERVICE_MAX_STREAMS ||
        streams[slot].paused || streams[slot].closing) {
        audio_unlock();
        return 0U;
    }

    struct nexus_audio_stream_slot *stream = &streams[slot];
    const uint32_t free_frames =
        NEXUS_AUDIO_SERVICE_RING_FRAMES - stream->queued_frames;
    const uint32_t accepted =
        frame_count < free_frames ? frame_count : free_frames;
    for (uint32_t frame = 0U; frame < accepted; ++frame) {
        const uint32_t destination =
            (stream->tail + frame) & AUDIO_SERVICE_RING_MASK;
        stream->samples[(size_t)destination * 2U] =
            samples[(size_t)frame * 2U];
        stream->samples[(size_t)destination * 2U + 1U] =
            samples[(size_t)frame * 2U + 1U];
    }
    stream->tail = (stream->tail + accepted) & AUDIO_SERVICE_RING_MASK;
    stream->queued_frames += accepted;
    audio_unlock();
    return accepted;
}

bool nexus_audio_stream_set_gain(uint32_t stream_id,
                                 uint16_t gain_left_q15,
                                 uint16_t gain_right_q15) {
    if (gain_left_q15 > NEXUS_AUDIO_GAIN_Q15_ONE ||
        gain_right_q15 > NEXUS_AUDIO_GAIN_Q15_ONE) return false;
    audio_lock();
    const size_t slot = find_stream(stream_id);
    if (slot == NEXUS_AUDIO_SERVICE_MAX_STREAMS || streams[slot].closing) {
        audio_unlock();
        return false;
    }
    streams[slot].gain_left_q15 = gain_left_q15;
    streams[slot].gain_right_q15 = gain_right_q15;
    audio_unlock();
    return true;
}

bool nexus_audio_stream_set_paused(uint32_t stream_id, bool paused) {
    audio_lock();
    const size_t slot = find_stream(stream_id);
    if (slot == NEXUS_AUDIO_SERVICE_MAX_STREAMS || streams[slot].closing) {
        audio_unlock();
        return false;
    }
    streams[slot].paused = paused;
    audio_unlock();
    return true;
}

bool nexus_audio_stream_close(uint32_t stream_id) {
    audio_lock();
    const size_t slot = find_stream(stream_id);
    if (slot == NEXUS_AUDIO_SERVICE_MAX_STREAMS) {
        audio_unlock();
        return false;
    }
    struct nexus_audio_stream_slot *stream = &streams[slot];
    stream->closing = true;
    stream->paused = false;
    /*
     * A process may exit with its final audio block still queued. Stop
     * accepting writes, but let the service drain that tail before releasing
     * the slot so the final samples are not cut off at process exit.
     */
    if (stream->queued_frames == 0U) {
        stream->active = false;
        stream->stream_id = 0U;
        stream->owner_id = 0U;
        stream->head = 0U;
        stream->tail = 0U;
        stream->gain_left_q15 = 0U;
        stream->gain_right_q15 = 0U;
    }
    audio_unlock();
    return true;
}

bool nexus_audio_stream_get_status(
    uint32_t stream_id, struct nexus_audio_stream_status *status) {
    if (status == NULL) return false;
    audio_lock();
    const size_t slot = find_stream(stream_id);
    if (slot == NEXUS_AUDIO_SERVICE_MAX_STREAMS) {
        audio_unlock();
        return false;
    }
    const struct nexus_audio_stream_slot *stream = &streams[slot];
    *status = (struct nexus_audio_stream_status){
        .stream_id = stream->stream_id,
        .owner_id = stream->owner_id,
        .queued_frames = stream->queued_frames,
        .gain_left_q15 = stream->gain_left_q15,
        .gain_right_q15 = stream->gain_right_q15,
        .paused = stream->paused,
        .closing = stream->closing
    };
    audio_unlock();
    return true;
}

bool nexus_audio_service_poll(void) {
    if (!nexus_audio_service_ready()) return false;

    audio_lock();
    size_t view_count = 0U;
    uint32_t consume_frames[NEXUS_AUDIO_SERVICE_MAX_STREAMS] = {0U};
    size_t stream_slots[NEXUS_AUDIO_SERVICE_MAX_STREAMS] = {0U};
    bool have_samples = false;

    for (size_t i = 0U; i < NEXUS_AUDIO_SERVICE_MAX_STREAMS; ++i) {
        struct nexus_audio_stream_slot *stream = &streams[i];
        if (!stream->active || stream->paused || stream->queued_frames == 0U)
            continue;

        const uint32_t frames =
            stream->queued_frames < NEXUS_AUDIO_SERVICE_BLOCK_FRAMES
            ? stream->queued_frames : NEXUS_AUDIO_SERVICE_BLOCK_FRAMES;
        for (uint32_t frame = 0U; frame < frames; ++frame) {
            const uint32_t source =
                (stream->head + frame) & AUDIO_SERVICE_RING_MASK;
            mixed_input[view_count][(size_t)frame * 2U] =
                stream->samples[(size_t)source * 2U];
            mixed_input[view_count][(size_t)frame * 2U + 1U] =
                stream->samples[(size_t)source * 2U + 1U];
        }

        mix_views[view_count] = (struct nexus_audio_mix_stream){
            .interleaved_s16_stereo = mixed_input[view_count],
            .frame_count = frames,
            .gain_left_q15 = stream->gain_left_q15,
            .gain_right_q15 = stream->gain_right_q15
        };
        consume_frames[view_count] = frames;
        stream_slots[view_count] = i;
        ++view_count;
        have_samples = true;
    }

    if (!have_samples) {
        audio_unlock();
        return false;
    }

    /*
     * AC'97 copies the mixed block to its DMA buffer before returning. Keep
     * the service lock until the result is known so source-ring head updates
     * remain atomic with respect to writers, pause, close, and gain changes.
     */
    const enum nexus_ac97_submit_result submitted =
        ac97_write_pcm_mixed_s16_stereo_48k(
            mix_views, view_count, NEXUS_AUDIO_SERVICE_BLOCK_FRAMES);
    if (submitted != NEXUS_AC97_SUBMIT_OK) {
        audio_unlock();
        return false;
    }

    for (size_t view = 0U; view < view_count; ++view) {
        struct nexus_audio_stream_slot *stream =
            &streams[stream_slots[view]];
        const uint32_t consumed = consume_frames[view];
        stream->head = (stream->head + consumed) & AUDIO_SERVICE_RING_MASK;
        stream->queued_frames -= consumed;
        if (stream->closing && stream->queued_frames == 0U) {
            stream->active = false;
            stream->stream_id = 0U;
            stream->owner_id = 0U;
            stream->head = 0U;
            stream->tail = 0U;
            stream->gain_left_q15 = 0U;
            stream->gain_right_q15 = 0U;
            stream->closing = false;
        }
    }
    audio_unlock();
    return true;
}
