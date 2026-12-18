/*
 * Unit tests for koditox_grid.c
 *
 * The grid picture is decoded again and single pixels are compared, so that
 * the tests also check where each caller is drawn.
 */

#include "harness.h"
#include "h264_helper.h"
#include "koditox_grid.h"
#include "yuv_helper.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/log.h>

// brightness of black, and of the test callers
#define BLACK  16

static const uint8_t LUMA[KODITOX_MAX_CALLERS] = {60, 100, 140, 180, 80, 120, 160, 200, 220};

static AVCodecContext *g_decoder = NULL;
static AVFrame *g_picture = NULL;

// every test starts with a new grid and a new decoder
static void reset_grid(void)
{
    koditox_grid_close();
    avcodec_free_context(&g_decoder);
    av_frame_free(&g_picture);

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    g_decoder = avcodec_alloc_context3(codec);
    g_decoder->thread_count = 1;
    g_decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    g_picture = av_frame_alloc();
    CHECK(avcodec_open2(g_decoder, codec, NULL) == 0);
}

static void send_caller(int slot, int width, int height, uint8_t luma)
{
    size_t size = 0;
    uint8_t *frame = make_h264_picture(width, height, luma, &size);
    koditox_grid_video(slot, frame, size);
    free(frame);
}

// renders the grid and decodes it into g_picture. bit 0 of "slots" stands
// for slot 0, bit 1 for slot 1 and so on
static bool render_slots(unsigned slots)
{
    bool shown[KODITOX_MAX_CALLERS];
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        shown[slot] = ((slots >> slot) & 1) != 0;
    }
    const uint8_t *h264 = NULL;
    size_t size = koditox_grid_render(shown, &h264);
    if (size == 0)
    {
        return false;
    }

    AVPacket *packet = av_packet_alloc();
    bool got_picture = false;
    if (av_new_packet(packet, (int)size) == 0)
    {
        memcpy(packet->data, h264, size);
        if (avcodec_send_packet(g_decoder, packet) == 0)
        {
            av_frame_unref(g_picture);
            got_picture = (avcodec_receive_frame(g_decoder, g_picture) == 0);
        }
    }
    av_packet_free(&packet);
    return got_picture;
}

// the same for the first 4 slots
static bool render(bool slot0, bool slot1, bool slot2, bool slot3)
{
    return render_slots((slot0 ? 1u : 0u) | (slot1 ? 2u : 0u) | (slot2 ? 4u : 0u) | (slot3 ? 8u : 0u));
}

// true if the pixel has about this brightness (H264 is not exact)
static bool pixel_is(int x, int y, int luma)
{
    int value = g_picture->data[0][y * g_picture->linesize[0] + x];
    return value >= luma - 6 && value <= luma + 6;
}

static void test_grid_without_pictures_is_black(void)
{
    reset_grid();
    CHECK(render(true, true, true, true));
    CHECK(g_picture->width == KODITOX_GRID_WIDTH);
    CHECK(g_picture->height == KODITOX_GRID_HEIGHT);
    CHECK(pixel_is(10, 10, BLACK));
    CHECK(pixel_is(630, 350, BLACK));
}

static void test_one_caller_fills_the_picture(void)
{
    reset_grid();
    send_caller(2, 1280, 720, LUMA[2]);
    CHECK(render(false, false, true, false));
    CHECK(pixel_is(5, 5, LUMA[2]));
    CHECK(pixel_is(634, 354, LUMA[2]));
}

static void test_two_callers_get_boxes_of_equal_size(void)
{
    reset_grid();
    send_caller(0, 640, 360, LUMA[0]);
    send_caller(3, 1920, 1080, LUMA[3]);
    CHECK(render(true, false, false, true));

    // both boxes are 320 x 180, in the middle of the picture
    CHECK(pixel_is(5, 95, LUMA[0]));
    CHECK(pixel_is(314, 264, LUMA[0]));
    CHECK(pixel_is(325, 95, LUMA[3]));
    CHECK(pixel_is(634, 264, LUMA[3]));
    CHECK(pixel_is(160, 45, BLACK));
    CHECK(pixel_is(480, 315, BLACK));
}

static void test_four_callers(void)
{
    reset_grid();
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        send_caller(slot, 640, 360, LUMA[slot]);
    }
    CHECK(render(true, true, true, true));
    CHECK(pixel_is(160, 90, LUMA[0]));
    CHECK(pixel_is(480, 90, LUMA[1]));
    CHECK(pixel_is(160, 270, LUMA[2]));
    CHECK(pixel_is(480, 270, LUMA[3]));
}

// 5 callers: 3 columns and 2 rows of 213 x 120, in the middle
static void test_five_callers(void)
{
    reset_grid();
    for (int slot = 0; slot < 5; slot++)
    {
        send_caller(slot, 640, 360, LUMA[slot]);
    }
    CHECK(render_slots(0x1f));
    CHECK(pixel_is(106, 120, LUMA[0]));
    CHECK(pixel_is(319, 120, LUMA[1]));
    CHECK(pixel_is(532, 120, LUMA[2]));
    CHECK(pixel_is(106, 240, LUMA[3]));
    CHECK(pixel_is(319, 240, LUMA[4]));
    // the free cell and the bars above and below stay black
    CHECK(pixel_is(532, 240, BLACK));
    CHECK(pixel_is(319, 30, BLACK));
    CHECK(pixel_is(319, 330, BLACK));
}

// all places taken: 3 rows, no black cell is left
static void test_all_callers(void)
{
    reset_grid();
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        send_caller(slot, 640, 360, LUMA[slot]);
    }
    CHECK(render_slots((1u << KODITOX_MAX_CALLERS) - 1));
    for (int cell = 0; cell < KODITOX_MAX_CALLERS; cell++)
    {
        CHECK(pixel_is((cell % 3) * 213 + 106, (cell / 3) * 120 + 60, LUMA[cell]));
    }
}

// a 4:3 and a portrait caller in boxes of 213 x 120
static void test_small_boxes_keep_the_shape(void)
{
    reset_grid();
    send_caller(0, 640, 480, LUMA[0]);
    send_caller(1, 360, 640, LUMA[1]);
    for (int slot = 2; slot < 6; slot++)
    {
        send_caller(slot, 640, 360, LUMA[slot]);
    }
    CHECK(render_slots(0x3f));
    // 4:3: 160 pixels wide, black left and right
    CHECK(pixel_is(106, 120, LUMA[0]));
    CHECK(pixel_is(10, 120, BLACK));
    CHECK(pixel_is(203, 120, BLACK));
    // portrait: 66 pixels wide
    CHECK(pixel_is(319, 120, LUMA[1]));
    CHECK(pixel_is(240, 120, BLACK));
    CHECK(pixel_is(400, 120, BLACK));
}

static void test_pictures_keep_their_shape(void)
{
    reset_grid();
    send_caller(0, 360, 640, LUMA[0]);  // portrait
    send_caller(1, 640, 480, LUMA[1]);  // 4:3
    CHECK(render(true, true, false, false));

    // portrait: 100 pixels wide, black left and right
    CHECK(pixel_is(160, 180, LUMA[0]));
    CHECK(pixel_is(50, 180, BLACK));
    CHECK(pixel_is(270, 180, BLACK));
    // 4:3: 240 pixels wide
    CHECK(pixel_is(480, 180, LUMA[1]));
    CHECK(pixel_is(330, 180, BLACK));
    CHECK(pixel_is(630, 180, BLACK));
}

static void test_removed_caller_leaves_a_black_box(void)
{
    reset_grid();
    send_caller(0, 640, 360, LUMA[0]);
    send_caller(1, 640, 360, LUMA[1]);
    CHECK(render(true, true, false, false));

    koditox_grid_remove(0);
    CHECK(render(true, true, false, false));
    CHECK(pixel_is(160, 180, BLACK));
    CHECK(pixel_is(480, 180, LUMA[1]));
}

static void test_size_change_of_a_caller(void)
{
    reset_grid();
    send_caller(0, 1280, 720, LUMA[0]);
    CHECK(render(true, false, false, false));
    send_caller(0, 240, 320, LUMA[1]);
    CHECK(render(true, false, false, false));
    CHECK(pixel_is(320, 180, LUMA[1]));
    CHECK(pixel_is(20, 180, BLACK));
}

// the smallest and the most stretched pictures must not write outside
static void test_extreme_picture_sizes(void)
{
    const int sizes[][2] = {{2, 2}, {16, 16}, {4096, 16}, {16, 2048},
                            {642, 362}, {1922, 1082}};

    reset_grid();
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
        {
            send_caller(slot, sizes[i][0], sizes[i][1], LUMA[slot]);
        }
        CHECK(render(true, true, true, true));
        CHECK(render_slots((1u << KODITOX_MAX_CALLERS) - 1));
        CHECK(render(true, false, false, false));
    }
}

static void test_broken_video_does_no_harm(void)
{
    reset_grid();
    size_t size = 0;
    uint8_t *frame = make_h264_picture(320, 240, LUMA[0], &size);

    // every frame cut off at many places
    for (size_t cut = 1; cut < size; cut += 7)
    {
        uint8_t *part = malloc(cut);
        memcpy(part, frame, cut);
        koditox_grid_video(0, part, cut);
        free(part);
    }

    // random bytes, always the same ones
    srand(1);
    uint8_t *noise = malloc(size);
    for (int round = 0; round < 500; round++)
    {
        memcpy(noise, frame, size);
        for (int i = 0; i < 20; i++)
        {
            noise[(size_t)rand() % size] = (uint8_t)rand();
        }
        koditox_grid_video(1, noise, size);
    }
    free(noise);
    free(frame);

    CHECK(render(true, true, false, false));
}

// a VP8 caller: toxcore gives the YUV picture
static void send_picture(int slot, int width, int height, uint8_t luma)
{
    TestPicture p = make_picture(width, height, luma);
    koditox_grid_picture(slot, p.width, p.height, p.y, p.u, p.v, p.ystride, p.ustride, p.vstride);
    free_picture(&p);
}

static void test_vp8_callers(void)
{
    reset_grid();
    send_picture(0, 640, 360, LUMA[0]);
    send_picture(1, 360, 640, LUMA[1]);  // portrait
    CHECK(render(true, true, false, false));
    CHECK(pixel_is(160, 180, LUMA[0]));
    CHECK(pixel_is(5, 95, LUMA[0]));
    // portrait: 100 pixels wide, black left and right
    CHECK(pixel_is(480, 180, LUMA[1]));
    CHECK(pixel_is(340, 180, BLACK));
    CHECK(pixel_is(620, 180, BLACK));
}

// H264 and VP8 callers in the same grid
static void test_h264_and_vp8_together(void)
{
    reset_grid();
    send_caller(0, 640, 360, LUMA[0]);
    send_picture(1, 1280, 720, LUMA[1]);
    send_caller(2, 1920, 1080, LUMA[2]);
    send_picture(3, 640, 480, LUMA[3]);
    CHECK(render(true, true, true, true));
    CHECK(pixel_is(160, 90, LUMA[0]));
    CHECK(pixel_is(480, 90, LUMA[1]));
    CHECK(pixel_is(160, 270, LUMA[2]));
    CHECK(pixel_is(480, 270, LUMA[3]));

    // a caller can change from H264 to VP8 and back, also starting with VP8
    send_picture(4, 640, 360, LUMA[4]);
    send_caller(4, 640, 360, LUMA[5]);
    send_picture(0, 640, 360, LUMA[4]);
    CHECK(render(true, true, true, true));
    CHECK(pixel_is(160, 90, LUMA[4]));
    send_caller(0, 640, 360, LUMA[5]);
    CHECK(render(true, true, true, true));
    CHECK(pixel_is(160, 90, LUMA[5]));
}

static void test_vp8_size_changes_and_odd_sizes(void)
{
    const int sizes[][2] = {{2, 2}, {3, 3}, {641, 361}, {1921, 1081}, {17, 1000},
                            {1000, 17}, {640, 360}, {4096, 2}, {2, 4096}};

    reset_grid();
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
        {
            send_picture(slot, sizes[i][0], sizes[i][1], LUMA[slot]);
        }
        CHECK(render_slots((1u << KODITOX_MAX_CALLERS) - 1));
        CHECK(render(true, false, false, false));
    }

    // padded lines, like libvpx gives them
    int w = 320;
    int h = 180;
    uint8_t *y = malloc(384 * 180);
    uint8_t *u = malloc(192 * 90);
    uint8_t *v = malloc(192 * 90);
    memset(y, 0, 384 * 180);
    for (int line = 0; line < h; line++)
    {
        memset(y + line * 384, LUMA[6], (size_t)w);
    }
    memset(u, 128, 192 * 90);
    memset(v, 128, 192 * 90);
    koditox_grid_picture(0, w, h, y, u, v, 384, 192, 192);
    free(y);
    free(u);
    free(v);
    CHECK(render(true, false, false, false));
    CHECK(pixel_is(630, 180, LUMA[6]));
}

static void test_bad_input_is_ignored(void)
{
    reset_grid();
    const uint8_t data[4] = {0, 0, 0, 1};
    koditox_grid_video(-1, data, sizeof(data));
    koditox_grid_video(KODITOX_MAX_CALLERS, data, sizeof(data));
    koditox_grid_video(0, NULL, 4);
    koditox_grid_video(0, data, 0);
    koditox_grid_remove(-1);
    koditox_grid_remove(KODITOX_MAX_CALLERS);

    TestPicture p = make_picture(64, 64, LUMA[0]);
    koditox_grid_picture(-1, 64, 64, p.y, p.u, p.v, 64, 32, 32);
    koditox_grid_picture(KODITOX_MAX_CALLERS, 64, 64, p.y, p.u, p.v, 64, 32, 32);
    koditox_grid_picture(0, 64, 64, NULL, p.u, p.v, 64, 32, 32);
    koditox_grid_picture(0, 64, 64, p.y, NULL, p.v, 64, 32, 32);
    koditox_grid_picture(0, 64, 64, p.y, p.u, NULL, 64, 32, 32);
    koditox_grid_picture(0, 1, 64, p.y, p.u, p.v, 64, 32, 32);
    koditox_grid_picture(0, 64, 0, p.y, p.u, p.v, 64, 32, 32);
    koditox_grid_picture(0, -64, 64, p.y, p.u, p.v, 64, 32, 32);
    koditox_grid_picture(0, 8192, 64, p.y, p.u, p.v, 8192, 4096, 4096);
    koditox_grid_picture(0, 64, 64, p.y, p.u, p.v, 32, 32, 32);
    koditox_grid_picture(0, 64, 64, p.y, p.u, p.v, 64, 16, 32);
    koditox_grid_picture(0, 64, 64, p.y, p.u, p.v, 64, 32, 31);
    free_picture(&p);
    CHECK(render(true, false, false, false));
    CHECK(pixel_is(320, 180, BLACK));
    koditox_grid_close();
    koditox_grid_close();
}

int main(void)
{
    av_log_set_level(AV_LOG_QUIET);

    RUN_TEST(test_grid_without_pictures_is_black);
    RUN_TEST(test_one_caller_fills_the_picture);
    RUN_TEST(test_two_callers_get_boxes_of_equal_size);
    RUN_TEST(test_four_callers);
    RUN_TEST(test_five_callers);
    RUN_TEST(test_all_callers);
    RUN_TEST(test_small_boxes_keep_the_shape);
    RUN_TEST(test_pictures_keep_their_shape);
    RUN_TEST(test_removed_caller_leaves_a_black_box);
    RUN_TEST(test_size_change_of_a_caller);
    RUN_TEST(test_extreme_picture_sizes);
    RUN_TEST(test_broken_video_does_no_harm);
    RUN_TEST(test_vp8_callers);
    RUN_TEST(test_h264_and_vp8_together);
    RUN_TEST(test_vp8_size_changes_and_odd_sizes);
    RUN_TEST(test_bad_input_is_ignored);

    koditox_grid_close();
    avcodec_free_context(&g_decoder);
    av_frame_free(&g_picture);
    return test_summary("test_grid");
}
