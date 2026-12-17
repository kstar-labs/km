# 阶段 6c 日志：范围 map/unmap 与根表生命周期

- 日期：2026-12-17
- 状态：**6c 完成（本文为 6c 当时快照）；后续 6d/激活/TLB/vmalloc 已完成**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 6c 契约](../stage6c-contract.md)、
  [阶段 6c ADR](../adr/0007-range-map-unmap-root-lifecycle.md)

## 1. 用户请求

用户确认下一阶段先做：“范围 map/unmap + 根表生命周期”。

## 2. 实现内容

- `include/km/pgtable.h`：
  - `struct km_pgtable.root_owned`；
  - `km_pgtable_alloc_root`；
  - `km_pgtable_destroy`；
  - `km_pgtable_map_range` / `km_pgtable_unmap_range`。
- `kernel/pgtable.c`：
  - 根表分配、清零、所有权标记；
  - 递归销毁中间表与 owned 根表、叶页不释放；
  - 范围 map 预检全部未映射、逐页映射、失败回滚；
  - 范围 unmap 的边界大页拆分、只读校验、清除、TLB 回调、空表回收；
  - 拆分 undo 日志和失败恢复；
  - 高 canonical 范围的低位索引推导；
  - 1 GiB → 2M → 4K 二级拆分路径。
- 测试扩展：
  - 测试页池支持 4 KiB/16 KiB 根表；
  - `pgtable.root-lifecycle`；
  - `pgtable.map-range`；
  - `pgtable.unmap-range`；
  - `pgtable.high-range`。

## 3. 测试结果

```text
[PASS] pgtable.formats
[PASS] pgtable.x86_64
[PASS] pgtable.aarch64
[PASS] pgtable.riscv64-sv39
[PASS] pgtable.riscv64-sv39x4
[PASS] pgtable.x86-ept
[PASS] pgtable.aarch64-stage2
[PASS] pgtable.invalid
[PASS] pgtable.map-unmap
[PASS] pgtable.map-rollback
[PASS] pgtable.huge-split
[PASS] pgtable.root-lifecycle
[PASS] pgtable.map-range
[PASS] pgtable.unmap-range
[PASS] pgtable.high-range
mem-lab: tests passed=15 failed=0
mem-lab: PASS
```

新增的 6c 测试首次运行通过；1G 二级拆分、失败回滚和高地址范围都在
同一套测试中加入。完整回归见 `make test-all`。

## 4. 关键决定

- 范围 map 不覆盖已有映射；对范围中的大页返回 `BUSY`，局部替换用基础页
  map。
- 范围 map 回滚只保证映射状态，空中间表可能被回收；不引入无界事务日志。
- 范围 unmap 的拆分数量有界，undo 日志用固定数组；1G 拆分失败时恢复原
  大叶。
- 根表大小/对齐通过已有 `page_ops` 分配，核心清零；Sv39x4 的 16 KiB 根
  表不再特殊处理。
- `destroy` 不负责 TLB；调用者必须保证没有 CPU 正在使用该根表。
- 当前仍没有页表锁/SMP；范围操作也不声称并发安全。

## 5. 已发现问题与处理

- 测试页池原来只支持 4 KiB；为测 Sv39x4 根表扩展为支持 4 KiB/16 KiB
  连续表页和失败注入。
- 范围 unmap 的 1 GiB 测试需要两个表页才能拆到 4 KiB；验证第二次分配
  失败时第一张新表也被释放。
- 范围校验使用高 canonical 地址的低位部分进行树遍历，测试新增高半区
  范围覆盖，避免只在低地址上工作。

## 6. 当前限制

- 范围 map 不覆盖已有大页；范围 unmap 跳过空洞；
- 无真实页表激活、TLB break-before-make/barrier、多 CPU shootdown；
- 无阶段 5 并发/锁/per-CPU；
- 无 vmalloc/VA 区域、缺页/COW；
- 无叶页所有权/引用计数、nofree/keep、内存属性；
- 无 x86 LA57、AArch64 16K/64K、RISC-V Sv48/Sv57；
- 根表销毁要求先停用页表，未做引用计数和激活中的销毁保护。

## 7. 下一步

建议进入之前讨论的第二批工作：

1. 阶段 5 并发/per-CPU 和 TLB 失效批次；
2. format pack（先 x86 LA57、RISC-V Sv48/Sv57，AArch64 16K/64K 稍后）；
3. x86_64 真实激活和 TLB；
4. vmalloc/VA 区域。
