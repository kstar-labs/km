# 内存虚拟化：终极目标的知识地图与设计

> 状态：**目标与设计草案（阶段 8）**。依赖阶段 5（并发）和阶段 6（页表/TLB），
> 是 mem-lab 的最终阶段。先读 [学习计划](../MEM_LEARNING_PLAN.md) 和
> [知识地图](knowledge-map.md)。
>
> 本文是范围/契约草稿，不是阶段 8 的实现设计定稿。最终 API 名字和工作划分在
> 阶段 8 开始前确定。

## 0. 先划清边界

“模块支持内存虚拟化”最容易滑向“重做整个 VMM”。**用户已确认：本项目只做
内存抽象，不做 VMM/vCPU。** 本文按这个范围定义：

**内存模块提供**：

- guest 物理地址空间（GPA）的对象管理：RAM 窗口、MMIO/空洞、保留区；
- 二级地址翻译（stage-2 / EPT / NPT / G-stage）的通用编排与后端接口；
- guest 物理页的后端分配、清零、所有权、释放；
- 缺页驱动的按需映射：fault → 判断 RAM/MMIO → 分配并映射 → 重试；
- 映射查询、权限、批量/块映射、TLB 失效接口；
- 多 vCPU 并发缺页时的串行化、幂等和失败语义；
- 统计与失败路径（OOM、部分块映射、并发兄弟 vCPU 已映射等）。

**宿主/VMM 负责**（不属于本模块）：

- vCPU 的创建、调度、寄存器/FPU 现场；
- VMCS/VM-exit、EL2 trap、H extension 的进入/退出与 decode；
- 设备 MMIO 模拟、中断/定时器、guest 启动与引导；
- 决定一次 fault 是“RAM 缺页”还是“设备 MMIO”并调用模块；
- 什么时候停止 vCPU、什么时候可以销毁地址空间；
- VM 生命周期、迁移编排、脏页追踪策略（可作为后续扩展）。

**架构无关的边界**：

- 核心不 include 架构头，不写 EPT/NPT/VTCR/hgatp 的位格式，不直接发
  `invept`/`tlbi`/`hfence` 指令；
- 嵌套页表格式、根表对齐、TLB 语义、CPU 激活方式由“翻译后端”提供；
- 首个后端可以是 x86_64 EPT；AArch64 stage-2 和 RISC-V G-stage 是同一接口的
  其它实例，而不是把 #ifdef 塞进核心。

不要把这条线和另外两条线混起来：

1. **普通内核/用户虚拟内存**（阶段 6/7）：GVA→PA、per-process page tables、
   VMA/COW；没有“guest 控制自己的第一级页表”这层。
2. **设备 DMA/IOMMU**：IOVA→PA，设备发起；它和 stage-2 都是“第二级翻译”，
   但主体、页表、缓存和失效指令不同。
3. **guest stage-2**：GPA→HPA，CPU 发起；guest 的第一级 GVA→GPA 由 guest
   自己管。

## 1. 两级翻译的心智模型

```text
guest 虚拟地址 GVA
      │  guest 自己的页表（由 guest 操作系统控制）
      ▼
guest 物理地址 GPA
      │  stage-2 / EPT / NPT / G-stage（由宿主/VMM 控制）
      ▼
宿主物理地址 HPA
```

- guest 第一次访问一个未映射的 GPA：硬件产生 stage-2 fault / EPT violation /
  guest-page fault，VMM 接管。
- VMM 看 GPA：
  - 在 guest RAM 窗口内：让模块按需分配宿主页并装二级映射；
  - 在 MMIO/设备窗口：交给设备模拟；
  - 越界/非法：向 guest 注入 fault（或停止 VM）。
- **缺页只是补映射，不替 guest 完成这次访问**：不推进 guest PC/ELR，让 guest
  重试同一条指令。MMIO 模拟则是 VMM 替 guest 做了访问，需要推进指令。两者
  走反了的症状分别是“死循环”和“跳过一条随机指令”。
- 初始二级页表可以为空：空表 = 全 trap；这样 MMIO 不需要先把非 RAM 区间
  清掉，也天然支持每次 guest RAM 只按需分配。
- GPA 不需要等于 HPA：guest 的 0 地址必须从 0 开始（x86 Linux 假定低端有
  常规内存），而宿主的物理 0 不能随便送给 guest；按需分页后每个 GPA 独立映射
  到一个现分配的 HPA，旧的 `hpa_base + gpa` 线性偏移可以消失。

## 2. 三种架构的同一件事

avatar-next 里已有三份“同模板不同格式”的实现，读它们时要把共同语义和格式
差异分开：

| 架构 | 机制 | 关键文件（avatar-next） | 差异点 |
|---|---|---|---|
| x86_64 | EPT | `include/arch/x86_64/ept.h`、`kernel/mm/x86_64/ept.c` | 4 级；EPT PTE 是 R/W/X + 内存类型，**不是**普通 x86 PTE；2 MiB 大页；根是 EPTP；返回/刷新用 INVEPT；INVEPT 只作用于当前逻辑处理器 |
| AArch64 | Stage-2 | `include/arch/aarch64/stage2.h`、`kernel/mm/aarch64/stage2.c` | LPAE 3 级（`VTCR_EL2`）；`VTTBR_EL2` 含 VMID；AF/S2AP/XN；软件 owner 位；TLBI 作用于“当前 VTTBR 指定的 VM”，刷新前要处理 VTTBR |
| RISC-V | G-stage | `include/arch/riscv64/gstage.h`、`kernel/mm/riscv64/gstage.c` | Sv39x4；`hgatp` 根表 16 KiB 对齐；PTE 格式像 Sv39 但含义是 GPA→HPA；`hfence.gvma` 的 VMID 操作数不依赖当前 hgatp |

共同点：

- 每个 VM 独立 context（不能全局一份；第二个 VM 会覆盖第一个）；
- 空表即全 trap；
- 4 KiB 页映射 + 2 MiB 块映射（一次装整块以减少 VM-exit/EL2/HS-mode 往返）；
- 有 `map_page/map_block/map_range/lookup/..._tlb_flush` 形状的接口；
- 销毁前要求该 VM 的 vCPU 已退出；
- 表页和 guest 页都要记账，全部由 PMM 提供；
- 缺页路径在多 vCPU 下会并发。

跨架构的坑：

- **根表对齐**：RISC-V `hgatp` 需要 16 KiB 根表；AArch64 `VTTBR` 有 VMID
  和对齐要求；x86 EPTP 有 walk length/内存类型位。通用的“表页 4K 对齐”不够。
- **表项格式/权限**：EPT 的 R/W/X 位布局和普通 x86 PTE 不同；AArch64 stage-2
  的 AF、S2AP、XN、owner 位是格式特定的；RISC-V 的 G-stage PTE 和第一级
  PTE 看起来一样，但地址含义和权限语义不同。
- **TLB 失效**：x86 `INVEPT` 是本逻辑处理器；AArch64 的 TLBI 按当前 VTTBR
  生效；RISC-V 的 `hfence.gvma` 操作数不依赖当前 hgatp。不要把“本地刷一条”
  当成跨 CPU 正确性的全部。
- **根表结构**：即使没有叶子映射，根→中间表的“表链”也必须存在；漏掉会导致
  硬件永远走不到叶子，症状是“guest 在一条指令上无限 fault”，而软件 lookup
  却可能命中。
- **失败返回值**：`map_block()` 返回“本次新装的页数”时，0 可能表示“兄弟
  vCPU 已经装好”而不是 OOM；成功判据必须是 `lookup()`。这是 avatar-next
  多 vCPU 缺页的真实 bug。

## 3. 必须先定的契约

### 3.1 地址空间与区域

- guest 地址空间由谁创建？模块对象还是宿主 VMM？
- RAM 窗口如何描述：起点/大小/对齐、是否多个不连续窗口、是否允许 hotplug；
- MMIO/空洞是“显式区域”还是“表里没有就 trap”；
- guest 物理地址宽度（x86 4 GiB 窗口 / AArch64 IPA 32 位 / RISC-V Sv39x4
  2 TiB 根）由谁决定；
- guest RAM 是否需要物理连续？按需分页下通常不需要；但设备 DMA 恒等窗口
  必须 IPA==PA，且对应宿主物理区间要提前保留。

### 3.2 翻译后端接口

一个 architecture-independent 的核心应该只依赖以下能力（名字待定）：

- 几何：页大小、各级表项数/覆盖范围、根表对齐、物理地址/表项宽度；
- 生命周期：创建/销毁翻译表、激活/停用（写 EPTP/VTTBR/hgatp 属于宿主或
  后端的 CPU 上下文操作）；
- 映射：设置/清除/修改一页或一块，权限/内存类型；
- 查询：GPA→HPA、是否已映射、leaf 的所有权；
- TLB：按 VM、按 GPA、按全体的失效；
- 页表页的分配/访问：是交给核心统一从 PMM 分配，还是后端自己调用 PMM？

两种可行拆分：

1. **后端拥有格式和 walk，核心拥有策略与页**：核心负责 guest 区域、页分配、
   所有权、锁、失败语义；后端负责表项编码、根表/中间表结构、TLB 指令。
   优点是核心真正架构无关；缺点是后端接口较大。
2. **通用 walk + 后端只提供编码器**：核心实现多级 walk/拆合，后端提供
   PTE 位定义/尺寸/特殊位。可复用度高，但不同架构的根表、AF、内存类型、
   大页规则差异很难被一个通用 walk 完整覆盖，容易变成泄漏的抽象。

建议在阶段 8 先做接口原型并用 mock 后端验证，再决定。无论哪种，页表页和 leaf
页的所有权、清零、失败回滚必须在核心或后端之一有唯一责任，不能两边都“顺手
处理”。

### 3.3 映射成功/失败

- 用显式结果（status + out 参数），避免“返回页数 0”这种语义歧义；
- 如果后端/接口返回“本次新装页数”，调用者必须再 lookup 才能确认成功；
- 部分成功（例如 2 MiB 块里 PMM 只够装 300 页）要定义：返回什么、已装的页
  是否保留、下一次 fault 怎么继续、如何回滚；
- OOM 时不能把“没页”和“已经有人装了”混在一起；
- 页内容默认清零，防止跨 VM 数据泄漏；明确哪些映射需要清零、哪些是设备页。

### 3.4 所有权

- 哪些 leaf 页是模块从 PMM 分配、需要销毁时释放的？
- 设备 MMIO 映射、NPU/无 IOMMU 设备的恒等窗口、驱动 pin 的页、共享页不能被
  stage-2 销毁时释放；
- AArch64 用 PTE 软件 owner 位区分“本模块拥有的 PMM leaf”；x86 当前靠表的
  slot/有效位遍历；RISC-V 由表结构遍历。通用核心必须把“是否由我释放”做成
  显式策略，不能靠 GPA 范围猜；
- 页共享/引用计数与 stage-2 的关系以后定义；本阶段至少保证“一页只释放一次”。

### 3.5 并发与 TLB

- 同一 VM 的多个 vCPU 可能同时缺页同一个 GPA/2 MiB 块：必须有 VM 级锁保护
  “查找-分配-装表”；不能让两个 vCPU 各分配一套并互相覆盖；
- 锁内不能做长操作/日志/可能睡眠的事；PMM 锁和 VM 锁的锁序要固定；
- 兄弟 vCPU 已经映射时，当前 vCPU 应视为成功并重试 guest 指令；
- 建立/修改/撤销映射后 TLB 失效的时机、范围（本地/远端）、与释放页的顺序；
- vCPU 退出/销毁前不能释放表页或 leaf 页；API 要写清“调用时无 vCPU 在跑”或
  “由宿主负责停机/远端 flush”；
- 一个页可能同时被 guest、宿主验证代码或设备访问；解除 stage-2 映射≠释放页。

### 3.6 生命周期与失败

- 销毁 guest 地址空间要释放：leaf 页（仅 owned）、PT 页、根表页、统计；
- 失败路径不能留下“表里指向已释放页”的状态；
- 多 VM 隔离：VM 的表/页/统计独立；分配出来的 HPA 不能被另一个 VM 通过旧
  映射访问；
- 设备/CPU 缓存（IOMMU TLB、EPT TLBs）的失效是正确性，不是优化。

## 4. 阶段 8 的拆分（建议）

真正实现前先完成阶段 5（并发）和阶段 6（页表/TLB）。建议子阶段：

### 8a 通用 guest 内存对象 + 后端接口 + mock 后端

- 定义 guest RAM 区域、MMIO 空洞、地址空间生命周期；
- 定义后端接口（格式/几何/映射/查询/TLB/激活）；
- 用 mock 后端实现“记录型页表”，在无硬件条件下验证：
  - RAM/MMIO 判定、按需映射、lookup、权限；
  - 所有权、OOM 注入、部分失败、销毁/泄漏；
  - 多并发 fault 的幂等与单次分配；
  - TLB 失效调用的次数/范围（mock 可观察）。
- 这是架构无关核心的单元测试基线。

### 8b 第一个真实后端

- 优先选择当前环境可验证的架构；x86_64 EPT 需要 VMX/EPT（QEMU/KVM 嵌套时
  还要宿主允许 nested virtualization），AArch64 stage-2 需要 EL2（QEMU virt
  的 virtualization 配置），RISC-V G-stage 需要 H extension；
- 先写“页表结构测试”：根表放置、中间表、4K/2M 映射、权限、查询、销毁；
- 若环境支持，再在**测试宿主**里用最小 guest/vCPU 验证真实 fault/retry/TLB
  （vCPU/VM-exit 属于宿主/VMM，不属于模块）；
- 真实硬件行为不能只用 mock 代替；mock 验证的是核心逻辑，不是位格式/CPU
  语义。

### 8c 缺页路径、并发与失败

- 接入 vCPU fault：`is_ram` 判断、RAM 缺页不推进 PC、MMIO 才推进；
- 多 vCPU 同块/同页 fault 压力；map 成功判据用 lookup；
- PMM OOM、块映射部分成功、失败后重试；
- 远程 TLB shootdown 与“何时可以释放页”；
- 统计（premap/fault/owned pages）与账本；
- 多 VM 隔离、删除 VM 时的页/表回收。

### 8d TLB/销毁/隔离的最终验收

- 解除映射后 guest 不再能访问旧 HPA；
- 释放页前失效（或调用前确保 vCPU 停止）；
- 销毁后 PMM 空闲页数恢复（按契约），无表页/leaf 泄漏；
- 设备恒等窗口、MMIO、非 owned 页不被销毁释放；
- 可选：大页、共享页、脏页追踪、访问位、迁移等扩展。

具体的验收测试和允许的非目标在进入阶段 8 前写进本文件/阶段计划。

## 5. 架构无关的实现约束

- 核心（`include/km/`、`kernel/`）不能 include `arch/`、`host/`、`kt/`；
  `make check-core-independence` 至少做 include 边界检查；
- 页大小是配置（`KM_CONFIG_PAGE_SHIFT`），不是“永远 4 KiB”；当前 x86_64
  底座使用默认 4 KiB；其它宿主可覆盖；
- 不把 x86 PTE/EPT 的位定义、`VTTBR`/`hgatp`、`INVEPT`/`TLBI` 指令放进通用
  核心；这些在架构后端/port；
- 通用核心的测试要有 mock 后端，真实后端要有格式/结构测试；
- 阶段 8 的架构无关性至少应由“一个真实后端 + 一个 mock/第二个后端”验证，
  而不是只靠“代码看起来没有 x86”。

## 6. avatar-next 的阅读路线（内存虚拟化）

按问题读，不要一次通读三套实现：

1. `include/arch/x86_64/ept.h` + `kernel/mm/x86_64/ept.c`
   - 为什么每个 VM 一份 context？空表如何成为“全 trap”？
   - EPT PTE 的 R/W/X/内存类型/2 MiB 大页；`EPTP` 编码；
   - `map_lock` 保护什么？`map_block()` 返回 0 为什么不能直接当失败？
   - `INVEPT` 为什么只作用于当前 CPU？
2. `include/arch/aarch64/stage2.h` + `kernel/mm/aarch64/stage2.c`
   - LPAE 3 级、`VTCR_EL2`/`VTTBR_EL2`、VMID；
   - AF/S2AP/XN 与软件 owner 位；
   - 为什么 TLBI 与当前 VTTBR 有关，刷新前要做什么？
3. `include/arch/riscv64/gstage.h` + `kernel/mm/riscv64/gstage.c`
   - Sv39x4、16 KiB 根表、`hgatp`；
   - 为什么 `hfence.gvma` 不依赖当前 hgatp？
   - “负向 TLB 缓存”与刷新策略的权衡。
4. 缺页处理路径：
   - `kernel/vmm/x86_64/vmx.c`（EPT violation 分支）；
   - `kernel/vmm/aarch64/el2_run.c`（Data Abort / stage-2）；
   - `kernel/vmm/riscv64/hext_run.c`（guest-page fault）；
   - 注意 RAM 缺页不推进 PC，MMIO 模拟推进 PC；
   - 注意“先分 RAM/MMIO，再决定谁处理”的顺序。
5. `kernel/vmm/loader/guest_mem.c`：加载期如何显式映射 guest 内核/DTB/initrd。
6. `docs/vmm/MULTI_VCPU.md`：§5.3 stage-2 并发、map_lock、lookup 判据；
   以及多 vCPU/中断/上下文的其他坑。
7. `docs/vmm/X86_VMX_GUIDE.md`、`docs/vmm/AARCH64_GUEST_NPU.md` 等：
   了解 vCPU/设备/设备 DMA 恒等窗口如何与 stage-2 交互。

读完后至少能回答：

- 为什么不能让两个 vCPU 各自调用 `map_block` 而不加锁？
- 为什么“返回 0”不是可靠的 OOM 判据？应该用什么？
- 为什么设备 MMIO 和 guest RAM 缺页的 PC 处理相反？
- 为什么关闭/销毁 VM 前必须确保 vCPU 已退出？
- 为什么 IOMMU 页表、普通页表、stage-2 三者不能共用一个 PTE 格式抽象？
- 如果宿主支持多个架构，哪些代码可以共享，哪些必须是后端？

## 7. 已确认范围与待确认项

**已确认**：

- 模块只做内存抽象（guest 内存/二级地址翻译/缺页映射/TLB/所有权等），
  **不做 VMM/vCPU/VM-exit/设备模拟**；这些由宿主/VMM 负责；
- 模块核心架构无关；架构相关页表格式/TLB 属于后端/port。

**仍待确认**：

1. **后端位置**：核心只定义接口，由宿主提供 EPT/stage-2/G-stage 后端；还是
   模块仓库自带这些架构后端（至少 x86_64 EPT）？
2. **架构验证**：最终至少验证哪些架构？x86_64 EPT、AArch64 stage-2、RISC-V
   G-stage 三选一/三选多？验证环境是否支持所需的硬件虚拟化（QEMU/KVM 嵌套、
   EL2、H extension）？
3. **可选特性**：2 MiB/更大块映射、共享页/COW、脏页追踪、访问位/迁移、
   IOMMU、DMA 恒等窗口——哪些进入最终验收，哪些是后续？
4. **对象模型**：地址空间对象用静态池还是宿主提供的 arena？guest 地址空间的
   生命周期/销毁时机由谁负责？

在上述仍待确认项解决前，阶段 8 只保留为目标，不写实现；
`docs/memory-virtualization.md` 可以随阶段推进持续调整。
