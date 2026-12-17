# MEM 学习计划：从物理页到可复用的内存模块

> 2026-12-17。本文件是 mem-lab 的主入口。新会话先读本文件；需要概念时读
> `docs/knowledge-map.md`；需要对照 Avatar 代码时读
> `docs/avatar-next-mm-reading.md`。**当前代码和测试优先于旧文档。**
>
> **当前进度：阶段 0–4、6a/6b/6c/6d 和 vmalloc 已完成（km 0.3.0，tag
>`km-0.3.0`）：真实激活、本地 TLB/#PF 负向、BBM、跨 CPU shootdown、vmalloc
>和 4/8 CPU 验证通过；阶段 5 进行中：km 无锁 + STB 单头，`km_page_cache` 与
>per-CPU 页缓存/OOM 回收通过；buddy/slab SMP、去锁负向、页表并发和 per-CPU
>slab 仍待做。**
> **最终目标：阶段 8 内存虚拟化（架构无关的 stage-2/EPT/G-stage 内存侧支持）。**
>
> 已确认的方向：模块名 `km`；**架构无关**；**只做内存抽象，不做 VMM/vCPU**；
> **km 不依赖 kt**。mem-lab 是 km 的独立开发/单核测试底座；阶段 5 的并发验证在
> `task_lab_demo/kt-demo` 中用 kt 作为宿主完成。协作方式：原学习模式由学习者
> 写核心、AI 审查；**2026-12-17 用户明确阶段 2 起由 AI 写实现、学习者审查/验收**
> （学习模式可随时切回）。

## 0. 一句话目标

用 x86_64 + QEMU/KVM 搭一个独立于 `kt` 的实验底座；从 boot 内存地图和物理页
分配器开始，逐层实现页分配器、slab、虚拟内存，最终把核心做成一个可被其它裸机
内核嵌入的**架构无关**内存模块 `km`（公共前缀 `km_`）。最后一个阶段（阶段 8）
是**内存虚拟化**：为 stage-2/EPT/NPT/G-stage 提供架构无关的内存侧支持。

目的不是造一个操作系统，而是把 kernel 里最容易“看起来会、实际会写错”的内存
不变量写成代码、断言和测试；架构相关的页表格式和 CPU 指令只能出现在后端/port。

## 1. 范围与非目标

### 1.1 主线做的（阶段 0–8）

- x86_64 + QEMU/KVM 独立实验底座（boot、串口、异常、内存地图、测试协议）；
- boot 内存地图与物理页分配器：bitmap 版本，再升级到 buddy；
- 内核堆：slab 风格分配器，提供 `kmalloc`/`kfree` 风格接口；
- 虚拟内存：页表、direct map、vmalloc、TLB；
- **架构无关的核心**：公共 API、内存管理、所有权、锁、失败语义不绑定 x86；
  页表格式/TLB/嵌套翻译通过后端/port 提供；页大小等属主属性可配置；
- **最终阶段（阶段 8）内存虚拟化**：guest 物理内存、二级地址翻译后端、
  按需缺页映射、TLB 失效、并发缺页与所有权；
- 每层的契约、不变量、统计、失败路径、负向测试和压力测试；
- 核心模块可独立发布：公共头 + 实现，不依赖 `kt`、不依赖实验底座的启动代码；
- 最后提供最小宿主示例和 release/link 检查（形式参考 task-lab，但不照抄）。

### 1.2 当前明确不做

- 任务、调度器、等待队列：task-lab/kt 已经覆盖；mem-lab 不依赖它，也不重做；
- Ring 3、用户进程、syscall、fork/exec、信号；
- 文件系统、网络、设备驱动；
- 完整 VMM：vCPU 运行循环、VM-exit/EL2/H-ext decode、设备模拟、guest 启动和
  调度属于宿主/VMM；本模块只提供内存虚拟化的内存侧支持（见阶段 8）；
- 完整内存回收：page cache、LRU、reclaim、swap、OOM killer；
- NUMA、cgroup、memory hotplug、CMA、zswap、KSM；
- Linux 内核模块（`insmod` 的 `.ko`）——除非以后单独开一条 Linux API 实验线；
- 多条架构的实验底座：先 x86_64；模块核心从第一天架构无关，阶段 8 至少用
  一个真实后端验证；其它架构后端按需增加，不在主线里承诺三架构同时实现；
- 生产级性能优化（per-CPU、批量、锁竞争优化放到正确的阶段，不提前混入）；
- 复制 avatar-next 的整套内存实现。它只作为参考，核心自己写。

用户地址空间（VMA、缺页、COW）在知识地图里讲清楚，但**不是核心模块发布的前置
条件**。它依赖用户态和任务模型，适合以后单独开项目。

## 2. 工程边界与硬约束

### 2.1 三层边界

| 层 | 计划位置 | 内容 | 是否随模块发布 | 允许依赖 |
|---|---|---|---|---|
| 模块核心 | `include/km/`、`kernel/` | 页分配、slab、页表/VM 等可复用实现 | 是 | 自己的头文件、宿主 port |
| 实验底座 | `arch/x86_64/`、`host/` | boot、串口、异常、测试入口、宿主 port 实现 | 否 | x86_64 硬件、模块公共头 |
| 测试与文档 | `tests/`、`docs/`、`tools/` | QEMU harness、测试、学习记录 | 部分随仓库 | 模块公共头、底座 |

**核心边界**：`kernel/` 不能 include `kt/`、`arch/`、`host/` 的私有头。需要宿主
提供的能力都通过一个明确的 port 头文件（名字在阶段 1 定）暴露；底座去实现它。

**独立发布**：只用 `include/km/` + `kernel/` 加最小宿主 stub 就能编译、链接，
证明它不是“藏着一个 task-lab 的模块”。

**架构后端**：页表格式、TLB 指令、嵌套页表（stage-2/EPT/G-stage）属于架构相关
实现，只能通过后端接口进入核心。后端是由宿主提供还是随模块发布、放在哪个目录，
在阶段 6/8 前确认（见 ADR 0002）；无论哪种，核心不出现 #ifdef ARCH 或 PTE 位定义。

### 2.2 硬规则

1. **不依赖 kt。** 不 include、不复制 kt 的调度/锁实现；锁和中断语义由 mem-lab
   自己的 port 边界定义。
2. **不假设 PA == VA。** 模块内部处理物理地址时，不直接用物理地址当指针。需要
   访问页内容时走宿主的 direct-map 转换 port；实验底座早期使用恒等映射，但
   这个事实不能泄漏进核心 API 的契约。
3. **不隐藏分配。** 分配器的元数据全部来自宿主在初始化时提供的 arena（或等价
   的显式输入）。模块不能在自己的分配路径里再调用自己来分配元数据。
4. **分配器优先可实例化。** 状态在调用者提供的对象里，便于用很小的假内存做
   OOM、边界和随机测试；全局单例只能是“宿主选择的实例”。
5. **错误必须显式。** 非法参数、越界、重复释放、保留区释放、容量不足都必须
   返回失败；不能返回半成功或静默 no-op。失败路径不能先改一半账本再报错。
6. **锁与上下文写进契约。** 每个公共 API 必须说明：是否可在 IRQ 上下文调用、
   是否会睡眠（本项目预期不会）、持有什么锁、调用者需不需要关中断、所有权是否
   转移。
7. **映射不等于所有权。** 页表里出现某个物理页，不代表 unmap 时可以释放它。
   共享页、设备页、页表页各有所有权规则，必须在 PTE 语义或 API 契约里写清楚。
8. **TLB 是正确性的一部分。** 撤销/修改映射后，不能把页还给分配器就完事；
   必须让旧翻译失效，必要时跨 CPU shootdown。不能靠“应该不会再访问了”。
9. **先单核正确，再显式加并发。** 阶段 2–4 的契约明确是单核；阶段 5 再引入
   SMP、锁、中断和 per-CPU，不能在中途悄悄加锁或偷偷变 SMP。
10. **契约先于实现。** 公共头的改动先看；没有契约、调用点、测试、失败路径的
    API 不算完成。测试期望在没有说明和确认时不能改弱。
11. **注释只写契约和不显然的为什么。** 不写实现流水账、临时状态、会过期的行号。
12. **证据优先。** “应该没问题”不算结论；给命令、日志、不变量、删掉保护后
    预期会失败的测试。
13. **架构差异只在后端/port。** 核心不 include `arch/`、`host/`、`kt/`，不写死
    x86 PTE/EPT 位、CR3/VTTBR/hgatp、INVEPT/TLBI/hfence 指令；页大小、物理宽度、
    表项几何等走配置或后端接口。`make check-core-independence` 必须通过。
14. **内存虚拟化是内存侧支持，不是完整 VMM。** 模块提供 guest 物理内存、二级
    翻译、缺页映射、TLB、所有权与失败语义；vCPU/VM-exit/设备模拟在宿主，除非
    范围明确扩大。阶段 8 的真实后端/验证环境在进入该阶段前确认。

## 3. 核心心智模型（详细见 knowledge-map）

先记住四个问题，再记 API：

1. 这块内存归谁？**物理页、映射、内容所有者是三件事。**
2. 它现在是什么形式？物理页？内核虚拟地址？某个页表里的映射？设备可见地址？
3. 什么事件负责释放它？谁核对“没有映射、没有引用、不是保留区”？
4. 如果这一步失败，已经改掉的账本怎么恢复？

需要始终对上的账：

- 物理页有三个状态：**存在不等于被管理，被管理不等于空闲**；
- 任何时刻：`managed = free + allocated + reserved`（或者把 `reserved` 明确定义
  为 `allocated` 的子集，但必须有唯一口径）；
- 保留页永远不能出现在分配结果里；
- 已映射的页不能在仍有可能被访问时还给分配器；
- 每次释放都必须验证所有权和状态，失败时状态不变。

分配器的一般流程：

```text
find free -> mark/claim -> 更新元数据与统计 -> 返回或失败
```

释放是逆过程，但顺序不同：

```text
验证范围/所有权/状态 -> 先在记账上认领（不半途改） -> 撤销映射/引用 -> 归还
```

## 4. 阶段路线

| 阶段 | 主题 | 你的核心工作 | AI 侧 | 验收关键词 |
|---|---|---|---|---|
| 0 | 知识地图与路线 | 阅读、问答、确认方向 | 文档与阅读指南 | 能回答 checkpoint |
| 1 | 独立实验底座 v0 | 审查底座与边界 | boot/串口/IDT/内存地图/测试协议 | 启动、明确 PASS/FAIL |
| 2 | 内存地图 + bitmap PMM | 内存地图归一化、保留区、分配/释放 | 契约、负向测试、压力测试 | 账本、整笔拒绝、无泄漏 |
| 3 | buddy 页分配器 | split/coalesce/order、统计 | 不变量检查、碎片与 OOM 测试 | 合并正确、无重复页 |
| 4 | slab/kmalloc | size class、slab 生命周期、freelist | 指针、对齐、OOM、泄漏、损坏测试 | 对象复用正确、可验证 |
| 5 | 并发与 per-CPU | 锁/中断安全、per-CPU 页缓存/对象缓存 | SMP 底座、并发压力、竞态审查 | 删掉锁/中断保护测试会失败 |
| 6 | 虚拟内存 | 页表遍历、映射/撤销、TLB、vmalloc | 页表测试、故障回滚、VA 泄漏检查 | 翻译正确、TLB 正确、无页表泄漏 |
| 7（可选） | 页生命周期/用户地址空间 | 引用计数、VMA/缺页/COW（之后再说） | 概念与对照实验 | 共享与释放语义正确 |
| 8（最终） | 内存虚拟化 | guest 内存、二级页表后端、缺页映射、TLB | mock 后端、结构测试、并发/失败注入、架构边界检查 | guest RAM 映射正确、并发缺页无重复、无泄漏 |

### 阶段 1：独立实验底座 v0（AI 搭建，你审查）——已完成

**目标**：能跑、能观察、失败得清楚。底座不是学习目标，但它必须可信任、可替换。

**内容**（细节见 `docs/base-design.md` 提案）：

- QEMU/KVM、x86_64 Multiboot1 加载、长模式、初期恒等映射；
- COM1 串口、`panic`、基本 IDT 异常处理；
- 解析 Multiboot 内存地图并打印；保留内核映像、boot info、元数据 arena；
- QEMU `isa-debug-exit` 测试退出、超时、日志；
- 模块公共 port 的最小宿主实现；
- 暂时没有调度器、定时器、SMP、任何堆分配。

**验收**：

- `make`、`make test` 能跑，成功/失败/挂死有不同且明确的结果；
- 能打印并校验内存范围，保留区不会进入可用集合；
- 异常能带着基本现场停下，而不是静默重启；
- 模块核心的 port 边界在代码里真实存在，而不是口头约定。

**不做**：memmap 归一化 API（阶段 2）、PMM、锁、SMP。

**状态**：已完成（2026-12-17）。实现、测试、KVM/TCG 差异和启动阶段发现的问题
见 `docs/stage-logs/stage1-base-v0.md` 与 `docs/base-design.md`。

### 阶段 2：内存地图 + bitmap 物理页分配器

**先写契约**，至少回答：

- 范围语义：半开区间、页对齐、可用/保留；
- 元数据从哪里来、容量不足怎么报；
- 分配返回物理地址还是页帧号；失败如何表示；
- reserve 的所有权、重叠、注销/释放规则；
- 统计口径：`present`/`managed`/`free`/`reserved` 各是什么；
- 单核上下文保证；是否允许在 IRQ 中使用（本阶段先写“不允许”或“尚未保证”）。

**2a 内存地图**：规范化 boot 提供的区间（去重/合并/裁剪/对齐），保留内核映像、
boot 信息、元数据 arena、模块配置要求的区间；输出可管理的页帧范围。

**2b bitmap PMM**：位图记录已用/保留，连续页查找，分配提示（next-fit/first-fit
自定但写清楚），保留区表，整笔释放检查，统计。参考 avatar-next 的语义，但代码
自己写，接口按本项目的契约重新设计。

**验收**：

- 单页/多页连续分配都返回页对齐、范围内、非保留的物理地址；
- 空间不足时整笔失败，不留下“分配了一半”的账；
- 对保留区、未对齐、越界、重复释放、零页请求（如契约规定非法）的释放/分配
  全部被拒绝且统计不变；
- reserve 重叠、表满、元数据 arena 不足都有确定失败；
- 统计在每次成功/失败后都能对上；
- 固定 seed 的随机 alloc/free 压力后，账本与不变量正确，无泄漏；
- 用小型假内存实例制造 OOM；不在真实 256MB 上把内存吃光来测。

**不做**：buddy/order、slab、SMP、per-CPU、回收。

**状态**：已完成（2026-12-17）。`kernel/memmap.c`、`kernel/pmm.c` 已实现，
15 项 `make test-pmm` 通过；实现、失败和限制见
`docs/stage-logs/stage2-memmap-pmm.md`。

### 阶段 3：buddy 物理页分配器

**目标**：从“位图能分配”进入“order、拆分、合并、碎片”的世界。

**核心**：按 `2^order` 页管理；请求 order N 时找不到就拆更高 order；释放时与
buddy 合并；保留区/边界不能参与合并；统计和调试不变量。

**验收**：

- 分配返回 `2^order` 页对齐的连续块；拆分和合并结果可验证；
- 两个 buddy 都在空闲态时必须合并；跨越保留区或管理边界的不能合并；
- free 的顺序/重复释放、非法 order、越界命令均被拒绝且状态不变；
- 可用空间足够但 high-order 不满足时允许拆低，低 order 用尽时返回失败；
- invariant checker 在随机操作后检查：无重叠、无重复入表、空闲页数对得上；
- 固定 seed 的混合 order 压力、碎片场景、OOM/恢复场景；
- 与阶段 2 对比：哪些接口/统计/失败语义保持一致，为什么。

**不做**：zone、migratetype、watermark、compaction、per-CPU 页缓存、NUMA。

**状态**：已完成（2026-12-17）。新增 `km_buddy`（与 `km_pmm` 并存）、order
标记数组表示、`km_buddy_check()` 不变量检查；13 项测试通过，含随机压力、
碎片和真实 boot map 集成。底座 metadata arena 扩为 256 KiB。实现/限制见
`docs/stage-logs/stage3-buddy.md`，契约见 `docs/stage3-contract.md`。

### 阶段 4：slab/kmalloc

**目标**：在页分配器上做对象缓存，理解小对象分配为什么要 slab，以及它的边界。

**核心**：size class（小对象）、slab（若干页）、对象 freelist、partial/full/empty
slab、slab 的获取与归还、大对象回退；`kmalloc`/`kfree` 风格的公共接口。
对象元数据与指针校验方式由你选，但契约要写清：对齐、是否清零、大小上限、
`kfree(NULL)`、错误指针、跨 size class 释放、泄漏与 double free 的可检测范围。

**验收**：

- 各 size class 分配/释放正确，对象复用后数据/元数据不串；
- 对齐与清零（按契约）满足；大对象回退路径正确；
- 所有对象释放后，页/ slabs 的账本回到契约允许的状态；
- 无可疑的 `kfree`（错误指针对齐、错误 size class、非 slab 指针）必须拒绝且不
  破坏 allocator；
- double free 至少在“未复用”时可检测；明确写出跨复用检测的限制；
- OOM、最大 size、溢出、零大小、随机 size 压力、泄漏检查；
- 删掉某条元数据校验后，对应测试必须失败。

**不做**：per-CPU 缓存、shrink/reclaim、kmemleak/KASAN 类完整调试设施、NUMA。

**状态**：已完成（2026-12-17）。新增可选对象层 `km_slab`、固定 size class
16..2048、`km_slab_alloc/free`、大对象 order 回退、空 slab 同步还页、指针/
立即 double-free 校验；新增 `km_page_provider`，slab 可选 `km_buddy` 或
`km_pmm` 作为页后端。12 项 `slab.*` 测试通过；底座保留 PA 0。契约见
`docs/stage4-contract.md`，实现/限制见 `docs/stage-logs/stage4-slab.md`，
分层选择见 `docs/adr/0004-slab-page-provider-choice.md`。

### 阶段 5：并发与 per-CPU

**当前方案（kt 集成版）**：km 无锁、纯内存；0.2.0 增加可选
`km_page_cache`（调用者同步、provider 后端、无 CPU/锁 port）；0.3.0 增加可选
`km_mmu_ops`、`km_pgtable_update_page`、`km_vmalloc`；kt 提供
SMP/锁/抢占/per-CPU；集成宿主在 `task_lab_demo/kt-demo`（不在 kt 源仓库里改 km）。

- **5-kt-1**：撤回 km 内 CPU 锁/IRQ/per-CPU 原语；STB 单头发布与独立检查；
  kt-demo 集成和 km 烟测。**已完成**。
- **5-kt-2**：kt 宿主下的 SMP 压力。PMM 的 per-CPU 页缓存已提升为
  `km_page_cache` API，远端释放、缓存空/满边界和 OOM 回收在 4/8 CPU 完成；
  buddy、slab 待做。
- **5-kt-3**：删除中央锁的负向验证。
- **5-kt-4**：页表 map/unmap/range 的 kt 侧锁与销毁/失效路径。
- **5-kt-5**：per-CPU slab 对象缓存/统计/回灌；PMM 页缓存已提升为
  `km_page_cache` API（完成）。
- **5-kt-6**：per-CPU TLB 批次和跨 CPU shootdown 的 kt 集成。

**验收**：

- 多 CPU 并行 alloc/free 压力后，不变量检查通过，没有重复页/丢页；
- 页可以被另一个 CPU 释放（远端释放），契约明确路径；
- per-CPU 缓存里的页/对象计入统计口径；缓存耗尽/回灌行为可验证；
- IRQ 上下文与任务上下文使用同一分配器的规则写清楚；需要时用 irqsave/关中断
  测试保护；
- 删除锁/关中断保护时，压力测试要能失败（人为制造错误实现验证测试有效）；
- 不引入调度器依赖；如果需要任务来制造并发，明确它是测试底座而不是模块依赖。

**不做**：NUMA、CPU hotplug、锁优化、无锁分配器、完整优先级/中断嵌套策略。

### 阶段 6：虚拟内存、页表与 vmalloc

**目标**：理解“分配物理页”和“让 CPU 看到虚拟地址”之间还差什么。

**内容**：

- 页表遍历的通用编排与页表页的分配/释放；表项编码、格式、TLB 指令通过架构
  后端/port 提供。阶段 6 可以先用 x86_64 实现做验证宿主，但核心不能依赖
  PML4/PDPT/PD/PT 的具体位布局或写 CR3；
- 内核 direct map 与 vmalloc 的区别；高半区/direct map 是否在底座里切换，单独
  决定；
- map/unmap 范围、权限/缓存属性、失败回滚、TLB 失效；
- vmalloc：VA 区域管理、非连续物理页、guard page、释放；大页作为可选加餐；
- 页表页自身的账本与泄漏检查。

**验收**：

- 映射后能通过虚拟地址读到/看到预期物理页（按宿主能力验证）；
- 稀疏映射会按需创建中间页表；失败时已创建的中间表能回收；
- 覆盖已有映射、权限冲突、未对齐、越界等非法操作明确失败；
- 撤销映射后 TLB 正确失效；把页还回分配器之前不留下可访问的旧翻译；
- 销毁地址空间/释放 table 不泄漏页；虚拟地址区间不泄漏；
- guard page、非连续映射、随机映射/撤销压力；
- 多 CPU 下的 TLB shootdown 作为本阶段后段或单独验证（依赖阶段 5）。

**不做**：用户进程/VMA/缺页/COW、swap、mmap 文件映射（只在知识地图和可选阶段）；
内存虚拟化二级译（阶段 8）。

**状态（阶段 6 完成，km 0.3.0）**：页表几何、PTE codec、只读 page walk、页面
粒度 map/unmap、表页分配/清零/回滚、大页拆分、范围事务和根表生命周期完成后，
已完成 `km_mmu_ops` 激活/TLB、x86_64 单核真实 CR3 激活、本地 #PF 负向验证、
BBM `update_page`、kt-demo 的跨 CPU IPI/ack shootdown，以及 `km_vmalloc`
VA/guard/非连续页映射。当前六种格式：x86_64 4-level/EPT、AArch64
4K/stage-2、RISC-V Sv39/Sv39x4 G-stage。测试共 16 pgtable + 4 activation +
5 vmalloc；4/8 CPU demo 的 A→B TLB shootdown 通过。

### 阶段 7（可选，后续项目）：页生命周期与用户地址空间

**目标**：理解引用计数、共享、COW、VMA 和缺页处理。它需要用户态、任务/异常
返回路径和每进程地址空间，建议在 mem-lab 核心模块稳定后单独立项。

**只做概念/对照实验**：

- `struct page`/folio 的 refcount 与 mapcount；
- shared mapping、COW、page cache、LRU、reclaim 的关系；
- fork 的 eager copy 与 COW 的所有权/引用计数区别；
- 设备页 pin/IOMMU 与普通页释放规则的区别。

**不做**：本轮模块的发布标准不包含它；不要在阶段 2–6 偷加用户态代码。它
**不是阶段 8 的前置条件**；阶段 8 需要的是阶段 5/6 的并发与页表/TLB 能力。

### 阶段 8（最终阶段）：内存虚拟化

**目标**：把内存虚拟化中**内存相关的抽象**（guest 物理内存、二级地址翻译、
按需缺页映射、TLB、所有权）做成架构无关的 `km` 能力，使一个外部 VMM 可以复用
它们；**不实现 VMM 本身**（vCPU、VM-exit、设备模拟等仍归宿主）。这是用户
确认的范围。

**先读**：[内存虚拟化设计与知识地图](docs/memory-virtualization.md)、
[ADR 0002](docs/adr/0002-arch-independent-memory-virtualization.md)。

**边界**：

- 做：guest 地址空间（RAM/MMIO/保留/identity 窗口）、二级页表后端接口、
  按需缺页映射、查询/权限/块映射、TLB 失效、页/表页所有权、并发缺页、统计；
- 不做：vCPU 运行循环、VM-exit/EL2/H extension decode、设备模拟、guest 启动、
  vCPU 调度（范围已确认，不属于本模块）；
- 核心仍架构无关：x86 EPT、AArch64 stage-2、RISC-V G-stage 是后端的实例，
  不是核心里的 #ifdef；第一个真实后端和验证架构在阶段 8 前决定。

**子阶段（建议）**：

- **8a**：guest 内存对象、翻译后端接口、mock 后端；在无硬件条件下验证区域/
  所有权/失败/并发/统计；
- **8b**：首个真实后端 + 页表结构测试（根表/中间表/4K/2M/权限/查询/销毁）；
  若环境支持，再在**测试宿主**里做最小 vCPU/guest 的 fault/retry/TLB 验证；
- **8c**：与宿主的缺页处理对接（RAM 缺页不推进 guest PC，MMIO 才推进）、多 vCPU
  同页/同块 fault、OOM/部分块映射失败、lookup 成功判据、TLB shootdown；
- **8d**：销毁/隔离/泄漏/非 owned 页保护，最终验收。

**验收**：

- mock 后端上，通用缺失路径、所有权、失败/泄漏/并发逻辑正确；
- 真实后端能建立/查询/销毁二级映射；失败回滚不留下悬空表项；
- 多 vCPU 同时缺页同一页/同一 2 MiB 块时，不双分配、不覆盖、不把“已映射”
  误判成 OOM；
- OOM/部分块映射失败可显式报告并安全重试；页内容按契约清零；
- 仅释放模块拥有的 leaf 页；设备恒等窗口/MMIO/外部 pin 页不被释放；
- 解除映射与 TLB 失效顺序正确，释放前无 guest/设备仍可使用旧翻译；
- VM 销毁后页/表/VA 账恢复，无泄漏；多 VM 相互隔离；
- `make check-core-independence` 通过；核心变更不引入架构相关 PTE/指令；
- 真实硬件验证环境若不可用，必须在阶段 8 开始前解决/调整验证架构，不能用
  mock 结果冒充硬件正确性。

**不做**：VMM/vCPU/VM 生命周期、迁移、脏页追踪策略、IOMMU、大页共享/COW 的
完整语义、guest 设备模拟；这些不属于内存抽象模块，可在以后另开阶段。

### 加餐（不占主线阶段）

等核心模块稳定，再挑一个做小实验或读码报告：

- memblock 风格的 boot allocator，以及它如何把内存交给 buddy；
- zones/watermarks、migratetype、compaction 的问题背景；
- per-CPU 页缓存与 slab 缓存的压力/统计；
- page cache/LRU/reclaim 的概念实现（需要块设备/swap，复杂度高）；
- DMA/IOMMU/设备页 pin 的对照阅读；
- KASAN/KFENCE/page owner/kmemleak 类工具的思想。

## 5. 每阶段 Definition of Done

- 代码能构建、能启动，编译器无新增 warning；
- 至少一个明确的验收测试通过，打印 `PASS`，失败/挂死/超时都算失败；
- 负向和失败路径有测试，不只是 happy path；
- 关键契约和不变量写在公共头或单独契约文档里，而不是只写在对话里；
- 能从第一性原理解释为什么正确；对关键保护做过“删掉它，测试应失败”的检查；
- 不存在未解释的 hack、特例、静默 fallback 或“暂时”分支；
- 本阶段不做下一阶段的功能；
- 公开 API 有调用点、测试、失败路径；
- 架构相关代码只出现在后端/port，`make check-core-independence` 通过；页大小等
  宿主属性从配置/后端几何推导；阶段 8 还需要 mock + 真实后端的测试；
- 打 tag，并写一段阶段日志：实现了什么、哪里容易错、测试、未解决项；
- 测试期望的改动经过确认，并说明原因。

## 6. 和 AI 的协作方式

### 6.1 分工

- **你**：写每个阶段的核心实现（尤其是元数据/账本、buddy 的拆分与合并、slab 的
  freelist、页表遍历与回滚、并发保护）；审查底座和公共契约；决定接口取舍。
- **AI**：知识地图、契约草案、测试（含负向/并发/随机/失败注入）、审查、对照
  Avatar/Linux 的差异、阶段日志草稿、底座脚手架。
- **AI 不代写核心**，除非你明确说“这阶段参考实现由 AI 写，我来审查”。原计划里
  switch/调度器/锁由学习者先写的原则，在这里对应为：分配器记账、拆分合并、
  freelist、页表回滚、并发保护由你写。
- **协作更新（2026-12-17）**：用户明确“你写实现 我看就行”。阶段 2 起由 AI 写
  核心实现，学习者负责审查/验收；上述“学习者先写”的模式保留为可切换选项，
  只要用户要求就切回。

### 6.2 每个阶段的流程

1. AI 给出本阶段知识单元、契约草案、失败模式和测试（测试先于实现，初始失败）。
2. 你审查契约，确认接口/所有权/失败语义。
3. 你写核心实现；AI 只回答问题、做设计审查、给测试和调试建议。
4. AI 跑测试、做对抗性审查，优先找：账本不一致、失败后半状态、泄漏、错误所有权、
   锁/中断、TLB、未测试的 API。
5. 你修；AI 补回归测试；记录阶段日志，打 tag。
6. 如果发现契约/测试需要改，先停下来提出，不直接改弱测试。

### 6.3 审查顺序

1. 公共契约/头文件：状态、所有权、锁、上下文、返回值；
2. 测试 diff：有没有改弱期望；
3. 实现 diff：失败路径、账本变更顺序、并发/中断、资源回收；
4. 注释/文档：是否复述代码、编造历史、留下过期描述；
5. 运行结果：命令、日志、PASS/FAIL、未覆盖项。

### 6.4 提问方式

尽量聚焦一个不变量或一个失败场景：

- 「这条检查保护哪个不变量？删掉它哪个测试会失败？」
- 「如果 `pmm_alloc` 在分配成功但日志/元数据更新失败，账会怎样？」
- 「这个指针的 ownership 是谁给的？释放前谁负责 unmap？」
- 「哪个契约保证这个统计读可以不加锁？如果失败会是什么症状？」

## 7. 测试协议

- **显式结果**：每项测试打印 `[PASS] name` / `[FAIL] name` 和最终总结；
  QEMU 通过 `isa-debug-exit` 返回退出码；挂死由超时判定失败；不能“日志里没有
  报错就算过”。
- **小实例优先**：模块支持多实例，用 16 页/1 MiB 的假内存测边界、OOM、碎片；
  再用真实启动内存做集成测试。
- **确定性与随机**：固定 seed 的随机序列，重复运行；打印 seed；不使用
  wall-clock 阈值判定正确性（本模块没有需要时间的语义）。
- **每项测试至少覆盖**：成功路径、边界、非法输入、资源耗尽、失败后状态、
  资源泄漏、随机/压力（适用时）、并发（阶段 5 起）。
- **不变量检查器**：独立于被测实现的 `check_invariants()`，在随机操作后和每次
  分配/释放后运行；它检查账本、重叠、重复入表、保留区、统计。
- **人为破坏验证**：删掉一条保护（锁、irqsave、double free 检查、TLB flush、
  失败回滚）后，对应测试必须失败；否则测试没有价值。
- **失败注入**：分配元数据/页表页失败时，调用者必须能回滚；用小容量实例制造
  确定性失败。
- **架构无关性**：`make check-core-independence` 检查核心没有引入架构/底座头；
  通用逻辑用 mock 后端测试，真实后端做页表结构测试；最终至少要有一个真实后端，
  不能只用 “grep 没有 x86” 证明架构无关；
- **日志**：失败日志保存在构建目录，阶段日志记录结论和命令；不提交生成物。

## 8. 底座设计

提案见 `docs/base-design.md`，基线是：

- x86_64、QEMU/KVM、Multiboot1、初期恒等映射、4 KiB 页；
- COM1 串口、panic、基本异常、Multiboot 内存地图、`isa-debug-exit`；
- 阶段 1 没有调度器、定时器、SMP、堆；
- 模块核心只通过 port 接口依赖底座；宿主提供内存地图、元数据 arena、
  direct-map 转换、日志/panic，以及后续的锁/中断、映射/TLB 能力。

底座建议由 AI 搭建、你审查；如果你想把底座也自己写，可以替代其中某部分，但不要
让底座复杂度抢走内存主线的注意力。v0 已按这个基线落地（见
`docs/stage-logs/stage1-base-v0.md`）。

## 9. 当前状态与下一步

**已完成**：

- **阶段 0**：知识地图、avatar-next 阅读指南、独立模块 ADR；确认独立底座、
  架构无关、只做内存抽象、最终阶段做内存虚拟化。
- **阶段 1（底座 v0）**：x86_64 Multiboot1 启动、恒等映射、串口、IDT 异常、
  Multiboot 内存地图；宿主 port；测试协议与 harness；8 项底座自测加
  fallback/预期失败/致命异常目标；KVM 优先、TCG 回退。
- **阶段 2（memmap + bitmap PMM）**：
  - `km_memmap_normalize()` 与内部迭代器；
  - arena 元数据、字节位图、初始/运行时保留区、显式错误语义；
  - `km_pmm_alloc_pages`（低地址 first-fit）、`km_pmm_free_pages`、统计；
  - 15 项 `pmm.*` 测试（含固定 seed stress 和真实 boot map 集成）全部通过；
  - `test-pmm` 已纳入 `test-all`；实现限制和过程见
    [阶段 2 日志](docs/stage-logs/stage2-memmap-pmm.md)；
  - `test-all`、`check-core-independence` 通过；阶段 2 时本环境 KVM 曾不可用，
    后续 STB/kt-demo 验证已在 KVM 下完成。
- **阶段 3（order buddy）**：
  - 新增 `km_buddy`，与阶段 2 的 `km_pmm` 并列；不替换精确连续页数分配；
  - order `0..KM_BUDDY_MAX_ORDER`，最小足够 order → 最低地址，拆分/合并；
  - 每页 order 标记 + used/reserved 位图，释放绑定原 block/order；
  - 运行时 reserve 重建自由块，保留已分配 block；`km_buddy_check()` 检查不变量；
  - 13 项 `buddy.*` 测试（含压力、碎片、真实 boot map）通过；
  - metadata arena 扩为 256 KiB；`test-buddy` 已纳入 `test-all`；
  - 契约/实现/限制见 [阶段 3 契约](docs/stage3-contract.md) 与
    [阶段 3 日志](docs/stage-logs/stage3-buddy.md)。
- **阶段 4（slab/kmalloc）**：
  - 新增可选对象层 `km_slab`，提供 `kmalloc` 风格的 `km_slab_alloc/free`；
  - 固定 class 16..2048、arena 元数据、位图 + freelist；空 slab 同步还页；
  - 大对象按 order 回退页后端，记录槽带 freed tombstone；
  - 释放通过扫描元数据校验，拒绝内部指针/未归属指针/立即 double free；
  - 新增 `km_page_provider`，slab 可选 buddy 或 bitmap 作为页后端；
  - 12 项 `slab.*` 测试（含 OOM、随机压力、双页后端）通过；
  - `/boot` 保留 PA 0，避免对象地址为 NULL；`test-slab` 已纳入 `test-all`；
  - 文档见 [阶段 4 契约](docs/stage4-contract.md)、
    [阶段 4 日志](docs/stage-logs/stage4-slab.md) 和
    [ADR 0004](docs/adr/0004-slab-page-provider-choice.md)。
- **阶段 5（并发集成，进行中）**：
  - 5a-1 的 CPU spinlock/IRQ/per-CPU 实现从 km 发布面撤回；km 保持无锁；
  - STB 单头发布：`make single-header` / `make check-single-header`；
  - `task_lab_demo/kt-demo`：PMM 使用 `km_page_cache` 和 kt 外部锁；
    快路径只锁本 CPU cache，慢路径统一 central -> cache；4/8 CPU、远端释放、
    缓存空/满和 OOM 回收通过；4 CPU 下 592 次本地 alloc/free 只有 25 次
    进入中央锁；
  - buddy/slab、去锁负向验证、页表并发、TLB shootdown、per-CPU slab 缓存
    待做；
  - 文档见 [阶段 5 契约](docs/stage5-contract.md)、
    [页缓存契约](docs/page-cache-contract.md)、
    [STB/集成日志](docs/stage-logs/stage5-kt-stb-release.md)、
    [per-CPU 缓存原型日志](docs/stage-logs/stage5-percpu-cache.md)、
    [page-cache API 日志](docs/stage-logs/stage5-page-cache-api.md)、
    [ADR 0009](docs/adr/0009-km-stb-kt-integration.md) 和
    [ADR 0010](docs/adr/0010-explicit-page-cache-layer.md)。
- **阶段 6d（真实激活 + TLB，完成）**：
  - 6d-1：新增 `km_mmu_ops`；x86_64 底座用 km 构造新根，真实写 CR3，并在新根
    下继续运行代码/栈和 0x40000000 非恒等测试页；
  - 6d-2：本地 TLB 负向测试、#PF 探针、`km_pgtable_update_page` 两阶段 BBM；
  - 6d-3：kt-demo 宿主 IPI+ack 的跨 CPU shootdown，4/8 CPU A→B 验证；
  - 文档见 [阶段 6d 契约](docs/stage6d-contract.md)、
    [ADR 0011](docs/adr/0011-mmu-activation-tlb-ops.md)、
    [6d-1 日志](docs/stage-logs/stage6d-x86-activation.md) 和
    [6d-2/3 日志](docs/stage-logs/stage6d-tlb-bbm-shootdown.md)。
- **阶段 6 vmalloc（完成）**：
  - 新增可选 `km_vmalloc`：VA first-fit、非连续 order-0 叶页、guard、失败回滚、
    释放校验、统计；宿主提供 root/provider/metadata/TLB；
  - `make test-vmalloc` 5 项通过，活动根下真实访问/缺页/释放也由
    `activation.x86_64-vmalloc` 验证；
  - 文档见 [`km_vmalloc` 契约](docs/vmalloc-contract.md)、
    [ADR 0012](docs/adr/0012-explicit-vmalloc-layer.md) 和
    [阶段 6 vmalloc 日志](docs/stage-logs/stage6-vmalloc.md)。
- **阶段 6a（页表几何/page walk）**：
  - 架构无关 geometry：运行时级数、每级索引 shift/bits、根表 bytes/align；
  - 只读 walk：ABSENT/TABLE/LEAF 分类、规范化权限位、canonical VA 校验；
  - 架构格式后端：x86_64 4-level、AArch64 4K、RISC-V Sv39、Sv39x4 G-stage；
  - 核心不包含 PTE 位定义，格式实现在 `backends/`，声明在
    `include/km/backends/`；
  - 6 项 `pgtable.*` 测试通过（含 Sv39x4 16 KiB/2048 项根表）；`test-pgtable`
    已纳入 `test-all`；
  - 文档见 [阶段 6a 契约](docs/stage6a-contract.md)、
    [阶段 6a 日志](docs/stage-logs/stage6a-pagewalk.md) 和
    [ADR 0005](docs/adr/0005-page-table-geometry-backends.md)。
- **阶段 6b（页表页 + map/unmap + 拆分）**：
  - 新增 `km_pgtable_page_ops`（表页分配/释放/TLB 回调）和
    `km_pgtable_map_page`/`unmap_page`；
  - 表页清零、分配失败回滚、2M/1G 大页拆分、空中间表回收；
  - 补齐 x86_64 EPT 和 AArch64 stage-2；六种格式共用同一前端；
  - 11 项 `pgtable.*` 测试，含六格式 map/unmap、注入 OOM 回滚、大页拆分与
    TLB 范围；
  - 文档见 [阶段 6b 契约](docs/stage6b-contract.md)、
    [阶段 6b 日志](docs/stage-logs/stage6b-map-unmap.md) 和
    [ADR 0006](docs/adr/0006-page-table-page-ops-map-split.md)。
- **阶段 6c（范围 map/unmap + 根表生命周期）**：
  - 范围 map 预检、失败回滚；范围 unmap 的边界大页拆分、只读校验、清除、
    TLB 回调和空表回收；
  - 1G→2M→4K 二级拆分及二次失败回滚；
  - 根表分配/销毁和整棵树销毁，根表所有权标记；
  - 高 canonical 范围测试（x86/AArch64/RISC-V Sv39）；
  - 当前 `pgtable.*` 测试共 16 项（6c 当时 15 项，6d 增加 `update-page`）；
  - 文档见 [阶段 6c 契约](docs/stage6c-contract.md)、
    [阶段 6c 日志](docs/stage-logs/stage6c-range-root.md) 和
    [ADR 0007](docs/adr/0007-range-map-unmap-root-lifecycle.md)。
- 用户补充要求（架构无关、内存虚拟化终极目标）已写入 ADR 0002；页大小可配置，
  内存虚拟化范围/阶段 8 设计见
  [内存虚拟化](docs/memory-virtualization.md)（范围已确认：只做内存抽象，
  不做 VMM/vCPU）。

**下一步**：

1. 学习者审查阶段 2–4 与阶段 6（6a/6b/6c/6d + vmalloc）实现（范围事务、
   根表生命周期、1G 拆分、真实激活/TLB/BBM/shootdown、vmalloc 和测试）；
2. 学习者审查阶段 6 的激活/TLB/BBM、shootdown 和 vmalloc 实现；阶段 5 余下
   buddy/slab SMP 压力、去锁负向验证、页表并发和 per-CPU slab 仍可继续；
3. 后续 optional：高层缺页/COW；format pack 补 x86 LA57、RISC-V Sv48/Sv57，
   再按目标决定 AArch64 16K/64K；
4. 阶段 8 开始前确认 x86 EPT、AArch64 stage-2 等二级后端和真实验证架构。

## 10. 参考资料

- [知识地图](docs/knowledge-map.md)
- [avatar-next 内存子系统阅读指南](docs/avatar-next-mm-reading.md)
- [独立模块 ADR](docs/adr/0001-standalone-module.md)
- [架构无关与内存虚拟化 ADR](docs/adr/0002-arch-independent-memory-virtualization.md)
- [buddy order 分配器 ADR](docs/adr/0003-buddy-order-allocator.md)
- [slab 页后端选择 ADR](docs/adr/0004-slab-page-provider-choice.md)
- [页表几何/后端 ADR](docs/adr/0005-page-table-geometry-backends.md)
- [页表页/map/unmap ADR](docs/adr/0006-page-table-page-ops-map-split.md)
- [范围/根表生命周期 ADR](docs/adr/0007-range-map-unmap-root-lifecycle.md)
- [STB/kt-demo 集成 ADR](docs/adr/0009-km-stb-kt-integration.md)
- [显式 page cache ADR](docs/adr/0010-explicit-page-cache-layer.md)
- [MMU 激活/TLB ADR](docs/adr/0011-mmu-activation-tlb-ops.md)
- [`km_vmalloc` 契约](docs/vmalloc-contract.md)
- [vmalloc ADR](docs/adr/0012-explicit-vmalloc-layer.md)
- [阶段 6d TLB/BBM/shootdown 日志](docs/stage-logs/stage6d-tlb-bbm-shootdown.md)
- [阶段 6 vmalloc 日志](docs/stage-logs/stage6-vmalloc.md)
- [阶段 6 发布记录](docs/stage-logs/stage6-release.md)
- [内存虚拟化设计与知识地图](docs/memory-virtualization.md)
- [底座设计提案](docs/base-design.md)
- [阶段 2 契约](docs/stage2-contract.md)
- [阶段 2 日志](docs/stage-logs/stage2-memmap-pmm.md)
- [阶段 3 契约](docs/stage3-contract.md)
- [阶段 3 日志](docs/stage-logs/stage3-buddy.md)
- [阶段 4 契约](docs/stage4-contract.md)
- [阶段 4 日志](docs/stage-logs/stage4-slab.md)
- [阶段 6a 契约](docs/stage6a-contract.md)
- [阶段 6a 日志](docs/stage-logs/stage6a-pagewalk.md)
- [阶段 6b 契约](docs/stage6b-contract.md)
- [阶段 6b 日志](docs/stage-logs/stage6b-map-unmap.md)
- [阶段 6c 契约](docs/stage6c-contract.md)
- [阶段 6c 日志](docs/stage-logs/stage6c-range-root.md)
- [阶段 5 契约](docs/stage5-contract.md)
- [阶段 5 STB/集成日志](docs/stage-logs/stage5-kt-stb-release.md)
- [阶段 5 per-CPU 页缓存原型日志](docs/stage-logs/stage5-percpu-cache.md)
- [页缓存契约](docs/page-cache-contract.md)
- [阶段 5 page-cache API 日志](docs/stage-logs/stage5-page-cache-api.md)
- [阶段 6d 契约](docs/stage6d-contract.md)
- [阶段 6d x86 激活日志](docs/stage-logs/stage6d-x86-activation.md)
- avatar-next 本地源码（相对路径 `../avatar-next/`）：
  - `include/mm/pmm.h`、`kernel/mm/pmm.c`
  - `include/mm/kmalloc.h`、`kernel/mm/kmalloc.c`
  - `include/mm/mm_vm.h`、`include/arch/x86_64/mmu.h`、`kernel/mm/x86_64/vmm.c`
  - `include/mm/mm_struct.h`、`kernel/mm/mm_struct.c`、`include/mm/vm_user.h`、
    `kernel/mm/vm_user.c`
  - `include/mm/shared_page.h`、`kernel/mm/shared_page.c`
  - `tests/unit-test/pmm_test.c`、`tests/unit-test/kmem_test.c`
  - `docs/bugfix/DEVICE_BUFFER_MMAP_OWNERSHIP.md`、
    `docs/bugfix/MMAP_SHARED_TABLE_OVERLAP.md`
  - 内存虚拟化：`include/arch/x86_64/ept.h`、`kernel/mm/x86_64/ept.c`、
    `include/arch/aarch64/stage2.h`、`kernel/mm/aarch64/stage2.c`、
    `include/arch/riscv64/gstage.h`、`kernel/mm/riscv64/gstage.c`
- Linux 官方文档：
  - [Memory Management Documentation](https://docs.kernel.org/mm/index.html)
  - [Memory Allocation Guide](https://docs.kernel.org/core-api/memory-allocation.html)
  - [Physical Memory](https://docs.kernel.org/mm/physical_memory.html)
  - 注意：部分 MM 章节（如 Boot Memory、Page Allocation）目前仍是空 stub；
    API 参考和源码优先于章节标题。
- Linux 源码阅读入口（按问题读，不要通读）：
  - `mm/memblock.c`：boot 内存地图与早期分配
  - `mm/page_alloc.c`：buddy、zone、PCP、watermark、失败路径
  - `mm/slub.c`：slab cache、per-CPU freelist、partial slab
  - `mm/vmalloc.c`：虚拟地址区间、页表映射、TLB
  - `mm/memory.c`、`mm/mmap.c`：VMA、缺页、COW（概念对照）
  - `include/linux/mm_types.h`、`include/linux/mmzone.h`、`include/linux/slab.h`
