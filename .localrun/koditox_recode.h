#ifndef KODITOX_RECODE_H
#define KODITOX_RECODE_H

/*
 * Turns the pictures of a VP8 or H265 caller into H264 for Kodi.
 *
 * toxcore decodes both itself and hands over YUV pictures (I420). Kodi only
 * gets H264 from us, so the pictures are encoded again, in the size they
 * come in. Every new size starts a new encoder, its first frame is a key
 * frame with SPS.
 *
 * All functions are thread safe.
 */

#include <stddef.h>
#include <stdint.h>

// ------------- settings, change these if needed -------------

// a key frame every this many pictures, so Kodi can start quickly
#define KODITOX_RECODE_KEYINT    25
// bit rate in kbit/s for every 1000 pixels of the picture (1280x720 gives
// about 2700 kbit/s), and the limits for it
#define KODITOX_RECODE_KBIT_PER_KPIXEL  3
#define KODITOX_RECODE_MIN_KBIT  300
#define KODITOX_RECODE_MAX_KBIT  5000

// encode one YUV 4:2:0 picture. returns the size of the H264 data (Annex B)
// in *out, or 0 if there is none. *out is a copy that belongs to the caller,
// who must free() it (other threads may close the encoder at any time).
// an odd width or height loses its last column or row
size_t koditox_recode_picture(int width, int height,
                              const uint8_t *y, const uint8_t *u, const uint8_t *v,
                              int ystride, int ustride, int vstride,
                              uint8_t **out);

// free the encoder. the next picture starts a new one, with a key frame
void koditox_recode_close(void);

#endif
