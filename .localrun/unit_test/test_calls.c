/*
 * Unit tests for the call handling in koditox.c
 *
 * koditox.c is included, not linked, so the tests can call its static
 * callbacks. toxcore is replaced by fake_tox.c.
 */

#include "harness.h"
#include "h264_helper.h"
#include "fake_tox.h"

#include "../koditox.c"

#include <libavutil/log.h>
#include <stdlib.h>

#define FAKE_AV ((ToxAV *)&g_fake_av)
static int g_fake_av;

static atomic_int g_ended_calls = 0;

static void count_ended(uint32_t friend_number)
{
    (void)friend_number;
    g_ended_calls++;
}

static void call_from(uint32_t friend_number)
{
    t_toxav_call_cb(FAKE_AV, friend_number, true, true, NULL);
}

static void hang_up_from(uint32_t friend_number)
{
    t_toxav_call_state_cb(FAKE_AV, friend_number, TOXAV_FRIEND_CALL_STATE_FINISHED, NULL);
}

// end everything and start clean
static void reset_all(void)
{
    stop_toxav_call();
    leave_grid();
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        koditox_mixer_remove(slot);
    }
    fake_reset();
    g_ended_calls = 0;
    g_grid_active = false;
    set_call_ended_callback(count_ended);
}

static void test_one_call(void)
{
    reset_all();
    fake_set_friend_name(3, "Alice");

    CHECK(get_current_caller() == -1);
    call_from(3);
    CHECK(get_current_caller() == 3);
    CHECK(caller_count() == 1);
    CHECK(fake_answer_count(3) == 1);
    CHECK(!g_grid_active);

    hang_up_from(3);
    CHECK(caller_count() == 0);
    CHECK(get_current_caller() == -1);
    CHECK(g_ended_calls == 1);
}

static void test_all_places_taken_and_one_more_is_rejected(void)
{
    const uint32_t extra = KODITOX_MAX_CALLERS;

    reset_all();
    for (uint32_t f = 0; f <= extra; f++)
    {
        fake_set_friend_name(f, "Friend");
        call_from(f);
    }

    CHECK(caller_count() == KODITOX_MAX_CALLERS);
    CHECK(g_grid_active);
    for (uint32_t f = 0; f < extra; f++)
    {
        CHECK(fake_answer_count(f) == 1);
        CHECK(fake_cancel_count(f) == 0);
    }
    CHECK(fake_answer_count(extra) == 0);
    CHECK(fake_cancel_count(extra) == 1);

    // Kodi is told only when the last one has gone
    for (uint32_t f = 0; f < extra - 1; f++)
    {
        hang_up_from(f);
    }
    CHECK(g_ended_calls == 0);
    CHECK(caller_count() == 1);
    hang_up_from(extra - 1);
    CHECK(g_ended_calls == 1);
    CHECK(!g_grid_active);
}

static void test_a_free_place_is_used_again(void)
{
    reset_all();
    for (uint32_t f = 0; f < KODITOX_MAX_CALLERS; f++)
    {
        call_from(f);
    }
    hang_up_from(1);
    call_from(15);
    CHECK(caller_count() == KODITOX_MAX_CALLERS);
    CHECK(fake_answer_count(15) == 1);
}

static void test_same_friend_calls_twice(void)
{
    reset_all();
    call_from(2);
    call_from(2);
    CHECK(caller_count() == 1);
}

static void test_failed_answer_frees_the_place(void)
{
    reset_all();
    fake_set_answer_fails(true);
    call_from(1);
    CHECK(caller_count() == 0);
    CHECK(!g_grid_active);
}

static void test_call_state_of_unknown_friend(void)
{
    reset_all();
    hang_up_from(7);
    t_toxav_call_state_cb(FAKE_AV, 7, TOXAV_FRIEND_CALL_STATE_ERROR, NULL);
    t_toxav_call_state_cb(FAKE_AV, 7, 0, NULL);
    CHECK(g_ended_calls == 0);
}

static void test_error_state_ends_the_call(void)
{
    reset_all();
    call_from(0);
    t_toxav_call_state_cb(FAKE_AV, 0, TOXAV_FRIEND_CALL_STATE_ERROR, NULL);
    CHECK(caller_count() == 0);
    CHECK(g_ended_calls == 1);
}

static void test_names(void)
{
    reset_all();
    char too_long[TOX_MAX_NAME_LENGTH + 1];
    memset(too_long, 'n', TOX_MAX_NAME_LENGTH);
    too_long[TOX_MAX_NAME_LENGTH] = '\0';

    fake_set_friend_name(0, "Alice");
    fake_set_friend_name(1, too_long);
    fake_set_friend_name(2, "");
    // friend 3 is unknown to toxcore
    call_from(0);
    call_from(1);
    call_from(2);
    call_from(3);

    uint32_t friend_number = 0;
    int64_t bitrate = 0, rtt = 0, fps = 0;
    uint32_t width = 0, height = 0;
    int32_t entries = 0;
    char text[200];
    memset(text, 'A', sizeof(text));

    // without a running stream there is nothing to report
    CHECK(get_latest_telemetry(&friend_number, &bitrate, &width, &height, &rtt,
                               &entries, &fps, text) == 0);
    is_streaming_active = 1;
    CHECK(get_latest_telemetry(&friend_number, &bitrate, &width, &height, &rtt,
                               &entries, &fps, text) == 1);
    is_streaming_active = 0;
    CHECK(memchr(text, '\0', sizeof(text)) != NULL);
    CHECK(strncmp(text, "CALLERS: Alice ", 15) == 0);
    CHECK(strstr(text, "???") != NULL);
    CHECK(width == KODITOX_GRID_WIDTH && height == KODITOX_GRID_HEIGHT);
    CHECK(fps == KODITOX_GRID_FPS);
}

static void test_caller_names(void)
{
    reset_all();
    char names[64];

    CHECK(get_caller_names(names, sizeof(names)) == 0);
    CHECK(names[0] == '\0');

    fake_set_friend_name(0, "Alice");
    fake_set_friend_name(1, "Bob\nSmith");
    fake_set_friend_name(2, "Carol");
    call_from(0);
    call_from(1);
    call_from(2);
    CHECK(get_caller_names(names, sizeof(names)) == 3);
    CHECK(strcmp(names, "Alice\nBob_Smith\nCarol") == 0);

    // a small buffer is cut off and still ends with a 0
    char *small = malloc(8);
    CHECK(get_caller_names(small, 8) == 3);
    CHECK(strcmp(small, "Alice\nB") == 0);
    free(small);

    CHECK(get_caller_names(NULL, 0) == 3);
    CHECK(get_caller_names(names, 0) == 3);
}

// copies "length" bytes of "src" with a buffer of "size" bytes and compares
static bool safe_copy_is(const char *src, size_t length, size_t size, const char *expected)
{
    char *dst = malloc(size);
    copy_safe_text(dst, size, (const uint8_t *)src, length);
    bool same = (strcmp(dst, expected) == 0);
    free(dst);
    return same;
}

// the allowed characters, written down a second time, independent of the
// table in koditox.c
static const char ALLOWED[] =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
    " !#&'()*+,-./:;=?@_";

static void test_every_byte_against_the_whitelist(void)
{
    for (int value = 0; value < 256; value++)
    {
        uint8_t byte = (uint8_t)value;
        char dst[2];
        copy_safe_text(dst, sizeof(dst), &byte, 1);

        bool allowed = (value != 0 && strchr(ALLOWED, value) != NULL);
        char expected = allowed ? (char)value : '_';
        if (dst[0] != expected || dst[1] != '\0')
        {
            printf("  byte 0x%02x\n", value);
            CHECK(dst[0] == expected && dst[1] == '\0');
        }
    }
}

static void test_names_are_made_safe(void)
{
    CHECK(safe_copy_is("Alice Smith-Jones", 17, 64, "Alice Smith-Jones"));
    // Kodi label tags and info labels
    CHECK(safe_copy_is("[COLOR 00000000]x[/COLOR]", 25, 64, "_COLOR 00000000_x_/COLOR_"));
    CHECK(safe_copy_is("$INFO[System.Time]", 18, 64, "_INFO_System.Time_"));
    // printf formats, quotes and line breaks
    CHECK(safe_copy_is("%s%n\"a\"\n\r\t", 10, 64, "_s_n_a____"));
    // UTF-8: every byte of "ö" becomes '_'
    CHECK(safe_copy_is("J\xc3\xb6rg", 5, 64, "J__rg"));
    // a 0 byte does not end the name
    CHECK(safe_copy_is("ab\0cd", 5, 64, "ab_cd"));
    // only "length" bytes are read
    CHECK(safe_copy_is("abcdef", 3, 64, "abc"));

    // the 0 at the end always fits
    CHECK(safe_copy_is("abcdef", 6, 4, "abc"));
    CHECK(safe_copy_is("abcdef", 6, 1, ""));
    CHECK(safe_copy_is("abc", 0, 8, ""));
    CHECK(copy_safe_text(NULL, 10, (const uint8_t *)"abc", 3) == 0);

    char dst[4] = "xyz";
    CHECK(copy_safe_text(dst, sizeof(dst), NULL, 3) == 0 && dst[0] == '\0');
}

// random bytes must always give only allowed characters and an ending 0
static void test_random_names(void)
{
    unsigned seed = 1;
    uint8_t src[200];
    char dst[64];

    for (int round = 0; round < 100000; round++)
    {
        size_t length = (size_t)(rand_r(&seed) % sizeof(src));
        for (size_t i = 0; i < length; i++)
        {
            src[i] = (uint8_t)rand_r(&seed);
        }

        size_t size = 1 + (size_t)(rand_r(&seed) % sizeof(dst));
        size_t written = copy_safe_text(dst, size, src, length);
        bool ok = (written < size && dst[written] == '\0' && strlen(dst) == written);

        for (size_t i = 0; ok && i < written; i++)
        {
            ok = (strchr(ALLOWED, dst[i]) != NULL || dst[i] == '_');
        }
        if (!ok)
        {
            CHECK(ok);
            break;
        }
    }
}

// the single caller line also gets only a safe copy of the name
static void test_unsafe_name_in_the_connection_line(void)
{
    reset_all();
    char long_name[TOX_MAX_NAME_LENGTH + 1];
    memset(long_name, '[', TOX_MAX_NAME_LENGTH);
    long_name[TOX_MAX_NAME_LENGTH] = '\0';
    fake_set_friend_name(0, "$INFO[x]");
    fake_set_friend_name(1, long_name);

    uint32_t friend_number = 0;
    int64_t bitrate = 0, rtt = 0, fps = 0;
    uint32_t width = 0, height = 0;
    int32_t entries = 0;
    char text[200];
    is_streaming_active = 1;

    t_toxav_call_comm_cb(FAKE_AV, 0, TOXAV_CALL_COMM_INCOMING_FPS, 12, NULL);
    get_latest_telemetry(&friend_number, &bitrate, &width, &height, &rtt, &entries, &fps, text);
    CHECK(strcmp(text, "CON: UDP CALLER: _INFO_x_") == 0);

    // a long name is cut, the line still ends with a 0
    t_toxav_call_comm_cb(FAKE_AV, 1, TOXAV_CALL_COMM_INCOMING_FPS, 12, NULL);
    get_latest_telemetry(&friend_number, &bitrate, &width, &height, &rtt, &entries, &fps, text);
    CHECK(strncmp(text, "CON: UDP CALLER: ____", 21) == 0);
    CHECK(strlen(text) == 99);

    is_streaming_active = 0;
}

// names from toxcore reach the caller list and the OSD only as a safe copy
static void test_unsafe_caller_names(void)
{
    reset_all();
    fake_set_friend_name(0, "[B]J\xc3\xb6rg[/B]");
    fake_set_friend_name(1, "$INFO[x]%s");
    call_from(0);
    call_from(1);

    char names[64];
    CHECK(get_caller_names(names, sizeof(names)) == 2);
    CHECK(strcmp(names, "_B_J__rg_/B_\n_INFO_x__s") == 0);

    uint32_t friend_number = 0;
    int64_t bitrate = 0, rtt = 0, fps = 0;
    uint32_t width = 0, height = 0;
    int32_t entries = 0;
    char text[200];
    is_streaming_active = 1;
    get_latest_telemetry(&friend_number, &bitrate, &width, &height, &rtt, &entries, &fps, text);
    is_streaming_active = 0;
    CHECK(strcmp(text, "CALLERS: _B_J__rg_/B_ _INFO_x__s") == 0);
}

static void test_audio_format(void)
{
    reset_all();
    uint32_t channels = 99, rate = 99;

    call_from(0);
    get_audio_format(&channels, &rate);
    CHECK(channels == 0 && rate == 0);

    call_from(1);
    get_audio_format(&channels, &rate);
    CHECK(channels == 2 && rate == KODITOX_MIX_RATE);
}

// the callbacks must cope with all kinds of input, also from unknown friends
static void test_media_callbacks_with_bad_input(void)
{
    reset_all();
    size_t size = 0;
    uint8_t *frame = make_h264_picture(320, 180, 100, &size);
    int16_t pcm[960 * 2] = {0};

    is_streaming_active = 1;

    // no call yet
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, frame, (uint32_t)size, NULL, 1000);
    t_toxav_receive_audio_frame_pts_cb(FAKE_AV, 0, pcm, 960, 2, 48000, NULL, 1000);

    call_from(0);
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, NULL, 10, NULL, 0);
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, frame, 0, NULL, 0);
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 5, frame, (uint32_t)size, NULL, 0);
    t_toxav_receive_audio_frame_pts_cb(FAKE_AV, 5, pcm, 960, 2, 48000, NULL, 0);
    t_toxav_receive_audio_frame_pts_cb(FAKE_AV, 0, pcm, 960, 3, 48000, NULL, 0);
    t_toxav_receive_audio_frame_pts_cb(FAKE_AV, 0, pcm, 960, 2, 44100, NULL, 0);

    // the SPS parser gets cut off and damaged data
    for (size_t cut = 1; cut < size && cut < 80; cut++)
    {
        t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, frame, (uint32_t)cut, NULL, 1000);
    }
    uint8_t sps_only[] = {0, 0, 1, 0x67, 0x64, 0, 0x1f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, sps_only, sizeof(sps_only), NULL, 1000);
    for (size_t len = 4; len <= sizeof(sps_only); len++)
    {
        parse_and_check_sps(&sps_only[3], len - 3);
    }

    // a real picture sets the size
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, frame, (uint32_t)size, NULL, 1000);
    CHECK(current_video_width == 320);
    CHECK(current_video_height == 180);

    is_streaming_active = 0;
    free(frame);
}

static void test_back_to_one_caller_leaves_the_grid_at_an_sps(void)
{
    reset_all();
    size_t size = 0;
    uint8_t *frame = make_h264_picture(320, 180, 100, &size);
    const uint8_t delta[] = {0, 0, 0, 1, 0x41, 0x9a, 0x00, 0x10};

    is_streaming_active = 1;
    call_from(0);
    call_from(1);
    CHECK(g_grid_active);
    hang_up_from(1);
    CHECK(g_grid_active);

    // a frame without SPS goes to the grid
    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, delta, sizeof(delta), NULL, 1000);
    CHECK(g_grid_active);

    t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, 0, frame, (uint32_t)size, NULL, 1020);
    CHECK(!g_grid_active);

    is_streaming_active = 0;
    free(frame);
}

static void test_stop_hangs_up_all_calls(void)
{
    reset_all();
    for (uint32_t f = 0; f < 3; f++)
    {
        call_from(f);
    }
    global_toxav = FAKE_AV;
    stop_toxav_call();
    global_toxav = NULL;

    for (uint32_t f = 0; f < 3; f++)
    {
        CHECK(fake_cancel_count(f) == 1);
    }
    CHECK(caller_count() == 0);
    CHECK(!g_grid_active);

    // nothing left to stop
    stop_toxav_call();
}

// -------- threads: the callbacks of toxcore run on several threads --------

static atomic_bool g_stress_run;

static void *stress_calls(void *arg)
{
    unsigned seed = (unsigned)(uintptr_t)arg;
    while (g_stress_run)
    {
        uint32_t f = (uint32_t)(rand_r(&seed) % (KODITOX_MAX_CALLERS + 2));
        if (rand_r(&seed) % 2)
        {
            call_from(f);
        }
        else
        {
            hang_up_from(f);
        }
    }
    return NULL;
}

static void *stress_media(void *arg)
{
    unsigned seed = (unsigned)(uintptr_t)arg;
    size_t size = 0;
    uint8_t *frame = make_h264_picture(320, 180, 100, &size);
    int16_t pcm[960 * 2] = {0};

    while (g_stress_run)
    {
        uint32_t f = (uint32_t)(rand_r(&seed) % (KODITOX_MAX_CALLERS + 2));
        t_toxav_receive_video_frame_h264_pts_cb(FAKE_AV, f, frame, (uint32_t)size, NULL, 1000);
        t_toxav_receive_audio_frame_pts_cb(FAKE_AV, f, pcm, 960, 2, 48000, NULL, 1000);
        t_toxav_call_comm_cb(FAKE_AV, f, TOXAV_CALL_COMM_INCOMING_FPS, 12, NULL);
    }
    free(frame);
    return NULL;
}

static void *stress_python(void *arg)
{
    uint32_t friend_number;
    int64_t bitrate, rtt, fps;
    uint32_t width, height, channels, rate;
    int32_t entries;
    char text[200];

    while (g_stress_run)
    {
        get_latest_telemetry(&friend_number, &bitrate, &width, &height, &rtt, &entries, &fps, text);
        get_audio_format(&channels, &rate);
        get_current_caller();
        get_caller_names(text, sizeof(text));
        get_stream_position_ms();
    }
    return NULL;
}

static void *stress_stop(void *arg)
{
    while (g_stress_run)
    {
        usleep(3000);
        stop_toxav_call();
    }
    return NULL;
}

static void test_threads_at_the_same_time(void)
{
    reset_all();
    is_streaming_active = 1;
    g_stress_run = true;
    koditox_stream_start(send_stream_to_kodi);

    // the grid thread of the real library
    g_grid_loop_running = true;
    pthread_t grid, calls1, calls2, media1, media2, python, stop;
    pthread_create(&grid, NULL, grid_worker_loop, NULL);
    pthread_create(&calls1, NULL, stress_calls, (void *)1);
    pthread_create(&calls2, NULL, stress_calls, (void *)2);
    pthread_create(&media1, NULL, stress_media, (void *)3);
    pthread_create(&media2, NULL, stress_media, (void *)4);
    pthread_create(&python, NULL, stress_python, NULL);
    pthread_create(&stop, NULL, stress_stop, NULL);

    sleep(5);

    g_stress_run = false;
    pthread_join(calls1, NULL);
    pthread_join(calls2, NULL);
    pthread_join(media1, NULL);
    pthread_join(media2, NULL);
    pthread_join(python, NULL);
    pthread_join(stop, NULL);
    g_grid_loop_running = false;
    pthread_join(grid, NULL);

    is_streaming_active = 0;
    koditox_stream_stop();
    stop_toxav_call();
    CHECK(caller_count() == 0);
}

int main(void)
{
    av_log_set_level(AV_LOG_QUIET);

    RUN_TEST(test_one_call);
    RUN_TEST(test_all_places_taken_and_one_more_is_rejected);
    RUN_TEST(test_a_free_place_is_used_again);
    RUN_TEST(test_same_friend_calls_twice);
    RUN_TEST(test_failed_answer_frees_the_place);
    RUN_TEST(test_call_state_of_unknown_friend);
    RUN_TEST(test_error_state_ends_the_call);
    RUN_TEST(test_names);
    RUN_TEST(test_caller_names);
    RUN_TEST(test_every_byte_against_the_whitelist);
    RUN_TEST(test_names_are_made_safe);
    RUN_TEST(test_random_names);
    RUN_TEST(test_unsafe_caller_names);
    RUN_TEST(test_unsafe_name_in_the_connection_line);
    RUN_TEST(test_audio_format);
    RUN_TEST(test_media_callbacks_with_bad_input);
    RUN_TEST(test_back_to_one_caller_leaves_the_grid_at_an_sps);
    RUN_TEST(test_stop_hangs_up_all_calls);
    RUN_TEST(test_threads_at_the_same_time);
    return test_summary("test_calls");
}
