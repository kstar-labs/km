# ADR 0012：显式 `km_vmalloc` VA 层

- 日期：2026-12-17
- 状态：采用；已随 km 0.3.0 实现
- 关联：[`km_vmalloc` 契约](../vmalloc-contract.md)、
  [阶段 6d 契约](../stage6d-contract.md)

## 背景

阶段 6 已有页表格式、walk、单页/范围 map-unmap、根表生命周期、真实激活、
本地 TLB/BBM 和跨 CPU shootdown。还需要一个把“连续 VA、非连续物理页、guard 页、
释放”串起来的内核侧层，且不把它做成任务/用户进程 VMA。

## 决策

1. 新增可选 `km_vmalloc` 模块，独立于 `km_pgtable`/`km_page_provider`，但运行在
   它们之上；不增加必需 host port，不依赖 kt。
2. **根表归宿主**：调用者把 `km_pgtable` root 和页表页回调交给 vmalloc；模块不
   拥有/销毁根表，避免在共享内核地址空间和独立地址空间之间偏向一种模型。
3. **叶页由 `km_page_provider` 提供**：逐页 order 0 申请，物理页可以不连续。
4. **VA 用宿主提供的位图做 first-fit**：metadata 由宿主提供并保持有效，模块不
   分配堆内存；分配/释放由宿主串行化。
5. **每次分配末尾保留 guard 页**：guard 不映射，也不计入返回的 size；释放时
   同时清除 guard 的保留位。
6. **free 采用显式 (va, size) 并做严格校验**：检查位图、起始边界、数据页映射和
   guard 未映射；不保存额外分配记录，保持结构和内存占用最小。
7. **TLB 回调必须在归还叶页前完成**：`page_ops->flush_tlb` 非空；SMP 宿主必须
   把它实现为包含 shootdown 的刷新。km 不在这里实现 IPI/锁。
8. 不做用户 VMA、缺页/COW、swap、文件映射和大页 vmalloc；这些属于后续可选项。

## 备选方案

- **让 `km_vmalloc` 自己拥有根表**：会限制共享内核页表或独立地址空间的用法，
  不采用。
- **分配元数据用内部堆**：与 km 的无隐式分配、宿主提供存储原则不一致，不采用。
- **复用 `km_page_cache` 存叶页**：vcache 是缓存/回收层，不负责 VA/guard/页表
  映射与释放顺序；不采用。
- **把 VMA/缺页引入本阶段**：需要任务/用户态/异常返回/COW，面向阶段 7 的可选
  项目，不采用。

## 后果

- 阶段 6 的 vmalloc 基础可独立测试和复用；宿主负责锁、根表生命周期和
  shootdown 策略；
- VA 分配是 O(页数) 位图扫描，first-fit；适合当前学习/验证规模，不是高性能
  vmalloc 实现；
- 实现简单但 free 要求调用者传准范围；误传会被校验拒绝；
- cache 属性、NUMA、按需分页和大页 vmalloc 保留为后续工作。
