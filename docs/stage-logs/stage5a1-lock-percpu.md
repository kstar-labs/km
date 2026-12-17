# 阶段 5a-1 日志：并发原语与 BSP per-CPU 接口

- 日期：2026-12-17
- 状态：**5a-1 完成；阶段 5 其余部分待做**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 5 契约](../stage5-contract.md)、
  [5a-1 ADR](../adr/0008-spinlock-host-concurrency.md)

## 1. 用户请求

用户确认开始阶段 5，并要求把复杂的阶段 5 拆成可逐步实现的子步骤。先做
并发原语和 per-CPU 接口，不伪造 SMP/TLB 完成。

## 2. 拆分

```text
5a-1  host IRQ/CPU + spinlock + per-CPU 索引      本轮
5a-2  SMP 底座（CPU 枚举/LAPIC/AP trampoline）
5b-1  PMM/buddy/slab 加锁与 SMP 压力
5b-2  页表 map/unmap/range 并发与锁
5c    per-CPU 页/slab 缓存
5d    per-CPU TLB 批次/shootdown 接口
```

## 3. 实现内容

- 宿主 port 增加：
  - `km_host_irq_save/restore`；
  - `km_host_cpu_relax`；
  - `km_host_cpu_id/count`；
  - x86_64 底座实现 `arch_irq_save/restore/enable/enabled` 和
    `arch_cpu_relax`。
- 核心增加：
  - `include/km/spinlock.h`、`kernel/spinlock.c`；
  - 编译器原子 spinlock + acquire/release；
  - `lock_irqsave/unlock_irqrestore`；
  - `include/km/cpu.h`、`kernel/cpu.c`；
  - `KM_MAX_CPUS`、`KM_DEFINE_PERCPU`、`KM_THIS_CPU`。
- 测试增加：
  - `tests/concurrency_tests.c`；
  - `make test-concurrency`：3 项；
  - `selftest=concurrency`。

本轮宿主明确是 BSP-only：`km_host_cpu_id()=0`、`km_host_cpu_count()=1`，
且没有 APIC/AP 启动。它提供真实接口和测试，但不是 SMP 实现。

## 4. 测试结果

```text
[PASS] lock.spinlock-basic
[PASS] lock.irqsave
[PASS] cpu.bsp-identity
mem-lab: tests passed=3 failed=0
mem-lab: PASS
```

`test-concurrency` 在 QEMU TCG 下单 BSP 运行。IRQ 测试会在 PIC 已屏蔽、
APIC 未启用的窗口中短暂开 IF；因此它验证 save/restore 的 IF 语义和嵌套，
不验证互斥或中断处理。

## 5. 关键决定

- 锁对象不保存 IRQ flags；flags 由调用者局部保存；
- 不引入抢占计数/调度器依赖；
- 先用编译器原子，避免依赖 `kt` 或架构内联锁实现；
- per-CPU 先使用编号 + 固定数组约定，不建立 GS 段；
- 5a-1 不宣称 SMP 完成，真正的并发竞争测试推迟到 5a-2/5b；
- TLB 批次/shootdown 不在本步伪造，放到 5d。

## 6. 下一步

**5a-2：SMP 底座**。需要：

- CPU 发现（ACPI MADT 或明确受限的 QEMU 枚举策略）；
- xAPIC/x2APIC 选择与 LAPIC 初始化；
- AP trampoline、初始化栈、每 CPU 身份；
- AP online 同步与最小 SMP 测试；
- 之后才能开始 5b 的分配器加锁和并发压力。

## 7. 当前限制

- 只有 BSP，`cpu_count=1`；
- 没有外部中断/APIC，`snapshot` 的 IF 测试不能验证中断路径；
- PMM/buddy/slab/页表全部仍为无锁单核实现；
- 没有 per-CPU 缓存或 TLB 状态/shootdown。
