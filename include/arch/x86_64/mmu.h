/* SPDX-License-Identifier: MIT */

#ifndef ARCH_X86_64_MMU_H
#define ARCH_X86_64_MMU_H

#include "km/mmu.h"
#include "km/types.h"

/*
 * mem-lab 底座使用的最小 x86_64 MMU 原语。
 *
 * 这里只放架构寄存器/指令封装；它们不属于 km 发布核心。
 */

static inline uint64_t arch_read_cr3(void)
{
    uint64_t value;

    __asm__ volatile("movq %%cr3, %0" : "=r"(value) :: "memory");
    return value;
}

static inline void arch_write_cr3(uint64_t root_pa)
{
    __asm__ volatile("movq %0, %%cr3" :: "r"(root_pa) : "memory");
}

static inline uint64_t arch_read_cr4(void)
{
    uint64_t value;

    __asm__ volatile("movq %%cr4, %0" : "=r"(value) :: "memory");
    return value;
}

static inline void arch_write_cr4(uint64_t value)
{
    __asm__ volatile("movq %0, %%cr4" :: "r"(value) : "memory");
}

static inline void arch_invlpg(uint64_t va)
{
    __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
}

static inline void arch_mmu_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

/* 真实本地 x86_64 4-level 激活/TLB 操作。 */
extern const struct km_mmu_ops arch_x86_64_native_mmu;

#endif /* ARCH_X86_64_MMU_H */
