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

// how often koditox answered, or hung up, the call of this friend
int fake_answer_count(uint32_t friend_number);
int fake_cancel_count(uint32_t friend_number);

#endif
