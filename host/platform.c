/* SPDX-License-Identifier: MIT */

#include "platform.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"

/* QEMU isa-debug-exit：写入 32 位值 V，QEMU 以 (V << 1) | 1 退出。 */
#define QEMU_DEBUG_EXIT_PORT 0xF4U

KM_NORETURN void platform_exit(uint32_t status)
{
    outl(QEMU_DEBUG_EXIT_PORT, status);
    platform_halt();
}

KM_NORETURN void platform_halt(void)
{
    for (;;) {
        arch_irq_disable();
        arch_halt();
    }
}
