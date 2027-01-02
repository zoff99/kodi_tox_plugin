/*
 * A toxcore that does nothing but remember what koditox.c did with it, so the
 * call handling can be tested without a network.
 */

#ifndef KODITOX_TEST_FAKE_TOX_H
#define KODITOX_TEST_FAKE_TOX_H

#include <stdbool.h>
#include <stdint.h>

#define FAKE_MAX_FRIENDS 16

// forget everything
void fake_reset(void);

// the name of a friend, NULL for a friend that toxcore does not know
void fake_set_friend_name(uint32_t friend_number, const char *name);

// make toxav_answer() fail
void fake_set_answer_fails(bool fails);

// make tox_new() fail with this error (a TOX_ERR_NEW value, 0 = no error)
void fake_set_new_error(int error);

// make toxav_new() fail
void fake_set_toxav_fails(bool fails);

// make tox_friend_add_norequest() fail
void fake_set_friend_add_fails(bool fails);

// the value that randombytes_random() returns next
void fake_set_random(uint32_t value);

// how often koditox answered, or hung up, the call of this friend
int fake_answer_count(uint32_t friend_number);
int fake_cancel_count(uint32_t friend_number);

#endif
