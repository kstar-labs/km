/* SPDX-License-Identifier: MIT */

#ifndef TRAP_H
#define TRAP_H

#include "km/types.h"

/*
 * x86_64 异常帧。exception.S 的布局：
 *   r15..r8, rbp, rdi, rsi, rdx, rcx, rbx, rax,
 *   vector, error_code, rip, cs, rflags, rsp, ss
 *
 * CPU 不压错误码的向量由桩压入哑值 0，因此所有向量帧布局统一。
 */
struct trap_frame {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rbp;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rbx;
    uint64_t rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

#define TRAP_VECTOR_BREAKPOINT 3U

void idt_init(void);
void trap_dispatch(struct trap_frame *frame);

/* #BP 只用于验证 IDT/返回路径；计数由本文件提供。 */
uint64_t trap_breakpoint_hits(void);

#endif /* TRAP_H */
