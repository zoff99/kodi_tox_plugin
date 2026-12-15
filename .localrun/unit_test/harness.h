/*
 * Very small test harness, no framework needed.
 *
 * A test is a function without arguments that uses CHECK(). main() runs the
 * tests with RUN_TEST() and returns test_summary().
 */

#ifndef KODITOX_TEST_HARNESS_H
#define KODITOX_TEST_HARNESS_H

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// a test that runs longer than this is taken as hanging and gets killed
#define TEST_TIMEOUT_SECONDS 60

// colors: only on a terminal. NO_COLOR turns them off, FORCE_COLOR turns them on
#define COLOR_GREEN  "\033[32m"
#define COLOR_RED    "\033[31m"
#define COLOR_BOLD   "\033[1m"
#define COLOR_OFF    "\033[0m"

#define MAX_LISTED_FAILURES 64

static const char *g_failed_names[MAX_LISTED_FAILURES];
static int g_failed_checks = 0;
static int g_failed_tests = 0;
static int g_run_tests = 0;

static int use_color(void)
{
    if (getenv("NO_COLOR") != NULL)
    {
        return 0;
    }
    return getenv("FORCE_COLOR") != NULL || isatty(STDOUT_FILENO);
}

// the word in green or red, for example "[ OK ]"
static void print_status(int ok, const char *test)
{
    const char *color = ok ? COLOR_GREEN : COLOR_RED;
    const char *word = ok ? "[ OK ]" : "[FAIL]";

    if (use_color())
    {
        printf("%s%s%s %s\n", color, word, COLOR_OFF, test);
    }
    else
    {
        printf("%s %s\n", word, test);
    }
}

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
            if (g_failed_tests < MAX_LISTED_FAILURES)                  \
            {                                                          \
                g_failed_names[g_failed_tests] = #test;                \
            }                                                          \
            g_failed_tests++;                                          \
            print_status(0, #test);                                    \
        }                                                              \
        else                                                           \
        {                                                              \
            print_status(1, #test);                                    \
        }                                                              \
    } while (0)

// prints the result of this program and returns the exit code for main().
// If TEST_TOTALS_FILE is set, one line "name run failed" is added to that
// file, the Makefile uses it for the total
static int test_summary(const char *program)
{
    int color = use_color();
    const char *start = "";
    const char *end = color ? COLOR_OFF : "";

    if (color)
    {
        start = (g_failed_tests == 0) ? COLOR_GREEN : COLOR_RED;
    }

    printf("%s%s: %d tests, %d passed, %d failed%s\n", start, program,
           g_run_tests, g_run_tests - g_failed_tests, g_failed_tests, end);

    const char *totals_path = getenv("TEST_TOTALS_FILE");
    if (totals_path != NULL)
    {
        FILE *totals = fopen(totals_path, "a");
        if (totals != NULL)
        {
            fprintf(totals, "%s %d %d\n", program, g_run_tests, g_failed_tests);
            for (int i = 0; i < g_failed_tests && i < MAX_LISTED_FAILURES; i++)
            {
                fprintf(totals, "FAILED %s %s\n", program, g_failed_names[i]);
            }
            fclose(totals);
        }
    }
    return (g_failed_tests == 0) ? 0 : 1;
}

#endif
