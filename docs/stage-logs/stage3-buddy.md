# 阶段 3 日志：order 物理页分配器（buddy）

- 日期：2026-12-17
- 状态：**完成**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 3 契约](../stage3-contract.md)、
  [阶段 3 ADR](../adr/0003-buddy-order-allocator.md)

## 1. 协作方式

延续阶段 2 的协作更新：**AI 写实现，学习者审查/验收**。本阶段的契约、测试、
实现和文档均由 AI 编写。

## 2. 实现内容

- 新公共头 `include/km/buddy.h`、实现 `kernel/buddy.c`；
- 与阶段 2 的 bitmap PMM 并存，不替换 `km_pmm`：
  - `km_pmm`：任意连续页数、位图；
  - `km_buddy`：`2^order` 页、buddy 拆分/合并、order 统计；
- 新增编译期配置 `KM_CONFIG_BUDDY_MAX_ORDER`（默认 10）；
- arena 元数据：`state | ranges | orders[N] | used bitmap | reserved bitmap |
  reserved records`，16 字节对齐，约 1.25 B/page；
- 每页 order 标记：自由块起点记 order、已分配块起点记 `0x80|order`、
  其它记 `0xff`；释放绑定原 order/块，拒绝错误 order、子块、重复释放；
- 分配策略：最小足够 order，再取该 order 最低地址；拆分时保留上半块，
  继续拆下半块；不跨范围、不跨保留页；
- 释放检查对齐/范围/保留页/标记/页状态后逐级合并，最多到 max order；
- 运行时 reserve 标记保留页并重建自由块结构，保留已分配标记；
- 新增公共 `km_buddy_check()`，完整扫描并验证标记、位图、统计、最大合并；
- 为真实 boot map 集成，`BOOT_ARENA_SIZE` 从 64 KiB 扩到 256 KiB。

## 3. 测试

`make test-buddy` 的 13 项全部通过：

```text
[PASS] buddy.metadata-size
[PASS] buddy.init-errors
[PASS] buddy.alloc-split-coalesce
[PASS] buddy.range-boundaries
[PASS] buddy.initial-reserved
[PASS] buddy.fragmentation
[PASS] buddy.reserve
[PASS] buddy.reserve-busy
[PASS] buddy.free-errors
[PASS] buddy.zero-address
[PASS] buddy.multiple-instances
[PASS] buddy.stress
[PASS] buddy.boot-map
mem-lab: tests passed=13 failed=0
mem-lab: PASS
```

同时：

- `make test-pmm`：15 项通过（阶段 2 回归）；
- `make test`：底座 8 项通过；
- `make check-core-independence`：通过；
- `make test-all` 已包含 `test-buddy`；
- 当前沙箱仍无法打开 `/dev/kvm`，测试在 TCG 下完成。

## 4. 发现的问题

- 13 项实现后首次运行时 12/13 通过；`buddy.free-errors` 失败，原因是测试自身
  在“先合法释放、把整个范围合并回 order 3”之后又期望对同一页执行成功 free。
  错误信息为 `free after error cases failed`。修正为“错误路径后重新分配 order 0
  再释放”，验证错误没有破坏状态；没有改弱实现期望。
- 由于阶段 3 每页需要 1 字节标记，256 MiB boot map 的元数据约 82 KiB，
  原 64 KiB 底座 arena 不够；`BOOT_ARENA_SIZE` 扩为 256 KiB，阶段 2 的 boot
  测试和底座测试仍通过。
- 实现中没有用 `free_area[order]` 链表，而是用标记数组避免重复入表和链表
  元数据；`km_buddy_check()` 用标记/位图/计数交叉检查补偿可观测性。

## 5. 当前限制

- 单核、无锁、非 IRQ；
- 无 zone、migratetype、watermark、compaction、reclaim、per-CPU pageset；
- 无 alloc hint/free list，分配和 reserve 重建是扫描实现；
- 无 unreserve、热插拔、NUMA；
- 两套页分配 API 暂时并存，尚无统一 page-allocator ops；
- 不能为不同用途预留 zone。

## 6. 下一步

阶段 4：slab/kmalloc；先写 size class、slab、对象 freelist、partial/full/empty、
大对象回退和错误指针/double-free 的契约/测试，再实现。阶段 4 需要先确定
使用 `km_buddy` 作为页分配后端，还是抽象统一层；当前建议优先基于 `km_buddy`。
