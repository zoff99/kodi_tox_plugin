/*
 * Unit tests for koditox_stream.c
 */

#include "harness.h"
#include "h264_helper.h"
#include "koditox_stream.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libavformat/avformat.h>

// everything the stream wrote
static uint8_t *g_ts = NULL;
static size_t g_ts_size = 0;

static void collect_output(const uint8_t *data, size_t size)
{
    uint8_t *bigger = realloc(g_ts, g_ts_size + size);
    if (bigger == NULL)
    {
        return;
    }
    g_ts = bigger;
    memcpy(g_ts + g_ts_size, data, size);
    g_ts_size += size;
}

static void start_stream(void)
{
    free(g_ts);
    g_ts = NULL;
    g_ts_size = 0;
    koditox_stream_start(collect_output);
}

static void send_picture(uint64_t pts_ms)
{
    size_t size = 0;
    uint8_t *frame = make_h264_picture(320, 180, 100, &size);
    koditox_stream_video(frame, size, pts_ms);
    free(frame);
}

static void send_sound(uint8_t channels, uint32_t rate, uint64_t pts_ms)
{
    // 20 ms, in a buffer of exactly this size
    size_t count = rate / 50;
    int16_t *pcm = calloc(count * channels, sizeof(int16_t));
    koditox_stream_audio(pcm, count, channels, rate, pts_ms);
    free(pcm);
}

// reads the MPEG-TS back and counts the packets of both streams
static void count_packets(int *video, int *audio)
{
    *video = 0;
    *audio = 0;

    char path[] = "/tmp/koditox_test_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
    {
        return;
    }
    if (write(fd, g_ts, g_ts_size) != (ssize_t)g_ts_size)
    {
        close(fd);
        unlink(path);
        return;
    }
    close(fd);

    AVFormatContext *input = NULL;
    if (avformat_open_input(&input, path, NULL, NULL) == 0)
    {
        AVPacket *packet = av_packet_alloc();
        while (av_read_frame(input, packet) == 0)
        {
            enum AVMediaType type = input->streams[packet->stream_index]->codecpar->codec_type;
            if (type == AVMEDIA_TYPE_VIDEO)
            {
                (*video)++;
            }
            else if (type == AVMEDIA_TYPE_AUDIO)
            {
                (*audio)++;
            }
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
        avformat_close_input(&input);
    }
    unlink(path);
}

static bool output_is_mpegts(void)
{
    if (g_ts_size == 0 || (g_ts_size % 188) != 0)
    {
        return false;
    }
    for (size_t i = 0; i < g_ts_size; i += 188)
    {
        if (g_ts[i] != 0x47)
        {
            return false;
        }
    }
    return true;
}

static void test_find_nal(void)
{
    const uint8_t data[] = {0, 0, 0, 1, 0x67, 0x11, 0, 0, 1, 0x68, 0x22};

    CHECK(koditox_find_h264_nal(data, sizeof(data), 7) == 4);
    CHECK(koditox_find_h264_nal(data, sizeof(data), 8) == 9);
    CHECK(koditox_find_h264_nal(data, sizeof(data), 5) == -1);
    CHECK(koditox_find_h264_nal(data, 0, 7) == -1);

    // a start code right at the end has no NAL header behind it
    uint8_t *cut = malloc(3);
    cut[0] = 0;
    cut[1] = 0;
    cut[2] = 1;
    CHECK(koditox_find_h264_nal(cut, 3, 7) == -1);
    free(cut);
}

static void test_stream_starts_at_an_sps(void)
{
    start_stream();

    const uint8_t no_sps[] = {0, 0, 0, 1, 0x41, 1, 2, 3};
    koditox_stream_video(no_sps, sizeof(no_sps), 1000);
    send_sound(2, 48000, 1000);
    CHECK(g_ts_size == 0);
    CHECK(koditox_stream_position_ms() == 0);

    send_picture(1000);
    CHECK(output_is_mpegts());
    koditox_stream_stop();
}

static void test_video_and_audio_are_written(void)
{
    start_stream();
    for (int i = 0; i < 50; i++)
    {
        send_picture(1000 + i * 20);
        send_sound(2, 48000, 1000 + i * 20);
    }

    int video = 0;
    int audio = 0;
    count_packets(&video, &audio);
    CHECK(output_is_mpegts());
    CHECK(video == 50);
    CHECK(audio > 10);
    koditox_stream_stop();
}

static void test_all_audio_formats(void)
{
    const uint32_t rates[] = {8000, 12000, 16000, 24000, 48000};

    start_stream();
    send_picture(1000);
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
    {
        for (uint8_t channels = 1; channels <= 2; channels++)
        {
            for (int i = 0; i < 10; i++)
            {
                send_sound(channels, rates[r], 1000);
            }
        }
    }
    CHECK(output_is_mpegts());
    koditox_stream_stop();
}

static void test_bad_input_is_ignored(void)
{
    start_stream();
    send_picture(1000);
    size_t size_before = g_ts_size;

    int16_t pcm[16] = {0};
    koditox_stream_video(NULL, 10, 0);
    koditox_stream_video((const uint8_t *)pcm, 0, 0);
    koditox_stream_audio(NULL, 4, 2, 48000, 0);
    koditox_stream_audio(pcm, 0, 2, 48000, 0);
    koditox_stream_audio(pcm, 4, 3, 48000, 0);
    koditox_stream_audio(pcm, 4, 0, 48000, 0);
    koditox_stream_audio(pcm, 4, 2, 0, 0);
    koditox_stream_audio(pcm, 4, 2, 44100, 0);
    CHECK(g_ts_size == size_before);
    koditox_stream_stop();
}

// the record time comes from the caller, it can be any number
static void test_strange_timestamps(void)
{
    const uint64_t times[] = {0, 1, 5000, 1, UINT64_MAX, (uint64_t)INT64_MAX,
                              (uint64_t)INT64_MAX / 2, 1ULL << 40, 100};

    start_stream();
    for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++)
    {
        send_picture(times[i]);
        send_sound(2, 48000, times[i]);
    }
    CHECK(output_is_mpegts());
    koditox_stream_stop();
}

static void test_skip_reset_and_stop(void)
{
    start_stream();
    koditox_stream_skip(1000); // no stream yet

    send_picture(1000);
    usleep(20000);
    CHECK(koditox_stream_position_ms() > 0);

    koditox_stream_skip(1500);
    koditox_stream_skip(-1500);
    for (int i = 0; i < 20; i++)
    {
        send_picture(1000 + i * 20);
        send_sound(2, 48000, 1000 + i * 20);
    }

    koditox_stream_reset();
    CHECK(koditox_stream_position_ms() == 0);
    send_picture(2000);
    CHECK(koditox_stream_position_ms() >= 0);

    koditox_stream_stop();
    koditox_stream_stop();

    // nothing may be written after stop
    size_t size_after_stop = g_ts_size;
    send_picture(3000);
    send_sound(2, 48000, 3000);
    CHECK(g_ts_size == size_after_stop);
}

int main(void)
{
    av_log_set_level(AV_LOG_QUIET);

    RUN_TEST(test_find_nal);
    RUN_TEST(test_stream_starts_at_an_sps);
    RUN_TEST(test_video_and_audio_are_written);
    RUN_TEST(test_all_audio_formats);
    RUN_TEST(test_bad_input_is_ignored);
    RUN_TEST(test_strange_timestamps);
    RUN_TEST(test_skip_reset_and_stop);

    free(g_ts);
    return test_summary("test_stream");
}
