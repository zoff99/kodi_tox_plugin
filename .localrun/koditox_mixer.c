/*
 * Audio mixer for several callers, see koditox_mixer.h
 */

#include "koditox_mixer.h"

#include <pthread.h>
#include <stdbool.h>
#include <string.h>

// room for one second of stereo sound
#define RING_FRAMES  KODITOX_MIX_RATE

#define MS_TO_FRAMES(ms)  ((size_t)(ms) * KODITOX_MIX_RATE / 1000)

typedef struct
{
    int16_t data[RING_FRAMES * 2];
    size_t read_pos; // oldest frame
    size_t fill;     // number of frames waiting
    bool playing;    // false while the buffer is filling up
} MixInput;

// ------------- state, protected by g_lock -------------

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static MixInput g_inputs[KODITOX_MAX_CALLERS];


// throw away the oldest frames. g_lock must be held
static void drop_oldest(MixInput *input, size_t frames)
{
    input->read_pos = (input->read_pos + frames) % RING_FRAMES;
    input->fill -= frames;
}

void koditox_mixer_audio(int slot, const int16_t *pcm, size_t sample_count,
                         uint8_t channels, uint32_t sampling_rate)
{
    if (slot < 0 || slot >= KODITOX_MAX_CALLERS || pcm == NULL)
    {
        return;
    }

    if ((channels != 1 && channels != 2)
            || sampling_rate == 0 || (KODITOX_MIX_RATE % sampling_rate) != 0)
    {
        return;
    }

    // Opus rates (8000, 12000, 16000, 24000, 48000) all divide 48000,
    // so we get to 48000 Hz by repeating each sample
    size_t repeat = KODITOX_MIX_RATE / sampling_rate;

    pthread_mutex_lock(&g_lock);
    MixInput *input = &g_inputs[slot];

    for (size_t i = 0; i < sample_count; i++)
    {
        int16_t left = pcm[i * channels];
        int16_t right = (channels == 2) ? pcm[i * channels + 1] : left;

        for (size_t r = 0; r < repeat; r++)
        {
            if (input->fill == RING_FRAMES)
            {
                drop_oldest(input, 1);
            }

            size_t pos = (input->read_pos + input->fill) % RING_FRAMES;
            input->data[pos * 2] = left;
            input->data[pos * 2 + 1] = right;
            input->fill++;
        }
    }

    // the clocks of the caller and ours are never exactly the same
    if (input->fill > MS_TO_FRAMES(KODITOX_MIX_MAX_MS))
    {
        drop_oldest(input, input->fill - MS_TO_FRAMES(KODITOX_MIX_PREBUFFER_MS));
    }
    pthread_mutex_unlock(&g_lock);
}

void koditox_mixer_remove(int slot)
{
    if (slot < 0 || slot >= KODITOX_MAX_CALLERS)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    g_inputs[slot].read_pos = 0;
    g_inputs[slot].fill = 0;
    g_inputs[slot].playing = false;
    pthread_mutex_unlock(&g_lock);
}

// keep a sum of samples inside the range of 16 bit
static int16_t clip(int32_t value)
{
    if (value > INT16_MAX)
    {
        return INT16_MAX;
    }
    if (value < INT16_MIN)
    {
        return INT16_MIN;
    }
    return (int16_t)value;
}

void koditox_mixer_read(int16_t *out, size_t frames)
{
    pthread_mutex_lock(&g_lock);
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        MixInput *input = &g_inputs[slot];
        if (!input->playing && input->fill >= MS_TO_FRAMES(KODITOX_MIX_PREBUFFER_MS))
        {
            input->playing = true;
        }
    }

    for (size_t i = 0; i < frames; i++)
    {
        int32_t left = 0;
        int32_t right = 0;

        for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
        {
            MixInput *input = &g_inputs[slot];
            if (!input->playing)
            {
                continue;
            }

            if (input->fill == 0)
            {
                // ran empty, collect some sound again before going on
                input->playing = false;
                continue;
            }

            left += input->data[input->read_pos * 2];
            right += input->data[input->read_pos * 2 + 1];
            drop_oldest(input, 1);
        }

        out[i * 2] = clip(left);
        out[i * 2 + 1] = clip(right);
    }
    pthread_mutex_unlock(&g_lock);
}
