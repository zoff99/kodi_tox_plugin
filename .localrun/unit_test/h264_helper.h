/*
 * Makes small H264 test pictures with x264.
 */

#ifndef KODITOX_TEST_H264_HELPER_H
#define KODITOX_TEST_H264_HELPER_H

#include <stddef.h>
#include <stdint.h>

// returns one key frame (Annex B, with SPS and PPS) of a picture with the
// given brightness. the caller must free() it
uint8_t *make_h264_picture(int width, int height, uint8_t luma, size_t *size);

#endif
