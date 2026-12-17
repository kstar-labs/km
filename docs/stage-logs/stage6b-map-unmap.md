# 阶段 6b 日志：页表页、基础页 map/unmap 与大页拆分

- 日期：2026-12-17
- 状态：**6b 页面粒度完成；阶段 6 其余部分未完成**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 6b 契约](../stage6b-contract.md)、
  [阶段 6b ADR](../adr/0006-page-table-page-ops-map-split.md)

## 1. 用户请求

用户要求实现上一轮列出的未做项：页表页分配、清零、失败回滚、map/unmap
和大页拆分；同时要求 avatar-next 里所有 page walk 都能使用统一前端，不管是
48 位、39 位还是 stage-2 PTE。

## 2. 实现内容

- `include/km/pgtable.h`：
  - `struct km_pgtable_page_ops`：表页分配/释放/TLB 回调；
  - `km_pgtable_map_page`、`km_pgtable_unmap_page`。
- `kernel/pgtable.c`：
  - 中间表页分配、核心清零、表编码安装；
  - map 失败回滚（释放新建表、恢复大页叶项）；
  - map 目标为大页覆盖时拆分，目标为基础页叶项时返回 `KM_ERR_BUSY`；
  - unmap 拆分大页、清除目标、从低到高回收全零中间表；
  - 拆分/分配失败回滚；
  - TLB 回调：map 成功回调；unmap 清项后、释放空表前回调；范围取最大拆分叶
    或基础页；
  - 根表不由本层分配/释放。
- 格式后端补齐：
  - `km_page_format_x86_64_ept`：4 级、48-bit GPA、R/W/X + large bit；
  - `km_page_format_aarch64_stage2`：avatar 的 3 级 L1/L2/L3、IPA 32 位、
    L1 只有 4 项、只有 L3 page 叶。
- 测试：
  - extend `pgtable.formats` 到六种格式；
  - `pgtable.x86-ept`、`pgtable.aarch64-stage2`；
  - `pgtable.map-unmap`：六格式 map→walk→冲突→unmap→回收；
  - `pgtable.map-rollback`：六格式注入第二次表页分配失败，验证回滚；
  - `pgtable.huge-split`：五种有 2M 叶的格式，验证 map/unmap 拆分、邻居保持、
    拆分失败回滚、TLB 范围。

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
mem-lab: tests passed=11 failed=0
mem-lab: PASS
```

实现后首次跑新增 map 测试已通过；大页测试首次失败是测试自己把 `va=0x1000`
的 PA 期望写成叶基址 `0x200000`（应为 `0x201000`），修正测试后通过。没有
为了让实现通过而放宽测试。

## 4. 设计决定

- map/unmap API 先做**单基础页**，不假装已有范围事务语义；当前用户明确列出
  的 map/unmap、分配/清零、失败回滚和大页拆分已覆盖。
- 表页由 `km_pgtable_page_ops` 注入，核心清零；这样测试用确定性页池可精确
  注入 OOM、统计回收，生产可接 buddy/bitmap/自定义页分配器。
- 根表仍归调用者；整棵页表树的创建/销毁留到下一步。
- map 允许拆大页但不覆盖已有 4K 叶项；已有 4K 叶项返回 BUSY。拆分/分配
  失败可恢复原状态。
- TLB 回调定义范围；真实硬件的 break-before-make、barrier、多 CPU shootdown
  仍未实现；当前模块没有激活实际页表，测试只验证范围/时机接口。
- AArch64 stage-2 按 avatar-next 的实际用法只支持 L3 page 叶；EPT 按 avatar
  的 R/W/X + large bit。

## 5. 当前限制

- 只有基础页级 map/unmap；没有连续范围 API、原子范围回滚或批量 TLB；
- 根表分配/销毁、整棵地址空间 destroy、表页泄漏检查未做；
- 无页表锁/SMP、无真实 CR3/SAT P/VTTBR/hgatp 激活、无 shootdown；
- 无 vmalloc/VA 区域管理/缺页/COW；
- 无叶页所有权、引用计数、nofree/keep、cache/memory type；
- 无 x86 LA57、AArch64 其它 granule、RISC-V Sv48/Sv57；
- 阶段 5 并发/per-CPU 仍未实现。

## 6. 下一步

1. 范围级 map/unmap，定义失败事务语义或返回部分进度；
2. 根表分配/销毁与整棵页表释放；
3. 真实 x86_64 页表激活、TLB 失效/多 CPU shootdown；
4. 之后做 vmalloc/VA 区域与缓存/所有权属性，再补阶段 5 并发。
