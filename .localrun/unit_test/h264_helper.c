#include "h264_helper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <x264.h>

static void stop_test(const char *message)
{
    printf("h264_helper: %s\n", message);
    exit(1);
}

uint8_t *make_h264_picture(int width, int height, uint8_t luma, size_t *size)
{
    x264_param_t param;
    if (x264_param_default_preset(&param, "ultrafast", "zerolatency") < 0)
    {
        stop_test("no x264 preset");
    }

    param.i_width = width;
    param.i_height = height;
    param.i_csp = X264_CSP_I420;
    param.i_threads = 1;
    param.i_log_level = X264_LOG_NONE;
    param.b_annexb = 1;
    param.b_repeat_headers = 1;

    x264_picture_t picture;
    if (x264_picture_alloc(&picture, X264_CSP_I420, width, height) < 0)
    {
        stop_test("no memory for the picture");
    }
    for (int plane = 0; plane < 3; plane++)
    {
        int lines = (plane == 0) ? height : height / 2;
        int value = (plane == 0) ? luma : 128;
        memset(picture.img.plane[plane], value, (size_t)picture.img.i_stride[plane] * lines);
    }

    x264_t *encoder = x264_encoder_open(&param);
    if (encoder == NULL)
    {
        stop_test("could not open x264");
    }

    x264_nal_t *nals = NULL;
    int nal_count = 0;
    x264_picture_t encoded;
    int result = x264_encoder_encode(encoder, &nals, &nal_count, &picture, &encoded);
    if (result <= 0)
    {
        stop_test("encoding failed");
    }

    uint8_t *frame = malloc((size_t)result);
    memcpy(frame, nals[0].p_payload, (size_t)result);
    *size = (size_t)result;

    x264_encoder_close(encoder);
    x264_picture_clean(&picture);
    return frame;
}
