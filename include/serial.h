/* SPDX-License-Identifier: MIT */

#ifndef SERIAL_H
#define SERIAL_H

/* COM1 上的 16550A，是 v0 唯一使用的输出设备。 */
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);

#endif /* SERIAL_H */
