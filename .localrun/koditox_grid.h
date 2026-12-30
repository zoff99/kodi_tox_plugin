#ifndef KODITOX_GRID_H
#define KODITOX_GRID_H

/*
 * Shows several callers in one picture: decodes the H264 of each caller (or
 * takes the YUV pictures of VP8 and H265 callers), places the pictures in a grid and
 * encodes the grid as H264 again.
 *
 * All functions are thread safe.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ------------- settings, change these if needed -------------

// at most 9, the grid has no room for more
#define KODITOX_MAX_CALLERS    9

// size and frame rate of the grid, keep them low to save CPU
#define KODITOX_GRID_WIDTH     640
#define KODITOX_GRID_HEIGHT    360
#define KODITOX_GRID_FPS       12
#define KODITOX_GRID_KBIT      500

// one H264 frame (Annex B) of the caller in this slot
void koditox_grid_video(int slot, const uint8_t *data, size_t size);

// one YUV 4:2:0 picture of the caller in this slot, for callers that send
// VP8 or H265 (toxcore decodes them already)
void koditox_grid_picture(int slot, int width, int height,
                          const uint8_t *y, const uint8_t *u, const uint8_t *v,
                          int ystride, int ustride, int vstride);

// forget the picture of this slot
void koditox_grid_remove(int slot);

// draw and encode the next grid picture. shown[] says which slots get a cell.
// returns the size of the H264 data in *out, or 0 if there is none.
// the data stays valid until the next call
size_t koditox_grid_render(const bool shown[KODITOX_MAX_CALLERS], const uint8_t **out);

// free all decoders and the encoder
void koditox_grid_close(void);

#endif
