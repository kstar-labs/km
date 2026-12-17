/* SPDX-License-Identifier: MIT */

#ifndef CONSOLE_H
#define CONSOLE_H

#include "arg.h"
#include "km/types.h"

/*
 * console 输出发往 COM1（QEMU -serial）。
 *
 * v0 没有任务、没有外部中断，console 只在单核的同步上下文里使用，
 * 因此没有锁。阶段 5 引入 SMP/IRQ 后，必须在公共输出入口重新定义
 * 串行化契约，而不能假设这里永远不需要锁。
 *
 * 支持 %% %c %s %d %u %x %p，整数长度修饰符 l、ll、z。
 * 不支持宽度、精度和标志；使用它们就是 bug。
 */
void console_init(void);
void console_write(const char *s);
void console_putc(char c);

void console_vprintf(const char *fmt, va_list ap)
    __attribute__((format(printf, 1, 0)));
void console_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* CONSOLE_H */
