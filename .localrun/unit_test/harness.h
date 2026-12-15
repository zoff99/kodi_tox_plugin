/*
 * Very small test harness, no framework needed.
 *
 * A test is a function without arguments that uses CHECK(). main() runs the
 * tests with RUN_TEST() and returns test_summary().
 */

#ifndef KODITOX_TEST_HARNESS_H
#define KODITOX_TEST_HARNESS_H

#include <stdio.h>
#include <unistd.h>

// a test that runs longer than this is taken as hanging and gets killed
#define TEST_TIMEOUT_SECONDS 60

static int g_failed_checks = 0;
static int g_failed_tests = 0;
static int g_run_tests = 0;

#define CHECK(condition)                                               \
    do                                                                 \
    {                                                                  \
        if (!(condition))                                              \
        {                                                              \
            printf("  %s:%d: CHECK failed: %s\n",                      \
                   __FILE__, __LINE__, #condition);                    \
            g_failed_checks++;                                         \
        }                                                              \
    } while (0)

#define RUN_TEST(test)                                                 \
    do                                                                 \
    {                                                                  \
        int failed_before = g_failed_checks;                           \
        alarm(TEST_TIMEOUT_SECONDS);                                   \
        test();                                                        \
        alarm(0);                                                      \
        g_run_tests++;                                                 \
        if (g_failed_checks != failed_before)                          \
        {                                                              \
            g_failed_tests++;                                          \
            printf("[FAIL] %s\n", #test);                              \
        }                                                              \
        else                                                           \
        {                                                              \
            printf("[ OK ] %s\n", #test);                              \
        }                                                              \
    } while (0)

// returns the exit code for main()
static int test_summary(void)
{
    printf("%d tests, %d failed\n", g_run_tests, g_failed_tests);
    return (g_failed_tests == 0) ? 0 : 1;
}

#endif
