# ADR 0003：buddy 作为独立的 order 物理页分配器

- 日期：2026-12-17
- 状态：**采用（阶段 3）**；待学习者审查
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 3 契约](../stage3-contract.md)、
  [独立模块 ADR](0001-standalone-module.md)、
  [架构无关 ADR](0002-arch-independent-memory-virtualization.md)

## 背景

阶段 2 的 bitmap PMM 已能按任意连续页数分配，并覆盖了初始/运行时保留区和
统计语义。阶段 3 的目标是理解 buddy 的 order、拆分、合并、边界和碎片。
阶段 4 的 slab 以及后续页表/VM 更自然地在页分配器上按 order 取页。

阶段 2 的接口不能直接替换成 buddy：调用者按任意页数 `pages` 分配和释放，
而 buddy 的释放必须知道 order；若用“向上取整到 order”实现，会需要额外记录
分配大小/浪费统计，语义与阶段 2 的 `km_pmm` 不一致。

## 决策

1. **新增 `km_buddy`，保留 `km_pmm`。** `km_pmm` 继续作为“任意连续页数”
   的 bitmap 基线；`km_buddy` 是 order 分配器。两者共享归一化算法、status、
   arena/保留区模型和统计恒等式，但实例状态/API 独立。
2. **公共 API 以 order 为单位**；`KM_BUDDY_MAX_ORDER` 编译期配置，默认 10。
3. **空闲块用页标记数组表示，不用 `free_area[order]` 链表。** 每页 1 字节
   标记 + used/reserved 位图；自由块/已分配块都只在起点做标记。这样元数据
   约 1.25 B/page，且能把释放绑定到原 order/块；代价是分配搜索和运行时
   reserve 重建需要扫描。
4. **确定性分配策略**：选最小足够 order，再选该 order 最低地址块；拆分时保留
   上半块、继续拆下半块。
5. **释放必须传入原 block 和 order。** 标记不匹配、子块、重复释放都拒绝；
   释放后逐级与 buddy 合并，不跨范围/保留页。
6. **运行时 reserve 通过重建自由块实现。** 保留页标位图后重建自由标记，
   保留已分配标记；保证已分配 block 不受影响。
7. **提供 `km_buddy_check()` 调试/测试接口**，验证标记、位图、统计和最大合并。
8. **为 boot map 集成扩大底座 arena**：`BOOT_ARENA_SIZE` 从 64 KiB 调到
   256 KiB。

## 后果

- 模块增加两套页分配 API；阶段 4 slab 可选择 `km_buddy`；未来若需要统一的
  page-allocator ops，需要再设计一层接口；
- 元数据随页数线性增长（~1.25 B/page），256 MiB boot map 需要扩大底座 arena；
- 分配、释放和 reserve 重建有扫描成本；没有 alloc hint/free list 优化；
- 阶段 2 的“精确连续页数”语义保留，buddy 不提供任意页数分配；
- 继承阶段 2 的边界：单核、无锁、无 zone/compaction/reclaim/per-CPU/NUMA；
- 不访问页内容、不清零，继续满足架构无关和“只做内存抽象”的约束。

## 待定

- 最终发布是否保留两个页分配器，或让 slab/上层通过统一接口选择；
- 是否需要 free list / per-order 位图以降低扫描成本；
- 阶段 5 的并发/per-CPU 如何在 `km_buddy` 上引入。
