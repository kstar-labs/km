# ADR 0011：激活/TLB 作为宿主提供的 `km_mmu_ops`

- 日期：2026-12-17
- 状态：**采用；x86_64 单核激活已实现，BBM/shootdown 待做**
- 关联：[阶段 6d 契约](../stage6d-contract.md)、
  [阶段 6 文档](../stage6c-contract.md)

## 背景

阶段 6a–6c 只实现了页表格式、walk、map/unmap、范围和根表生命周期；页表还没
真正写进 CR3，也没有本地或远端 TLB 失效。下一步必需让页表同时具备：

- 架构相关的根激活（CR3/SAT P/VTTBR/hgatp）；
- 本地 TLB 失效（INVLPG/TLBI 等）与排序屏障；
- 跨 CPU shootdown；
- 映射更新时的 break-before-make 契约。

用户明确要求把它们作为**同一阶段**（6d）处理，先做 x86_64 单核激活，再到
本地 TLB/BBM，最后做跨 CPU shootdown。

## 决策

1. **激活/TLB 指令留在架构宿主，不进入 km 核心。**
   km 提供 `struct km_mmu_ops`，由宿主/架构实现；km 不写 CR3，不发 TLB
   指令，也不 include 架构头。
2. **接口是可选能力，不增加必需 host port。**
   已有宿主的四个内存 host port 不变；需要激活/TLB 的宿主提供
   `km_mmu_ops`。
3. **接口分成 activation 和 local TLB 两类回调。**
   `activate`、`flush_range`、`flush_all`、可选 `barrier`；跨 CPU shootdown
   不放进本地 ops，由后续 kernel/host 机制实现。
4. **第一个实现是 x86_64 原生 4-level。**
   实现位于 mem-lab `arch/x86_64`（`arch_x86_64_native_mmu`），不是 km
   发布核心。它只接受普通 x86_64 4-level；EPT 等格式返回
   `KM_ERR_UNIMPLEMENTED`。
5. **真实测试优先于 mock。**
   测试用 km 构造新根，映射低 16 MiB 恒等窗口和非恒等测试页，真实写 CR3，
   并在新根下运行测试总结。
6. **break-before-make 和 shootdown 仍在同一阶段完成。**
   本次只提供接口与本地 flush 原语，负向 TLB/BBM 测试和跨 CPU shootdown
   作为 6d-2/6d-3 继续；不会另立阶段。

## 备选方案

- **把 CR3/INVLPG 放进 km 核心或 x86 格式后端**：会让跨架构发布的单头包含
  架构指令，破坏核心边界，不采用。
- **增加必需 host port**：会让不关心 MMU 的宿主也被迫实现激活/TLB，不采用。
- **把激活和 TLB 拆成两个阶段**：用户明确要求同阶段，不采用。

## 后果

- km 核心继续保持架构无关；页表格式与激活/TLB 的边界清楚；
- 宿主需要自己正确实现 CR3/TLB 以及 IRQ/并发语义；
- 跨 CPU shootdown 和 BBM 的正确性必须由后续 6d-2/6d-3 的真实测试补齐；
- 当前 x86 实现没有 PCID/ASID/VMID；后续扩展接口时要处理这些上下文；
- 根表何时可销毁仍由宿主保证；后续需要激活状态/引用计数机制。
