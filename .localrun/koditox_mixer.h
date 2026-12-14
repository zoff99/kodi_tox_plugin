#ifndef KODITOX_MIXER_H
#define KODITOX_MIXER_H

/*
 * Mixes the sound of several callers into one 48000 Hz stereo signal.
 *
 * Each caller has a small buffer, because the sound of the callers does not
 * arrive at the same moment.
 *
 * All functions are thread safe.
 */

#include <stddef.h>
#include <stdint.h>

#include "koditox_grid.h" // KODITOX_MAX_CALLERS

// ------------- settings, change these if needed -------------

#define KODITOX_MIX_RATE          48000
// a caller is heard once this much of his sound has arrived
#define KODITOX_MIX_PREBUFFER_MS  100
// more than this waiting means we fall behind: the oldest sound is dropped
#define KODITOX_MIX_MAX_MS        400

// interleaved PCM audio of the caller in this slot. sample_count is per channel
void koditox_mixer_audio(int slot, const int16_t *pcm, size_t sample_count,
                         uint8_t channels, uint32_t sampling_rate);

// forget the sound of this slot
void koditox_mixer_remove(int slot);

// the next piece of the mixed signal, stereo, "frames" samples per channel.
// callers without data are silent
void koditox_mixer_read(int16_t *out, size_t frames);

#endif
