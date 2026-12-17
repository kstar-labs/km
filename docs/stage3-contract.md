# 阶段 3 契约：order 物理页分配器（buddy）

> 状态：**已实现（2026-12-17）；13 项阶段 3 测试通过。**
> 关联：[学习计划](../MEM_LEARNING_PLAN.md)、
> [阶段 2 契约](stage2-contract.md)、
> [阶段 3 ADR](adr/0003-buddy-order-allocator.md)、
> [架构无关与内存虚拟化 ADR](adr/0002-arch-independent-memory-virtualization.md)。
>
> 公共接口以 [`include/km/buddy.h`](../include/km/buddy.h) 为准；实现见
> [`kernel/buddy.c`](../kernel/buddy.c)，测试见
> [`tests/buddy_tests.c`](../tests/buddy_tests.c)，过程记录见
> [阶段 3 日志](stage-logs/stage3-buddy.md)。

## 1. 范围

- 新增按 `2^order` 页管理的 buddy 分配器；
- 保留阶段 2 的 bitmap PMM，作为按“任意连续页数”分配的实现/对照；
- 不引入 zone、migratetype、watermark、compaction、per-CPU 缓存、NUMA；
- 不做 slab、页表、VMM 或内存虚拟化；这些属于后续阶段。

## 2. 公共 API

```c
km_status_t km_buddy_metadata_size(const struct km_buddy_config *config,
                                   size_t *out_bytes);
km_status_t km_buddy_init(struct km_buddy *buddy,
                          const struct km_buddy_config *config,
                          void *arena, size_t arena_size);
km_status_t km_buddy_reserve(struct km_buddy *buddy,
                             uint64_t start, uint64_t end, const char *tag);
km_status_t km_buddy_alloc(struct km_buddy *buddy, size_t order,
                           uint64_t *out_pa);
km_status_t km_buddy_free(struct km_buddy *buddy, uint64_t pa, size_t order);
km_status_t km_buddy_get_stats(const struct km_buddy *buddy,
                               struct km_buddy_stats *out);
km_status_t km_buddy_check(const struct km_buddy *buddy);
```

- `order` 最大值为 `KM_BUDDY_MAX_ORDER`（默认
  `KM_CONFIG_BUDDY_MAX_ORDER = 10`，编译期可覆盖）；
- `km_buddy_config.usable` 仍是原始可用区间，由 PMM 按 `KM_PAGE_SIZE`
  向内对齐、排序、合并；初始/运行时保留区的规则与阶段 2 相同；
- 使用不透明句柄 + 调用者 arena，显式 `km_status_t` + out 参数，PA 0 合法；
- 不访问/清零页内容，不依赖架构指令或宿主 direct map。

## 3. 语义

### 3.1 块与对齐

- order `o` 的块包含 `2^o` 页，大小为 `(1 << o) * KM_PAGE_SIZE`；
- 块起点物理地址必须按块大小对齐；
- 一次分配不能跨越归一化可用区间（不能跨空洞）；
- 只管理归一化区间内、未被初始/运行时保留的页。

### 3.2 分配策略（契约的一部分）

`km_buddy_alloc(buddy, order, &pa)`：

1. 在 `order >= 请求 order` 的自由块中，选择**最小的足够 order**；
2. 同一 order 内选择**物理地址最低**的块；
3. 若选中的块更大，逐级拆成两个 buddy：把上半块作为自由块放回，
   继续拆下半块，直到请求 order；
4. 返回的半块起点按请求块大小对齐，写入 `*pa`；
5. 找不到合适 order 返回 `KM_ERR_NOMEM`；`order > max`、空参数返回
   `KM_ERR_INVALID`；失败时不写 `*pa`。

策略是确定性的，测试依赖它构造拆分/合并序列。它不保证低地址整体最优，
也不提供 alloc hint。

### 3.3 自由块表示

- 元数据中每个 managed 页有一个字节标记：
  - 自由块起点：`0..KM_BUDDY_MAX_ORDER`，值就是该自由块的 order；
  - 已分配块起点：`0x80 | order`，把释放绑定到原分配块；
  - 其它页：`0xff`；
- 另有 used 位图（allocated 或 reserved）和 reserved 位图；
- 同一 order 的 buddy 在空闲时必须已经合并；自由块不跨范围边界或保留页；
- “free_area”在本实现中是标记数组，不是链表；因此“重复入表”在表示层
  不存在，`km_buddy_check()` 检查标记、位图、统计和最大合并性质。

### 3.4 分配/释放的所有权

- 释放必须传入**与原分配相同的 `pa` 和 `order`**；
- 释放会检查：块按大小对齐、完整落在 managed 区间、无保留页、起点有
  `0x80|order` 标记、块内页全是 allocated；
- 错误 order、子块、重复释放、非分配页都会返回 `KM_ERR_NOT_ALLOCATED`
  （错误优先级见 §3.7）；这比阶段 2 的“不记录分配大小”更强；
- 释放后清除 used 位、删除已分配标记、设置自由标记，并与同 order 的 buddy
  逐级合并，直到不能合并或达到 max order；
- 合并不能跨归一化范围，也不能吞并保留页。

### 3.5 保留区

- 初始保留区在初始化时标记，再构造自由块；初始条目必须 `start < end`；
- 运行时 `km_buddy_reserve` 允许与既有保留区重叠；不能覆盖已分配页；
- 新保留区可能切开自由块。实现会先标记保留页，再重建自由块结构；
  重建保留所有已分配块标记，不影响已分配 block 的边界/所有权；
- 容量、range、BUSY 的错误优先级与阶段 2 相同：
  `INVALID -> RANGE -> CAPACITY -> BUSY`；
- 每个成功的 reserve（含初始化条目）占一个记录槽；无 unreserve。

### 3.6 统计和不变量检查

`struct km_buddy_stats`：

- `managed_pages/free_pages/allocated_pages/reserved_pages`；
- `range_count/reserved_entry_count`；
- `free_blocks[KM_BUDDY_MAX_ORDER + 1]`：每个 order 的自由块数量。

恒有：

```text
managed = free + allocated + reserved
free    = sum(free_blocks[o] * 2^o, o = 0..KM_BUDDY_MAX_ORDER)
```

`km_buddy_check()` 还会检查：

- 位图与统计一致；
- 每个自由/已分配标记的 order、对齐、所在范围；
- 块内部页状态正确，标记之间无重叠；
- 自由块没有可合并的 buddy；
- `free_blocks[]` 与标记计数一致。

它是调试/测试接口，不修改状态；失败返回 `KM_ERR_INVALID`。

### 3.7 错误优先级

- alloc：`INVALID`（参数/order）→ `NOMEM`（无足够 order）；
- free：`INVALID`（参数/order/溢出）→ `ALIGN` → `RANGE` →
  `RESERVED` → `NOT_ALLOCATED`（标记或页状态不对）；
- reserve：`INVALID` → `RANGE` → `CAPACITY` → `BUSY`；
- 初始化/元数据：参数、无可用页、保留区非法、容量不足按对应错误返回；
- 所有错误路径不修改状态（失败时 init 还会把 `buddy->state` 置 NULL）。

## 4. 与阶段 2 的对比

保持一致：

- 使用同一个 `km_memmap_iter` 归一化算法和 `km_status_t`；
- 同样的 arena/不透明句柄、初始/运行时保留区模型、显式 out 参数、PA 0 合法；
- `managed = free + allocated + reserved` 的统计恒等式；
- 不访问页内容、不依赖架构/宿主 direct map、单核无锁边界。

阶段 3 新增/不同：

| 主题 | 阶段 2 `km_pmm` | 阶段 3 `km_buddy` |
|---|---|---|
| 分配单位 | 任意 `pages` 连续页 | `2^order` 页 |
| 空闲结构 | 位图 + 线性扫描 | order 标记数组 + 双位图 + 拆分/合并 |
| 释放校验 | 记录页分配状态，不记录分配大小 | 标记绑定原 order/块，拒绝错误 order/子块/重复释放 |
| 分配策略 | 低地址 first-fit | 最小足够 order → 最低地址；拆下半块 |
| 运行时保留 | 标位图，不改变空闲结构 | 重建自由块结构，保留已分配标记 |
| 统计 | 基础页计数 | 额外 `free_blocks[order]` + `km_buddy_check()` |
| 元数据 | 约 2 个位图 | 额外 1 字节/页 order 标记 |

`km_pmm` 保留为精确页数分配的基线；`km_buddy` 是后续 slab/VM 更可能使用的
order 分配器。是否在更高层提供统一 page-allocator 接口，留到后续阶段决定。

## 5. 元数据与 arena

arena 内布局（16 字节对齐）：

```text
state | ranges | orders[N bytes] | used bitmap | reserved bitmap | reserved records
```

- `N` 是归一化后 managed 页数；
- `orders` 每页 1 字节，used/reserved 位图各 `ceil(N/8)` 字节；
- 元数据约 `1.25 * N` 字节，另有范围表/保留表/状态开销；
- 为支持真实 256 MiB boot map 的 buddy 集成，底座 `BOOT_ARENA_SIZE` 从
  64 KiB 扩为 **256 KiB**；真实 boot map 测试要求元数据小于该 arena。

## 6. 测试矩阵（13 项）

| 测试 | 覆盖 |
|---|---|
| `buddy.metadata-size` | 元数据大小、arena、初始大块 order 和统计 |
| `buddy.init-errors` | NULL/容量/对齐/非法配置/空保留区/state 置空 |
| `buddy.alloc-split-coalesce` | 逐级拆分、最小足够 order、逐级合并、OOM、错误 order |
| `buddy.range-boundaries` | 多范围/空洞、不能跨范围合并、底层碎片化 OOM |
| `buddy.initial-reserved` | 初始保留区切分自由块、唯一页统计、保留页保护 |
| `buddy.fragmentation` | 空闲页总数足够但 order 3 无块时返回 NOMEM |
| `buddy.reserve` | 运行时保留、重叠、容量满、重建后的自由块/分配 |
| `buddy.reserve-busy` | 保留区覆盖已分配块、释放与重建共存 |
| `buddy.free-errors` | 错误 order/内部页/对齐/越界/重复释放/未初始化句柄 |
| `buddy.zero-address` | PA 0 的 order 0/order 3 分配释放 |
| `buddy.multiple-instances` | 两个 buddy 实例互不影响 |
| `buddy.stress` | 固定 seed 混合 order 压力、shadow、统计/checker、最终最大合并 |
| `buddy.boot-map` | QEMU 真实 boot map + 保留候选 + 256 KiB 底座 arena 集成 |

测试使用小型合成地图；OOM 通过小型地图/碎片场景构造，不在真实 256 MiB
上耗尽内存。

## 7. 当前限制

- 单核、无锁、非 IRQ（阶段 5 再定义并发/per-CPU）；
- 没有 zone/migratetype/watermark/compaction/reclaim/per-CPU pageset；
- 没有 free list/alloc hint；分配搜索和运行时 reserve 重建都需要扫描元数据；
- 没有 unreserve、内存热插拔、NUMA；
- 不能为不同用途预留 zone/migratetype；
- `km_buddy` 与 `km_pmm` 两套 API 暂时并列，尚未统一为公共 page-allocator
  ops；后续阶段再决定接口。
