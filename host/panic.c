/* SPDX-License-Identifier: MIT */

#include "panic.h"

#include "console.h"
#include "platform.h"

KM_NORETURN void panic_v(const char *fmt, va_list ap)
{
    console_write("\nPANIC: ");
    console_vprintf(fmt, ap);
    console_write("\n");
    platform_exit(PLATFORM_EXIT_FAIL);
}

KM_NORETURN void panic(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    panic_v(fmt, ap);
    va_end(ap);
}
