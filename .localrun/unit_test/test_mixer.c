/*
 * Unit tests for koditox_mixer.c
 *
 * The buffers are made with malloc() in exactly the needed size, so that
 * AddressSanitizer sees a read or write past the end.
 */

#include "harness.h"
#include "koditox_mixer.h"

#include <stdint.h>
#include <stdlib.h>

#define MS(ms)  ((size_t)(ms) * KODITOX_MIX_RATE / 1000)

static void clear_mixer(void)
{
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        koditox_mixer_remove(slot);
    }
}

// feed "frames" samples that all have the same value
static void feed(int slot, size_t frames, uint8_t channels, uint32_t rate, int16_t value)
{
    int16_t *pcm = malloc(frames * channels * sizeof(int16_t));
    for (size_t i = 0; i < frames * channels; i++)
    {
        pcm[i] = value;
    }
    koditox_mixer_audio(slot, pcm, frames, channels, rate);
    free(pcm);
}

// read "frames" stereo samples, the caller must free() the result
static int16_t *read_frames(size_t frames)
{
    int16_t *out = malloc(frames * 2 * sizeof(int16_t));
    koditox_mixer_read(out, frames);
    return out;
}

// how many frames have exactly this value on both channels
static size_t count_frames(const int16_t *out, size_t frames, int16_t value)
{
    size_t count = 0;
    for (size_t i = 0; i < frames; i++)
    {
        if (out[i * 2] == value && out[i * 2 + 1] == value)
        {
            count++;
        }
    }
    return count;
}

static void test_empty_mixer_is_silent(void)
{
    clear_mixer();
    int16_t *out = read_frames(MS(20));
    CHECK(count_frames(out, MS(20), 0) == MS(20));
    free(out);
}

static void test_waits_until_enough_is_buffered(void)
{
    clear_mixer();
    feed(0, MS(KODITOX_MIX_PREBUFFER_MS) - 1, 2, 48000, 1000);
    int16_t *out = read_frames(MS(20));
    CHECK(count_frames(out, MS(20), 0) == MS(20));
    free(out);

    feed(0, 1, 2, 48000, 1000);
    out = read_frames(MS(20));
    CHECK(count_frames(out, MS(20), 1000) == MS(20));
    free(out);
}

static void test_low_rate_mono_becomes_48khz_stereo(void)
{
    // 100 ms at each Opus rate must give 100 ms of 48 kHz stereo
    const uint32_t rates[] = {8000, 12000, 16000, 24000, 48000};

    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
    {
        clear_mixer();
        feed(1, rates[r] / 10, 1, rates[r], 700);
        int16_t *out = read_frames(MS(120));
        CHECK(count_frames(out, MS(120), 700) == MS(100));
        CHECK(count_frames(out, MS(120), 0) == MS(20));
        free(out);
    }
}

static void test_callers_are_added_up(void)
{
    clear_mixer();
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        feed(slot, MS(100), 2, 48000, 100);
    }
    int16_t *out = read_frames(MS(100));
    CHECK(count_frames(out, MS(100), 100 * KODITOX_MAX_CALLERS) == MS(100));
    free(out);
}

static void test_loud_sound_is_clipped(void)
{
    const int16_t values[] = {INT16_MAX, INT16_MIN};

    for (int v = 0; v < 2; v++)
    {
        clear_mixer();
        feed(0, MS(100), 2, 48000, values[v]);
        feed(1, MS(100), 2, 48000, values[v]);
        int16_t *out = read_frames(MS(100));
        CHECK(count_frames(out, MS(100), values[v]) == MS(100));
        free(out);
    }
}

static void test_too_much_sound_is_dropped(void)
{
    clear_mixer();
    // more than the ring buffer can hold, several times
    for (int i = 0; i < 100; i++)
    {
        feed(2, MS(100), 2, 48000, 5);
    }
    int16_t *out = read_frames(MS(1000));
    CHECK(count_frames(out, MS(1000), 5) <= MS(KODITOX_MIX_MAX_MS));
    free(out);

    // one huge block
    clear_mixer();
    feed(2, MS(3000), 2, 48000, 5);
    out = read_frames(MS(1000));
    CHECK(count_frames(out, MS(1000), 5) <= MS(KODITOX_MIX_MAX_MS));
    free(out);
}

static void test_removed_caller_is_silent(void)
{
    clear_mixer();
    feed(3, MS(200), 2, 48000, 900);
    koditox_mixer_remove(3);
    int16_t *out = read_frames(MS(20));
    CHECK(count_frames(out, MS(20), 0) == MS(20));
    free(out);
}

static void test_bad_input_is_ignored(void)
{
    clear_mixer();
    int16_t pcm[8] = {0};

    koditox_mixer_audio(-1, pcm, 4, 2, 48000);
    koditox_mixer_audio(KODITOX_MAX_CALLERS, pcm, 4, 2, 48000);
    koditox_mixer_audio(0, NULL, 4, 2, 48000);
    koditox_mixer_audio(0, pcm, 0, 2, 48000);
    koditox_mixer_remove(-1);
    koditox_mixer_remove(KODITOX_MAX_CALLERS);

    // formats that must not be used at all
    feed(0, MS(200), 3, 48000, 1);
    feed(0, MS(200), 2, 44100, 1);
    feed(0, MS(200), 2, 96000, 1);
    koditox_mixer_audio(0, pcm, 4, 0, 48000);
    koditox_mixer_audio(0, pcm, 4, 2, 0);

    int16_t *out = read_frames(MS(20));
    CHECK(count_frames(out, MS(20), 0) == MS(20));
    free(out);
}

int main(void)
{
    RUN_TEST(test_empty_mixer_is_silent);
    RUN_TEST(test_waits_until_enough_is_buffered);
    RUN_TEST(test_low_rate_mono_becomes_48khz_stereo);
    RUN_TEST(test_callers_are_added_up);
    RUN_TEST(test_loud_sound_is_clipped);
    RUN_TEST(test_too_much_sound_is_dropped);
    RUN_TEST(test_removed_caller_is_silent);
    RUN_TEST(test_bad_input_is_ignored);
    return test_summary("test_mixer");
}
