/*
 * Video grid for several callers, see koditox_grid.h
 */

#include "koditox_grid.h"
#include "koditox_stream.h"

#include <pthread.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <x264.h>

typedef struct
{
    AVCodecContext *decoder;
    AVPacket *packet;
    AVFrame *decoded;
    AVFrame *latest; // last picture of this caller, empty until there is one
} GridInput;

// ------------- state, protected by g_lock -------------

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static GridInput g_inputs[KODITOX_MAX_CALLERS];
static x264_t *g_encoder = NULL;
static x264_picture_t g_canvas;
static int64_t g_frame_number = 0;


static void close_input(GridInput *input)
{
    // these functions all accept NULL
    avcodec_free_context(&input->decoder);
    av_packet_free(&input->packet);
    av_frame_free(&input->decoded);
    av_frame_free(&input->latest);
}

static bool open_input(GridInput *input)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (codec == NULL)
    {
        write_log("[grid] H264 decoder is missing in ffmpeg");
        return false;
    }

    input->decoder = avcodec_alloc_context3(codec);
    input->packet = av_packet_alloc();
    input->decoded = av_frame_alloc();
    // a VP8 or H265 picture may be there already (the caller changed the codec)
    if (input->latest == NULL)
    {
        input->latest = av_frame_alloc();
    }
    if (input->decoder == NULL || input->packet == NULL
            || input->decoded == NULL || input->latest == NULL)
    {
        close_input(input);
        return false;
    }

    // save CPU and delay. the pictures are scaled down, so the loop filter
    // (it smooths block edges) is not needed
    input->decoder->thread_count = 1;
    input->decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    input->decoder->skip_loop_filter = AVDISCARD_ALL;

    if (avcodec_open2(input->decoder, codec, NULL) < 0)
    {
        write_log("[grid] could not open the H264 decoder");
        close_input(input);
        return false;
    }

    return true;
}

void koditox_grid_video(int slot, const uint8_t *data, size_t size)
{
    if (slot < 0 || slot >= KODITOX_MAX_CALLERS || data == NULL || size == 0)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    GridInput *input = &g_inputs[slot];

    if (input->decoder != NULL || open_input(input))
    {
        // av_new_packet adds the padding that the decoder needs
        if (av_new_packet(input->packet, (int)size) == 0)
        {
            memcpy(input->packet->data, data, size);

            // errors are normal here until the first key frame has arrived
            if (avcodec_send_packet(input->decoder, input->packet) == 0)
            {
                while (avcodec_receive_frame(input->decoder, input->decoded) == 0)
                {
                    av_frame_unref(input->latest);
                    av_frame_move_ref(input->latest, input->decoded);
                }
            }
            av_packet_unref(input->packet);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

void koditox_grid_picture(int slot, int width, int height,
                          const uint8_t *y, const uint8_t *u, const uint8_t *v,
                          int ystride, int ustride, int vstride)
{
    if (slot < 0 || slot >= KODITOX_MAX_CALLERS || y == NULL || u == NULL || v == NULL)
    {
        return;
    }

    // toxcore sends at most 1920x1080, anything much larger is garbage
    if (width < 2 || height < 2 || width > 4096 || height > 4096)
    {
        return;
    }

    // the strides must hold a whole line
    int chroma_w = (width + 1) / 2;
    int chroma_h = (height + 1) / 2;
    if (ystride < width || ustride < chroma_w || vstride < chroma_w)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    GridInput *input = &g_inputs[slot];

    if (input->latest == NULL)
    {
        input->latest = av_frame_alloc();
    }

    if (input->latest != NULL)
    {
        AVFrame *frame = input->latest;

        // keep the buffer of the last picture if it fits, else get a new one
        bool reuse = frame->buf[0] != NULL && frame->width == width && frame->height == height
                     && frame->format == AV_PIX_FMT_YUV420P && av_frame_is_writable(frame);
        if (!reuse)
        {
            av_frame_unref(frame);
            frame->format = AV_PIX_FMT_YUV420P;
            frame->width = width;
            frame->height = height;
            if (av_frame_get_buffer(frame, 0) < 0)
            {
                av_frame_unref(frame);
                pthread_mutex_unlock(&g_lock);
                return;
            }
        }

        av_image_copy_plane(frame->data[0], frame->linesize[0], y, ystride, width, height);
        av_image_copy_plane(frame->data[1], frame->linesize[1], u, ustride, chroma_w, chroma_h);
        av_image_copy_plane(frame->data[2], frame->linesize[2], v, vstride, chroma_w, chroma_h);
    }
    pthread_mutex_unlock(&g_lock);
}

void koditox_grid_remove(int slot)
{
    if (slot < 0 || slot >= KODITOX_MAX_CALLERS)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    close_input(&g_inputs[slot]);
    pthread_mutex_unlock(&g_lock);
}

// make one plane smaller (or larger). every new pixel is the average of
// 4 pixels of the source, which looks much better than picking just one
static void scale_plane(const uint8_t *src, int src_stride, int src_w, int src_h,
                        uint8_t *dst, int dst_stride, int dst_w, int dst_h)
{
    for (int y = 0; y < dst_h; y++)
    {
        const uint8_t *row1 = src + (int64_t)src_stride * ((y * 4 + 1) * src_h / (dst_h * 4));
        const uint8_t *row2 = src + (int64_t)src_stride * ((y * 4 + 3) * src_h / (dst_h * 4));
        uint8_t *out = dst + (int64_t)dst_stride * y;

        for (int x = 0; x < dst_w; x++)
        {
            int x1 = (x * 4 + 1) * src_w / (dst_w * 4);
            int x2 = (x * 4 + 3) * src_w / (dst_w * 4);
            out[x] = (uint8_t)((row1[x1] + row1[x2] + row2[x1] + row2[x2] + 2) / 4);
        }
    }
}

// draw a picture into the cell, as large as possible without distorting it.
// g_lock must be held
static void draw_cell(const AVFrame *frame, int cell_x, int cell_y, int cell_w, int cell_h)
{
    // only 8 bit 4:2:0 is handled, this is what phones and toxcore send
    if (frame->data[0] == NULL || frame->width < 2 || frame->height < 2
            || (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P))
    {
        return;
    }

    int w = cell_w;
    int h = frame->height * cell_w / frame->width;
    if (h > cell_h)
    {
        h = cell_h;
        w = frame->width * cell_h / frame->height;
    }

    // 4:2:0 needs even numbers
    w &= ~1;
    h &= ~1;
    int x = (cell_x + (cell_w - w) / 2) & ~1;
    int y = (cell_y + (cell_h - h) / 2) & ~1;

    for (int plane = 0; plane < 3; plane++)
    {
        // the two colour planes have half the width and height
        int half = (plane == 0) ? 1 : 2;
        int stride = g_canvas.img.i_stride[plane];
        uint8_t *dst = g_canvas.img.plane[plane] + (y / half) * stride + (x / half);

        scale_plane(frame->data[plane], frame->linesize[plane],
                    (frame->width + half - 1) / half, (frame->height + half - 1) / half,
                    dst, stride, w / half, h / half);
    }
}

// g_lock must be held
static bool open_encoder(void)
{
    x264_param_t param;
    if (x264_param_default_preset(&param, "ultrafast", "zerolatency") < 0)
    {
        return false;
    }

    param.i_width = KODITOX_GRID_WIDTH;
    param.i_height = KODITOX_GRID_HEIGHT;
    param.i_csp = X264_CSP_I420;
    param.i_fps_num = KODITOX_GRID_FPS;
    param.i_fps_den = 1;
    param.i_threads = 1;
    param.i_log_level = X264_LOG_NONE;
    // a key frame every second, so Kodi can start quickly
    param.i_keyint_max = KODITOX_GRID_FPS;
    param.b_repeat_headers = 1;
    param.b_annexb = 1;
    param.rc.i_rc_method = X264_RC_ABR;
    param.rc.i_bitrate = KODITOX_GRID_KBIT;
    param.rc.i_vbv_max_bitrate = KODITOX_GRID_KBIT * 3 / 2;
    param.rc.i_vbv_buffer_size = KODITOX_GRID_KBIT;

    if (x264_param_apply_profile(&param, "baseline") < 0)
    {
        return false;
    }

    if (x264_picture_alloc(&g_canvas, X264_CSP_I420, KODITOX_GRID_WIDTH, KODITOX_GRID_HEIGHT) < 0)
    {
        return false;
    }

    g_encoder = x264_encoder_open(&param);
    if (g_encoder == NULL)
    {
        x264_picture_clean(&g_canvas);
        write_log("[grid] could not open the H264 encoder");
        return false;
    }

    g_frame_number = 0;
    write_log("[grid] encoder opened: %dx%d %d fps", KODITOX_GRID_WIDTH, KODITOX_GRID_HEIGHT, KODITOX_GRID_FPS);
    return true;
}

// fill the canvas with black. g_lock must be held
static void clear_canvas(void)
{
    for (int plane = 0; plane < 3; plane++)
    {
        int height = (plane == 0) ? KODITOX_GRID_HEIGHT : KODITOX_GRID_HEIGHT / 2;
        int value = (plane == 0) ? 16 : 128;
        memset(g_canvas.img.plane[plane], value, (size_t)g_canvas.img.i_stride[plane] * height);
    }
}

size_t koditox_grid_render(const bool shown[KODITOX_MAX_CALLERS], const uint8_t **out)
{
    size_t size = 0;

    pthread_mutex_lock(&g_lock);
    if (g_encoder != NULL || open_encoder())
    {
        int count = 0;
        for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
        {
            if (shown[slot])
            {
                count++;
            }
        }

        // all boxes have the same size, no matter what size the callers send.
        // 2 to 4 callers get a quarter of the picture each (2 columns), 5 to 9
        // callers a ninth (3 columns). a caller who is the only one left fills
        // the picture
        int columns = 1;
        if (count > 4)
        {
            columns = 3;
        }
        else if (count > 1)
        {
            columns = 2;
        }
        int rows = (count + columns - 1) / columns;
        int cell_w = KODITOX_GRID_WIDTH / columns;
        int cell_h = KODITOX_GRID_HEIGHT / columns;
        // fewer rows than columns, put them in the middle
        int top = (KODITOX_GRID_HEIGHT - rows * cell_h) / 2;

        clear_canvas();

        int cell = 0;
        for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
        {
            if (!shown[slot])
            {
                continue;
            }

            // a caller without a picture yet keeps a black cell
            if (g_inputs[slot].latest != NULL)
            {
                draw_cell(g_inputs[slot].latest, (cell % columns) * cell_w,
                          top + (cell / columns) * cell_h, cell_w, cell_h);
            }
            cell++;
        }

        x264_nal_t *nals = NULL;
        int nal_count = 0;
        x264_picture_t encoded;
        g_canvas.i_pts = g_frame_number++;

        int result = x264_encoder_encode(g_encoder, &nals, &nal_count, &g_canvas, &encoded);
        if (result > 0 && nal_count > 0)
        {
            // x264 keeps all NAL units of one frame behind each other
            *out = nals[0].p_payload;
            size = (size_t)result;
        }
    }
    pthread_mutex_unlock(&g_lock);

    return size;
}

void koditox_grid_close(void)
{
    pthread_mutex_lock(&g_lock);
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        close_input(&g_inputs[slot]);
    }

    if (g_encoder != NULL)
    {
        x264_encoder_close(g_encoder);
        x264_picture_clean(&g_canvas);
        g_encoder = NULL;
    }
    pthread_mutex_unlock(&g_lock);
}
