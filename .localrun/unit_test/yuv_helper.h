/*
 * YUV 4:2:0 test pictures, like toxcore hands them over for VP8 callers.
 * Every plane is its own malloc() of exactly the needed size, so that
 * AddressSanitizer sees any read past the end.
 */

#ifndef KODITOX_TEST_YUV_HELPER_H
#define KODITOX_TEST_YUV_HELPER_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    int width;
    int height;
    uint8_t *y;
    uint8_t *u;
    uint8_t *v;
    int ystride;
    int ustride;
    int vstride;
} TestPicture;

// a picture of one brightness, grey colour. free it with free_picture()
static TestPicture make_picture(int width, int height, uint8_t luma)
{
    TestPicture p;
    p.width = width;
    p.height = height;
    p.ystride = width;
    p.ustride = (width + 1) / 2;
    p.vstride = (width + 1) / 2;
    size_t chroma = (size_t)p.ustride * (size_t)((height + 1) / 2);
    p.y = malloc((size_t)width * (size_t)height);
    p.u = malloc(chroma);
    p.v = malloc(chroma);
    memset(p.y, luma, (size_t)width * (size_t)height);
    memset(p.u, 128, chroma);
    memset(p.v, 128, chroma);
    return p;
}

static void free_picture(TestPicture *p)
{
    free(p->y);
    free(p->u);
    free(p->v);
    p->y = NULL;
    p->u = NULL;
    p->v = NULL;
}

#endif
