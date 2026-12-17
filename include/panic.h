/* SPDX-License-Identifier: MIT */

#ifndef PANIC_H
#define PANIC_H

#include "arg.h"
#include "km/types.h"

/*
 * 打印 "PANIC: ..." 并在 QEMU 测试设备上以失败状态终止。
 * 绝不返回。v0 没有栈展开；在 IRQ/异常处理中调用它是调用方的
 * 诊断路径，不是可恢复的错误。
 */
KM_NORETURN void panic(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

KM_NORETURN void panic_v(const char *fmt, va_list ap)
    __attribute__((format(printf, 1, 0)));

#endif /* PANIC_H */
