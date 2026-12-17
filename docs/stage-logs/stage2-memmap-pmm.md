# 阶段 2 日志：内存地图 + bitmap 物理页分配器

- 日期：2026-12-17
- 状态：**完成**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 2 契约](../stage2-contract.md)、
  [架构无关与内存虚拟化 ADR](../adr/0002-arch-independent-memory-virtualization.md)

## 1. 协作方式变化

阶段 2 开始时契约、公共头、测试和桩由 AI 编写。根据用户随后明确的
“你写实现 我看就行”，本阶段由 **AI 完成实现，学习者负责审查/验收**。
原学习模式（学习者先写、AI 审查）仍可在后续阶段切回。

## 2. 实现内容

### 2.1 内存地图归一化

- `include/km/memmap.h` 的 `km_memmap_normalize()`；
- `kernel/memmap_internal.h` 中的内部迭代器 `km_memmap_iter`，同时被公共
  normalize 和 PMM 的 metadata 规划/初始化使用，避免两套归一化算法漂移；
- 输入为可用 RAM 的半开字节区间；按 `KM_PAGE_SIZE` 向内取整；去重、排序、
  合并重叠/相邻区间；不分配临时数组；
- 输出容量按**最终合并后的区间数**判断，不要求等于 raw 数量；
- 空输入合法；`start > end` 为 `KM_ERR_INVALID`；无完整页的区间忽略。

### 2.2 PMM

`kernel/pmm.c`：

- arena 元数据布局（16 字节对齐）：
  `state | 归一化范围表 | used bitmap | reserved bitmap | 保留记录表`；
- `km_pmm_metadata_size()` 与 `km_pmm_init()` 共用 plan/layout 计算，保证
  “返回大小可用、更小失败”；
- used/reserved 双位图：used 表示分配或保留，reserved 单独标记保留，释放时能
  区分 `KM_ERR_RESERVED` 与 `KM_ERR_NOT_ALLOCATED`；
- 归一化范围表记录 `base_page`，所有操作在 managed 页上做线性页号访问；
- 分配搜索策略：**低地址优先 first-fit**，不跨归一化范围，没有 alloc hint；
- 初始化/运行时保留区共用记录表，向外对齐，支持重叠；容量不足返回
  `KM_ERR_CAPACITY`，覆盖已分配页返回 `KM_ERR_BUSY`；
- 初始化先完成配置校验/元数据规划，再填充范围和位图，最后应用初始保留区；
  失败时句柄的 `state` 为 NULL；
- 不访问页内容、不清零、不依赖宿主 direct map 或任何架构指令；
- 为配合调用者以字节 arena 作为内部对象存储，构建加入
  `-fno-strict-aliasing`。

### 2.3 契约细节修正

- 配置中的初始保留区条目和运行时 `km_pmm_reserve()` 一样要求
  `start < end`（`start >= end` 为 `KM_ERR_INVALID`），每个条目占一个记录槽；
  相应说明已同步到 `include/km/pmm.h` 和阶段 2 契约；
- 其他 API 行为与阶段 2 契约一致；测试期望没有放宽。

## 3. 测试

`make test-pmm` 的 15 项全部通过：

```text
[PASS] pmm.memmap-normalize
[PASS] pmm.metadata-size
[PASS] pmm.init-errors
[PASS] pmm.basic-alloc-free
[PASS] pmm.raw-map
[PASS] pmm.reserved-exclusion
[PASS] pmm.free-errors
[PASS] pmm.reserve-overlap
[PASS] pmm.reserve-busy
[PASS] pmm.reserve-errors
[PASS] pmm.initial-reserved-overlap
[PASS] pmm.zero-address
[PASS] pmm.multiple-instances
[PASS] pmm.stress
[PASS] pmm.boot-map
mem-lab: tests passed=15 failed=0
mem-lab: PASS
```

同时：

- `make test`：底座 8 项通过；
- `make test-fallback`、`make test-negative`、`make test-exception`：通过；
- `make test-all` 现在包含 `test-pmm`，全部通过；
- `make check-core-independence` 通过；
- 真实 boot map 集成测试（QEMU 提供的 9 个 E820 区间、保留候选）通过；
- 当前沙箱仍无法打开 `/dev/kvm`，测试继续在 TCG 下验证。

## 4. 发现的问题

- 第一次运行 `test-pmm` 时 14/15 通过，`pmm.raw-map` 报
  “normalized stats are wrong”。定位为**测试夹具遗漏**：该测试的 raw 区间缺少
  `[A+4P, A+5P)`，归一化后只有 5 页（3 + 2），而测试期望 6 页（4 + 2）。
  补上区间后 15 项全部通过；实现没有为通过测试而改弱任何断言。
- 实现初期比较了“用 raw/out 同时排序”的简单方案和“用迭代器只产出合并组”的
  方案；最终选了后者，这样 `out_capacity` 表示最终输出容量，不需要为排序准备
  raw_count 大小的临时数组。迭代器由阶段 2 后续 PMM 复用。

## 5. 当前限制

- 单核、无锁、非 IRQ（阶段 5 再定义并发/per-CPU）；
- 分配为无 hint 的 first-fit，扫描开销与范围大小相关；
- 不记录分配时的 pages，释放子区间/错误 pages 属于调用者违约；
- 不清零页内容；
- 不支持 unreserve、内存热插拔/收缩、NUMA、回收；
- 元数据大小随 `reserved_capacity` 和归一化页数增长；arena 需要 host 计算/提供。

## 6. 下一步

- 阶段 3：buddy 物理页分配器；
- 先写契约与测试（order、拆分/合并、边界、碎片/OOM/invariant checker），
  再实现；
- 继承阶段 5 再引入并发/per-CPU；阶段 3 仍保持单核契约。
