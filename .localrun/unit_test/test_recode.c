/*
 * Unit tests for koditox_recode.c (VP8 pictures to H264)
 */

#include "harness.h"
#include "yuv_helper.h"
#include "koditox_recode.h"
#include "koditox_stream.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/log.h>

static AVCodecContext *g_decoder = NULL;
static AVFrame *g_decoded = NULL;

static void reset_decoder(void)
{
    avcodec_free_context(&g_decoder);
    av_frame_free(&g_decoded);

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    g_decoder = avcodec_alloc_context3(codec);
    g_decoder->thread_count = 1;
    g_decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    g_decoded = av_frame_alloc();
    CHECK(avcodec_open2(g_decoder, codec, NULL) == 0);
}

// encodes the picture, returns the size of the H264 data
static size_t recode(const TestPicture *p, uint8_t **out)
{
    // the result of the last call is not needed anymore
    free(*out);
    *out = NULL;
    return koditox_recode_picture(p->width, p->height, p->y, p->u, p->v,
                                  p->ystride, p->ustride, p->vstride, out);
}

// decodes H264 data into g_decoded, true if a picture came out
static bool decode(const uint8_t *data, size_t size)
{
    AVPacket *packet = av_packet_alloc();
    bool got_picture = false;
    if (av_new_packet(packet, (int)size) == 0)
    {
        memcpy(packet->data, data, size);
        if (avcodec_send_packet(g_decoder, packet) == 0)
        {
            av_frame_unref(g_decoded);
            got_picture = (avcodec_receive_frame(g_decoder, g_decoded) == 0);
        }
    }
    av_packet_free(&packet);
    return got_picture;
}

static bool has_sps(const uint8_t *data, size_t size)
{
    return koditox_find_h264_nal(data, size, 7) >= 0;
}

static int middle_luma(void)
{
    return g_decoded->data[0][(g_decoded->height / 2) * g_decoded->linesize[0] + g_decoded->width / 2];
}

static void test_first_picture_is_a_key_frame(void)
{
    koditox_recode_close();
    reset_decoder();
    TestPicture p = make_picture(640, 480, 150);
    uint8_t *h264 = NULL;

    size_t size = recode(&p, &h264);
    CHECK(size > 0);
    CHECK(has_sps(h264, size));
    CHECK(koditox_find_h264_nal(h264, size, 5) >= 0); // 5 = IDR
    CHECK(decode(h264, size));
    CHECK(g_decoded->width == 640 && g_decoded->height == 480);
    CHECK(abs(middle_luma() - 150) < 6);

    // the next one is not a key frame
    size = recode(&p, &h264);
    CHECK(size > 0);
    CHECK(!has_sps(h264, size));
    free(h264);
    free_picture(&p);
}

static void test_key_frames_come_regularly(void)
{
    koditox_recode_close();
    TestPicture p = make_picture(320, 240, 90);
    uint8_t *h264 = NULL;
    int key_frames = 0;

    for (int i = 0; i < KODITOX_RECODE_KEYINT * 3; i++)
    {
        size_t size = recode(&p, &h264);
        if (size > 0 && has_sps(h264, size))
        {
            key_frames++;
        }
    }
    CHECK(key_frames == 3);
    free(h264);
    free_picture(&p);
}

static void test_new_size_starts_a_new_encoder(void)
{
    koditox_recode_close();
    reset_decoder();
    TestPicture big = make_picture(1280, 720, 60);
    TestPicture small = make_picture(360, 640, 200);
    uint8_t *h264 = NULL;

    recode(&big, &h264);
    recode(&big, &h264);
    size_t size = recode(&small, &h264);
    CHECK(size > 0 && has_sps(h264, size));
    CHECK(decode(h264, size));
    CHECK(g_decoded->width == 360 && g_decoded->height == 640);
    CHECK(abs(middle_luma() - 200) < 6);

    free(h264);
    free_picture(&big);
    free_picture(&small);
}

static void test_close_starts_with_a_key_frame(void)
{
    koditox_recode_close();
    TestPicture p = make_picture(320, 240, 90);
    uint8_t *h264 = NULL;

    recode(&p, &h264);
    recode(&p, &h264);
    koditox_recode_close();
    size_t size = recode(&p, &h264);
    CHECK(size > 0 && has_sps(h264, size));
    free(h264);
    free_picture(&p);
}

static void test_odd_size_loses_a_line(void)
{
    koditox_recode_close();
    reset_decoder();
    TestPicture p = make_picture(641, 361, 120);
    uint8_t *h264 = NULL;

    size_t size = recode(&p, &h264);
    CHECK(size > 0);
    CHECK(decode(h264, size));
    CHECK(g_decoded->width == 640 && g_decoded->height == 360);
    free(h264);
    free_picture(&p);
}

// larger strides, like libvpx gives them
static void test_padded_lines(void)
{
    koditox_recode_close();
    reset_decoder();
    int w = 320;
    int h = 240;
    int ystride = 384;
    int cstride = 192;
    uint8_t *y = malloc((size_t)ystride * h);
    uint8_t *u = malloc((size_t)cstride * h / 2);
    uint8_t *v = malloc((size_t)cstride * h / 2);
    memset(y, 0, (size_t)ystride * h);
    memset(u, 128, (size_t)cstride * h / 2);
    memset(v, 128, (size_t)cstride * h / 2);
    // the picture is bright, the padding behind each line is black
    for (int line = 0; line < h; line++)
    {
        memset(y + line * ystride, 180, (size_t)w);
    }

    uint8_t *h264 = NULL;
    size_t size = koditox_recode_picture(w, h, y, u, v, ystride, cstride, cstride, &h264);
    CHECK(size > 0 && decode(h264, size));
    CHECK(g_decoded->width == 320);
    CHECK(abs(g_decoded->data[0][100 * g_decoded->linesize[0] + 318] - 180) < 8);

    free(h264);
    free(y);
    free(u);
    free(v);
}

static void test_bad_input_is_ignored(void)
{
    koditox_recode_close();
    TestPicture p = make_picture(64, 64, 100);
    uint8_t *h264 = NULL;

    CHECK(koditox_recode_picture(64, 64, NULL, p.u, p.v, 64, 32, 32, &h264) == 0);
    CHECK(koditox_recode_picture(64, 64, p.y, NULL, p.v, 64, 32, 32, &h264) == 0);
    CHECK(koditox_recode_picture(64, 64, p.y, p.u, NULL, 64, 32, 32, &h264) == 0);
    CHECK(koditox_recode_picture(64, 64, p.y, p.u, p.v, 64, 32, 32, NULL) == 0);
    // too small, too large, strides too short
    CHECK(koditox_recode_picture(8, 8, p.y, p.u, p.v, 8, 4, 4, &h264) == 0);
    CHECK(koditox_recode_picture(0, 64, p.y, p.u, p.v, 64, 32, 32, &h264) == 0);
    CHECK(koditox_recode_picture(-64, 64, p.y, p.u, p.v, 64, 32, 32, &h264) == 0);
    CHECK(koditox_recode_picture(8192, 64, p.y, p.u, p.v, 8192, 4096, 4096, &h264) == 0);
    CHECK(koditox_recode_picture(64, 64, p.y, p.u, p.v, 32, 32, 32, &h264) == 0);
    CHECK(koditox_recode_picture(64, 64, p.y, p.u, p.v, 64, 16, 32, &h264) == 0);
    CHECK(koditox_recode_picture(64, 64, p.y, p.u, p.v, -64, 32, 32, &h264) == 0);
    free_picture(&p);

    koditox_recode_close();
    koditox_recode_close();
}

// many sizes one after the other, to find reads past the end
static void test_many_sizes(void)
{
    const int sizes[][2] = {{16, 16}, {17, 17}, {33, 1000}, {1000, 33}, {176, 144},
                            {1920, 1080}, {1921, 1081}, {480, 854}, {16, 16}};
    uint8_t *h264 = NULL;

    koditox_recode_close();
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        TestPicture p = make_picture(sizes[i][0], sizes[i][1], 100);
        CHECK(recode(&p, &h264) > 0);
        CHECK(recode(&p, &h264) > 0);
        free_picture(&p);
    }
    free(h264);
    koditox_recode_close();
}

int main(void)
{
    av_log_set_level(AV_LOG_QUIET);

    RUN_TEST(test_first_picture_is_a_key_frame);
    RUN_TEST(test_key_frames_come_regularly);
    RUN_TEST(test_new_size_starts_a_new_encoder);
    RUN_TEST(test_close_starts_with_a_key_frame);
    RUN_TEST(test_odd_size_loses_a_line);
    RUN_TEST(test_padded_lines);
    RUN_TEST(test_bad_input_is_ignored);
    RUN_TEST(test_many_sizes);

    koditox_recode_close();
    avcodec_free_context(&g_decoder);
    av_frame_free(&g_decoded);
    return test_summary("test_recode");
}
