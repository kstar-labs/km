# ADR 0008：锁用编译器原子，IRQ/CPU 身份走宿主 port

- 日期：2026-12-17
- 状态：**采用（阶段 5a-1）**；待学习者审查
- 关联：[阶段 5 契约](../stage5-contract.md)、
  [5a-1 日志](../stage-logs/stage5a1-lock-percpu.md)

## 背景

阶段 5 需要并发基础。当前底座仍是单 BSP，没有 APIC/AP 启动、没有 per-CPU
段；模块要求架构无关，核心不能直接写 `cli/sti`、GS 或 LAPIC 寄存器。用户
要求先把阶段 5 拆开做，避免把 SMP 启动、锁、分配器改造和 per-CPU 缓存混在
一次改动里。

## 决策

1. **阶段 5 拆成 5a-1/5a-2/5b/5c/5d。** 5a-1 只做并发接口和 BSP 语义；真实
   SMP 放 5a-2；分配器/页表锁放 5b；per-CPU 缓存放 5c；TLB 批次和 shootdown
   接口放 5d。
2. **spinlock 在当前核心用编译器原子实现。** acquire 用 0→1 原子交换，
   release 用 release store；自旋使用宿主 `cpu_relax`。这样核心不写架构
   指令，也不依赖调度器/kt 原子接口。
3. **IRQ 保存/恢复走宿主 port。** 核心不写 `cli/sti`；`irq_save` 返回标志，
   `irq_restore` 恢复。允许嵌套，标志保存在调用者局部变量，不放进锁对象，
   避免不同 CPU/嵌套层串台。
4. **不引入抢占计数。** 当前没有任务/调度器；锁只解决 CPU 并发和 IRQ 重入
   的最低基础。以后加入抢占时再单独设计，不在本阶段偷偷加。
5. **当前 CPU 身份也走宿主 port。** 核心用 `km_cpu_id()` 和固定长度
   `KM_MAX_CPUS` 数组。这样核心不依赖 x86 GS/LAPIC，5a-2 的 x86 底座可在
   AP 上设置自己的 CPU 身份；接口保持 BSP-only 时返回 0/1，不伪造 SMP。
6. **5a-1 不建立 per-CPU GS 段。** `KM_DEFINE_PERCPU`/`KM_THIS_CPU` 只是数组
   索引约定，真正的每 CPU 状态由 5a-2/5c 填充。当前 CPU id/count 的宿主实现
   是明确的 BSP-only stub。
7. **TLB 不在本步伪造。** 5a-1 不创建 TLB 状态或 shootdown 调用；5d 只定义
   per-CPU 批次/通知接口，真实失效指令需要页表激活阶段验证。

## 后果

- 核心获得可测试的自旋锁和 IRQ-safe 锁接口；当前单核测试只能验证语义，
  不能验证互斥或 SMP 正确性。
- 5a-2 可以在不改核心 API 的情况下替换 host 实现，让 AP 拥有真实 ID/count。
- PMM/buddy/slab/页表仍然是无锁单核实现；在所有锁接入和 SMP 压力测试完成前
  ，阶段 5 不算完成。
- 需要在后续加锁时补锁顺序、IRQ 上下文、统计口径/远端释放契约。
- 当前 `KM_MAX_CPUS` 可配置，但 BSP-only 宿主只返回 1 个 CPU。 
