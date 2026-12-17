/* SPDX-License-Identifier: MIT */

#include "km/spinlock.h"

#include "km/host.h"

static void spinlock_require(km_spinlock_t *lock, const char *what)
{
    if (lock == NULL)
        km_host_panic("km: %s on NULL spinlock", what);
}

void km_spinlock_init(km_spinlock_t *lock)
{
    spinlock_require(lock, "init");
    __atomic_store_n(&lock->value, 0U, __ATOMIC_RELEASE);
}

void km_spinlock_lock(km_spinlock_t *lock)
{
    spinlock_require(lock, "lock");

    /*
     * test-and-test-and-set：先在本地读，锁忙时用 cpu_relax 减少缓存
     * 总线压力；交换成功才获得锁。
     */
    while (__atomic_exchange_n(&lock->value, 1U, __ATOMIC_ACQUIRE) != 0U) {
        while (__atomic_load_n(&lock->value, __ATOMIC_RELAXED) != 0U)
            km_host_cpu_relax();
    }
}

void km_spinlock_unlock(km_spinlock_t *lock)
{
    spinlock_require(lock, "unlock");
    __atomic_store_n(&lock->value, 0U, __ATOMIC_RELEASE);
}

void km_spinlock_lock_irqsave(km_spinlock_t *lock, uint64_t *flags)
{
    spinlock_require(lock, "lock_irqsave");
    if (flags == NULL)
        km_host_panic("km: lock_irqsave on NULL flags");

    *flags = km_host_irq_save();
    km_spinlock_lock(lock);
}

void km_spinlock_unlock_irqrestore(km_spinlock_t *lock, uint64_t flags)
{
    spinlock_require(lock, "unlock_irqrestore");
    km_spinlock_unlock(lock);
    km_host_irq_restore(flags);
}
