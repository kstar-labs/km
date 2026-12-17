/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "console.h"

static unsigned g_passed;
static unsigned g_failed;
static const char *g_failure_message;

void test_runner_reset(void)
{
    g_passed = 0;
    g_failed = 0;
    g_failure_message = NULL;
}

void test_runner_set_failure(const char *message)
{
    g_failure_message = message != NULL ? message : "unspecified failure";
}

void test_run(const char *name, test_fn_t fn)
{
    g_failure_message = NULL;

    if (fn()) {
        g_passed++;
        console_printf("[PASS] %s\n", name);
        return;
    }

    g_failed++;
    console_printf("[FAIL] %s: %s\n", name,
                   g_failure_message != NULL ? g_failure_message : "unspecified failure");
}

void test_runner_summary(void)
{
    console_printf("mem-lab: tests passed=%u failed=%u\n", g_passed, g_failed);
}

unsigned test_runner_passed(void)
{
    return g_passed;
}

unsigned test_runner_failed(void)
{
    return g_failed;
}
