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

static inline void arch_irq_enable(void)
{
    __asm__ volatile("sti" ::: "memory");
}

static inline bool arch_irq_enabled(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq\n\tpopq %0" : "=r"(flags));
    return (flags & (1ULL << 9)) != 0;
}

static inline uint64_t arch_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq\n\tcli\n\tpopq %0"
                     : "=r"(flags)
                     :
                     : "memory", "cc");
    return flags;
}

static inline void arch_irq_restore(uint64_t flags)
{
    __asm__ volatile("pushq %0\n\tpopfq"
                     :
                     : "r"(flags)
                     : "memory", "cc");
}

static inline void arch_cpu_relax(void)
{
    __asm__ volatile("pause" ::: "memory");
}

static inline void arch_halt(void)
{
    __asm__ volatile("hlt" ::: "memory");
}

#endif /* ARCH_X86_64_CPU_H */
