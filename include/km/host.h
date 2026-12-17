/* SPDX-License-Identifier: MIT */

#ifndef KM_HOST_H
#define KM_HOST_H

#include "km/types.h"

/*
 * 宿主提供给 km 核心的服务。
 *
 * 这是模块与宿主之间的最小边界：核心不能直接操作串口、CR3、TLB 或
 * CPU 寄存器。v0 只有下面四项；锁/中断、映射/TLB 等能力在后续阶段
 * 才加入，并且必须同样在这里写清上下文与失败契约。普通页表/嵌套页表
 * 的格式、根表几何和 TLB 指令属于架构后端（阶段 6/8），不是核心代码。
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

#endif /* KM_HOST_H */
