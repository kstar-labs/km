/* SPDX-License-Identifier: MIT */

#ifndef KM_SPINLOCK_H
#define KM_SPINLOCK_H

#include "km/types.h"

/*
 * 非递归自旋锁。
 *
 * 约定：
 *  - 锁字段只表达 0/1，acquire/release 由核心实现；
 *  - spin_lock 不关中断；如果锁可能在 IRQ 路径中被取得，调用者必须使用
 *    irqsave 版本，否则同 CPU 的 IRQ 会在持锁时死锁；
 *  - IRQ 标志由调用者局部保存，不放进锁对象，避免不同 CPU 的标志串台；
 *  - 不关抢占/不做优先级继承/不支持递归；
 *  - 自旋期间只执行 cpu_relax，不睡眠、不调用宿主阻塞服务。
 */
typedef struct km_spinlock {
    uint32_t value;
} km_spinlock_t;

#define KM_SPINLOCK_INIT { .value = 0U }

void km_spinlock_init(km_spinlock_t *lock);
void km_spinlock_lock(km_spinlock_t *lock);
void km_spinlock_unlock(km_spinlock_t *lock);
void km_spinlock_lock_irqsave(km_spinlock_t *lock, uint64_t *flags);
void km_spinlock_unlock_irqrestore(km_spinlock_t *lock, uint64_t flags);

#endif /* KM_SPINLOCK_H */
