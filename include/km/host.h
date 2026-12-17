/* SPDX-License-Identifier: MIT */

#ifndef KM_HOST_H
#define KM_HOST_H

#include "km/types.h"

/*
 * 宿主提供给 km 核心的服务。
 *
 * 这是模块与宿主之间的最小边界：核心不能直接操作串口、CR3、TLB 或
 * CPU 寄存器。阶段 5 起增加中断保存/恢复、当前 CPU 身份和 CPU 数量；
 * 映射/TLB 指令属于架构后端（阶段 6/8），不在核心。
 *
 * 并发服务约定：
 *  - irq_save() 返回本次调用前的可恢复标志，并保证返回时本 CPU 中断
 *    已关闭；irq_restore(flags) 只能在同一 CPU、同一嵌套层配平；
 *    不要求把标志存进锁对象；
 *  - cpu_relax() 只用于自旋等待，可被实现成 arch 的 pause/yield；
 *  - cpu_id() 返回当前 CPU 的逻辑编号，必须 < KM_MAX_CPUS；
 *  - cpu_count() 返回当前 online 的逻辑 CPU 数，至少为 1；
 *    本阶段 BSP-only 宿主返回 1/0，真实 SMP 由底座在 5a-2 接入。
 *
 * 约定：
 *  - km_host_panic() 不返回；
 *  - km_host_log() 只是诊断输出，不参与正确性；
 *  - phys_to_virt()/virt_to_phys() 只保证对模块自己的内存有效，宿主
 *    必须保证它的 direct-map（或 v0 的恒等映射）覆盖这些页。
 */

KM_NORETURN void km_host_panic(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

void km_host_log(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

void *km_host_phys_to_virt(uint64_t pa);
uint64_t km_host_virt_to_phys(const void *va);

uint64_t km_host_irq_save(void);
void km_host_irq_restore(uint64_t flags);
void km_host_cpu_relax(void);
uint32_t km_host_cpu_id(void);
uint32_t km_host_cpu_count(void);

#endif /* KM_HOST_H */
