/* SPDX-License-Identifier: MIT */

#include "km/host.h"

#include "arch/x86_64/cpu.h"
#include "arg.h"
#include "console.h"
#include "panic.h"

/*
 * v0 宿主服务实现。
 *
 * 目前没有任务、没有外部中断，所以日志只是同步串口输出。
 * 地址转换是恒等映射：底座在阶段 1 建立 0..1 GiB 的 identity map。
 * 核心不应依赖 PA == VA；这里只是当前宿主的实现。
 */

void km_host_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    console_vprintf(fmt, ap);
    va_end(ap);
}

KM_NORETURN void km_host_panic(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    panic_v(fmt, ap);
    va_end(ap);
}

void *km_host_phys_to_virt(uint64_t pa)
{
    return (void *)(uintptr_t)pa;
}

uint64_t km_host_virt_to_phys(const void *va)
{
    return (uint64_t)(uintptr_t)va;
}

uint64_t km_host_irq_save(void)
{
    return arch_irq_save();
}

void km_host_irq_restore(uint64_t flags)
{
    arch_irq_restore(flags);
}

void km_host_cpu_relax(void)
{
    arch_cpu_relax();
}

/*
 * 阶段 5a-1 是 BSP-only 宿主：还没有 AP/GS 每 CPU 区。
 * 真实 SMP 后，这两个值由底座按 CPU 身份提供。
 */
uint32_t km_host_cpu_id(void)
{
    return 0U;
}

uint32_t km_host_cpu_count(void)
{
    return 1U;
}
