/* SPDX-License-Identifier: MIT */

#ifndef PLATFORM_H
#define PLATFORM_H

#include "km/types.h"

/*
 * 测试终止钩子。
 *
 * PLATFORM_EXIT_PASS/FAIL 是写入 QEMU isa-debug-exit 设备的值；QEMU 把
 * 值 V 转成进程退出状态 (V << 1) | 1。它只在带该设备的 QEMU 上存在，
 * 不是通用关机接口。
 */
#define PLATFORM_EXIT_PASS 0U
#define PLATFORM_EXIT_FAIL 1U

KM_NORETURN void platform_exit(uint32_t status);
KM_NORETURN void platform_halt(void);

#endif /* PLATFORM_H */
