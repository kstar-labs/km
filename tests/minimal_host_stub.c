/* SPDX-License-Identifier: MIT */

#include "km.h"

void km_host_log(const char *fmt, ...)
{
    (void)fmt;
}

KM_NORETURN void km_host_panic(const char *fmt, ...)
{
    (void)fmt;
    for (;;) {
    }
}

void *km_host_phys_to_virt(uint64_t pa)
{
    return (void *)(uintptr_t)pa;
}

uint64_t km_host_virt_to_phys(const void *va)
{
    return (uint64_t)(uintptr_t)va;
}
