/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "arch/x86_64/cpu.h"
#include "km/cpu.h"
#include "km/host.h"
#include "km/spinlock.h"

static KM_DEFINE_PERCPU(uint32_t, cpu_slots);

static bool test_spinlock_basic(void)
{
    km_spinlock_t lock = KM_SPINLOCK_INIT;

    arch_irq_disable();
    km_spinlock_init(&lock);
    km_spinlock_lock(&lock);
    TEST_CHECK(!arch_irq_enabled(), "spinlock unexpectedly enabled interrupts");
    km_spinlock_unlock(&lock);
    km_spinlock_lock(&lock);
    km_spinlock_unlock(&lock);

    /* 锁处于未持有状态；再次初始化后仍可使用。 */
    TEST_CHECK(lock.value == 0U, "spinlock remained held after unlock");
    km_spinlock_init(&lock);
    km_spinlock_lock(&lock);
    km_spinlock_unlock(&lock);
    return true;
}

static bool test_spinlock_irqsave(void)
{
    km_spinlock_t lock = KM_SPINLOCK_INIT;
    uint64_t flags = 0;
    uint64_t outer_flags;
    uint64_t inner_flags;
    bool enabled;

    km_spinlock_init(&lock);

    arch_irq_enable();
    /* BSP v0 的 PIC 被屏蔽且没有 APIC/timer 中断源，这里只短暂打开 IF。 */
    km_spinlock_lock_irqsave(&lock, &flags);
    enabled = arch_irq_enabled();
    arch_irq_disable();
    TEST_CHECK(!enabled, "lock_irqsave did not disable interrupts");

    km_spinlock_unlock_irqrestore(&lock, flags);
    enabled = arch_irq_enabled();
    arch_irq_disable();
    TEST_CHECK(enabled, "unlock_irqrestore did not restore interrupts");

    /* 宿主 save/restore 必须支持嵌套：内层恢复不能提前打开 IF。 */
    arch_irq_enable();
    outer_flags = km_host_irq_save();
    inner_flags = km_host_irq_save();
    km_host_irq_restore(inner_flags);
    enabled = arch_irq_enabled();
    arch_irq_disable();
    TEST_CHECK(!enabled, "nested irq restore enabled interrupts early");

    km_host_irq_restore(outer_flags);
    enabled = arch_irq_enabled();
    arch_irq_disable();
    TEST_CHECK(enabled, "outer irq restore did not restore interrupts");
    return true;
}

static bool test_cpu_bsp_identity(void)
{
    uint32_t id;
    uint32_t count;

    arch_irq_disable();
    id = km_cpu_id();
    count = km_cpu_count();
    TEST_CHECK(KM_MAX_CPUS > 0U, "KM_MAX_CPUS is zero");
    TEST_CHECK(id < KM_MAX_CPUS, "current CPU id exceeds KM_MAX_CPUS");
    TEST_CHECK(count >= 1U && count <= KM_MAX_CPUS, "CPU count is invalid");
    TEST_CHECK(id < count, "current CPU id is not online");

    cpu_slots[id] = 0x5A5A5A5AU;
    TEST_CHECK(KM_THIS_CPU(cpu_slots) == 0x5A5A5A5AU,
               "per-CPU array indexing did not reach the current CPU slot");
    cpu_slots[id] = 0U;
    return true;
}

void concurrency_tests_run(void)
{
    test_run("lock.spinlock-basic", test_spinlock_basic);
    test_run("lock.irqsave", test_spinlock_irqsave);
    test_run("cpu.bsp-identity", test_cpu_bsp_identity);
}
