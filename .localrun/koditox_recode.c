/*
 * VP8 and H265 pictures to H264, see koditox_recode.h
 */

#include "koditox_recode.h"
#include "koditox_stream.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <x264.h>

// pictures smaller than this are not encoded
#define MIN_SIZE  16
// and larger ones neither, toxcore sends at most 1920x1080
#define MAX_SIZE  4096

// ------------- state, protected by g_lock -------------

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static x264_t *g_encoder = NULL;
static x264_picture_t g_picture;
static int g_width = 0;
static int g_height = 0;
static int64_t g_frame_number = 0;


// g_lock must be held
static void close_encoder(void)
{
    if (g_encoder != NULL)
    {
        x264_encoder_close(g_encoder);
        x264_picture_clean(&g_picture);
        g_encoder = NULL;
    }
    g_width = 0;
    g_height = 0;
}

// g_lock must be held
static bool open_encoder(int width, int height)
{
    x264_param_t param;
    if (x264_param_default_preset(&param, "ultrafast", "zerolatency") < 0)
    {
        return false;
    }

    int kbit = (int)((int64_t)width * height * KODITOX_RECODE_KBIT_PER_KPIXEL / 1000);
    if (kbit < KODITOX_RECODE_MIN_KBIT)
    {
        kbit = KODITOX_RECODE_MIN_KBIT;
    }
    if (kbit > KODITOX_RECODE_MAX_KBIT)
    {
        kbit = KODITOX_RECODE_MAX_KBIT;
    }

    param.i_width = width;
    param.i_height = height;
    param.i_csp = X264_CSP_I420;
    // only used for the bit rate, the times for Kodi come from the stream
    param.i_fps_num = 25;
    param.i_fps_den = 1;
    param.i_threads = 1;
    param.i_log_level = X264_LOG_NONE;
    param.i_keyint_max = KODITOX_RECODE_KEYINT;
    param.b_repeat_headers = 1;
    param.b_annexb = 1;
    param.rc.i_rc_method = X264_RC_ABR;
    param.rc.i_bitrate = kbit;
    param.rc.i_vbv_max_bitrate = kbit * 3 / 2;
    param.rc.i_vbv_buffer_size = kbit;

    if (x264_param_apply_profile(&param, "baseline") < 0)
    {
        return false;
    }

    if (x264_picture_alloc(&g_picture, X264_CSP_I420, width, height) < 0)
    {
        return false;
    }

    g_encoder = x264_encoder_open(&param);
    if (g_encoder == NULL)
    {
        x264_picture_clean(&g_picture);
        write_log("[recode] could not open the H264 encoder");
        return false;
    }

    g_width = width;
    g_height = height;
    g_frame_number = 0;
    write_log("[recode] encoder opened: %dx%d %d kbit/s", width, height, kbit);
    return true;
}

// copy "lines" lines of "bytes" bytes
static void copy_plane(uint8_t *dst, int dst_stride, const uint8_t *src, int src_stride,
                       int bytes, int lines)
{
    for (int line = 0; line < lines; line++)
    {
        memcpy(dst + (int64_t)dst_stride * line, src + (int64_t)src_stride * line, (size_t)bytes);
    }
}

size_t koditox_recode_picture(int width, int height,
                              const uint8_t *y, const uint8_t *u, const uint8_t *v,
                              int ystride, int ustride, int vstride,
                              uint8_t **out)
{
    if (out == NULL)
    {
        return 0;
    }
    *out = NULL;

    if (y == NULL || u == NULL || v == NULL)
    {
        return 0;
    }

    // 4:2:0 needs an even size, an odd last column or row is left out
    int even_w = width & ~1;
    int even_h = height & ~1;
    if (even_w < MIN_SIZE || even_h < MIN_SIZE || even_w > MAX_SIZE || even_h > MAX_SIZE)
    {
        return 0;
    }

    // the strides must hold a whole line
    if (ystride < even_w || ustride < even_w / 2 || vstride < even_w / 2)
    {
        return 0;
    }

    size_t size = 0;

    pthread_mutex_lock(&g_lock);

    // a new size needs a new encoder
    if (g_encoder != NULL && (even_w != g_width || even_h != g_height))
    {
        close_encoder();
    }

    if (g_encoder != NULL || open_encoder(even_w, even_h))
    {
        copy_plane(g_picture.img.plane[0], g_picture.img.i_stride[0], y, ystride, even_w, even_h);
        copy_plane(g_picture.img.plane[1], g_picture.img.i_stride[1], u, ustride, even_w / 2, even_h / 2);
        copy_plane(g_picture.img.plane[2], g_picture.img.i_stride[2], v, vstride, even_w / 2, even_h / 2);
        g_picture.i_pts = g_frame_number++;

        x264_nal_t *nals = NULL;
        int nal_count = 0;
        x264_picture_t encoded;
        int result = x264_encoder_encode(g_encoder, &nals, &nal_count, &g_picture, &encoded);
        if (result > 0 && nal_count > 0)
        {
            // x264 keeps all NAL units of one frame behind each other. its
            // buffer is reused by the next picture, so hand out a copy
            *out = malloc((size_t)result);
            if (*out != NULL)
            {
                memcpy(*out, nals[0].p_payload, (size_t)result);
                size = (size_t)result;
            }
        }
    }

    pthread_mutex_unlock(&g_lock);
    return size;
}

void koditox_recode_close(void)
{
    pthread_mutex_lock(&g_lock);
    close_encoder();
    pthread_mutex_unlock(&g_lock);
}
