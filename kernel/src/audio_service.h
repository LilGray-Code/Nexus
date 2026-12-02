#ifndef NEXUS_AUDIO_SERVICE_H
#define NEXUS_AUDIO_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_AUDIO_SERVICE_MAX_STREAMS 8U
#define NEXUS_AUDIO_SERVICE_RING_FRAMES 4096U
#define NEXUS_AUDIO_SERVICE_BLOCK_FRAMES 1024U

struct nexus_audio_stream_status {
    uint32_t stream_id;
    uint32_t owner_id;
    uint32_t queued_frames;
    uint16_t gain_left_q15;
    uint16_t gain_right_q15;
    bool paused;
    bool closing;
};

/*
 * Initialize the bounded stream table after the audio device is started.
 * This does not allocate memory or start hardware by itself.
 */
void nexus_audio_service_init(void);
bool nexus_audio_service_ready(void);

/*
 * Open one 48 kHz S16 stereo stream associated with an application/process
 * owner ID. Gains range from 0 (mute) through 32768 (unity).
 */
bool nexus_audio_stream_open(uint32_t owner_id,
                             uint16_t gain_left_q15,
                             uint16_t gain_right_q15,
                             uint32_t *stream_id);

/*
 * Queue samples without blocking. The return value is the number of frames
 * accepted, which may be smaller than requested when the ring is near full.
 */
uint32_t nexus_audio_stream_write(uint32_t stream_id,
                                  const int16_t *interleaved_s16_stereo,
                                  uint32_t frame_count);
bool nexus_audio_stream_set_gain(uint32_t stream_id,
                                 uint16_t gain_left_q15,
                                 uint16_t gain_right_q15);
bool nexus_audio_stream_set_paused(uint32_t stream_id, bool paused);
bool nexus_audio_stream_close(uint32_t stream_id);
bool nexus_audio_stream_get_status(uint32_t stream_id,
                                   struct nexus_audio_stream_status *status);

/*
 * Drain one bounded mixed block to AC'97 when the previous DMA block has
 * completed. A busy device leaves every source queue unchanged for retry.
 */
bool nexus_audio_service_poll(void);

#endif
