#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <tox/tox.h>
#ifdef TOX_HAVE_TOXUTIL
    #include <tox/toxutil.h>
#endif
#include <tox/toxav.h>

#include "koditox_stream.h"
#include "koditox_grid.h"
#include "koditox_recode.h"
#include "koditox_mixer.h"

#include <libavutil/time.h>

#include <sodium.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

// Cross-platform threading and sleeping
#if defined(_WIN32) || defined(_WIN64)
    #define EXPORT __declspec(dllexport)
    #include <windows.h>
    #define THREAD_RETURN DWORD WINAPI
    typedef HANDLE thread_t;
#else
    #define EXPORT __attribute__((visibility("default")))
    #include <pthread.h>
    #include <unistd.h>
    #define THREAD_RETURN void*
    typedef pthread_t thread_t;
#endif

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #define SOCKET_TYPE SOCKET
    #define CLOSE_SOCKET(s) closesocket(s)
#else
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <unistd.h>
    #define SOCKET_TYPE int
    #define INVALID_SOCKET -1
    #define CLOSE_SOCKET(s) close(s)
#endif


#ifdef __cplusplus
extern "C" {
#endif

#define MAX_PATH_LEN 2048
#define DEFAULT_GLOBAL_VID_BITRATE_NORMAL_QUALITY 600
#define DEFAULT_GLOBAL_AUD_BITRATE 32
// Kodi reads the MPEG-TS stream from this UDP port on localhost
#define KODI_STREAM_PORT 28890

static SOCKET_TYPE udp_socket = INVALID_SOCKET;
static struct sockaddr_in kodi_addr;


static char g_profile_dir[MAX_PATH_LEN] = {0};
static Tox *global_tox = NULL;
static ToxAV *global_toxav = NULL;
// the Tox ID as it was when Tox started. init() gives this buffer to Python, so
// it must not be changed while Tox runs. Use get_tox_id() for the current one
static char g_tox_id_hexstr[TOX_ADDRESS_SIZE * 2 + 1] = {0};
// the current Tox ID. written by the tox thread and read by Python, only use it
// while holding g_tox_id_lock
static char g_current_tox_id[TOX_ADDRESS_SIZE * 2 + 1] = {0};
static pthread_mutex_t g_tox_id_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *tox_name = "KodiTox";

volatile int is_streaming_active = 0;
// the next 8 values are written by the toxav thread and read by Python and
// other threads, so they are atomic
static _Atomic uint32_t current_video_width = 0;
static _Atomic uint32_t current_video_height = 0;
static _Atomic int current_width = 0;
static _Atomic int current_height = 0;

// format of the incoming audio (for the OSD), 0 while unknown
static _Atomic uint32_t current_audio_channels = 0;
static _Atomic uint32_t current_audio_rate = 0;

// the video codec a caller sends, for the OSD
#define CODEC_UNKNOWN  0
#define CODEC_H264     1
#define CODEC_VP8      2
#define CODEC_H265     3

// one entry for every running call, the place in the list is the "slot"
typedef struct
{
    bool used;
    uint32_t friend_number;
    char name[32];
    int codec;
    // the caller changed to H264, its next key frame is not here yet
    bool wait_for_key_frame;
} Caller;

static Caller g_callers[KODITOX_MAX_CALLERS];
pthread_mutex_t caller_lock = PTHREAD_MUTEX_INITIALIZER;

// true while the callers are shown together in one grid picture. with only one
// caller his H264 goes to Kodi unchanged, which is better and needs no CPU
static atomic_bool g_grid_active = false;
// held while a grid picture is written, or the grid is switched off
static pthread_mutex_t g_grid_lock = PTHREAD_MUTEX_INITIALIZER;

// Python registers this function to learn when the remote side ends a call.
// It is called from the toxav thread.
typedef void (*koditox_call_ended_cb)(uint32_t friend_number);
static koditox_call_ended_cb g_call_ended_cb = NULL;

EXPORT void set_call_ended_callback(koditox_call_ended_cb callback)
{
    g_call_ended_cb = callback;
}

static void notify_call_ended(uint32_t friend_number)
{
    koditox_call_ended_cb callback = g_call_ended_cb;

    if (callback != NULL)
    {
        callback(friend_number);
    }
}

// Thread tracking variables
static volatile bool g_loop_running = false;
static volatile bool gav_loop_running = false;
static volatile bool gava_loop_running = false;
static thread_t g_worker_thread;
static thread_t gav_worker_thread;
static thread_t gava_worker_thread;
static atomic_bool g_grid_loop_running = false;
static thread_t g_grid_worker_thread;

// Struct to represent a standard bootstrap node and TCP relay
typedef struct NetworkNode {
    const char *address;
    uint16_t port;
    const char *key_hex;
} NetworkNode;

// Stable nodes from the official Tox network functioning as both UDP Bootstrap and TCP Relays
static const NetworkNode bootstrap_nodes[] = {
    {"3.0.24.15",                         33445, "E20ABCF38CDBFFD7D04B29C956B33F7B27A3BB7AF0618101617B036E4AEA402D"},
    {"43.198.227.166",                    33445, "AD13AB0D434BCE6C83FE2649237183964AE3341D0AFB3BE1694B18505E4E135E"},
    {"43.198.227.166",                    3389,  "AD13AB0D434BCE6C83FE2649237183964AE3341D0AFB3BE1694B18505E4E135E"},
    {"91.146.66.26",                      33445, "B5E7DAC610DBDE55F359C7F8690B294C8E4FCEC4385DE9525DBFA5523EAD9D53"},
    {"144.217.167.73",                    33445, "7E5668E0EE09E19F320AD47902419331FFEE147BB3606769CFBE921A2A2FD34C"},
    {"172.104.215.182",                     443, "DA2BD927E01CD05EBCC2574EBE5BEBB10FF59AE0B2105A7D1E2B40E49BB20239"},
    {"188.214.122.30",                    33445, "2A9F7A620581D5D1B09B004624559211C5ED3D1D712E8066ACDB0896A7335705"},
    {"205.185.115.131",                      53, "3091C6BEB2A993F1C6300C16549FABA67098FF3D62C6D253828B531470B53D68"},
    {"205.185.115.131",                   33445, "3091C6BEB2A993F1C6300C16549FABA67098FF3D62C6D253828B531470B53D68"},
    {"tox1.mf-net.eu",                    33445, "B3E5FA80DC8EBD1149AD2AB35ED8B85BD546DEDE261CA593234C619249419506"},
    {"tox.initramfs.io",                  33445, "3F0A45A268367C1BEA652F258C85F4A66DA76BCAA667A49E770BCC4917AB6A25"},
    {"tox.hidemybits.com",                33445, "5D57B95EE4A7F37BA031DAD0CBD9510A9C96FFE09C1CE24A9C33746F39817D6E"},
    {"tox.hidemybits.com",                443,   "5D57B95EE4A7F37BA031DAD0CBD9510A9C96FFE09C1CE24A9C33746F39817D6E"},
    {"2400:8902::f03c:93ff:fe69:bf77",    33445, "F76A11284547163889DDC89A7738CF271797BF5E5E220643E97AD3C7E7903D55"},
    {"2600:3c04::f03c:92ff:fe30:5df",     33445, "D46E97CF995DC1820B92B7D899E152A217D36ABE22730FEA4B6BF1BFC06C617C"},
};


// Forward declarations
Tox *create_tox(const char* p_dir, bool *savedata_damaged);
void update_savedata_file(const Tox *tox);
EXPORT const char* init(const char* profile_dir);





void write_log(const char *format, ...) {
    // Cross-platform safe path for file generation
    const char *log_path = "/tmp/koditox.log";
#if defined(_WIN32) || defined(_WIN64)
    log_path = "C:\\Windows\\Temp\\koditox.log";
#endif

    FILE *f = fopen(log_path, "a");
    if (f) {
        // 1. Generate and write the timestamp anchor prefix
        time_t now = time(NULL);
#if defined(_WIN32) || defined(_WIN64)
        struct tm *t = localtime(&now);
#else
        // localtime() shares one buffer between all threads
        struct tm tm_buffer;
        struct tm *t = localtime_r(&now, &tm_buffer);
#endif
        char time_str[32];
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", t);
        fprintf(f, "[%s] ", time_str);

        // 2. Initialize variable arguments and print payload
        va_list args;
        va_start(args, format);
        vfprintf(f, format, args);
        va_end(args);

        // 3. Append trailing newline and flush buffers cleanly
        fprintf(f, "\n");
        fflush(f);
        fclose(f);
    }
}


EXPORT const char* get_stream_url() {
    return "/tmp/koditox_video.fifo";
}

// Internal utility function to convert a Hex String into a Raw Byte Array
static void hex_to_bin(const char *hex, uint8_t *bin) {
    for (size_t i = 0; i < TOX_PUBLIC_KEY_SIZE; i++) {
        unsigned int byte;
        sscanf(&hex[i * 2], "%2x", &byte);
        bin[i] = (uint8_t)byte;
    }
}

// Cross-platform sleep helper
static void sleep_ms(int milliseconds) {
#if defined(_WIN32) || defined(_WIN64)
    Sleep(milliseconds);
#else
    usleep(milliseconds * 1000);
#endif
}


// Background thread loop function
static THREAD_RETURN tox_worker_loop(void *arg) {
#if defined(__linux__) || defined(__ANDROID__)
    pthread_setname_np(pthread_self(), "tox_it");
#elif defined(__APPLE__)
    pthread_setname_np("tox_it");
#endif

    write_log("tox thread starting ...");
    while (g_loop_running) {
        if (global_tox != NULL) {
            tox_iterate(global_tox, NULL);
        }
        sleep_ms(4);
    }
    write_log("tox thread finished");
    return 0;
}


// Background thread loop function
static THREAD_RETURN toxav_worker_loop(void *arg) {
#if defined(__linux__) || defined(__ANDROID__)
    pthread_setname_np(pthread_self(), "toxav_it");
#elif defined(__APPLE__)
    pthread_setname_np("toxav_it");
#endif

    write_log("toxav thread starting ...");
    while (gav_loop_running) {
        if (global_toxav != NULL) {
            toxav_iterate(global_toxav);
        }
        sleep_ms(4);
    }
    write_log("toxav thread finished");
    return 0;
}

// Background thread loop function
static THREAD_RETURN toxava_worker_loop(void *arg) {
#if defined(__linux__) || defined(__ANDROID__)
    pthread_setname_np(pthread_self(), "toxava_it");
#elif defined(__APPLE__)
    pthread_setname_np("toxava_it");
#endif

    write_log("toxava thread starting ...");
    while (gava_loop_running) {
        if (global_toxav != NULL) {
            toxav_audio_iterate(global_toxav);
        }
        sleep_ms(10);
    }
    write_log("toxava thread finished");
    return 0;
}


// caller_lock must be held. returns -1 if this friend has no call
static int find_slot_locked(uint32_t friend_number)
{
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        if (g_callers[slot].used && g_callers[slot].friend_number == friend_number)
        {
            return slot;
        }
    }
    return -1;
}

static int find_slot(uint32_t friend_number)
{
    pthread_mutex_lock(&caller_lock);
    int slot = find_slot_locked(friend_number);
    pthread_mutex_unlock(&caller_lock);
    return slot;
}

static int caller_count(void)
{
    int count = 0;

    pthread_mutex_lock(&caller_lock);
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        if (g_callers[slot].used)
        {
            count++;
        }
    }
    pthread_mutex_unlock(&caller_lock);
    return count;
}

// returns the friend of one call, or -1 if there is none
EXPORT int64_t get_current_caller(void)
{
    int64_t current = -1;

    pthread_mutex_lock(&caller_lock);
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        if (g_callers[slot].used)
        {
            current = (int64_t)g_callers[slot].friend_number;
            break;
        }
    }
    pthread_mutex_unlock(&caller_lock);
    return current;
}

// returns the slot of the new call, or -1 if all slots are taken
// 1 = this byte may be shown on the OSD, 0 = it is replaced by '_'.
// Text from other Tox users (their names) only ever reaches the OSD through
// copy_safe_text(), so the OSD gets nothing but these plain ASCII characters:
//   letters, digits, space and  ! # & ' ( ) * + , - . / : ; = ? @ _
// Left out on purpose:
//   - control characters (0x00 - 0x1F) and DEL (0x7F)
//   - every byte above 0x7F, so also all UTF-8 characters
//   - [ and ] (Kodi label tags like [COLOR] and [B]) and $ (Kodi $INFO[...])
//   - % (printf formats), " ` \ < > { } | ~ ^
static const uint8_t g_safe_text_chars[256] =
{
    // 0x00 - 0x0F: control characters
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x10 - 0x1F: control characters
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x20 - 0x2F: space !  "  #  $  %  &  '  (  )  *  +  ,  -  .  /
    1, 1, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    // 0x30 - 0x3F: 0  1  2  3  4  5  6  7  8  9  :  ;  <  =  >  ?
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1,
    // 0x40 - 0x4F: @  A  B  C  D  E  F  G  H  I  J  K  L  M  N  O
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    // 0x50 - 0x5F: P  Q  R  S  T  U  V  W  X  Y  Z  [  \  ]  ^  _
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1,
    // 0x60 - 0x6F: `  a  b  c  d  e  f  g  h  i  j  k  l  m  n  o
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    // 0x70 - 0x7F: p  q  r  s  t  u  v  w  x  y  z  {  |  }  ~  DEL
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    // 0x80 - 0xFF: not listed here, so they are all 0
};

// copies "length" bytes of "src" into "dst" and replaces every byte that is
// not allowed in g_safe_text_chars by '_'. A 0 byte in "src" is replaced too,
// it does not end the text. At most "size" - 1 bytes are copied, "dst" always
// ends with a 0 when "size" is not 0. Returns the bytes written without the 0
static size_t copy_safe_text(char *dst, size_t size, const uint8_t *src, size_t length)
{
    size_t used = 0;

    if (dst == NULL || size == 0)
    {
        return 0;
    }

    if (src != NULL)
    {
        while (used < length && used + 1 < size)
        {
            uint8_t byte = src[used];
            dst[used] = (g_safe_text_chars[byte] == 1) ? (char)byte : '_';
            used++;
        }
    }

    dst[used] = '\0';
    return used;
}

static int add_caller(uint32_t friend_number, const char *name)
{
    pthread_mutex_lock(&caller_lock);
    int slot = find_slot_locked(friend_number);

    for (int i = 0; i < KODITOX_MAX_CALLERS && slot < 0; i++)
    {
        if (!g_callers[i].used)
        {
            slot = i;
        }
    }

    if (slot >= 0)
    {
        g_callers[slot].used = true;
        g_callers[slot].friend_number = friend_number;
        g_callers[slot].codec = CODEC_UNKNOWN;
        g_callers[slot].wait_for_key_frame = false;
        // a name that is too long is cut off, the OSD has only little room
        copy_safe_text(g_callers[slot].name, sizeof(g_callers[slot].name), (const uint8_t *)name, strlen(name));
    }
    pthread_mutex_unlock(&caller_lock);

    if (slot >= 0)
    {
        // the slot may still hold picture and sound of an earlier caller
        koditox_grid_remove(slot);
        koditox_mixer_remove(slot);
    }
    return slot;
}

static void leave_grid(void)
{
    pthread_mutex_lock(&g_grid_lock);
    g_grid_active = false;
    koditox_grid_close();
    pthread_mutex_unlock(&g_grid_lock);
    // a VP8 or H265 caller who is alone again must start with a key frame
    koditox_recode_close();
}

// remembers the codec of this caller, for the OSD. returns true if the caller
// used another codec before, a caller can change it during the call
static bool set_caller_codec(int slot, int codec)
{
    pthread_mutex_lock(&caller_lock);
    int old_codec = g_callers[slot].codec;
    g_callers[slot].codec = codec;
    pthread_mutex_unlock(&caller_lock);

    return old_codec != CODEC_UNKNOWN && old_codec != codec;
}

// H264 frames after a change from H265 or VP8 can only be used from the next
// key frame on, the ones before it need pictures that we never got.
// returns true if this frame must be skipped
static bool skip_until_key_frame(int slot, bool codec_changed, bool is_key_frame)
{
    pthread_mutex_lock(&caller_lock);
    if (codec_changed)
    {
        g_callers[slot].wait_for_key_frame = true;
    }
    if (is_key_frame)
    {
        g_callers[slot].wait_for_key_frame = false;
    }
    bool skip = g_callers[slot].wait_for_key_frame;
    pthread_mutex_unlock(&caller_lock);

    return skip;
}

// " (H264)", " (H265)", " (VP8)" or "" for the OSD
static const char *codec_label(int codec)
{
    if (codec == CODEC_H264)
    {
        return " (H264)";
    }
    if (codec == CODEC_VP8)
    {
        return " (VP8)";
    }
    if (codec == CODEC_H265)
    {
        return " (H265)";
    }
    return "";
}

static int caller_codec(uint32_t friend_number)
{
    int codec = CODEC_UNKNOWN;

    pthread_mutex_lock(&caller_lock);
    int slot = find_slot_locked(friend_number);
    if (slot >= 0)
    {
        codec = g_callers[slot].codec;
    }
    pthread_mutex_unlock(&caller_lock);
    return codec;
}

// returns how many calls are left, or -1 if this friend had no call
static int remove_caller(uint32_t friend_number)
{
    pthread_mutex_lock(&caller_lock);
    int slot = find_slot_locked(friend_number);
    if (slot >= 0)
    {
        g_callers[slot].used = false;
    }
    pthread_mutex_unlock(&caller_lock);

    if (slot < 0)
    {
        return -1;
    }

    koditox_grid_remove(slot);
    koditox_mixer_remove(slot);

    int left = caller_count();
    if (left == 0)
    {
        leave_grid();
    }
    // with one caller left, the grid stays until his next key frame arrives
    return left;
}

// writes the grid picture and the mixed sound into the stream
static THREAD_RETURN grid_worker_loop(void *arg)
{
#if defined(__linux__) || defined(__ANDROID__)
    pthread_setname_np(pthread_self(), "grid_it");
#elif defined(__APPLE__)
    pthread_setname_np("grid_it");
#endif

    // 20 ms of sound per step
    const size_t audio_frames = KODITOX_MIX_RATE / 50;
    static int16_t pcm[KODITOX_MIX_RATE / 50 * 2];
    int64_t next_audio_us = 0;
    int64_t next_video_us = 0;
    bool was_active = false;

    write_log("grid thread starting ...");
    while (g_grid_loop_running)
    {
        pthread_mutex_lock(&g_grid_lock);
        if (g_grid_active && is_streaming_active)
        {
            int64_t now_us = av_gettime_relative();

            // start the clocks, also after a long stall
            if (!was_active || now_us - next_audio_us > 500000)
            {
                next_audio_us = now_us;
                next_video_us = now_us;
            }
            was_active = true;

            while (now_us >= next_audio_us)
            {
                koditox_mixer_read(pcm, audio_frames);
                // the sound waited in the mixer, so it is older than "now"
                koditox_stream_audio(pcm, audio_frames, 2, KODITOX_MIX_RATE,
                                     (uint64_t)(next_audio_us / 1000 - KODITOX_MIX_PREBUFFER_MS));
                next_audio_us += 20000;
            }

            if (now_us >= next_video_us)
            {
                bool shown[KODITOX_MAX_CALLERS];

                pthread_mutex_lock(&caller_lock);
                for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
                {
                    shown[slot] = g_callers[slot].used;
                }
                pthread_mutex_unlock(&caller_lock);

                const uint8_t *h264 = NULL;
                size_t size = koditox_grid_render(shown, &h264);
                if (size > 0)
                {
                    koditox_stream_video(h264, size, (uint64_t)(now_us / 1000));
                }
                next_video_us += 1000000 / KODITOX_GRID_FPS;
            }
        }
        else
        {
            was_active = false;
        }
        pthread_mutex_unlock(&g_grid_lock);

        sleep_ms(5);
    }
    write_log("grid thread finished");
    return 0;
}

// used by addon.py to see how far Kodi is behind the stream
EXPORT int64_t get_stream_position_ms(void)
{
    return koditox_stream_position_ms();
}

// used by addon.py when Kodi is too far behind
EXPORT void skip_stream(int milliseconds)
{
    koditox_stream_skip(milliseconds);
}

// used by addon.py to show the format of the incoming audio on the OSD
EXPORT void get_audio_format(uint32_t *channels, uint32_t *sampling_rate)
{
    if (g_grid_active)
    {
        // the mixed sound of all callers
        *channels = 2;
        *sampling_rate = KODITOX_MIX_RATE;
        return;
    }

    *channels = current_audio_channels;
    *sampling_rate = current_audio_rate;
}

// ends all calls
// writes the names of all callers into "out", one name per line, for the OSD.
// "size" is the size of "out" in bytes, the text is always ended with a 0 and
// cut off if it does not fit. returns the number of callers
EXPORT int get_caller_names(char *out, uint32_t size)
{
    int count = 0;
    size_t used = 0;

    if (out != NULL && size > 0)
    {
        out[0] = '\0';
    }

    pthread_mutex_lock(&caller_lock);
    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        if (!g_callers[slot].used)
        {
            continue;
        }
        count++;

        if (out == NULL || size == 0)
        {
            continue;
        }

        // a line break between the names, and room for the 0 at the end
        if (count > 1 && used + 1 < size)
        {
            out[used] = '\n';
            used++;
        }
        // "used" is always below "size" here
        const char *name = g_callers[slot].name;
        used += copy_safe_text(out + used, size - used, (const uint8_t *)name, strlen(name));

        // the codec behind the name, our own text, only if it fits whole
        const char *label = codec_label(g_callers[slot].codec);
        size_t label_length = strlen(label);
        if (used + label_length < size)
        {
            memcpy(out + used, label, label_length + 1);
            used += label_length;
        }
    }
    pthread_mutex_unlock(&caller_lock);

    return count;
}

EXPORT void stop_toxav_call()
{
    write_log("stop_toxav_call: stopping an active toxav call ...");

    if (caller_count() == 0)
    {
        write_log("stop_toxav_call: there is no active call");
        return;
    }

    for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
    {
        pthread_mutex_lock(&caller_lock);
        bool used = g_callers[slot].used;
        uint32_t friend_number = g_callers[slot].friend_number;
        pthread_mutex_unlock(&caller_lock);

        if (!used)
        {
            continue;
        }

        if (global_toxav != NULL)
        {
            write_log("stop_toxav_call: hang up call with friend %d", (int)friend_number);

            TOXAV_ERR_CALL_CONTROL error = TOXAV_ERR_CALL_CONTROL_OK;
            toxav_call_control(global_toxav, friend_number, TOXAV_CALL_CONTROL_CANCEL, &error);
            if (error != TOXAV_ERR_CALL_CONTROL_OK)
            {
                write_log("stop_toxav_call: call control failed with error %d", (int)error);
            }
        }
        else
        {
            write_log("stop_toxav_call: toxav is gone, only clearing the call state");
        }

        // forget the call even if cancelling failed, so it can not block new calls
        remove_caller(friend_number);
    }
}

// a savedata file is much smaller than this, anything larger is broken
#define MAX_SAVEDATA_SIZE  (64 * 1024 * 1024)

// reads the whole file. returns the data, which the caller must free(), or NULL
// if the file is empty, too large or can not be read
static uint8_t *read_savedata(FILE *f, size_t *size)
{
    if (fseek(f, 0, SEEK_END) != 0)
    {
        return NULL;
    }
    long file_size = ftell(f);
    if (file_size <= 0 || file_size > MAX_SAVEDATA_SIZE || fseek(f, 0, SEEK_SET) != 0)
    {
        return NULL;
    }

    uint8_t *data = calloc(1, (size_t)file_size);
    if (data == NULL)
    {
        return NULL;
    }
    if (fread(data, (size_t)file_size, 1, f) != 1)
    {
        free(data);
        return NULL;
    }

    *size = (size_t)file_size;
    return data;
}

// loads Tox from the savedata file, or makes a new one if there is no file.
// returns NULL if that fails. *savedata_damaged tells if the file is the reason,
// the file is never changed here
Tox *create_tox(const char* p_dir, bool *savedata_damaged)
{
    Tox *tox = NULL;
    *savedata_damaged = false;
    struct Tox_Options options;
    tox_options_default(&options);
    
    options.udp_enabled = true;
    options.ipv6_enabled = true;
    options.local_discovery_enabled = true;
    options.hole_punching_enabled = true;
    options.tcp_port = 0; 
    options.proxy_type = TOX_PROXY_TYPE_NONE;

    char savedata_filename[MAX_PATH_LEN];
    int path_length = snprintf(savedata_filename, sizeof(savedata_filename), "%ssavedata.tox", g_profile_dir);
    if (path_length < 0 || (size_t)path_length >= sizeof(savedata_filename))
    {
        write_log("create_tox: the profile path is too long");
        return NULL;
    }

    uint8_t *savedata = NULL;
    FILE *f = fopen(savedata_filename, "rb");
    if (f == NULL)
    {
        // only a missing file means that this is the very first start. with any
        // other error a new Tox would overwrite the old savedata
        if (errno != ENOENT)
        {
            write_log("create_tox: could not open the savedata file, error %d", errno);
            *savedata_damaged = true;
            return NULL;
        }
    }
    else
    {
        size_t size = 0;
        savedata = read_savedata(f, &size);
        fclose(f);
        if (savedata == NULL)
        {
            write_log("create_tox: the savedata file is empty or can not be read");
            *savedata_damaged = true;
            return NULL;
        }
        options.savedata_type = TOX_SAVEDATA_TYPE_TOX_SAVE;
        options.savedata_data = savedata;
        options.savedata_length = size;
    }

    TOX_ERR_NEW error = TOX_ERR_NEW_OK;
#ifdef TOX_HAVE_TOXUTIL
    tox = tox_utils_new(&options, &error);
#else
    tox = tox_new(&options, &error);
#endif
    free(savedata);

    if (tox == NULL)
    {
        write_log("create_tox: could not create Tox, error %d", (int)error);
        *savedata_damaged = (error == TOX_ERR_NEW_LOAD_BAD_FORMAT || error == TOX_ERR_NEW_LOAD_ENCRYPTED);
    }
    return tox;
}

void update_savedata_file(const Tox *tox)
{
    if (!tox) return;
    size_t size = tox_get_savedata_size(tox);
    if (size == 0)
    {
        write_log("update_savedata_file: nothing to save");
        return;
    }
    char *savedata = calloc(1, size);
    if (savedata == NULL)
    {
        write_log("update_savedata_file: out of memory");
        return;
    }
    tox_get_savedata(tox, (uint8_t *)savedata);

    char savedata_filename[MAX_PATH_LEN];
    char savedata_tmp_filename[MAX_PATH_LEN];
    int path_length = snprintf(savedata_filename, sizeof(savedata_filename), "%ssavedata.tox", g_profile_dir);
    int tmp_length = snprintf(savedata_tmp_filename, sizeof(savedata_tmp_filename), "%ssavedata.tox.tmp", g_profile_dir);
    if (path_length < 0 || (size_t)path_length >= sizeof(savedata_filename)
            || tmp_length < 0 || (size_t)tmp_length >= sizeof(savedata_tmp_filename))
    {
        write_log("update_savedata_file: the profile path is too long");
        free(savedata);
        return;
    }

    FILE *f = fopen(savedata_tmp_filename, "wb");
    if (f == NULL)
    {
        write_log("update_savedata_file: could not open the temporary file");
        free(savedata);
        return;
    }

    // a full disk can show up in fwrite() or only in fclose(), check both
    bool written = (fwrite(savedata, size, 1, f) == 1);
    if (fclose(f) != 0)
    {
        written = false;
    }
    free(savedata);

    // only a complete file may replace the last good one
    if (!written)
    {
        write_log("update_savedata_file: could not write, keeping the old file");
        remove(savedata_tmp_filename);
        return;
    }

    if (rename(savedata_tmp_filename, savedata_filename) != 0)
    {
        write_log("update_savedata_file: could not replace the old file");
    }
}

// takes the Tox ID from toxcore and keeps a copy for get_tox_id().
// call this only from the tox thread, or while the tox thread is not running
static void update_tox_id(const Tox *tox)
{
    uint8_t tox_id_bin[TOX_ADDRESS_SIZE];
    char tox_id_hex[TOX_ADDRESS_SIZE * 2 + 1] = {0};

    tox_self_get_address(tox, tox_id_bin);
    for (size_t i = 0; i < TOX_ADDRESS_SIZE; i++)
    {
        snprintf(&tox_id_hex[i * 2], 3, "%02X", tox_id_bin[i]);
    }

    pthread_mutex_lock(&g_tox_id_lock);
    memcpy(g_current_tox_id, tox_id_hex, sizeof(g_current_tox_id));
    pthread_mutex_unlock(&g_tox_id_lock);

    write_log("ToxID: %s", tox_id_hex);
}

// writes the current Tox ID (76 hex digits) into "out". "size" is the size of
// "out" in bytes, it must be at least 77. returns the length of the text, or 0
// if there is no Tox ID or if it does not fit. can be called from any thread
EXPORT int get_tox_id(char *out, uint32_t size)
{
    if (out == NULL || size == 0)
    {
        return 0;
    }
    out[0] = '\0';

    if (size < sizeof(g_current_tox_id))
    {
        return 0;
    }

    pthread_mutex_lock(&g_tox_id_lock);
    memcpy(out, g_current_tox_id, sizeof(g_current_tox_id));
    pthread_mutex_unlock(&g_tox_id_lock);

    return (int)strlen(out);
}

// gives us a new random nospam value, this changes the last part of the Tox ID.
// friends stay friends, but nobody can send a friend request with the old ID.
// call this only from the tox thread
static void change_nospam(Tox *tox)
{
    uint32_t old_nospam = tox_self_get_nospam(tox);
    uint32_t new_nospam = randombytes_random();

    // 1 in 4 billion, but then the ID would stay the same
    if (new_nospam == old_nospam)
    {
        new_nospam = old_nospam + 1;
    }

    tox_self_set_nospam(tox, new_nospam);
    update_tox_id(tox);
}

EXPORT const char* init(const char* profile_dir) {
    if (profile_dir != NULL && strlen(g_profile_dir) == 0) {
        snprintf(g_profile_dir, sizeof(g_profile_dir), "%s", profile_dir);
    }

    if (global_tox != NULL) {
        return g_tox_id_hexstr;
    }

    bool savedata_damaged = false;
    global_tox = create_tox(g_profile_dir, &savedata_damaged);
    if (!global_tox) {
        // addon.py knows these two texts
        return savedata_damaged ? "error_savedata_damaged" : "error_initializing_tox_instance";
    }

    tox_self_set_name(global_tox, (uint8_t *)tox_name, strlen(tox_name), NULL);
    update_savedata_file(global_tox);

    update_tox_id(global_tox);
    get_tox_id(g_tox_id_hexstr, sizeof(g_tox_id_hexstr));

    TOXAV_ERR_NEW rc;
    global_toxav = toxav_new(global_tox, &rc);
    if (global_toxav == NULL)
    {
        write_log("init: could not create ToxAV, error %d", (int)rc);
#ifdef TOX_HAVE_TOXUTIL
        tox_utils_kill(global_tox);
#else
        tox_kill(global_tox);
#endif
        global_tox = NULL;
        return "error_initializing_tox_instance";
    }
    toxav_audio_iterate_seperation(global_toxav, true);

    return g_tox_id_hexstr;
}

void friend_request_cb(Tox *tox, const uint8_t *public_key, const uint8_t *message, size_t length, void *user_data)
{
    // toxcore calls this from tox_iterate(), so this is the tox thread
    write_log("new friend request");

    TOX_ERR_FRIEND_ADD error = TOX_ERR_FRIEND_ADD_OK;
    uint32_t friend_number = tox_friend_add_norequest(tox, public_key, &error);
    if (friend_number == UINT32_MAX || error != TOX_ERR_FRIEND_ADD_OK)
    {
        write_log("could not add the friend, error %d", (int)error);
        return;
    }

    // every Tox ID works for one new friend only. save both changes together
    change_nospam(tox);
    update_savedata_file(tox);
    write_log("friend added, the old Tox ID can not be used anymore");
}

void on_tox_friend_status(Tox *tox, uint32_t friend_number, TOX_USER_STATUS status, void *user_data)
{
}

void friend_name_cb(Tox *tox, uint32_t friend_number, const uint8_t *name, size_t length, void *user_data)
{
}

void self_connection_status_cb(Tox *tox, TOX_CONNECTION connection_status, void *user_data)
{
    write_log("self connection status change: %d", (int)connection_status);
}

void friendlist_onConnectionChange(Tox *m, uint32_t num, TOX_CONNECTION connection_status, void *user_data)
{
    write_log("friend connection status change: %d", (int)connection_status);
}

static void t_toxav_call_cb(ToxAV *av, uint32_t friend_number, bool audio_enabled, bool video_enabled, void *user_data)
{
    write_log("t_toxav_call_cb: incoming call ...");

    // start a new stream for the first call, but keep running calls untouched
    if (caller_count() == 0)
    {
        // reset known video resolution, so we scan incoming H264 packets again
        current_video_width = 0;
        current_video_height = 0;
        current_width = 0;
        current_height = 0;
        current_audio_channels = 0;
        current_audio_rate = 0;

        koditox_stream_reset();
        koditox_recode_close();
    }

    // the name is shown on the OSD
    // the name comes from the other side, it can hold any bytes. only the
    // safe copy of it is used
    uint8_t raw_name[TOX_MAX_NAME_LENGTH];
    char name[TOX_MAX_NAME_LENGTH + 1] = "???";
    Tox *tox = toxav_get_tox(av);
    TOX_ERR_FRIEND_QUERY query_error;
    size_t name_length = tox_friend_get_name_size(tox, friend_number, &query_error);
    if (query_error == TOX_ERR_FRIEND_QUERY_OK && name_length > 0 && name_length <= TOX_MAX_NAME_LENGTH
            && tox_friend_get_name(tox, friend_number, raw_name, &query_error))
    {
        copy_safe_text(name, sizeof(name), raw_name, name_length);
    }

    if (add_caller(friend_number, name) >= 0)
    {
        write_log("t_toxav_call_cb: starting call ...");
        TOXAV_ERR_ANSWER err;
        toxav_answer(av, friend_number, DEFAULT_GLOBAL_AUD_BITRATE, DEFAULT_GLOBAL_VID_BITRATE_NORMAL_QUALITY, &err);
        if (err != TOXAV_ERR_ANSWER_OK)
        {
            write_log("t_toxav_call_cb: answering failed with error %d", (int)err);
            remove_caller(friend_number);
        }
        else if (caller_count() > 1)
        {
            g_grid_active = true;
            // a VP8 or H265 caller who is alone again later must start with a
            // key frame
            koditox_recode_close();
        }
    }
    else
    {
        write_log("t_toxav_call_cb: all %d places are taken, reject incoming call", KODITOX_MAX_CALLERS);
        TOXAV_ERR_CALL_CONTROL error = 0;
        toxav_call_control(av, friend_number, TOXAV_CALL_CONTROL_CANCEL, &error);
    }
}

static void t_toxav_call_state_cb(ToxAV *av, uint32_t friend_number, uint32_t state, void *user_data)
{
    write_log("t_toxav_call_state_cb: call state change fn: %d state: %d", (int)friend_number, (int)state);

    if (state & (TOXAV_FRIEND_CALL_STATE_FINISHED | TOXAV_FRIEND_CALL_STATE_ERROR))
    {
        // Kodi stops playing only when the last call has ended
        if (remove_caller(friend_number) == 0)
        {
            write_log("t_toxav_call_state_cb: the last call has ended");
            notify_call_ended(friend_number);
        }
    }
}

static void t_toxav_bit_rate_status_cb(ToxAV *av, uint32_t friend_number,
                                       uint32_t audio_bit_rate, uint32_t video_bit_rate,
                                       void *user_data)
{
    write_log("t_toxav_bit_rate_status_cb: suggested audio_bit_rate=%u video_bit_rate=%u", audio_bit_rate, video_bit_rate);
}

// reads the video size from an SPS, it is further down
static void parse_and_check_sps(const uint8_t *sps, size_t size);

// shows one decoded picture of a VP8 or H265 caller: in the grid, or encoded
// to H264 when there is only one caller. pts is the record time of the sender
// in ms, or 0 if it is not known
static void show_decoded_picture(uint32_t friend_number, int codec,
                                 int width, int height,
                                 const uint8_t *y, const uint8_t *u, const uint8_t *v,
                                 int ystride, int ustride, int vstride,
                                 uint64_t pts)
{
    if (!is_streaming_active)
    {
        return;
    }

    if (y == NULL || u == NULL || v == NULL)
    {
        return;
    }

    int slot = find_slot(friend_number);
    if (slot < 0)
    {
        return;
    }

    if (set_caller_codec(slot, codec))
    {
        // our encoder may still be open from before the change. Kodi got other
        // frames since then, so start again with a key frame
        koditox_recode_close();
    }

    if (g_grid_active)
    {
        // back to one caller: every picture is complete here, so switch over
        // at once. leave_grid() makes the encoder start with a key frame
        if (caller_count() == 1)
        {
            leave_grid();
        }
        else
        {
            koditox_grid_picture(slot, width, height, y, u, v, ystride, ustride, vstride);
            return;
        }
    }

    uint8_t *h264 = NULL;
    size_t size = koditox_recode_picture(width, height, y, u, v, ystride, ustride, vstride, &h264);
    if (size == 0)
    {
        return;
    }

    // the size for the OSD comes from the SPS, like for H264 callers
    long sps = koditox_find_h264_nal(h264, size, 7); // 7 = SPS
    if (sps >= 0)
    {
        parse_and_check_sps(&h264[sps], size - (size_t)sps);
    }

    koditox_stream_video(h264, size, pts);
    free(h264);
}

// decoded picture from toxcore, without a time. toxcore uses this callback only
// for VP8, because the callbacks for H264 and for pictures with a time are
// registered too
static void t_toxav_receive_video_frame_cb(ToxAV *av, uint32_t friend_number,
        uint16_t width, uint16_t height,
        uint8_t const *y, uint8_t const *u, uint8_t const *v,
        int32_t ystride, int32_t ustride, int32_t vstride,
        void *user_data)
{
    // without the time they were recorded, the pictures are shown when they
    // arrive. Sound and picture are not kept together (best effort)
    show_decoded_picture(friend_number, CODEC_VP8, width, height,
                         y, u, v, ystride, ustride, vstride, 0);
}




// Helper to read individual bits from the raw SPS byte array
typedef struct {
    const uint8_t *data;
    size_t size;
    size_t byte_idx;
    size_t bit_idx;
} BitParser;

static uint32_t read_bit(BitParser *p) {
    if (p->byte_idx >= p->size) return 0;
    uint32_t bit = (p->data[p->byte_idx] >> (7 - p->bit_idx)) & 0x01;
    p->bit_idx++;
    if (p->bit_idx == 8) {
        p->bit_idx = 0;
        p->byte_idx++;
        // in "00 00 03" the 03 is only there to avoid a start code, skip it
        if (p->byte_idx >= 2 && p->byte_idx < p->size &&
            p->data[p->byte_idx - 2] == 0x00 &&
            p->data[p->byte_idx - 1] == 0x00 &&
            p->data[p->byte_idx] == 0x03)
        {
            p->byte_idx++;
        }
    }
    return bit;
}

// Read Exponential-Golomb unsigned integer values (ue(v))
static uint32_t read_ue(BitParser *p) {
    uint32_t zero_bits = 0;
    while (read_bit(p) == 0 && zero_bits < 32) {
        zero_bits++;
    }
    uint32_t val = 0;
    for (uint32_t i = 0; i < zero_bits; i++) {
        val = (val << 1) | read_bit(p);
    }
    // 64 bit, because zero_bits can be 32 in damaged data
    return (uint32_t)((((uint64_t)1 << zero_bits) - 1) + val);
}

// Parses raw SPS payload bits to calculate dimensions
static void parse_and_check_sps(const uint8_t *sps, size_t size) {
    if (size < 4) return;
    
    BitParser p = { sps, size, 0, 0 };
    
    // Skip NAL header byte (usually 0x67)
    p.byte_idx = 1;
    
    uint8_t profile_idc = sps[p.byte_idx++];
    p.byte_idx++; // Skip constraint flags
    p.byte_idx++; // Skip level_idc
    read_ue(&p);  // Skip sps_id

    // 1 means 4:2:0, used when the profile does not say something else
    uint32_t chroma_format_idc = 1;
    
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 || 
        profile_idc == 244 || profile_idc == 44 || profile_idc == 83 || 
        profile_idc == 86 || profile_idc == 118 || profile_idc == 128) {
        chroma_format_idc = read_ue(&p);
        if (chroma_format_idc == 3) {
            read_bit(&p); // separate_colour_plane_flag
        }
        read_ue(&p); // bit_depth_luma_minus8
        read_ue(&p); // bit_depth_chroma_minus8
        read_bit(&p); // qpprime_y_zero_transform_bypass_flag
        uint32_t seq_scaling_matrix_present_flag = read_bit(&p);
        if (seq_scaling_matrix_present_flag) {
            uint32_t loops = (chroma_format_idc != 3) ? 8 : 12;
            for (uint32_t i = 0; i < loops; i++) {
                if (read_bit(&p)) { // seq_scaling_list_present_flag
                    // Skip scaling list details
                    int last = 8, next = 8;
                    for (int j = 0; j < (i < 6 ? 16 : 64); j++) {
                        if (next != 0) {
                            int delta = read_ue(&p); // signed mapping approximation
                            next = (last + delta) % 256;
                        }
                        last = (next == 0) ? last : next;
                    }
                }
            }
        }
    }
    
    read_ue(&p); // log2_max_frame_num_minus4
    uint32_t pic_order_cnt_type = read_ue(&p);
    if (pic_order_cnt_type == 0) {
        read_ue(&p); // log2_max_pic_order_cnt_lsb_minus4
    } else if (pic_order_cnt_type == 1) {
        read_bit(&p); // delta_pic_order_always_zero_flag
        read_ue(&p);  // offset_for_non_ref_pic
        read_ue(&p);  // offset_for_top_to_bottom_field
        uint32_t num_ref_frames_in_pic_order_cnt_cycle = read_ue(&p);
        for (uint32_t i = 0; i < num_ref_frames_in_pic_order_cnt_cycle; i++) {
            read_ue(&p); // offset_for_ref_frame
        }
    }
    
    read_ue(&p); // max_num_ref_frames
    read_bit(&p); // gaps_in_frame_num_value_allowed_flag
    
    // Core Dimension Calculations
    uint32_t pic_width_in_mbs_minus1 = read_ue(&p);
    uint32_t pic_height_in_map_units_minus1 = read_ue(&p);
    uint32_t frame_mbs_only_flag = read_bit(&p);
    
    if (!frame_mbs_only_flag) {
        read_bit(&p); // mb_adaptive_frame_field_flag
    }
    read_bit(&p); // direct_8x8_inference_flag
    
    // Convert Macroblocks to absolute Pixels
    int width = (pic_width_in_mbs_minus1 + 1) * 16;
    int height = (pic_height_in_map_units_minus1 + 1) * 16 * (2 - frame_mbs_only_flag);

    // the picture is stored in blocks of 16 pixels, the SPS says how much
    // to cut off, for example 1088 lines are cut down to 1080
    if (read_bit(&p)) // frame_cropping_flag
    {
        int crop_left = (int)read_ue(&p);
        int crop_right = (int)read_ue(&p);
        int crop_top = (int)read_ue(&p);
        int crop_bottom = (int)read_ue(&p);

        // size of one crop step, depends on the colour format
        int step_x = 1;
        int step_y = 2 - (int)frame_mbs_only_flag;
        if (chroma_format_idc == 1 || chroma_format_idc == 2)
        {
            step_x = 2;
        }
        if (chroma_format_idc == 1)
        {
            step_y = step_y * 2;
        }

        width -= (crop_left + crop_right) * step_x;
        height -= (crop_top + crop_bottom) * step_y;
    }

    if (width != current_video_width || height != current_video_height) {
        current_video_width = width;
        current_video_height = height;
    }
    
    // Check if the resolution changed during runtime execution
    if (width != current_width || height != current_height) {
        write_log("[Koditox Resolution] CHANGE DETECTED: %dx%dp -> %dx%dp", current_width, current_height, width, height);
        current_width = width;
        current_height = height;
    }
}
























// called by the stream muxer with finished MPEG-TS data
static void send_stream_to_kodi(const uint8_t *data, size_t size)
{
    if (udp_socket == INVALID_SOCKET)
    {
        return;
    }

    // nobody may be listening yet, so errors are ignored on purpose
    sendto(udp_socket, (const char*)data, size, MSG_NOSIGNAL,
           (struct sockaddr*)&kodi_addr, sizeof(kodi_addr));
}

void native_start_video_stream(const char* dummy_path)
{
    if (udp_socket != INVALID_SOCKET)
    {
        return;
    }

#ifdef _WIN32
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif

    udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp_socket == INVALID_SOCKET)
    {
        write_log("[Koditox Native] ERROR: Failed to create socket");
        return;
    }

    int socket_buffer_size = 2 * 1024 * 1024;
    setsockopt(udp_socket, SOL_SOCKET, SO_SNDBUF, (const char*)&socket_buffer_size, sizeof(socket_buffer_size));

    memset(&kodi_addr, 0, sizeof(kodi_addr));
    kodi_addr.sin_family = AF_INET;
    kodi_addr.sin_port = htons(KODI_STREAM_PORT);
    kodi_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    koditox_stream_start(send_stream_to_kodi);

    // Toggle execution flag ON
    is_streaming_active = 1;
}


void native_stop_video_stream(const char* dummy_path)
{
    is_streaming_active = 0;

    // this waits until no callback is using the stream anymore
    koditox_stream_stop();

    if (udp_socket != INVALID_SOCKET)
    {
        CLOSE_SOCKET(udp_socket);
        udp_socket = INVALID_SOCKET;
    }
#ifdef _WIN32
    WSACleanup();
#endif
}


// raw H264 (Annex B) frame from toxcore, pts is the record time of the sender in ms
static void t_toxav_receive_video_frame_h264_pts_cb(ToxAV *av, uint32_t friend_number,
        const uint8_t *buf, const uint32_t buf_size, void *user_data, uint64_t pts)
{
    if (!is_streaming_active)
    {
        return;
    }

    if (buf == NULL || buf_size == 0)
    {
        return;
    }

    int slot = find_slot(friend_number);
    if (slot < 0)
    {
        return;
    }

    bool codec_changed = set_caller_codec(slot, CODEC_H264);

    long sps = koditox_find_h264_nal(buf, buf_size, 7); // 7 = SPS

    // a key frame starts with an SPS. until it comes, the last picture stays
    if (skip_until_key_frame(slot, codec_changed, sps >= 0))
    {
        return;
    }

    if (g_grid_active)
    {
        // back to one caller: switch over at a key frame, it starts with an SPS
        if (sps >= 0 && caller_count() == 1)
        {
            leave_grid();
        }
        else
        {
            koditox_grid_video(slot, buf, buf_size);
            return;
        }
    }

    // read the video resolution (for the OSD) from every SPS, because it can
    // change during a call, for example when the sender rotates the phone
    if (sps >= 0)
    {
        parse_and_check_sps(&buf[sps], buf_size - (size_t)sps);
    }

    koditox_stream_video(buf, buf_size, pts);
}






// decoded picture from toxcore, pts is the record time of the sender in ms.
// toxcore uses this callback only for H265 (H264 goes to the raw H264 callback,
// and VP8 to the callback without a time)
static void t_toxav_receive_video_frame_pts_cb(ToxAV *av, uint32_t friend_number,
        uint16_t width, uint16_t height,
        const uint8_t *y, const uint8_t *u, const uint8_t *v,
        int32_t ystride, int32_t ustride, int32_t vstride,
        void *user_data, uint64_t pts)
{
    show_decoded_picture(friend_number, CODEC_H265, width, height,
                         y, u, v, ystride, ustride, vstride, pts);
}




static void t_toxav_receive_audio_frame_cb(ToxAV *av, uint32_t friend_number,
        int16_t const *pcm,
        size_t sample_count,
        uint8_t channels,
        uint32_t sampling_rate,
        void *user_data)
{
    // write_log("[Koditox Native] ENTER t_toxav_receive_audio_frame_cb ...");
}



// raw PCM audio from toxcore, pts is the record time of the sender in ms
static void t_toxav_receive_audio_frame_pts_cb(ToxAV *av, uint32_t friend_number,
        int16_t const *pcm,
        size_t sample_count,
        uint8_t channels,
        uint32_t sampling_rate,
        void *user_data,
        uint64_t pts)
{
    if (!is_streaming_active)
    {
        return;
    }

    int slot = find_slot(friend_number);
    if (slot < 0)
    {
        return;
    }

    if (g_grid_active)
    {
        koditox_mixer_audio(slot, pcm, sample_count, channels, sampling_rate);
        return;
    }

    // remember the format for the OSD, it can change during a call
    current_audio_channels = channels;
    current_audio_rate = sampling_rate;

    koditox_stream_audio(pcm, sample_count, channels, sampling_rate, pts);
}





// A structure to safely house the latest network updates
typedef struct {
    uint32_t friend_number;
    int64_t toxav_decoder_bitrate;
    uint32_t toxav_video_width;
    uint32_t toxav_video_height;
    int64_t toxav_network_roundtrip_ms;
    int32_t toxav_play_buffer_entries;
    int64_t toxav_incoming_fps;
    char status_message[100];
    int data_ready; // Acts as a flag: 1 means new data arrived, 0 means no change
} ToxTelemetryData;

// Global thread-local memory allocation
static ToxTelemetryData g_latest_telemetry = {0, 0, 0, 0, 0, 0, 0, "", 0};
// held while g_latest_telemetry is written (toxav thread) or read (Python)
static pthread_mutex_t g_telemetry_lock = PTHREAD_MUTEX_INITIALIZER;

// size of the text buffer that addon.py passes to get_latest_telemetry()
#define TELEMETRY_TEXT_SIZE 200

// Your actual Tox library callback function running on the network thread
static void t_toxav_call_comm_cb(ToxAV *av, uint32_t friend_number, TOXAV_CALL_COMM_INFO comm_value,
                                 int64_t comm_number, void *user_data)
{
    // write_log("t_toxav_call_comm_cb ... %d", (int)comm_value);

#if 0
    if (comm_value == TOXAV_CALL_COMM_DECODER_IN_USE_VP8)
    {
        write_log("TOXAV_CALL_COMM_DECODER_IN_USE_VP8:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_DECODER_IN_USE_H264)
    {
        write_log("TOXAV_CALL_COMM_DECODER_IN_USE_H264:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_DECODER_IN_USE_H265)
    {
        write_log("TOXAV_CALL_COMM_DECODER_IN_USE_H265:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_ENCODER_IN_USE_VP8)
    {
        write_log("TOXAV_CALL_COMM_ENCODER_IN_USE_VP8:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_ENCODER_IN_USE_H264)
    {
        write_log("TOXAV_CALL_COMM_ENCODER_IN_USE_H264:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_ENCODER_IN_USE_H265)
    {
        write_log("TOXAV_CALL_COMM_ENCODER_IN_USE_H265:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_ENCODER_IN_USE_H264_OMX_PI)
    {
        write_log("TOXAV_CALL_COMM_ENCODER_IN_USE_H264_OMX_PI:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_DECODER_CURRENT_BITRATE)
    {
        write_log("TOXAV_CALL_COMM_DECODER_CURRENT_BITRATE:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_NETWORK_ROUND_TRIP_MS)
    {
        write_log("TOXAV_CALL_COMM_NETWORK_ROUND_TRIP_MS:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_PLAY_DELAY)
    {
        write_log("TOXAV_CALL_COMM_PLAY_DELAY:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_PLAY_BUFFER_ENTRIES)
    {
        write_log("TOXAV_CALL_COMM_PLAY_BUFFER_ENTRIES:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_DECODER_H264_PROFILE)
    {
        write_log("TOXAV_CALL_COMM_DECODER_H264_PROFILE:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_DECODER_H264_LEVEL)
    {
        write_log("TOXAV_CALL_COMM_DECODER_H264_LEVEL:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_PLAY_VIDEO_ORIENTATION)
    {
        write_log("TOXAV_CALL_COMM_PLAY_VIDEO_ORIENTATION:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_ENCODER_CURRENT_BITRATE)
    {
        write_log("TOXAV_CALL_COMM_ENCODER_CURRENT_BITRATE:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_INCOMING_FPS)
    {
        write_log("TOXAV_CALL_COMM_INCOMING_FPS:%d", (int)comm_number);
    }
    else if (comm_value == TOXAV_CALL_COMM_REMOTE_RECORD_DELAY)
    {
        write_log("TOXAV_CALL_COMM_REMOTE_RECORD_DELAY:%d", (int)comm_number);
    }
#endif

    pthread_mutex_lock(&g_telemetry_lock);
    g_latest_telemetry.friend_number = friend_number;
    if ((int)comm_value == TOXAV_CALL_COMM_DECODER_CURRENT_BITRATE) { g_latest_telemetry.toxav_decoder_bitrate = comm_number; }
    if ((int)comm_value == TOXAV_CALL_COMM_NETWORK_ROUND_TRIP_MS) { g_latest_telemetry.toxav_network_roundtrip_ms = comm_number; }
    if ((int)comm_value == TOXAV_CALL_COMM_PLAY_BUFFER_ENTRIES) { g_latest_telemetry.toxav_play_buffer_entries = (int)comm_number; }
    if ((int)comm_value == TOXAV_CALL_COMM_INCOMING_FPS) { g_latest_telemetry.toxav_incoming_fps = comm_number; }

    g_latest_telemetry.toxav_video_width = current_video_width;
    g_latest_telemetry.toxav_video_height = current_video_height;
    // write_log("video resolution:%d x %d", current_video_width, current_video_height);

    TOX_ERR_FRIEND_QUERY error3;
    TOX_ERR_FRIEND_QUERY error4;
    uint8_t *f_name = NULL;
    Tox *t = toxav_get_tox(av);
    size_t name_len = tox_friend_get_name_size(t, friend_number, &error3);
    if (error3 == 0)
    {
        Tox_Err_Friend_Query err_tc;
        Tox_Connection tc = tox_friend_get_connection_status(t, friend_number, &err_tc);

        char *tc_str = "TCP";
        if (tc == TOX_CONNECTION_UDP)
        {
            tc_str = "UDP";
        }

        if (name_len > 0)
        {
            // one more byte, the name from toxcore has no 0 at the end
            f_name = calloc(1, name_len + 1);
            if (f_name)
            {
                if (tox_friend_get_name(t, friend_number, f_name, &error4) && error4 == TOX_ERR_FRIEND_QUERY_OK)
                {
                    char *message = g_latest_telemetry.status_message;
                    size_t message_size = sizeof(g_latest_telemetry.status_message);
                    int prefix = snprintf(message, message_size, "CON: %s CALLER: ", tc_str);
                    if (prefix > 0 && (size_t)prefix < message_size)
                    {
                        // the name comes from the other side, only show a safe copy
                        size_t name_end = (size_t)prefix + copy_safe_text(message + prefix, message_size - (size_t)prefix,
                                                                          f_name, name_len);
                        // the codec behind it, cut off if there is no room
                        snprintf(message + name_end, message_size - name_end, "%s",
                                 codec_label(caller_codec(friend_number)));
                    }
                }
                free(f_name);
            }
        }
        else
        {                
            snprintf(g_latest_telemetry.status_message, sizeof(g_latest_telemetry.status_message), 
                     "CON: %s CALLER: ???", tc_str);
        }
    }
    // Explicitly force null-termination at the very end of the array
    g_latest_telemetry.status_message[sizeof(g_latest_telemetry.status_message) - 1] = '\0';
    pthread_mutex_unlock(&g_telemetry_lock);
}


// Python will poll this function to copy the telemetry values out
EXPORT int get_latest_telemetry(uint32_t *out_friend,
            int64_t *toxav_decoder_bitrate,
            uint32_t *toxav_video_width,
            uint32_t *toxav_video_height,
            int64_t *toxav_network_roundtrip_ms,
            int32_t *toxav_play_buffer_entries,
            int64_t *toxav_incoming_fps,
            char* out_string) {

    if (!is_streaming_active)
    {
        return 0;
    }

    // write_log("get_latest_telemetry ...");
    
    // Feed the stored variables into Python's reference pointers
    pthread_mutex_lock(&g_telemetry_lock);
    *out_friend = g_latest_telemetry.friend_number;

    *toxav_decoder_bitrate = g_latest_telemetry.toxav_decoder_bitrate;
    // the size of the stream that Kodi gets, addon.py restarts on a change
    *toxav_video_width = current_video_width;
    *toxav_video_height = current_video_height;
    *toxav_network_roundtrip_ms = g_latest_telemetry.toxav_network_roundtrip_ms;
    *toxav_play_buffer_entries = g_latest_telemetry.toxav_play_buffer_entries;
    *toxav_incoming_fps = g_latest_telemetry.toxav_incoming_fps;

    snprintf(out_string, TELEMETRY_TEXT_SIZE, "%s", g_latest_telemetry.status_message);
    pthread_mutex_unlock(&g_telemetry_lock);

    if (g_grid_active)
    {
        *toxav_video_width = KODITOX_GRID_WIDTH;
        *toxav_video_height = KODITOX_GRID_HEIGHT;
        *toxav_incoming_fps = KODITOX_GRID_FPS;
        *toxav_decoder_bitrate = KODITOX_GRID_KBIT;

        // show the names of all callers
        size_t used = (size_t)snprintf(out_string, TELEMETRY_TEXT_SIZE, "CALLERS:");

        pthread_mutex_lock(&caller_lock);
        for (int slot = 0; slot < KODITOX_MAX_CALLERS; slot++)
        {
            if (g_callers[slot].used && used < TELEMETRY_TEXT_SIZE)
            {
                used += (size_t)snprintf(out_string + used, TELEMETRY_TEXT_SIZE - used, " %s%s",
                                         g_callers[slot].name, codec_label(g_callers[slot].codec));
            }
        }
        pthread_mutex_unlock(&caller_lock);
    }

    return 1; // Return 1 to signify new data is ready
}




EXPORT int start_tox_service() {
    if (g_loop_running) {
        write_log("tox already running");
        return 0; // Loop already active
    }

    write_log("trying to start tox ...");
    
    if (!global_tox) {
        write_log("start tox");
        init(g_profile_dir);
    }

    if (global_tox == NULL || global_toxav == NULL)
    {
        write_log("start_tox_service: there is no Tox, not starting");
        return -1;
    }

    // --------- Tox callbacks --------- 
    tox_callback_friend_request(global_tox, friend_request_cb);
    tox_callback_friend_status(global_tox, on_tox_friend_status);
    tox_callback_friend_name(global_tox, friend_name_cb);

#ifdef TOX_HAVE_TOXUTIL
    tox_utils_callback_self_connection_status(global_tox, self_connection_status_cb);
    tox_callback_self_connection_status(global_tox, tox_utils_self_connection_status_cb);
    tox_utils_callback_friend_connection_status(global_tox, friendlist_onConnectionChange);
    tox_callback_friend_connection_status(global_tox, tox_utils_friend_connection_status_cb);
    tox_callback_friend_lossless_packet(global_tox, tox_utils_friend_lossless_packet_cb);
#else
    tox_callback_self_connection_status(global_tox, self_connection_status_cb);
    tox_callback_friend_connection_status(global_tox, friendlist_onConnectionChange);
#endif
    write_log("set callbacks");
    // --------- Tox callbacks --------- 
    
    // --------- ToxAV callbacks --------- 
    toxav_callback_call(global_toxav, t_toxav_call_cb, NULL);
    toxav_callback_call_state(global_toxav, t_toxav_call_state_cb, NULL);
    toxav_callback_bit_rate_status(global_toxav, t_toxav_bit_rate_status_cb, NULL);
    toxav_callback_video_receive_frame(global_toxav, t_toxav_receive_video_frame_cb, NULL);
    toxav_callback_video_receive_frame_pts(global_toxav, t_toxav_receive_video_frame_pts_cb, NULL);
    toxav_callback_video_receive_frame_h264_pts(global_toxav, t_toxav_receive_video_frame_h264_pts_cb, NULL);
    // -----------------
    toxav_callback_audio_receive_frame(global_toxav, t_toxav_receive_audio_frame_cb, NULL);
    toxav_callback_audio_receive_frame_pts(global_toxav, t_toxav_receive_audio_frame_pts_cb, NULL);
#ifdef TOX_HAVE_TOXAV_CALLBACKS_002
    toxav_callback_call_comm(global_toxav, t_toxav_call_comm_cb, NULL);
#endif
    write_log("set av callbacks");
    // --------- ToxAV callbacks --------- 
    
    // Process network endpoints setup
    size_t num_nodes = sizeof(bootstrap_nodes) / sizeof(bootstrap_nodes[0]);
    uint8_t bin_key[TOX_PUBLIC_KEY_SIZE];

    for (size_t i = 0; i < num_nodes; i++) {
        hex_to_bin(bootstrap_nodes[i].key_hex, bin_key);
        
        // 1. Core UDP Bootstrap addition (standard protocol entry)
        tox_bootstrap(global_tox, bootstrap_nodes[i].address, bootstrap_nodes[i].port, bin_key, NULL);
        
        // 2. Core TCP Relay addition (fall-back tunnel wrapper for firewalled networks)
        tox_add_tcp_relay(global_tox, bootstrap_nodes[i].address, bootstrap_nodes[i].port, bin_key, NULL);
    }
    write_log("bootstrap");

    g_loop_running = true;

    native_start_video_stream(get_stream_url());
    write_log("native_start_video_stream");

    // Spawn background processing loop thread
#if defined(_WIN32) || defined(_WIN64)
    g_worker_thread = CreateThread(NULL, 0, tox_worker_loop, NULL, 0, NULL);
    if (g_worker_thread == NULL) {
        g_loop_running = false;
        return -1;
    }
    #if defined(_MSC_VER) && (WINVER >= 0x0A00)
        SetThreadDescription(g_worker_thread, L"tox_it");
    #endif
#else
    if (pthread_create(&g_worker_thread, NULL, tox_worker_loop, NULL) != 0) {
        g_loop_running = false;
        return -1;
    }
#endif
    write_log("started tox thread");

    gav_loop_running = true;

    // Spawn background toxav processing loop thread
#if defined(_WIN32) || defined(_WIN64)
    gav_worker_thread = CreateThread(NULL, 0, toxav_worker_loop, NULL, 0, NULL);
    if (gav_worker_thread == NULL) {
        gav_loop_running = false;
        return -1;
    }
    #if defined(_MSC_VER) && (WINVER >= 0x0A00)
        SetThreadDescription(gav_worker_thread, L"toxav_it");
    #endif
#else
    if (pthread_create(&gav_worker_thread, NULL, toxav_worker_loop, NULL) != 0) {
        gav_loop_running = false;
        return -1;
    }
#endif
    write_log("started toxav thread");

    gava_loop_running = true;

    // Spawn background toxav processing loop thread
#if defined(_WIN32) || defined(_WIN64)
    gava_worker_thread = CreateThread(NULL, 0, toxava_worker_loop, NULL, 0, NULL);
    if (gava_worker_thread == NULL) {
        gava_loop_running = false;
        return -1;
    }
    #if defined(_MSC_VER) && (WINVER >= 0x0A00)
        SetThreadDescription(gava_worker_thread, L"toxava_it");
    #endif
#else
    if (pthread_create(&gava_worker_thread, NULL, toxava_worker_loop, NULL) != 0) {
        gava_loop_running = false;
        return -1;
    }
#endif
    write_log("started toxava thread");

    g_grid_loop_running = true;

#if defined(_WIN32) || defined(_WIN64)
    g_grid_worker_thread = CreateThread(NULL, 0, grid_worker_loop, NULL, 0, NULL);
    if (g_grid_worker_thread == NULL)
    {
        g_grid_loop_running = false;
        return -1;
    }
#else
    if (pthread_create(&g_grid_worker_thread, NULL, grid_worker_loop, NULL) != 0)
    {
        g_grid_loop_running = false;
        return -1;
    }
#endif
    write_log("started grid thread");


    return 1;
}

EXPORT int stop_tox_service() {
    write_log("stop_tox_service:001");

    // end a running call first, so the remote side is not left alone
    stop_toxav_call();

    if (!g_loop_running) {
        write_log("tox already stopped");
        return 0; 
    }
    
    write_log("trying to stop tox ...");

    g_grid_loop_running = false;

#if defined(_WIN32) || defined(_WIN64)
    WaitForSingleObject(g_grid_worker_thread, INFINITE);
    CloseHandle(g_grid_worker_thread);
#else
    pthread_join(g_grid_worker_thread, NULL);
#endif
    
    native_stop_video_stream(get_stream_url());
    
    gav_loop_running = false;

#if defined(_WIN32) || defined(_WIN64)
    WaitForSingleObject(gav_worker_thread, INFINITE);
    CloseHandle(gav_worker_thread);
#else
    pthread_join(gav_worker_thread, NULL);
#endif

    gava_loop_running = false;

#if defined(_WIN32) || defined(_WIN64)
    WaitForSingleObject(gava_worker_thread, INFINITE);
    CloseHandle(gava_worker_thread);
#else
    pthread_join(gava_worker_thread, NULL);
#endif

    g_loop_running = false;

#if defined(_WIN32) || defined(_WIN64)
    WaitForSingleObject(g_worker_thread, INFINITE);
    CloseHandle(g_worker_thread);
#else
    pthread_join(g_worker_thread, NULL);
#endif

    if (global_tox) {
        update_savedata_file(global_tox);

        ToxAV *tox_av_global_copy = global_toxav;
        global_toxav = NULL;

        Tox *tox_global_copy = global_tox;
        global_tox = NULL; 

        toxav_kill(tox_av_global_copy);
        write_log("kill toxav");

#ifdef TOX_HAVE_TOXUTIL
        tox_utils_kill(tox_global_copy);
#else
        tox_kill(tox_global_copy);
#endif
    }
    write_log("kill tox");
    
    return 1;
}

#ifdef __cplusplus
}
#endif
