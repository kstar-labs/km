# 阶段 6b 契约：页表页、基础页 map/unmap 与大页拆分

> 状态：**6b 页面粒度实现已完成（2026-12-17）；11 项 pgtable 测试通过。**
> 后续 [阶段 6c](stage6c-contract.md) 已补齐范围 map/unmap、根表分配/销毁和
> 整树销毁；[阶段 6d](stage6d-contract.md) 和
> [`km_vmalloc`](vmalloc-contract.md) 又完成了真实激活/TLB/BBM/shootdown 和
> vmalloc。本文件记录 6b 当时的实现快照。
> 关联：[阶段 6a 契约](stage6a-contract.md)、
> [阶段 6b ADR](adr/0006-page-table-page-ops-map-split.md)、
> [阶段 6b 日志](stage-logs/stage6b-map-unmap.md)。

## 1. 范围

本段完成：

- 页表页分配、清零、失败回滚；
- 基础页级 `map_page` / `unmap_page`；
- 大页（block/large leaf）拆分；
- 空中间表页回收（根表除外）；
- TLB 失效回调（由调用者的 page ops 提供）；
- 补齐 avatar-next 的另外两种页表：
  - x86_64 EPT；
  - AArch64 stage-2（avatar 的 L1/L2/L3 + 4 KiB page 配置）。

当前可通过统一前端 walk/map/unmap 的六种格式：

| 格式 | 地址宽度 | 级数 | 根表 | 说明 |
|---|---|---|---|---|
| `km_page_format_x86_64_4level` | 48 | 4 | 4K | x86 stage-1；4K/2M/1G 叶 |
| `km_page_format_x86_64_ept` | 48 | 4 | 4K | EPT；R/W/X 权限；2M/1G large leaf |
| `km_page_format_aarch64_4k` | 48 | 4 | 4K | AArch64 stage-1；L3 page、L2/L1 block |
| `km_page_format_aarch64_stage2` | 32 (IPA) | 3 | 4K（L1 仅 4 项） | avatar stage-2；只有 L3 page 叶 |
| `km_page_format_riscv64_sv39` | 39 | 3 | 4K | RISC-V stage-1 |
| `km_page_format_riscv64_sv39x4` | 41 (GPA) | 3 | 16K/2048 项 | RISC-V G-stage |

## 2. 新增 API

```c
struct km_pgtable_page_ops {
    void *ctx;
    km_status_t (*alloc_table)(void *ctx, size_t bytes, size_t align,
                               uint64_t *out_pa);
    void (*free_table)(void *ctx, uint64_t pa, size_t bytes);
    void (*flush_tlb)(void *ctx, uint64_t va, uint64_t size); /* 可为 NULL */
};

km_status_t km_pgtable_map_page(struct km_pgtable *table,
                                const struct km_pgtable_page_ops *pages,
                                uint64_t va, uint64_t pa,
                                const struct km_pte_attrs *attrs);
km_status_t km_pgtable_unmap_page(struct km_pgtable *table,
                                  const struct km_pgtable_page_ops *pages,
                                  uint64_t va);
```

- `alloc_table` 返回原始表页（不必清零）；核心按该级的表大小清零；
- 根表仍由调用者分配、清零、对齐后交给 `km_pgtable_init()`；本段不分配/
  释放根表；
- 中间表页由 `pages` 管理；unmap 回收空中间表页，不回收根表；
- 叶页（数据页）不由 map/unmap 分配或释放，也不检查 PA 是否真实可访问；
- `flush_tlb` 可为 NULL；提供时，map 成功后和 unmap 清项后调用；
- `map_page`/`unmap_page` 一次处理一个基础页（`1 << page_shift`），不是范围 API。

## 3. map_page 语义

- 目标基础页已经是叶项：`KM_ERR_BUSY`；
- 目标被更大的叶项覆盖：按需拆分大页，再替换目标基础页；
  - 失败时恢复原来的大页叶项，并释放本次新建的表页；
- 路径中间表缺失：分配、清零、安装表项；
  - 分配/编码失败时回滚本次所有新表；
- 目标路径中存在非法表项/非法表地址：`KM_ERR_INVALID`；
- VA/PA 未按基础页对齐：`KM_ERR_ALIGN`；
- 调用者提供 attrs；叶子编码先验证，避免拆完大页后才发现 attrs 非法；
- 不覆盖已存在的 **基础页叶项**；大页覆盖属于拆分替换路径。

## 4. unmap_page 语义

- 目标未映射：`KM_ERR_NOT_ALLOCATED`；
- 目标由大页覆盖：拆到基础页后清除目标项，其余子页保持原映射；
- 清除后从 level 0 向上回收全零中间表，直到根表为止；
- 拆分所需表页分配失败时回滚，目标映射不变；
- 不释放叶页；
- 先调用 `flush_tlb`，再释放空表页（释放顺序的硬件 TLB 语义仍需激活阶段
  补全，见限制）。

## 5. 分配/清零/回滚细节

- 表页大小由 `index_bits * 8` 推导；当前所有中间表页为 4 KiB；
- 分配对齐为几何中的基础页大小（当前 4 KiB）；调用者决定从 buddy、bitmap
  还是自定义池提供表页；
- 核心清零新表页，保证未使用的项为 ABSENT；
- map/unmap 在单页操作内记录新建表页和大页拆分的旧叶项；失败逆序恢复并
  释放新表页；
- TLB 回调本次拆分覆盖的最大叶范围（例如 2M 拆分时传 2M 对齐范围），否则
  传基础页。

## 6. TLB 说明

本段只提供失效回调，不激活页表：

- 调用者可在 `flush_tlb` 中执行 `invlpg`/TLBI/刷 CR3 等后端操作；
- map 成功后调用；unmap 在清除 leaf 后、释放空表页前调用；
- 拆分大页需要 break-before-make；真实硬件的次序、barrier 和多 CPU
  shootdown 尚未实现。当前模块不运行硬件页表，因此测试只验证回调范围与顺序
  的接口约定，不宣称 TLB 正确性已完成。

## 7. 测试矩阵（11 项）

新增/扩展：

- `pgtable.formats`：六种格式几何；
- `pgtable.x86-ept`、`pgtable.aarch64-stage2`：新格式 walk；
- `pgtable.map-unmap`：六种格式 map→walk→冲突→unmap→空表回收；
- `pgtable.map-rollback`：六种格式中注入第二个表页分配失败，验证清零失败
  路径不遗留映射/表页；
- `pgtable.huge-split`：五种有 2M 叶的格式，验证 map/unmap 拆分、邻居保持、
  失败拆分回滚、TLB 范围。

## 8. 尚未完成

- 范围级 map/unmap（连续 VA 长度、跨大页且原子回滚）——已在
  [阶段 6c](stage6c-contract.md) 完成；
- 根表分配/销毁 API、整棵地址空间销毁与表页泄漏检查——已在阶段 6c 完成；
- 页表/叶页的引用计数、所有权标志、cache/memory type；
- 真实 x86_64 页表激活、CR3/SAT P/VTTBR/hgatp、TLB shootdown、SMP 锁；
- vmalloc/VA 区域管理、guard page、缺页；
- x86 LA57、AArch64 其它 granule、RISC-V Sv48/Sv57；
- AArch64 stage-2 block（本实现按 avatar-next 只用 L3 page）；
- 阶段 5 并发/per-CPU。
