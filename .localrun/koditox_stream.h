#ifndef KODITOX_STREAM_H
#define KODITOX_STREAM_H

/*
 * Turns the data from toxcore into one live MPEG-TS stream for Kodi.
 *
 *   video: H264 (Annex B) is copied as it is, it is NOT re-encoded
 *   audio: raw PCM is encoded to AAC, 48000 Hz stereo
 *
 * All functions are thread safe.
 */

#include <stddef.h>
#include <stdint.h>

// receives the finished MPEG-TS bytes
typedef void (*koditox_output_fn)(const uint8_t *data, size_t size);

// switch the stream on and set where the output goes
void koditox_stream_start(koditox_output_fn output);

// switch the stream off and free everything
void koditox_stream_stop(void);

// forget the current stream (for example when a new call comes in)
void koditox_stream_reset(void);

// one H264 frame in Annex B format.
// sender_pts_ms is the record time of the sender, 0 if unknown.
void koditox_stream_video(const uint8_t *data, size_t size, uint64_t sender_pts_ms);

// interleaved PCM audio. sample_count is per channel.
// sender_pts_ms is the record time of the sender, 0 if unknown.
void koditox_stream_audio(const int16_t *pcm, size_t sample_count, uint8_t channels,
                          uint32_t sampling_rate, uint64_t sender_pts_ms);

// milliseconds of stream sent since it was opened, 0 if there is no stream
int64_t koditox_stream_position_ms(void);

// Kodi is behind: move the stream clock back by this much. Sound is dropped
// and video is hurried until the new clock has caught up.
void koditox_stream_skip(int milliseconds);

// returns the position of the first NAL unit of this type (its header byte),
// or -1 if the buffer has no such NAL unit
long koditox_find_h264_nal(const uint8_t *data, size_t size, uint8_t nal_type);

// implemented in koditox.c
void write_log(const char *format, ...);

#endif
