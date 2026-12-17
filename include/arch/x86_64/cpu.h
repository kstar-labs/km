/* SPDX-License-Identifier: MIT */

#ifndef ARCH_X86_64_CPU_H
#define ARCH_X86_64_CPU_H

#include "km/types.h"

static inline uint64_t arch_read_cr2(void)
{
    uint64_t value;

    __asm__ volatile("movq %%cr2, %0" : "=r"(value));
    return value;
}

static inline void arch_irq_disable(void)
{
    __asm__ volatile("cli" ::: "memory");
}

static inline void arch_halt(void)
{
    __asm__ volatile("hlt" ::: "memory");
}

#endif /* ARCH_X86_64_CPU_H */
