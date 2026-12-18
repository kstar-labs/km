# mem-lab

Kernel 内存管理学习与实验项目。目标是把物理页分配、slab、页表/vmalloc 和并发
保护逐个做成有契约、有测试的内容，最终把核心作为**架构无关**的内存模块 `km`
提供给其它裸机内核使用。最后阶段（阶段 8）支持**内存虚拟化**：为
stage-2/EPT/NPT/G-stage 提供内存侧支持。**模块只做内存抽象，不做 VMM/vCPU**。

本项目**不依赖** `task-lab`/`kt`，也没有任务和调度器；基础类型来自独立的
`ktypes` 包，实验底座自建。协作方式：
阶段 2 起由 AI 写实现、学习者审查/验收（原“学习者写、AI 审”的学习模式可切回）。
学习路线与协作规则见 [`MEM_LEARNING_PLAN.md`](MEM_LEARNING_PLAN.md)。

## 当前状态（2026-12-17）

当前发布版本 `km` **0.3.0**（tag `km-0.3.0`）；`km-0.1.0` 是首个 STB 发布，
0.2.0 增加了可选的 `km_page_cache` 层；0.3.0 增加了 `km_mmu_ops` 激活/TLB 接口、
`km_pgtable_update_page` 的 BBM 更新路径和 `km_vmalloc`，并完成阶段 6。
当前 STB 单头由 `task_lab_demo/kt-demo` 的 kpm workspace 管理，vendor 路径为
`vendor/kpm/km/include/km.h`；`kpackage.toml` 声明依赖 `ktypes`。

- 阶段 0（知识地图、学习路线、avatar-next 阅读指南、独立模块 ADR）已完成。
- 阶段 1（独立实验底座 v0）已完成并通过自测：
  - x86_64 Multiboot1 启动、长模式、0..1 GiB 恒等映射；
  - COM1 串口、panic、基本 IDT 异常；
  - Multiboot 内存地图解析（QEMU 提供 mmap；支持 `mem_upper` 回退）；
  - 内核映像、boot info、mmap、cmdline、boot loader name 的保留候选；
  - QEMU `isa-debug-exit` 测试退出、超时与结果判定；
  - `km` 公共边界最小头和宿主 port（panic/log/物理虚拟转换）；
  - 没有任何 task、调度器、SMP、定时器或堆分配器。
- **阶段 2（已完成）**：内存地图归一化与 bitmap PMM 已实现；15 项阶段 2 测试
  全部通过，`test-pmm` 已纳入 `test-all`。契约、实现和限制见
  [docs/stage2-contract.md](docs/stage2-contract.md) 与
  [docs/stage-logs/stage2-memmap-pmm.md](docs/stage-logs/stage2-memmap-pmm.md)。
- **阶段 3（已完成）**：order buddy 物理页分配器已实现（与阶段 2 的 bitmap PMM
  并存）；13 项阶段 3 测试全部通过，包含拆分/合并、空洞/保留区边界、运行时
  reserve 重建、碎片/OOM、固定 seed 压力、真实 boot map 集成，以及公共
  `km_buddy_check()` 不变量检查。`test-buddy` 已纳入 `test-all`。底座 metadata
  arena 扩为 256 KiB。详见
  [docs/stage3-contract.md](docs/stage3-contract.md)、
  [docs/stage-logs/stage3-buddy.md](docs/stage-logs/stage3-buddy.md) 和
  [ADR 0003](docs/adr/0003-buddy-order-allocator.md)。
- **阶段 4（已完成）**：可选对象层 `km_slab` 已实现，提供 `kmalloc` 风格的
  `km_slab_alloc/free`；固定 size class 16..2048，空 slab 同步还页，大对象
  order 回退，指针/立即 double free 检查，以及页后端 `km_page_provider`。
  slab 可选 buddy 或 bitmap 作为页后端，用户仍可直接使用页层。12 项
  `slab.*` 测试全部通过，`test-slab` 已纳入 `test-all`；底座保留 PA 0。
  契约/实现/限制见 [docs/stage4-contract.md](docs/stage4-contract.md)、
  [docs/stage-logs/stage4-slab.md](docs/stage-logs/stage4-slab.md) 和
  [ADR 0004](docs/adr/0004-slab-page-provider-choice.md)。
- **阶段 6a（页表几何 + page walk）已完成**：架构无关的页表 geometry、
  运行时级数、PTE `ABSENT/TABLE/LEAF` 分类、只读 walk；初始四个格式后端
  为 x86_64 4-level、AArch64 4K 4-level、RISC-V Sv39 和 Sv39x4 G-stage
  （Sv39x4 根表 16 KiB/2048 项）。契约见
  [docs/stage6a-contract.md](docs/stage6a-contract.md)。
- **阶段 6b（页表页 + 基础页 map/unmap + 大页拆分）已完成**：新增
  `km_pgtable_page_ops`、`km_pgtable_map_page`/`unmap_page`；表页分配/清零/
  回滚、2M/1G 大页拆分、空中间表回收和 TLB 回调。补齐 x86_64 EPT 与 AArch64
  stage-2，目前六种页表格式共用同一前端。11 项 `pgtable.*` 测试通过，
  `test-pgtable` 已纳入 `test-all`。契约/实现/限制见
  [docs/stage6b-contract.md](docs/stage6b-contract.md)、
  [docs/stage-logs/stage6b-map-unmap.md](docs/stage-logs/stage6b-map-unmap.md)
  和 [ADR 0006](docs/adr/0006-page-table-page-ops-map-split.md)。
- **阶段 6c（范围 map/unmap + 根表生命周期）已完成**：新增范围 map/unmap
  （范围 map 目标必须全未映射，失败回滚；范围 unmap 边界大页拆分、原子
  回滚、空表回收）、`km_pgtable_alloc_root`/`km_pgtable_destroy`、根表所有权
  和整树销毁。当前 16 项 `pgtable.*` 测试通过（含 6d 的 `update-page`），
  含 1G 二级拆分/失败回滚和高 canonical 范围。契约/实现/限制见
  [docs/stage6c-contract.md](docs/stage6c-contract.md)、
  [docs/stage-logs/stage6c-range-root.md](docs/stage-logs/stage6c-range-root.md)
  和 [ADR 0007](docs/adr/0007-range-map-unmap-root-lifecycle.md)。
- **阶段 5（并发集成）进行中**：旧的 5a-1 CPU spinlock/IRQ/per-CPU 原型已从
  km 发布面撤回，km 保持纯内存、无锁；新增 STB 单头发布
  `make single-header` / `make check-single-header`。0.2.0 新增可选
  `km_page_cache`（调用者同步、无 CPU/lock port、使用 km_page_provider）。
  集成在 `task_lab_demo/kt-demo`（x86_64）进行：PMM 使用 per-CPU 页缓存，
  慢路径锁序为 central -> cache；4/8 CPU 的远端释放、缓存边界和 OOM 回收
  均通过。中央 km PMM 仍由宿主单锁串行化；buddy/slab、去锁负向验证、
  页表并发和 per-CPU slab 缓存仍待做。TLB shootdown 已在阶段 6d-3 完成。决策/流程见
  [ADR 0009](docs/adr/0009-km-stb-kt-integration.md)、
  [ADR 0010](docs/adr/0010-explicit-page-cache-layer.md)、
  [页缓存契约](docs/page-cache-contract.md)、
  [阶段 5 契约](docs/stage5-contract.md)、
  [STB/集成日志](docs/stage-logs/stage5-kt-stb-release.md)、
  [per-CPU cache 原型日志](docs/stage-logs/stage5-percpu-cache.md) 和
  [page-cache API 日志](docs/stage-logs/stage5-page-cache-api.md)。
- **阶段 6d（真实激活 + TLB）已完成**：
  - 6d-1：`km_mmu_ops`；x86_64 底座真实写 CR3，并在新根下运行代码/栈和
    0x40000000 非恒等测试页；
  - 6d-2：`km_pgtable_update_page` 两阶段 BBM flush、真实 #PF 探针、本地 TLB
    负向验证和六种格式 update 测试；
  - 6d-3：kt-demo 中以 IPI+ack 实现跨 CPU shootdown，4/8 CPU 的 A→B 重映射
    均通过；
  - 测试：`pgtable 16`、`activation 4`；契约/决策见
    [docs/stage6d-contract.md](docs/stage6d-contract.md)、
    [ADR 0011](docs/adr/0011-mmu-activation-tlb-ops.md)、
    [6d-1 日志](docs/stage-logs/stage6d-x86-activation.md) 和
    [6d-2/3 日志](docs/stage-logs/stage6d-tlb-bbm-shootdown.md)。
- **阶段 6 的 vmalloc 已完成**：新增可选 `km_vmalloc`，宿主提供 VA 范围/根表/
    页 provider/metadata；支持 first-fit VA、非连续物理页、guard 页、失败回滚、
    释放校验、统计和活动根下真实访问。`make test-vmalloc` 5 项通过，
    `activation.x86_64-vmalloc` 另验证真实读写/guard #PF/释放后缺页。契约/决策见
    [docs/vmalloc-contract.md](docs/vmalloc-contract.md)、
    [ADR 0012](docs/adr/0012-explicit-vmalloc-layer.md) 和
    [日志](docs/stage-logs/stage6-vmalloc.md)。
- 下一步：阶段 5 余下的 buddy/slab SMP 压力、去锁负向验证、页表并发和
  per-CPU slab 缓存；之后是高层缺页/COW、format pack（x86 LA57、
  RISC-V Sv48/Sv57）；阶段 8 前确认二级翻译真实架构。
- 架构无关约束已记录在 [ADR 0002](docs/adr/0002-arch-independent-memory-virtualization.md)；
  页大小和 buddy max order 可配置（`KM_CONFIG_PAGE_SHIFT`、
  `KM_CONFIG_BUDDY_MAX_ORDER`），并加入核心 include 边界检查。
- 内存虚拟化是最终目标，初步范围/设计见
  [docs/memory-virtualization.md](docs/memory-virtualization.md)；阶段 8 前会确认
  后端位置和真实硬件验证架构。

## 快速开始

要求：`gcc`、`qemu-system-x86_64`、`python3`。核心公共头依赖并排的
`../ktypes/include/ktypes.h`；Makefile 默认设置 `KTYPES_INCLUDE` 为该目录，可用
同名 make 变量或环境变量覆盖。`make test` 会优先尝试 KVM；如果 `/dev/kvm`
打不开（沙箱/CI）会自动回退到 TCG。

```sh
make                  # 构建 build/kernel.bin
make run              # QEMU 中启动并运行底座自测
make test             # 正常路径：Multiboot mmap
make test-fallback    # 强制 mem_upper 回退地图
make test-negative    # 故意失败，验证失败路径与 harness
make test-exception   # 触发 #UD，验证异常现场和 panic
make test-all         # 先检查核心边界和单头自洽，再运行全部测试
make test-pmm         # 阶段 2：15 项内存地图 + bitmap PMM 测试
make test-buddy       # 阶段 3：13 项 order buddy 测试
make test-slab        # 阶段 4：12 项 slab/kmalloc 测试
make test-pgtable     # 阶段 6：16 项页表 walk/map/unmap/范围/根表/update 测试
make test-page-cache  # 可选 km_page_cache 层：5 项测试
make test-activation  # 阶段 6d：x86_64 真实激活/TLB/BBM/vmalloc（4 项）
make test-vmalloc     # 阶段 6：vmalloc/VA 区间（5 项）
make single-header    # 生成 STB 单头 build/single-header/km.h
make check-single-header  # 单头独立编译/链接检查
make check-core-independence  # 只做核心 include 边界检查
make clean
```

也可以显式选择加速器：

```sh
make test QEMU_ACCEL=tcg
```

### 当前自测

正常路径下 8 项底座测试全部 `[PASS]`：

```text
[PASS] base.km-version
[PASS] base.multiboot
[PASS] base.memory-map
[PASS] base.kernel-image
[PASS] base.metadata-arena
[PASS] base.host-port
[PASS] base.reserved-ranges
[PASS] base.breakpoint-trap
mem-lab: tests passed=8 failed=0
mem-lab: PASS
```

阶段 2/3/4 分别由 `make test-pmm`（15 项）、`make test-buddy`（13 项）和
`make test-slab`（12 项）验证，阶段 6 页表由 `make test-pgtable`（16 项）验证；
可选 `km_page_cache` 由 `make test-page-cache`（5 项）、阶段 6d 由
`make test-activation`（4 项）、vmalloc 由 `make test-vmalloc`（5 项）验证，
均全部 `[PASS]`；`make test-all` 会先做核心边界检查和单头检查，再串行跑全部目标。

## STB 单头发布与 kt 集成

```sh
make single-header        # 生成 build/single-header/km.h
make check-single-header  # 最小 host stub + -nostdinc 独立编译/链接
```

- 单头包含 19 个公共头（含 host port、page cache、mmu、vmalloc 接口和六种
  页表格式声明）、1 个内部头、`kernel/` 与 `backends/` 的全部 13 个源文件；
- 在恰好一个 C 翻译单元中 `#define KM_IMPLEMENTATION` 后包含 `km.h`，其它
  翻译单元只包含 `km.h`；
- 跨源同名 file-local static 函数由生成器在单 TU 内用私有宏重命名，源文件
  模块化构建不受影响；
- km 的基础类型来自 `ktypes.h`（外部依赖）；除 ktypes 外只依赖四个内存 host
  port：`km_host_panic`、`km_host_log`、`km_host_phys_to_virt`、
  `km_host_virt_to_phys`；不包含 CPU 锁/IRQ/scheduler；
- `km_mmu_ops` 和 `km_vmalloc` 都是可选接口，不增加必需 host port；TLB/IPI/锁
  由宿主提供；
- `km_page_cache` 是显式、调用者同步的页缓存：快路径只要求 cache lock，慢路径
  `refill/drain` 要求 cache + provider 锁；慢路径统一 **central -> cache**；
- 实际使用示例在
  [`task_lab_demo/kt-demo`](../task_lab_demo/kt-demo/README.md)：4/8 CPU 任务用
  per-CPU 页缓存，包含远端释放、满/空 cache 和 OOM 回收；
- 迭代流程：mem-lab 修改 → `make single-header`/`check-single-header` → 提交 →
  在 kt-demo 执行 `kpm sync --update` → `kpm doctor`/`kpm build` 验证。不要直接
  改 vendor 输出。更详细流程见 [阶段 5 契约](docs/stage5-contract.md)。

## 目录

```text
MEM_LEARNING_PLAN.md      学习路线、硬规则、阶段与协作方式（主入口）
README.md                 本文件
docs/
  knowledge-map.md        kernel mem 知识地图与 checkpoint
  memory-virtualization.md 终极目标：stage-2/EPT/G-stage 内存侧支持
  avatar-next-mm-reading.md
  base-design.md          v0 底座设计与实现结果
  adr/0001-standalone-module.md
  adr/0002-arch-independent-memory-virtualization.md
  adr/0003-buddy-order-allocator.md
  adr/0004-slab-page-provider-choice.md
  adr/0005-page-table-geometry-backends.md
  adr/0006-page-table-page-ops-map-split.md
  adr/0007-range-map-unmap-root-lifecycle.md
  adr/0009-km-stb-kt-integration.md
  adr/0010-explicit-page-cache-layer.md
  adr/0011-mmu-activation-tlb-ops.md
  adr/0012-explicit-vmalloc-layer.md
  page-cache-contract.md  可选 km_page_cache 的 API/锁序/统计/测试
  vmalloc-contract.md     可选 km_vmalloc 的 API/guard/释放/测试
  stage6d-contract.md     阶段 6d：真实激活与 TLB
  stage-logs/             阶段记录
include/km/               模块公共头（types/config/page/status/memmap/pmm/buddy/page_provider/page_cache/mmu/vmalloc/slab/pgtable/version/host）
include/km/backends/      六个页表格式声明（x86_64/aarch64/riscv64）
tools/                    单头生成工具（amalgamate.py）
kernel/                   模块核心（memmap、PMM、buddy、page_provider、page_cache、mmu 封装、vmalloc、slab、pgtable walk/map/unmap/update）
backends/                 架构页表格式实现（纯格式，不含 CPU 指令）
arch/x86_64/              实验底座：boot、异常、IDT、MMU 激活/TLB、#PF 探针、链接脚本
host/                     实验底座：kernel_main、串口、内存地图、port 实现
lib/                      底座自有最小字符串函数
tests/                    测试入口、测试协议与 QEMU harness
```

## 底座边界

`km` 的核心只能通过 [`include/km/host.h`](include/km/host.h) 依赖宿主。v0 提
供四项服务：

- `km_host_panic()` / `km_host_log()`；
- `km_host_phys_to_virt()` / `km_host_virt_to_phys()`（当前是恒等映射）。

底座（`arch/x86_64/`、`host/`）不属于模块发布内容；内存核心（`include/km/`、
`kernel/`）不依赖 `kt`、启动代码或 x86 寄存器。

## 文档入口

1. [`MEM_LEARNING_PLAN.md`](MEM_LEARNING_PLAN.md)：目标、边界、阶段、验收、分工。
2. [`docs/knowledge-map.md`](docs/knowledge-map.md)：完整知识地图与 28 个 checkpoint。
3. [`docs/avatar-next-mm-reading.md`](docs/avatar-next-mm-reading.md)：对照 avatar-next
   内存源码的阅读路线（含 stage-2/EPT/G-stage）。
4. [`docs/base-design.md`](docs/base-design.md)：底座 v0 设计与实际结果。
5. [`docs/stage-logs/stage1-base-v0.md`](docs/stage-logs/stage1-base-v0.md)：阶段 1
   的实现、实测结果与踩过的坑。
6. [`docs/memory-virtualization.md`](docs/memory-virtualization.md)：内存虚拟化的边界、
   三种架构差异、契约、阶段 8 拆分和 avatar-next 阅读路线。
7. [`docs/stage2-contract.md`](docs/stage2-contract.md)：阶段 2 的 API、语义、错误码、
   测试矩阵和待确认的设计选择。
8. [`docs/adr/0002-arch-independent-memory-virtualization.md`](docs/adr/0002-arch-independent-memory-virtualization.md)：
   架构无关、页大小配置和内存虚拟化最终阶段的目标决策。
9. [`docs/stage-logs/stage2-memmap-pmm.md`](docs/stage-logs/stage2-memmap-pmm.md)：
   阶段 2 的实现、测试、问题和当前限制。
10. [`docs/adr/0003-buddy-order-allocator.md`](docs/adr/0003-buddy-order-allocator.md)：
    buddy 独立 order API、表示方式和运行时 reserve 的决策。
11. [`docs/stage3-contract.md`](docs/stage3-contract.md)：阶段 3 的 API、语义、与
    阶段 2 的对比、测试矩阵和当前限制。
12. [`docs/stage-logs/stage3-buddy.md`](docs/stage-logs/stage3-buddy.md)：阶段 3
    的实现、测试、局限和下一步。
13. [`docs/adr/0004-slab-page-provider-choice.md`](docs/adr/0004-slab-page-provider-choice.md)：
    页层/对象层分离、slab 页后端选择和对象元数据/空 slab 策略的决策。
14. [`docs/stage4-contract.md`](docs/stage4-contract.md)：阶段 4 的 API、size
    class、指针校验、页后端选择、测试矩阵和限制。
15. [`docs/stage-logs/stage4-slab.md`](docs/stage-logs/stage4-slab.md)：阶段 4
    的实现、测试、设计决定和下一步。
16. [`docs/adr/0005-page-table-geometry-backends.md`](docs/adr/0005-page-table-geometry-backends.md)：
    级数参数化、PTE 后端和架构格式目录的决策。
17. [`docs/stage6a-contract.md`](docs/stage6a-contract.md)：阶段 6a 的几何、
    PTE codec、walk API、四种格式和后端边界。
18. [`docs/stage-logs/stage6a-pagewalk.md`](docs/stage-logs/stage6a-pagewalk.md)：
    阶段 6a 的实现、测试、限制和下一步。
19. [`docs/adr/0006-page-table-page-ops-map-split.md`](docs/adr/0006-page-table-page-ops-map-split.md)：
    页表页回调、基础页 map/unmap、大页拆分和 TLB 接口决策。
20. [`docs/stage6b-contract.md`](docs/stage6b-contract.md)：阶段 6b 的 API、
    map/unmap 语义、回滚/拆分、六种格式和限制。
21. [`docs/stage-logs/stage6b-map-unmap.md`](docs/stage-logs/stage6b-map-unmap.md)：
    阶段 6b 的实现、测试、限制和下一步。
22. [`docs/adr/0007-range-map-unmap-root-lifecycle.md`](docs/adr/0007-range-map-unmap-root-lifecycle.md)：
    范围事务、unmap 边界拆分和根表生命周期的决策。
23. [`docs/stage6c-contract.md`](docs/stage6c-contract.md)：阶段 6c 的范围
    API、根表/整树生命周期、原子性边界和测试矩阵。
24. [`docs/stage-logs/stage6c-range-root.md`](docs/stage-logs/stage6c-range-root.md)：
    阶段 6c 的实现、测试、限制和下一步。
25. [`docs/adr/0009-km-stb-kt-integration.md`](docs/adr/0009-km-stb-kt-integration.md)：
    km 无锁、STB 单头发布、kt-demo 集成的决策。
26. [`docs/stage5-contract.md`](docs/stage5-contract.md)：阶段 5 的边界、
    迭代流程、拆分和当前验证。
27. [`docs/stage-logs/stage5-kt-stb-release.md`](docs/stage-logs/stage5-kt-stb-release.md)：
    阶段 5a-1 撤回、STB 发布和初始 kt-demo PMM 压测日志。
28. [`docs/stage-logs/stage5-percpu-cache.md`](docs/stage-logs/stage5-percpu-cache.md)：
    demo 集成层 per-CPU 页缓存、远端释放、缓存边界和 4/8 CPU 验证日志。
29. [`docs/adr/0010-explicit-page-cache-layer.md`](docs/adr/0010-explicit-page-cache-layer.md)：
    显式、调用者同步的 `km_page_cache`、central -> cache 锁序和宿主 OOM 回收的决策。
30. [`docs/page-cache-contract.md`](docs/page-cache-contract.md)：`km_page_cache`
    的 API、锁序契约、统计口径、OOM 宿主职责和测试。
31. [`docs/stage-logs/stage5-page-cache-api.md`](docs/stage-logs/stage5-page-cache-api.md)：
    page-cache API 实现、demo 接入、OOM 测试和 1/4/8 CPU 日志。
32. [`docs/adr/0011-mmu-activation-tlb-ops.md`](docs/adr/0011-mmu-activation-tlb-ops.md)：
    激活/TLB 作为宿主 `km_mmu_ops`、核心不直接操作 CR3/TLB 的决策。
33. [`docs/stage6d-contract.md`](docs/stage6d-contract.md)：阶段 6d 的完整激活/TLB、
    BBM 和跨 CPU shootdown 契约与限制。
34. [`docs/stage-logs/stage6d-x86-activation.md`](docs/stage-logs/stage6d-x86-activation.md)：
    x86_64 单核真实 CR3 激活的实现、测试和当前限制。
35. [`docs/vmalloc-contract.md`](docs/vmalloc-contract.md)：`km_vmalloc` 的配置、
    VA/guard、分配/释放、统计、TLB 和测试契约。
36. [`docs/adr/0012-explicit-vmalloc-layer.md`](docs/adr/0012-explicit-vmalloc-layer.md)：
    vmalloc 作为显式可选 VA 层的决策。
37. [`docs/stage-logs/stage6d-tlb-bbm-shootdown.md`](docs/stage-logs/stage6d-tlb-bbm-shootdown.md)：
    本地 TLB/BBM、#PF 探针和跨 CPU shootdown 的实现日志。
38. [`docs/stage-logs/stage6-vmalloc.md`](docs/stage-logs/stage6-vmalloc.md)：
    vmalloc 实现、5 项测试和活动根访问日志。
39. [`docs/stage-logs/stage6-release.md`](docs/stage-logs/stage6-release.md)：
    阶段 6 完成与 km 0.3.0 发布记录。

## 参考

- avatar-next：`../avatar-next/`（内存实现与 bugfix 阅读案例）；
- task-lab：`../task-lab/`（启动/测试/库边界与学习方法的参考）；
- Linux MM 文档：<https://docs.kernel.org/mm/index.html>；
- Linux 内存分配指南：<https://docs.kernel.org/core-api/memory-allocation.html>。

## 许可

MIT，见 [`LICENSE`](LICENSE)。
