# 阶段 2 契约：内存地图 + bitmap 物理页分配器

> 状态：**已实现（2026-12-17）；15 项阶段 2 测试通过。**
> 关联：[学习计划](../MEM_LEARNING_PLAN.md)、[知识地图](knowledge-map.md)、
> [架构无关/内存虚拟化 ADR](adr/0002-arch-independent-memory-virtualization.md)。
>
> 这份文档是阶段 2 的公共契约摘要；具体逐条规则以
> [`include/km/status.h`](../include/km/status.h)、
> [`include/km/memmap.h`](../include/km/memmap.h)、
> [`include/km/pmm.h`](../include/km/pmm.h) 为准。
> 核心实现在 [`kernel/memmap.c`](../kernel/memmap.c)、
> [`kernel/pmm.c`](../kernel/pmm.c)；测试在
> [`tests/pmm_tests.c`](../tests/pmm_tests.c)；过程记录见
> [阶段 2 日志](stage-logs/stage2-memmap-pmm.md)。

## 1. 范围

- **2a 内存地图**：主机把 boot 内存地图筛成“可用 RAM”区间；核心把它们做
  页对齐、排序、合并、去重，输出可管理的页区间。
- **2b bitmap PMM**：在归一化后的可用区间上维护页状态，支持连续页分配、
  释放、初始/运行时保留、统计。
- 单核、非 IRQ 上下文；阶段 2 没有锁，也不实现 SMP。
- 核心架构无关：不 include `arch/`、`host/`、`kt/`，不假设 PA == VA，
  不触碰页内容，不依赖宿主 direct map。
- 不做：buddy/order、slab、SMP、per-CPU、回收、页预清零、分配大小追踪。

## 2. 文件与 API

新增公共头：

- `include/km/status.h`：`km_status_t` 与错误语义；
- `include/km/memmap.h`：`struct km_mem_range`、`km_memmap_normalize()`；
- `include/km/pmm.h`：配置、保留区、统计、`struct km_pmm` 与 PMM API。

API 摘要：

```c
km_status_t km_memmap_normalize(const struct km_mem_range *raw, size_t raw_count,
                                struct km_mem_range *out, size_t out_capacity,
                                size_t *out_count);

km_status_t km_pmm_metadata_size(const struct km_pmm_config *config, size_t *out_bytes);
km_status_t km_pmm_init(struct km_pmm *pmm, const struct km_pmm_config *config,
                        void *arena, size_t arena_size);
km_status_t km_pmm_reserve(struct km_pmm *pmm, uint64_t start, uint64_t end,
                           const char *tag);
km_status_t km_pmm_alloc_pages(struct km_pmm *pmm, size_t pages, uint64_t *out_pa);
km_status_t km_pmm_free_pages(struct km_pmm *pmm, uint64_t pa, size_t pages);
km_status_t km_pmm_get_stats(const struct km_pmm *pmm, struct km_pmm_stats *out);
```

测试运行：

```sh
make
make test-pmm    # 15 项 pmm.* 全部 [PASS]，最终 mem-lab: PASS
```

`make test-all` 已包含 `test-pmm`。

## 3. 关键设计决定（待你审查）

### 3.1 输入：主机筛出 usable 区间

- `KM_PAGE_SIZE` 是构建配置（当前 x86_64 底座为 4 KiB），核心不硬编码 4096。
- `km_memmap_normalize()` 的输入是**可用 RAM 的字节区间**，不是平台类型枚举；
  E820 的 reserved/ACPI 等不可用区间由主机排除。这样核心不绑定 E820/Multiboot。
- 区间统一为半开 `[start, end)`；输入可乱序、可重叠、可不页对齐。
- 对齐规则：**向内取整**（start 向上、end 向下）；部分落在区间外的页不管理。
- 去重/合并后输出严格递增、非重叠、非相邻的区间。
- 两缓冲区不得重叠；容量不足返回 `KM_ERR_CAPACITY`；`start > end` 为
  `KM_ERR_INVALID`；`start == end` 忽略；空输入合法，输出 0 个区间。

### 3.2 PMM 接收 raw 区间并内部归一化

`km_pmm_config.usable` 接收原始可用区间（不要求已归一化）；PMM 使用与
`km_memmap_normalize()` 相同的语义。为什么这样：

- 宿主可以直接把 boot map 交给 PMM，减少两步 API 的耦合；
- 同时保留 `km_memmap_normalize()` 作为 2a 的独立、可测试抽象。

两者必须产生一致的结果：`pmm.raw-map` 测试会用乱序、重叠、非对齐输入检查
PMM 的 `range_count` 和连续分配边界。

### 3.3 实例、arena 与不透明状态

- `struct km_pmm` 是调用者持有的句柄，只有一个不透明的 `state` 指针；
  实际状态放在调用者提供的 arena 内，PMM 不做任何动态分配。
- arena 必须 `KM_PMM_ARENA_ALIGN`（16）对齐；`km_pmm_init()` 失败时把
  `pmm->state` 置 NULL。
- `km_pmm_metadata_size(config)` 返回该配置所需的 arena 大小；`init` 要求
  `arena_size >=` 该值。具体布局由实现决定，测试只依赖“返回大小足够、
  更小则失败”。
- 支持多实例；每个实例有自己的 arena，互不影响。

### 3.4 页状态、统计与不变量

- `managed_pages`：归一化可用区间的总页数（包含保留页）。
- `reserved_pages`：被至少一个保留记录覆盖的 managed 页数（重叠只计一次）。
- `free_pages`、`allocated_pages`：当前空闲/已分配页数。
- 恒有 `managed_pages == free + allocated + reserved`。
- `range_count` 与 `reserved_entry_count` 是可观测的归一化/保留记录数。
- 分配成功才写入 `*out_pa`；失败时输出不变。物理地址 0 合法，**不能用 0
  当失败哨兵**（`pmm.zero-address`）。
- PMM 不读写页内容；新分配页不清零。需要清零的调用者自己处理。

### 3.5 分配

- 请求必须在**同一个归一化可用区间**内连续，且页都不是保留页；
- 具体搜索策略（first-fit/next-fit/hint）由你定，契约不保证地址；
- 找不到连续块返回 `KM_ERR_NOMEM`（即使总空闲页足够，碎片化也可能返回
  NOMEM，这是允许的）；
- `pages == 0`、输出指针为空、`pages * KM_PAGE_SIZE` 溢出返回
  `KM_ERR_INVALID`。

### 3.6 释放

- `pa` 页对齐；`pages > 0`；乘加溢出为 `KM_ERR_INVALID`；
- 整段必须在 managed 区间内（不能跨空洞）→ `KM_ERR_RANGE`；
- 含保留页 → `KM_ERR_RESERVED`；
- 含非已分配页 → `KM_ERR_NOT_ALLOCATED`（重复释放走这里）；
- **整段原子**：任何错误都不动位图/统计；
- PMM 不记录分配时的页数；调用者必须按 alloc 的原样 `(pa, pages)` 释放。
  释放子区间不会被识别为错误，但会违反调用者契约；这条限制写入阶段日志。

### 3.7 保留区

- `km_pmm_config.reserved` 在初始化时应用；`km_pmm_reserve()` 支持运行时新增。
- 区间向外对齐；完整区间必须落在 managed 页内，否则 `KM_ERR_RANGE`；
- 初始化条目和运行时 reserve 都要求 `start < end`，空/反转区间是 `KM_ERR_INVALID`。
- 重叠预留允许，唯一页只计一次；每次成功（含初始化条目）的 reserve 占一个记录槽；
  容量（`reserved_capacity`）不足返回 `KM_ERR_CAPACITY`，即使区间已经全部保留；
- 覆盖已分配页返回 `KM_ERR_BUSY`；失败不改变状态、不消耗容量；
- 没有 unreserve；保留页到实例生命周期结束都保持保留。tag 是静态字符串指针，
  可为 NULL，PMM 不复制字符串。

### 3.8 错误优先级

- free：`INVALID/ALIGN -> RANGE -> RESERVED -> NOT_ALLOCATED`；
- reserve：`INVALID -> RANGE -> CAPACITY -> BUSY`；
- 分配：参数/溢出 → `INVALID`；找不到连续块 → `NOMEM`；
- 配置/元数据：参数、`usable` 无页、容量不足等按头文件注释的对应错误返回。
- 测试不会依赖未定义的错误优先级；如果契约需要调整，先改头文件和测试。

## 4. 测试矩阵（15 项）

| 测试 | 覆盖 |
|---|---|
| `pmm.memmap-normalize` | 乱序/重叠/相邻/非对齐区间、向内对齐、容量不足、反转区间、空输入 |
| `pmm.metadata-size` | 所需大小、指定大小初始化、初始统计、范围数/记录数 |
| `pmm.init-errors` | NULL、容量不足、未对齐 arena、失败清空 state、非法配置/无可用页/保留区越界/空保留条目 |
| `pmm.basic-alloc-free` | 单页/多页/整段分配、对齐、非重叠、NOMEM、失败不改 out、零页/溢出 |
| `pmm.raw-map` | PMM 内部归一化、跨空洞不可分配/不可释放 |
| `pmm.reserved-exclusion` | 初始保留页不被分配、保留页释放被拒绝、碎片场景 |
| `pmm.free-errors` | 分配不重叠、混合已分配/空闲整段拒绝、重复释放、未对齐、越界、溢出 |
| `pmm.reserve-overlap` | 非对齐 reserve、重叠/完全重叠/部分重叠、免费页转保留、容量满 |
| `pmm.reserve-busy` | reserve 覆盖已分配页返回 BUSY 且不消耗槽位；覆盖空闲页成功 |
| `pmm.reserve-errors` | 跨空洞、越界、空区间、反转、容量 0 |
| `pmm.initial-reserved-overlap` | 初始化保留区重叠时唯一页只计一次 |
| `pmm.zero-address` | PA 0 的分配/释放（不使用 0 哨兵） |
| `pmm.multiple-instances` | 多实例状态独立 |
| `pmm.stress` | 固定 seed 1000 轮 alloc/free，shadow 状态模型、每轮统计校验、保留页不被触碰 |
| `pmm.boot-map` | 用 QEMU 真实 boot 内存地图 + 保留候选初始化，真实地图集成验证 |

测试使用小型合成地图，OOM 不依赖耗尽真实 256 MiB。保留页/跨空洞/统计
不变量都通过公共 API 验证，不读取 PMM 内部字段。

## 5. 实现落点（已完成）

- `kernel/memmap.c`：`km_memmap_normalize()` 和内部迭代器；不分配临时数组，
  用扫描方式选下一个合并组，支持输出容量小于 raw_count 但足够容纳最终结果；
- `kernel/pmm.c`：元数据规划、arena 布局、归一化范围表、used/reserved 双位图、
  保留记录表、分配/释放/统计；`km_memmap_iter` 由 memmap.c 与 pmm.c 共用，
  避免两份归一化算法漂移；
- 元数据布局（arena，16 字节对齐）：
  `state | 归一化范围表 | used bitmap | reserved bitmap | 保留记录表`；
- 分配策略：**低地址优先 first-fit**，没有 alloc_hint；一次分配不能跨越归一化
  范围。复杂度主要取决于搜索扫描的页数，后续 buddy/slab 阶段再优化；
- 初始化时传入的保留区条目要求 `start < end`（否则 `KM_ERR_INVALID`），并和运行时
  reserve 共用记录表/容量；
- 构建新增 `-fno-strict-aliasing`：调用者的 arena 是字节缓冲，内部按结构体
  布局使用它。

## 6. 实现记录与限制

- `make test-pmm`：15 passed；`make test-all`：全部通过；
- 已知限制（阶段 2 契约范围内）：单核无锁、无 unreserve、无 hotplug、不记录
  分配大小、不清零页内容、first-fit 无 hint、无内存热插拔/收缩；
- 测试夹具修复：`pmm.raw-map` 原本漏了 `[A+4P,A+5P)`，导致期望 6 页而实际只有
  5 页；补上区间后与“归一化后为 [A+P,A+5P) + [A+20P,A+22P)，6 页”的预期一致；
- 完整实现、失败和验证记录见 [阶段 2 日志](stage-logs/stage2-memmap-pmm.md)。

## 7. 已采用的 API 决策

1. PMM 接收 raw usable 区间并内部归一化，同时公开 `km_memmap_normalize()`；
2. 实例用 `struct km_pmm { void *state; }` + arena，而不是把内部字段暴露给调用者；
3. 初始/运行时保留区用统一记录表，有显式 `reserved_capacity`，无 unreserve；
4. 分配/释放使用显式 `km_status_t` + out 参数，不使用 0 哨兵；
5. PMM 不清零页内容、不记录分配大小；
6. 错误的优先级和 `KM_ERR_*` 的具体映射。
