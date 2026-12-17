# ADR 0005：几何驱动 page walk，架构格式放独立后端

- 日期：2026-12-17
- 状态：**采用（阶段 6a）**；待学习者审查
- 关联：[阶段 6a 契约](../stage6a-contract.md)、
  [内存虚拟化设计](../memory-virtualization.md)、
  [架构无关 ADR](0002-arch-independent-memory-virtualization.md)

## 背景

用户要求实现虚拟内存管理，至少先支持 avatar-next 三架构的页表类型和 page
walk。当前 avatar-next 几何并不统一：

- x86_64：4 级，PML4/PDPT/PD/PT；
- AArch64：4 KiB granule 4 级；
- RISC-V Sv39：3 级；
- RISC-V Sv39x4 G-stage：仍是 3 级，但根表是 16 KiB、2048 项、11-bit 根索引。

未来还有 x86 LA57、Sv48/Sv57、AArch64 其它 granule、EPT/stage-2 等，不能把
4 级或 512 项写死进核心。

## 决策

1. **逻辑级数不固定，最大数组容量固定。** `geometry.levels` 运行时使用；
   `KM_PGTABLE_MAX_LEVELS = 6` 只限制核心的临时数组/层结构。walker 按
   `levels` 循环。
2. **每级保存独立索引几何。** `level[i].index_shift/index_bits/can_leaf`；
   level 0 是最低层，不使用 PML4/PUD 等架构命名。这样 Sv39x4 根索引 11 bit
   和未来不同 granule 不需要修改 walker。
3. **根表单独描述。** `root_bytes/root_align` 让 Sv39x4 的 16 KiB/16 KiB 对齐
   根表可表达；普通根表仍 4 KiB。
4. **核心只理解 ABSENT/TABLE/LEAF。** PTE 位布局、table/block/leaf 判定、
   PTE↔PA 编解码、canonical VA 检查都由后端 ops 提供。
5. **架构格式放独立后端。** 实现位于 `backends/`，公开格式声明位于
   `include/km/backends/`；核心 `kernel/`/`include/km/` 不包含架构 PTE 位或
   后端头。当前提供 x86_64/AArch64/Sv39/Sv39x4 四个格式。
6. **本段只做只读 walk。** 表页通过宿主 direct map 访问；不分配表页、不修改
   页表、不做 TLB/CR3/SAT P/VTTBR/hgatp 激活。后续映射 API 复用这套
   geometry/ops。
7. **RISC-V G-stage 现在就用独立几何验证模型。** 它与 stage-1 共用 PTE
   codec，但使用 41-bit GPA 校验和 Sv39x4 根表几何。

## 后果

- 核心 walker 可以支持 3/4/5 级而无需条件编译；当前四个格式只是几何数据。
- 架构相关格式不再散进核心；`make check-core-independence` 额外禁止核心
  include `km/backends/`。
- 后端是纯格式代码，不含 CPU 指令；TLB/根表激活仍由后续宿主/后端 port
  负责。
- 当前只覆盖 avatar-next 的三架构 stage-1 与 RISC-V Sv39x4；x86 EPT、
  AArch64 stage-2、x86 LA57、AArch64 其它 granule、Sv48/Sv57 需要后续加
  格式常量/后端。
- walk 通过 direct map 访问页表页，需要宿主已经建立 direct map；尚未处理
  映射改变的 TLB/并发语义。
- 缓存/内存类型、所有权标志（nofree/keep）、页表页分配与失败回滚留到后续。

## 待定

- 表页分配方式已由 [ADR 0006](0006-page-table-page-ops-map-split.md) 确定为
  `km_pgtable_page_ops` 回调，核心清零；
- TLB/根表激活接口放在宿主 port 还是架构后端；
- stage-2/EPT/AArch64 stage-2 是否复用同一 walker，还是保留后端接管 walk 的
  扩展点。
