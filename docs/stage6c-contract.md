# 阶段 6c 契约：范围 map/unmap 与根表生命周期

> 状态：**6c 已完成（2026-12-17）；当时 15 项 pgtable 测试通过（现含 6d 的
> update-page 共 16 项）。** 后续 [6d](stage6d-contract.md) 完成了真实激活/TLB/
> BBM/shootdown，[`km_vmalloc`](vmalloc-contract.md) 完成了 vmalloc；缺页/COW
> 属可选后续阶段。
> 关联：[阶段 6a](stage6a-contract.md)、[阶段 6b](stage6b-contract.md)、
> [阶段 6c ADR](adr/0007-range-map-unmap-root-lifecycle.md)、
> [阶段 6c 日志](stage-logs/stage6c-range-root.md)。

## 1. 范围

本段完成：

- 连续范围 `km_pgtable_map_range()` / `km_pgtable_unmap_range()`；
- 范围 map 失败时回滚已建立的映射；
- 范围 unmap 的边界大页拆分、完整大页清除、空中间表回收；
- 范围 unmap 拆分失败/校验失败时的回滚；
- 根表分配 `km_pgtable_alloc_root()`；
- 整棵页表树销毁 `km_pgtable_destroy()`；
- 根表所有权字段 `root_owned`；
- 高 canonical 地址区域（x86/AArch64 48-bit、RISC-V Sv39）的范围测试；
- 1 GiB 大页二级拆分和二级拆分失败回滚。

## 2. API

```c
km_status_t km_pgtable_alloc_root(struct km_pgtable *table,
                                  const struct km_page_format *format,
                                  const struct km_pgtable_page_ops *pages);
km_status_t km_pgtable_destroy(struct km_pgtable *table,
                               const struct km_pgtable_page_ops *pages);
km_status_t km_pgtable_map_range(struct km_pgtable *table,
                                 const struct km_pgtable_page_ops *pages,
                                 uint64_t va, uint64_t pa, uint64_t size,
                                 const struct km_pte_attrs *attrs);
km_status_t km_pgtable_unmap_range(struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t va, uint64_t size);
```

`km_pgtable` 现在有 `root_owned`：

- `km_pgtable_init()` 设置 `root_owned=false`；
- `km_pgtable_alloc_root()` 通过 `pages->alloc_table(root_bytes, root_align)`
  申请根表、核心清零并设置 `root_owned=true`；
- 根表大小/对齐不必等于一个基础页，例如 Sv39x4 是 16 KiB/16 KiB 对齐；
- 中间表仍按各级表大小申请；叶页不由这些 API 分配或释放。

## 3. 根表与整树生命周期

`km_pgtable_destroy()`：

- 递归清空/释放所有中间表；
- 叶项清空，但**不释放叶页**；
- `root_owned=true` 时释放根表，`root_pa=0`、`root_owned=false`；
- `root_owned=false` 时只清空根表内容，根表仍归调用者；
- 根表当前被 CPU 激活时不能直接销毁；本 API 不做 TLB 全失效；
- 非法表项返回 `KM_ERR_INVALID`，此时可能已释放部分子树；合法树应无此错误。

## 4. 范围 map

`km_pgtable_map_range(table, pages, va, pa, size, attrs)`：

- `va`/`pa`/`size` 按基础页对齐，`size > 0`；
- 目标范围必须全部未映射；任何基础页已映射（包括被大页覆盖）返回
  `KM_ERR_BUSY`，不修改页表；
- 逐基础页映射，PA 连续递增；
- 每页中间表按需创建；任何页失败时回滚本次之前已映射的页；
- 失败后映射状态恢复；空中间表可能被回收（不保证保留调用前的空表结
  构）；
- 成功后可能逐页调用 `flush_tlb`（当前实现沿用 page map 的 TLB 回调）。

## 5. 范围 unmap

`km_pgtable_unmap_range(table, pages, va, size)`：

- `va`/`size` 按基础页对齐，`size > 0`；
- 未映射的区域跳过；全部未映射返回 `KM_OK`；
- 完全覆盖的大页直接清除，不必拆到基础页；
- 仅部分覆盖的大页（边界页）先拆到基础页，再清除范围内叶项；
- 清除后从低到高回收变空的中间表；
- 范围中仍存在部分覆盖的大页、非法表项，或拆分表页分配失败时，
  回滚本次已做的大页拆分，范围保持原内容；
- 清除叶项后调用 TLB 回调，再释放空表页；回调范围包括请求范围和被拆分
  的原始大页范围；
- 不释放叶页。

### 大页边界处理

1. 找到范围起点和终点 `end-1` 所在叶项；
2. 只有叶项未完整落在范围内时才拆到基础页；
3. 对范围做只读校验，确保范围内所有叶项都已完整覆盖且表项合法；
4. 清除范围内叶项（不立即释放表页）；
5. TLB 回调；
6. 沿范围路径回收变空的中间表。

### 高 canonical 地址

范围递推使用 `va_bits` 的低位进行索引和边界比较，实际 VA 用于：
- 后端 canonical 校验；
- 大页拆分路径查找；
- TLB 范围。

因此 x86/AArch64 48-bit 高半区和 RISC-V Sv39 高半区都能处理；范围不会
被误当成从 0 开始。测试包含高 canonical 地址范围。

## 6. 分配器与失败注入

- 范围 map 的原子性用“先预检目标全部未映射，再逐页 map，失败后 unmap
  已映射页”实现；不覆盖已有映射；
- 范围 unmap 只可能在拆分边界大页时分配表页；分配失败会回滚已拆分部分；
- 测试页池支持 4 KiB 和 16 KiB 根表分配，并能注入第 N 次分配失败；
- 1 GiB 叶拆到基础页需要两次表页分配，测试验证第二次分配失败时第一张
  新表也被回收、原 1 GiB 叶保持不变。

## 7. 测试矩阵（15 项）

新增：

| 测试 | 覆盖 |
|---|---|
| `pgtable.root-lifecycle` | 六格式根表 alloc/owned、map、destroy；调用者根表 destroy；根表分配失败 |
| `pgtable.map-range` | 六格式范围 map、冲突 BUSY、unmap、回滚注入失败 |
| `pgtable.unmap-range` | 2M/1G 大页部分与完整 unmap、1G 二级拆分、失败回滚、邻居保持 |
| `pgtable.high-range` | x86/AArch64/RISC-V Sv39 高 canonical 范围 map/unmap |

原有 11 项继续通过。

## 8. 尚未完成

- TLB break-before-make/barrier、跨 CPU shootdown、批量失效；
- 真实 CR3/SAT P/VTTBR/hgatp 激活；
- 根表被激活/多 CPU 使用时的销毁顺序；
- vmalloc/VA 区域、缺页、COW；
- 页表/叶页所有权/引用计数、nofree/keep；
- 范围 map 的“覆盖已有大页”语义（当前明确 BUSY）；
- 阶段 5 并发/per-CPU；
- 常见格式扩展（x86 LA57、AArch64 16K/64K、RISC-V Sv48/Sv57）。
