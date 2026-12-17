# `km_vmalloc` 契约：VA 区域管理与非连续页映射

> 状态：已实现（2026-12-17），随 **km 0.3.0** 的 STB 单头发布。
> 关联：[阶段 6d 契约](stage6d-contract.md)、
> [ADR 0012](adr/0012-explicit-vmalloc-layer.md)、
> [实现日志](stage-logs/stage6-vmalloc.md)。

## 1. 定位

`km_vmalloc` 是阶段 6 的可选 vmalloc/VA 管理层。它建立在已有模块上：

- 页表页由 `km_pgtable` 管理，根表由宿主提供并保持有效；
- 数据叶页由 `km_page_provider` 以 order 0 逐页申请；
- 宿主 `km_pgtable_page_ops` 提供表页分配/释放，并必须提供 `flush_tlb`；
- km 核心不写 CR3、不执行 TLB 指令，也不依赖 kt。

它**不是** Linux 的 VMA/缺页/COW 实现：不做按需分页、用户态、swap、文件映射。
这里只做“连续 VA 区间 + 非连续物理叶页 + guard 页 + 释放”的内核侧基础设施。

## 2. 配置与初始化

```c
struct km_vmalloc_config {
    struct km_pgtable *table;
    const struct km_pgtable_page_ops *page_ops;
    const struct km_page_provider *provider;
    const struct km_pte_attrs *attrs;
    uint64_t va_base;
    uint64_t va_size;
    uint64_t guard_pages;
    void *metadata;
    size_t metadata_size;
};
```

- `table`、`page_ops`、`provider`、`attrs` 在初始化时复制；根表本身仍归宿主所有。
- `va_base`/`va_size` 必须按基础页对齐；范围必须按格式 canonical。
- `guard_pages >= 1`，且 `va_size` 至少能容纳一个数据页加 guard。
- `metadata` 是宿主提供的位图空间；可用
  `km_vmalloc_metadata_size()` 查询最小字节数。`km_vmalloc_init()` 会把位图清零。
- `page_ops->flush_tlb` **必须非空**：释放叶页前必须完成 TLB 失效。
- 宿主必须串行化同一个 `km_vmalloc` 的分配/释放及其页表操作；km 不加锁。

## 3. VA 与 guard 页

- 使用范围位图做 page 级 first-fit：每次分配需要
  `ceil(size / page_size) + guard_pages` 个连续 VA 页。
- 数据页映射到 `va_base` 起的连续 VA；`guard_pages` 留在数据页末尾，始终不映射。
- 分配前用 `km_pgtable_walk()` 检查目标范围（含 guard）全部未映射；如果根表已有映射，
  返回 `KM_ERR_BUSY`，不会去拆分或覆盖。
- VA 区间必须专用于该实例；宿主不能在区间内自行放映射。

## 4. 分配与释放

```c
km_status_t km_vmalloc_alloc(struct km_vmalloc *vm, uint64_t size,
                             uint64_t *out_va);
km_status_t km_vmalloc_free(struct km_vmalloc *vm, uint64_t va, uint64_t size);
```

- `alloc`：逐页向 provider 申请 order-0 页并映射；任何一步失败都会
  解除已建映射、归还已申请的叶页、清除位图。物理页不连续是合法的。
- `free`：`va/size` 必须与成功 `alloc` 对应；内部会校验：
  - 位图范围全部已保留；
  - 起始页之前是未映射页（防止从分配中间开始切）；
  - 数据页都是基础页映射；
  - guard 页确实未映射。
- 校验通过后逐页 `unmap`；每次 `flush_tlb` 返回后才调用 provider 归还叶页。
  对 SMP 宿主，`flush_tlb` 必须包含跨 CPU shootdown（或证明该 VA 没有远端使用者）。
- 分配失败和释放失败都不允许泄漏 VA/叶页；内部没有分配器之外的内存占用。

## 5. 统计

```c
struct km_vmalloc_stats {
    uint64_t allocations;
    uint64_t frees;
    uint64_t live_allocations;
    uint64_t mapped_pages;
    uint64_t reserved_va_pages;  /* 数据 + guard */
    uint64_t failed_allocations;
};
```

统计只描述一个实例。页表页的泄漏由宿主页表页分配器/测试计数检查；叶页泄漏由
provider 的 alloc/free 计数检查。

## 6. 测试

`make test-vmalloc`（5 项）：

- `vmalloc.init-errors`：元数据大小、表/根/VA/guard/provider/flush/metadata 校验；
- `vmalloc.alloc-guard`：连续 VA、非连续物理页、guard 未映射、错误 free 校验；
- `vmalloc.rollback`：provider 失败、页表分配失败时的回滚与无泄漏；
- `vmalloc.reuse`：first-fit 复用、错误/重复 free；
- `vmalloc.stress`：300 次确定性伪随机分配/释放压力，检查 VA/页表/叶页/元数据泄漏。

另在 `make test-activation` 中增加 `activation.x86_64-vmalloc`：活动根下真实读写
vmalloc 映射、guard 页缺页、释放后数据页缺页，并核对页表页回落。

## 7. 当前限制

- 仅 order-0 叶页，不使用大页映射；
- `free` 必须传原始 `va/size`；没有额外记录每次分配长度；
- 没有独立的 `destroy()`：宿主先释放全部区间，再按自己的生命周期销毁根表；
- 没有 per-PTE cache 属性、NUMA、按需分页、用户态 VMA/COW；
- 根表是否仍被某 CPU 使用由宿主保证；km 不做激活引用计数。
