# 阶段 6a 日志：页表几何与三架构 page walk

- 日期：2026-12-17
- 状态：**6a 完成；阶段 6 其余部分未完成**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 6a 契约](../stage6a-contract.md)、
  [阶段 6a ADR](../adr/0005-page-table-geometry-backends.md)

## 1. 用户请求

用户提出：“我想实现虚拟内存管理（至少现在要支持 avatar-next 三架构的页类型，
就是 page walk 那一套）”，并在建议后确认“开干”。因此本轮先做 page walk、
页表几何和后端 PTE codec，不把 map/unmap/TLB 一起塞进来。

## 2. 实现内容

- `include/km/pgtable.h`、`kernel/pgtable.c`：
  - 运行时级数、每级索引 shift/bits、根表 bytes/align、`KM_PGTABLE_MAX_LEVELS=6`；
  - `ABSENT/TABLE/LEAF` 和规范化 read/write/execute/user/global/accessed/dirty；
  - 只读 `km_pgtable_walk`，使用 `km_host_phys_to_virt` 读取表页；
  - 后端 `decode/encode/validate_va` 接口；
  - 根表对齐、表/叶地址对齐、canonical VA 校验、非法 PTE 组合拒绝。
- 架构格式后端：
  - `backends/x86_64/pgtable.c` + `include/km/backends/x86_64.h`；
  - `backends/aarch64/pgtable.c` + `include/km/backends/aarch64.h`；
  - `backends/riscv64/pgtable.c` + `include/km/backends/riscv64.h`；
  - RISC-V 提供 Sv39（stage-1）和 Sv39x4（G-stage，16 KiB/2048 项根表）。
- 测试 `tests/pgtable_tests.c`：6 项，包含四种格式、PTE 编解码、4K/2M/1G
  叶、非规范 VA、根层非法叶、W&!R、Sv39x4 根索引等。
- `check-core-independence` 增加禁止核心 include `km/backends/` 的检查。

## 3. 测试结果

```text
[PASS] pgtable.formats
[PASS] pgtable.x86_64
[PASS] pgtable.aarch64
[PASS] pgtable.riscv64-sv39
[PASS] pgtable.riscv64-sv39x4
[PASS] pgtable.invalid
mem-lab: tests passed=6 failed=0
mem-lab: PASS
```

回归：

- `make test`：8 项通过；
- `make test-pmm`：15 项通过；
- `make test-buddy`：13 项通过；
- `make test-slab`：12 项通过；
- `make test-all` 已包含 `test-pgtable`，全部通过；
- 当前沙箱 KVM 仍不可用，测试在 TCG 下完成。

实现后首次构建只有一个测试表达式优先级告警，修正后 6 项首次运行全部通过。

## 4. 关键决定

- 不固定死页表级数：用后端 geometry 的 `levels`，最大数组 6；当前格式是
  3/4 级，Sv39x4 证明根表几何也能不同。
- 核心不解析 PTE 位：x86 PS、AArch64 table/block/page、RISC-V R/W/X
  全部由后端分类。
- 表页只通过 direct map 读取；本轮 leaf PA 可以是合成地址，walk 不访问
  真正的 leaf 页。
- 当前没有 TLB/根表激活/映射 API/表页分配；这些属于 6b，不假装本阶段已经
  有“完整虚拟内存管理”。

## 5. 当前限制

- 只读 walk；不能 map/unmap，也不分配/清零表页；
- 无 TLB/CR3/SAT P/VTTBR/hgatp 激活；无多 CPU shootdown；
- 无 x86 EPT、AArch64 stage-2、x86 5-level、AArch64 16K/64K granule、
  RISC-V Sv48/Sv57 格式常量；
- 无 cache/memory type 与 nofree/keep 所有权字段；
- 无 vmalloc/VA 区域管理/guard page/缺页；
- 阶段 5 的 SMP/锁/并发语义仍未实现（用户本轮要求先做虚拟内存）。

## 6. 下一步

阶段 6b：
1. 页表页分配/清零/失败回滚；
2. map/unmap/覆盖/范围拆分、TLB 失效接口；
3. 真实 x86_64 后端激活和映射验证；
4. 然后补其它 granule/5-level/EPT/AArch64 stage-2 或回到并发阶段 5。
