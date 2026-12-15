/*
 * MPEG-TS muxer for the Kodi stream, see koditox_stream.h
 *
 * Timing:
 *   All times are microseconds since the stream was opened.
 *   - video and audio both carry the record time of the sender, taken from the
 *     same clock. It decides when a frame is shown (pts), so lips and voice
 *     stay together even if one of them arrives late.
 *   - "anchor" ties the sender clock to our clock. Only video sets it.
 *   - everything is shown SHOW_DELAY_US later, to have time for late data.
 *   - the video dts is the time the frame arrived. It drives the stream clock.
 *   - missing audio is filled with silence, so Kodi never waits for audio.
 */

#include "koditox_stream.h"

#include <pthread.h>
#include <stdbool.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/time.h>

// ------------- settings, change these if needed -------------

#define AUDIO_RATE         48000
#define AUDIO_CHANNELS     2
#define AUDIO_BIT_RATE     96000

// output is handed out in blocks of at most 7 TS packets
#define TS_BLOCK_SIZE      (7 * 188)

// move the audio later (positive) or earlier (negative) to tune lip sync
#define AUDIO_OFFSET_MS    0

// frames are shown this long after the video arrived. Raise it if audio drops
// out, lower it for less delay. Keep it larger than REANCHOR_US.
#define SHOW_DELAY_US      500000
// audio timestamps further away than this from our clock are not believed
#define MAX_CLOCK_ERROR_US 3000000

// sender clock and our clock differ by more than this: tie them together again
#define REANCHOR_US        300000
// gap in the audio larger than this is filled with silence
#define AUDIO_GAP_US       100000
// audio that is ahead of its place by more than this is dropped
#define AUDIO_AHEAD_US     100000
// no audio data for this long while video arrives: add silence
#define SILENCE_AFTER_US   500000
// never write more than this much silence at once, jump forward instead
#define MAX_SILENCE_US     2000000
// a sender time larger than this is garbage and is not used (it would overflow
// when it is converted to microseconds)
#define MAX_SENDER_PTS_MS  (1ULL << 50)

// ------------- H264 NAL unit types -------------

#define NAL_IDR  5
#define NAL_SPS  7

// ------------- state, protected by g_lock -------------

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static koditox_output_fn g_output = NULL;

static AVFormatContext *g_muxer = NULL;
static AVStream *g_video_stream = NULL;
static AVStream *g_audio_stream = NULL;
static AVCodecContext *g_audio_encoder = NULL;
static AVFrame *g_audio_frame = NULL;
static AVPacket *g_packet = NULL;

static int64_t g_start_us = 0;        // our clock when the stream was opened
static int64_t g_last_video_dts = -1; // in video stream time base
static int64_t g_last_video_pts = -1; // in video stream time base
static int64_t g_last_audio_us = 0;   // when audio data arrived last
static int64_t g_audio_samples = 0;   // audio position, in samples
static int g_frame_fill = 0;          // samples waiting in g_audio_frame
static bool g_have_anchor = false;
static bool g_catching_up = false;    // true after a skip, until audio fits
static int64_t g_anchor_us = 0;       // arrival time = sender time + anchor


long koditox_find_h264_nal(const uint8_t *data, size_t size, uint8_t nal_type)
{
    // every NAL unit starts with 00 00 01 (a 00 00 00 01 start code contains it)
    for (size_t i = 0; i + 3 < size; i++)
    {
        if (data[i] == 0x00 && data[i + 1] == 0x00 && data[i + 2] == 0x01)
        {
            if ((data[i + 3] & 0x1F) == nal_type)
            {
                return (long)(i + 3);
            }
        }
    }
    return -1;
}

static int64_t stream_time_us(void)
{
    return av_gettime_relative() - g_start_us;
}

static int64_t samples_to_us(int64_t samples)
{
    return samples * 1000000 / AUDIO_RATE;
}

static int64_t us_to_samples(int64_t us)
{
    return us * AUDIO_RATE / 1000000;
}

// the muxer calls this with finished TS data
static int muxer_write_cb(void *opaque, const uint8_t *data, int size)
{
    (void)opaque;

    if (g_output != NULL)
    {
        g_output(data, (size_t)size);
    }
    return size;
}

static void close_muxer(void)
{
    if (g_muxer != NULL)
    {
        if (g_muxer->pb != NULL)
        {
            av_freep(&g_muxer->pb->buffer);
            avio_context_free(&g_muxer->pb);
        }
        avformat_free_context(g_muxer);
        g_muxer = NULL;
    }

    // these functions all accept NULL
    avcodec_free_context(&g_audio_encoder);
    av_frame_free(&g_audio_frame);
    av_packet_free(&g_packet);

    g_video_stream = NULL;
    g_audio_stream = NULL;
}

static bool open_audio_encoder(void)
{
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (codec == NULL)
    {
        write_log("[stream] AAC encoder is missing in ffmpeg");
        return false;
    }

    g_audio_encoder = avcodec_alloc_context3(codec);
    if (g_audio_encoder == NULL)
    {
        return false;
    }

    g_audio_encoder->sample_rate = AUDIO_RATE;
    g_audio_encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
    g_audio_encoder->bit_rate = AUDIO_BIT_RATE;
    g_audio_encoder->time_base = (AVRational){1, AUDIO_RATE};
    // the TS muxer needs the codec "extradata" to write AAC headers
    g_audio_encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_channel_layout_default(&g_audio_encoder->ch_layout, AUDIO_CHANNELS);

    if (avcodec_open2(g_audio_encoder, codec, NULL) < 0)
    {
        write_log("[stream] could not open the AAC encoder");
        return false;
    }

    g_audio_frame = av_frame_alloc();
    if (g_audio_frame == NULL)
    {
        return false;
    }

    g_audio_frame->format = g_audio_encoder->sample_fmt;
    g_audio_frame->sample_rate = AUDIO_RATE;
    g_audio_frame->nb_samples = g_audio_encoder->frame_size;
    av_channel_layout_default(&g_audio_frame->ch_layout, AUDIO_CHANNELS);

    if (av_frame_get_buffer(g_audio_frame, 0) < 0)
    {
        return false;
    }

    return true;
}

static bool open_streams(void)
{
    if (avformat_alloc_output_context2(&g_muxer, NULL, "mpegts", NULL) < 0)
    {
        write_log("[stream] MPEG-TS muxer is missing in ffmpeg");
        return false;
    }

    // send the output to our callback instead of a file
    uint8_t *buffer = av_malloc(TS_BLOCK_SIZE);
    if (buffer == NULL)
    {
        return false;
    }

    g_muxer->pb = avio_alloc_context(buffer, TS_BLOCK_SIZE, 1, NULL, NULL, muxer_write_cb, NULL);
    if (g_muxer->pb == NULL)
    {
        av_free(buffer);
        return false;
    }

    g_muxer->flags |= AVFMT_FLAG_CUSTOM_IO | AVFMT_FLAG_FLUSH_PACKETS;
    // lets the muxer start the timestamps a bit above zero. without this the
    // first audio packet gets a negative time, which wraps around in MPEG-TS
    g_muxer->max_delay = 200000;

    // stream 0: video
    g_video_stream = avformat_new_stream(g_muxer, NULL);
    if (g_video_stream == NULL)
    {
        return false;
    }
    g_video_stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    g_video_stream->codecpar->codec_id = AV_CODEC_ID_H264;
    g_video_stream->time_base = (AVRational){1, 90000};

    // stream 1: audio
    if (!open_audio_encoder())
    {
        return false;
    }

    g_audio_stream = avformat_new_stream(g_muxer, NULL);
    if (g_audio_stream == NULL)
    {
        return false;
    }
    if (avcodec_parameters_from_context(g_audio_stream->codecpar, g_audio_encoder) < 0)
    {
        return false;
    }
    g_audio_stream->time_base = g_audio_encoder->time_base;

    g_packet = av_packet_alloc();
    if (g_packet == NULL)
    {
        return false;
    }

    // do not collect several audio frames before writing them (less delay)
    AVDictionary *options = NULL;
    av_dict_set(&options, "pes_payload_size", "0", 0);
    int result = avformat_write_header(g_muxer, &options);
    av_dict_free(&options);

    if (result < 0)
    {
        write_log("[stream] could not write the stream header: %d", result);
        return false;
    }

    return true;
}

static bool open_muxer(void)
{
    if (!open_streams())
    {
        write_log("[stream] opening the stream failed");
        close_muxer();
        return false;
    }

    g_start_us = av_gettime_relative();
    g_last_video_dts = -1;
    g_last_video_pts = -1;
    g_last_audio_us = 0;
    g_audio_samples = 0;
    g_frame_fill = 0;
    g_have_anchor = false;
    g_catching_up = false;

    write_log("[stream] MPEG-TS stream opened");
    return true;
}

static void write_packet(AVPacket *packet)
{
    // av_write_frame does not wait for the other stream, so there is no delay
    int result = av_write_frame(g_muxer, packet);
    if (result < 0)
    {
        write_log("[stream] writing a packet failed: %d", result);
    }
    av_packet_unref(packet);
}

// encode the full audio frame and write the result
static void encode_audio_frame(void)
{
    g_audio_frame->pts = g_audio_samples - g_audio_frame->nb_samples;

    if (avcodec_send_frame(g_audio_encoder, g_audio_frame) < 0)
    {
        write_log("[stream] AAC encoding failed");
        return;
    }

    while (avcodec_receive_packet(g_audio_encoder, g_packet) == 0)
    {
        av_packet_rescale_ts(g_packet, g_audio_encoder->time_base, g_audio_stream->time_base);
        g_packet->stream_index = g_audio_stream->index;
        write_packet(g_packet);
    }
}

// add one stereo sample, encode when the frame is full
static void push_sample(int16_t left, int16_t right)
{
    if (g_frame_fill == 0)
    {
        // the encoder may still hold the old buffer
        if (av_frame_make_writable(g_audio_frame) < 0)
        {
            // skip this sample, but count it, so silence filling can not hang
            g_audio_samples++;
            return;
        }
    }

    float *left_out = (float *)g_audio_frame->data[0];
    float *right_out = (float *)g_audio_frame->data[1];
    left_out[g_frame_fill] = (float)left / 32768.0f;
    right_out[g_frame_fill] = (float)right / 32768.0f;

    g_frame_fill++;
    g_audio_samples++;

    if (g_frame_fill == g_audio_frame->nb_samples)
    {
        encode_audio_frame();
        g_frame_fill = 0;
    }
}

// move the audio position forward to target_sample
static void add_silence_until(int64_t target_sample)
{
    if (target_sample - g_audio_samples > us_to_samples(MAX_SILENCE_US))
    {
        // very large gap: jump instead of encoding a lot of silence
        g_audio_samples = target_sample;
        g_frame_fill = 0;
        return;
    }

    while (g_audio_samples < target_sample)
    {
        push_sample(0, 0);
    }
}

void koditox_stream_start(koditox_output_fn output)
{
    pthread_mutex_lock(&g_lock);
    g_output = output;
    pthread_mutex_unlock(&g_lock);
}

void koditox_stream_stop(void)
{
    pthread_mutex_lock(&g_lock);
    close_muxer();
    g_output = NULL;
    pthread_mutex_unlock(&g_lock);
}

void koditox_stream_reset(void)
{
    pthread_mutex_lock(&g_lock);
    close_muxer();
    pthread_mutex_unlock(&g_lock);
}

int64_t koditox_stream_position_ms(void)
{
    int64_t position_ms = 0;

    pthread_mutex_lock(&g_lock);
    if (g_muxer != NULL)
    {
        position_ms = stream_time_us() / 1000;
    }
    pthread_mutex_unlock(&g_lock);

    return position_ms;
}

void koditox_stream_skip(int milliseconds)
{
    pthread_mutex_lock(&g_lock);
    if (g_muxer != NULL && milliseconds > 0)
    {
        int64_t skip_us = (int64_t)milliseconds * 1000;

        // our clock and the sender times both move back. until the old
        // timestamps are reached again, write_audio() drops the sound and
        // write_video() gives the frames almost the same time
        g_start_us += skip_us;
        g_anchor_us -= skip_us;
        g_catching_up = true;
        write_log("[stream] skipping %d ms to catch up", milliseconds);
    }
    pthread_mutex_unlock(&g_lock);
}

// returns the time on our clock for a sender time, without SHOW_DELAY_US.
// g_lock must be held
static int64_t video_time_from_sender(uint64_t sender_pts_ms, int64_t now_us)
{
    if (sender_pts_ms == 0 || sender_pts_ms > MAX_SENDER_PTS_MS)
    {
        return now_us;
    }

    int64_t sender_us = (int64_t)sender_pts_ms * 1000;
    int64_t error_us = sender_us + g_anchor_us - now_us;

    // first frame, or the clocks moved apart: tie them together again
    if (!g_have_anchor || error_us > REANCHOR_US || error_us < -REANCHOR_US)
    {
        g_anchor_us = now_us - sender_us;
        g_have_anchor = true;
    }

    return sender_us + g_anchor_us;
}

// g_lock must be held
static void write_video(const uint8_t *data, size_t size, uint64_t sender_pts_ms)
{
    bool has_sps = (koditox_find_h264_nal(data, size, NAL_SPS) >= 0);
    bool has_idr = (koditox_find_h264_nal(data, size, NAL_IDR) >= 0);

    if (g_muxer == NULL)
    {
        // Kodi can only start decoding at an SPS, so wait for the first one
        if (!has_sps)
        {
            return;
        }
        if (!open_muxer())
        {
            return;
        }
    }

    int64_t now_us = stream_time_us();
    int64_t show_us = video_time_from_sender(sender_pts_ms, now_us) + SHOW_DELAY_US;
    int64_t dts = av_rescale_q(now_us, AV_TIME_BASE_Q, g_video_stream->time_base);
    int64_t pts = av_rescale_q(show_us, AV_TIME_BASE_Q, g_video_stream->time_base);

    // timestamps must always go up, and a frame can not be shown before its dts
    if (dts <= g_last_video_dts)
    {
        dts = g_last_video_dts + 1;
    }
    if (pts <= g_last_video_pts)
    {
        pts = g_last_video_pts + 1;
    }
    if (pts < dts)
    {
        pts = dts;
    }
    g_last_video_dts = dts;
    g_last_video_pts = pts;

    if (av_new_packet(g_packet, (int)size) < 0)
    {
        write_log("[stream] out of memory for a video packet");
        return;
    }
    memcpy(g_packet->data, data, size);
    g_packet->stream_index = g_video_stream->index;
    g_packet->pts = pts;
    g_packet->dts = dts; // toxcore senders use no B frames

    if (has_sps || has_idr)
    {
        g_packet->flags |= AV_PKT_FLAG_KEY;
    }

    write_packet(g_packet);

    // keep the audio track going if the sender sends no audio
    if (now_us - g_last_audio_us > SILENCE_AFTER_US)
    {
        // only up to "now": real audio is shown later than that (now +
        // SHOW_DELAY_US - its lateness), so it still lands at its own place
        add_silence_until(us_to_samples(now_us));
    }
}

void koditox_stream_video(const uint8_t *data, size_t size, uint64_t sender_pts_ms)
{
    if (data == NULL || size == 0)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    if (g_output != NULL)
    {
        write_video(data, size, sender_pts_ms);
    }
    pthread_mutex_unlock(&g_lock);
}

// g_lock must be held
static void write_audio(const int16_t *pcm, size_t sample_count, uint8_t channels,
                        uint32_t sampling_rate, uint64_t sender_pts_ms)
{
    // the stream is opened by the first video frame
    if (g_muxer == NULL)
    {
        return;
    }

    int64_t now_us = stream_time_us();
    g_last_audio_us = now_us;

    bool pts_in_range = sender_pts_ms > 0 && sender_pts_ms <= MAX_SENDER_PTS_MS;
    int64_t video_time_us = pts_in_range ? (int64_t)sender_pts_ms * 1000 + g_anchor_us : 0;
    bool pts_usable = pts_in_range && g_have_anchor
                      && video_time_us - now_us < MAX_CLOCK_ERROR_US
                      && now_us - video_time_us < MAX_CLOCK_ERROR_US;

    // without a usable timestamp the audio is just appended
    if (pts_usable)
    {
        int64_t wanted_us = video_time_us + SHOW_DELAY_US + AUDIO_OFFSET_MS * 1000;

        int64_t gap_us = wanted_us - samples_to_us(g_audio_samples);

        // after a skip, drop sound until it is exactly at its place again,
        // otherwise it could stay up to AUDIO_AHEAD_US behind the video
        if (g_catching_up)
        {
            if (gap_us < 0)
            {
                return;
            }
            g_catching_up = false;
        }

        if (gap_us > AUDIO_GAP_US)
        {
            add_silence_until(us_to_samples(wanted_us));
        }
        else if (gap_us < -AUDIO_AHEAD_US)
        {
            return;
        }
    }

    // Opus rates (8000, 12000, 16000, 24000, 48000) all divide 48000,
    // so we get to 48000 Hz by repeating each sample
    size_t repeat = AUDIO_RATE / sampling_rate;

    for (size_t i = 0; i < sample_count; i++)
    {
        int16_t left = pcm[i * channels];
        int16_t right = left;

        if (channels == 2)
        {
            right = pcm[i * channels + 1];
        }

        for (size_t r = 0; r < repeat; r++)
        {
            push_sample(left, right);
        }
    }
}

void koditox_stream_audio(const int16_t *pcm, size_t sample_count, uint8_t channels,
                          uint32_t sampling_rate, uint64_t sender_pts_ms)
{
    if (pcm == NULL || sample_count == 0)
    {
        return;
    }

    if (channels != 1 && channels != 2)
    {
        return;
    }

    if (sampling_rate == 0 || (AUDIO_RATE % sampling_rate) != 0)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    if (g_output != NULL)
    {
        write_audio(pcm, sample_count, channels, sampling_rate, sender_pts_ms);
    }
    pthread_mutex_unlock(&g_lock);
}
