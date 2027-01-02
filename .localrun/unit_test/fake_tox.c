#include "fake_tox.h"

#include <tox/tox.h>
#include <tox/toxutil.h>
#include <tox/toxav.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

// the fake is used by several threads, so it needs its own lock
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_names[FAKE_MAX_FRIENDS][TOX_MAX_NAME_LENGTH + 1];
static bool g_known[FAKE_MAX_FRIENDS];
static int g_answers[FAKE_MAX_FRIENDS];
static int g_cancels[FAKE_MAX_FRIENDS];
static bool g_answer_fails = false;
static bool g_friend_add_fails = false;
static int g_new_error = 0;
static bool g_toxav_fails = false;
static uint32_t g_random = 0;
static uint32_t g_nospam = 0;

// only the addresses of these are used
static int g_tox_object;
static int g_toxav_object;

void fake_reset(void)
{
    pthread_mutex_lock(&g_lock);
    memset(g_names, 0, sizeof(g_names));
    memset(g_known, 0, sizeof(g_known));
    memset(g_answers, 0, sizeof(g_answers));
    memset(g_cancels, 0, sizeof(g_cancels));
    g_answer_fails = false;
    g_friend_add_fails = false;
    g_new_error = 0;
    g_toxav_fails = false;
    g_random = 0;
    g_nospam = 0;
    pthread_mutex_unlock(&g_lock);
}

void fake_set_friend_name(uint32_t friend_number, const char *name)
{
    if (friend_number >= FAKE_MAX_FRIENDS)
    {
        return;
    }

    pthread_mutex_lock(&g_lock);
    g_known[friend_number] = (name != NULL);
    memset(g_names[friend_number], 0, sizeof(g_names[friend_number]));
    if (name != NULL)
    {
        strncpy(g_names[friend_number], name, TOX_MAX_NAME_LENGTH);
    }
    pthread_mutex_unlock(&g_lock);
}

void fake_set_answer_fails(bool fails)
{
    pthread_mutex_lock(&g_lock);
    g_answer_fails = fails;
    pthread_mutex_unlock(&g_lock);
}

void fake_set_friend_add_fails(bool fails)
{
    pthread_mutex_lock(&g_lock);
    g_friend_add_fails = fails;
    pthread_mutex_unlock(&g_lock);
}

void fake_set_new_error(int error)
{
    pthread_mutex_lock(&g_lock);
    g_new_error = error;
    pthread_mutex_unlock(&g_lock);
}

void fake_set_toxav_fails(bool fails)
{
    pthread_mutex_lock(&g_lock);
    g_toxav_fails = fails;
    pthread_mutex_unlock(&g_lock);
}

void fake_set_random(uint32_t value)
{
    pthread_mutex_lock(&g_lock);
    g_random = value;
    pthread_mutex_unlock(&g_lock);
}

// replaces the function of libsodium
uint32_t randombytes_random(void)
{
    pthread_mutex_lock(&g_lock);
    uint32_t value = g_random;
    pthread_mutex_unlock(&g_lock);
    return value;
}

static int read_counter(const int *counters, uint32_t friend_number)
{
    int count = 0;

    pthread_mutex_lock(&g_lock);
    if (friend_number < FAKE_MAX_FRIENDS)
    {
        count = counters[friend_number];
    }
    pthread_mutex_unlock(&g_lock);
    return count;
}

int fake_answer_count(uint32_t friend_number)
{
    return read_counter(g_answers, friend_number);
}

int fake_cancel_count(uint32_t friend_number)
{
    return read_counter(g_cancels, friend_number);
}

// ------------- tox -------------

static Tox *new_tox(Tox_Err_New *error)
{
    pthread_mutex_lock(&g_lock);
    int new_error = g_new_error;
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = (Tox_Err_New)new_error;
    }
    return (new_error == 0) ? (Tox *)&g_tox_object : NULL;
}

Tox *tox_new(const struct Tox_Options *options, Tox_Err_New *error)
{
    return new_tox(error);
}

Tox *tox_utils_new(const struct Tox_Options *options, Tox_Err_New *error)
{
    return new_tox(error);
}

void tox_kill(Tox *tox)
{
}

void tox_utils_kill(Tox *tox)
{
}

void tox_options_default(struct Tox_Options *options)
{
    memset(options, 0, sizeof(*options));
}

void tox_iterate(Tox *tox, void *user_data)
{
}

size_t tox_get_savedata_size(const Tox *tox)
{
    return 16;
}

void tox_get_savedata(const Tox *tox, uint8_t *savedata)
{
    memset(savedata, 'x', 16);

    // like toxcore, the savedata has the nospam value in it
    uint32_t nospam = tox_self_get_nospam(tox);
    memcpy(savedata, &nospam, sizeof(nospam));
}

// not protected by the lock on purpose: toxcore has no lock here either, so
// ThreadSanitizer reports it if two threads use the same Tox
void tox_self_set_nospam(Tox *tox, uint32_t nospam)
{
    g_nospam = nospam;
}

uint32_t tox_self_get_nospam(const Tox *tox)
{
    return g_nospam;
}

void tox_self_get_address(const Tox *tox, uint8_t *address)
{
    memset(address, 0xAB, TOX_ADDRESS_SIZE);

    // public key, nospam (most significant byte first), checksum
    for (int i = 0; i < 4; i++)
    {
        address[TOX_PUBLIC_KEY_SIZE + i] = (uint8_t)(g_nospam >> (24 - 8 * i));
    }
}

bool tox_self_set_name(Tox *tox, const uint8_t *name, size_t length, Tox_Err_Set_Info *error)
{
    return true;
}

bool tox_bootstrap(Tox *tox, const char *host, uint16_t port, const uint8_t *public_key,
                   Tox_Err_Bootstrap *error)
{
    return true;
}

bool tox_add_tcp_relay(Tox *tox, const char *host, uint16_t port, const uint8_t *public_key,
                       Tox_Err_Bootstrap *error)
{
    return true;
}

uint32_t tox_friend_add_norequest(Tox *tox, const uint8_t *public_key, Tox_Err_Friend_Add *error)
{
    pthread_mutex_lock(&g_lock);
    bool fails = g_friend_add_fails;
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = fails ? TOX_ERR_FRIEND_ADD_ALREADY_SENT : TOX_ERR_FRIEND_ADD_OK;
    }
    return fails ? UINT32_MAX : 0;
}

size_t tox_friend_get_name_size(const Tox *tox, uint32_t friend_number, Tox_Err_Friend_Query *error)
{
    size_t size = SIZE_MAX;
    Tox_Err_Friend_Query result = TOX_ERR_FRIEND_QUERY_FRIEND_NOT_FOUND;

    pthread_mutex_lock(&g_lock);
    if (friend_number < FAKE_MAX_FRIENDS && g_known[friend_number])
    {
        size = strlen(g_names[friend_number]);
        result = TOX_ERR_FRIEND_QUERY_OK;
    }
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = result;
    }
    return size;
}

// like toxcore, this writes the name without a 0 at the end
bool tox_friend_get_name(const Tox *tox, uint32_t friend_number, uint8_t *name,
                         Tox_Err_Friend_Query *error)
{
    bool found = false;

    pthread_mutex_lock(&g_lock);
    if (friend_number < FAKE_MAX_FRIENDS && g_known[friend_number])
    {
        memcpy(name, g_names[friend_number], strlen(g_names[friend_number]));
        found = true;
    }
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = found ? TOX_ERR_FRIEND_QUERY_OK : TOX_ERR_FRIEND_QUERY_FRIEND_NOT_FOUND;
    }
    return found;
}

Tox_Connection tox_friend_get_connection_status(const Tox *tox, uint32_t friend_number,
        Tox_Err_Friend_Query *error)
{
    if (error != NULL)
    {
        *error = TOX_ERR_FRIEND_QUERY_OK;
    }
    return TOX_CONNECTION_UDP;
}

void tox_callback_friend_request(Tox *tox, tox_friend_request_cb *callback)
{
}

void tox_callback_friend_status(Tox *tox, tox_friend_status_cb *callback)
{
}

void tox_callback_friend_name(Tox *tox, tox_friend_name_cb *callback)
{
}

void tox_callback_friend_connection_status(Tox *tox, tox_friend_connection_status_cb *callback)
{
}

void tox_callback_self_connection_status(Tox *tox, tox_self_connection_status_cb *callback)
{
}

void tox_callback_friend_lossless_packet(Tox *tox, tox_friend_lossless_packet_cb *callback)
{
}

// ------------- toxutil -------------

void tox_utils_callback_self_connection_status(Tox *tox, tox_self_connection_status_cb *callback)
{
}

void tox_utils_callback_friend_connection_status(Tox *tox,
        tox_friend_connection_status_cb *callback)
{
}

void tox_utils_self_connection_status_cb(Tox *tox, Tox_Connection connection_status,
        void *user_data)
{
}

void tox_utils_friend_connection_status_cb(Tox *tox, uint32_t friend_number,
        Tox_Connection connection_status, void *user_data)
{
}

void tox_utils_friend_lossless_packet_cb(Tox *tox, uint32_t friend_number, const uint8_t *data,
        size_t length, void *user_data)
{
}

// ------------- toxav -------------

ToxAV *toxav_new(Tox *tox, Toxav_Err_New *error)
{
    pthread_mutex_lock(&g_lock);
    bool fails = g_toxav_fails;
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = fails ? TOXAV_ERR_NEW_MALLOC : TOXAV_ERR_NEW_OK;
    }
    return fails ? NULL : (ToxAV *)&g_toxav_object;
}

void toxav_kill(ToxAV *av)
{
}

Tox *toxav_get_tox(const ToxAV *av)
{
    return (Tox *)&g_tox_object;
}

void toxav_iterate(ToxAV *av)
{
}

void toxav_audio_iterate(ToxAV *av)
{
}

void toxav_audio_iterate_seperation(ToxAV *av, bool active)
{
}

bool toxav_answer(ToxAV *av, uint32_t friend_number, uint32_t audio_bit_rate,
                  uint32_t video_bit_rate, Toxav_Err_Answer *error)
{
    pthread_mutex_lock(&g_lock);
    bool fails = g_answer_fails;
    if (friend_number < FAKE_MAX_FRIENDS)
    {
        g_answers[friend_number]++;
    }
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = fails ? TOXAV_ERR_ANSWER_CODEC_INITIALIZATION : TOXAV_ERR_ANSWER_OK;
    }
    return !fails;
}

bool toxav_call_control(ToxAV *av, uint32_t friend_number, Toxav_Call_Control control,
                        Toxav_Err_Call_Control *error)
{
    pthread_mutex_lock(&g_lock);
    if (friend_number < FAKE_MAX_FRIENDS && control == TOXAV_CALL_CONTROL_CANCEL)
    {
        g_cancels[friend_number]++;
    }
    pthread_mutex_unlock(&g_lock);

    if (error != NULL)
    {
        *error = TOXAV_ERR_CALL_CONTROL_OK;
    }
    return true;
}

void toxav_callback_call(ToxAV *av, toxav_call_cb *callback, void *user_data)
{
}

void toxav_callback_call_state(ToxAV *av, toxav_call_state_cb *callback, void *user_data)
{
}

void toxav_callback_call_comm(ToxAV *av, toxav_call_comm_cb *callback, void *user_data)
{
}

void toxav_callback_bit_rate_status(ToxAV *av, toxav_bit_rate_status_cb *callback,
                                    void *user_data)
{
}

void toxav_callback_video_receive_frame(ToxAV *av, toxav_video_receive_frame_cb *callback,
                                        void *user_data)
{
}

void toxav_callback_video_receive_frame_pts(ToxAV *av,
        toxav_video_receive_frame_pts_cb *callback, void *user_data)
{
}

void toxav_callback_video_receive_frame_h264_pts(ToxAV *av,
        toxav_video_receive_frame_h264_pts_cb *callback, void *user_data)
{
}

void toxav_callback_audio_receive_frame(ToxAV *av, toxav_audio_receive_frame_cb *callback,
                                        void *user_data)
{
}

void toxav_callback_audio_receive_frame_pts(ToxAV *av,
        toxav_audio_receive_frame_pts_cb *callback, void *user_data)
{
}
