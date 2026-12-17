/* SPDX-License-Identifier: MIT */

#ifndef ARCH_X86_64_FAULT_PROBE_H
#define ARCH_X86_64_FAULT_PROBE_H

#include "km/types.h"

/*
 * 测试用缺页探针。
 *
 * arch_fault_probe_read64() 正常读取 *addr 到 *out 并返回 false；若访问触发
 * 已被 trap_arm_page_fault() 武装的 #PF，trap 会跳到 resume 标签，函数返回
 * true。调用者必须让 *out 指向有效内存。
 *
 * 这些是 mem-lab 底座的测试辅助代码，不属于 km 发布核心。
 */
bool arch_fault_probe_read64(const volatile uint64_t *addr, uint64_t *out);
void arch_fault_probe_read64_resume(void);

#endif /* ARCH_X86_64_FAULT_PROBE_H */
