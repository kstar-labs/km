/* SPDX-License-Identifier: MIT */

/*
 * 缺页探针：正常路径返回 0 并写回读取值；trap 恢复到 resume 标签时返回 1。
 * 调用栈上的返回地址不变，因此 resume 可以直接 ret 回 C 调用者。
 */
.section .text
.code64

.globl arch_fault_probe_read64
.type arch_fault_probe_read64, @function
arch_fault_probe_read64:
    movq (%rdi), %rax
    movq %rax, (%rsi)
    xorl %eax, %eax
    ret
.size arch_fault_probe_read64, . - arch_fault_probe_read64

.globl arch_fault_probe_read64_resume
.type arch_fault_probe_read64_resume, @function
arch_fault_probe_read64_resume:
    movl $1, %eax
    ret
.size arch_fault_probe_read64_resume, . - arch_fault_probe_read64_resume

.section .note.GNU-stack, "", @progbits
