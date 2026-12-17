# ADR 0004：页层/对象层分离，slab 的页后端可切换

- 日期：2026-12-17
- 状态：**采用（阶段 4）**；待学习者审查
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 4 契约](../stage4-contract.md)、
  [阶段 3 ADR](0003-buddy-order-allocator.md)

## 背景

阶段 3 留下了 `km_pmm`（任意连续页数）与 `km_buddy`（order 页）两个页层。
阶段 4 要在这个页层上做对象缓存；用户明确询问：“将来用户可以选择使用
buddy/slab 吗？”

需要回答两层问题：

1. 用户能否直接使用页分配器，而不是被迫使用对象分配器？
2. 用户使用 slab 时，能否换下面的页分配器？

## 决策

1. **页层和对象层是两个独立选择。** `km_buddy`/`km_pmm` 仍然是公共 API，用户
   可以直接调用；`km_slab` 是可选上一层。slab 不替换页层，也不强制所有分配
   都经过 slab。
2. **slab 通过 `km_page_provider` 取得页。** 提供者是一个很小的函数指针接口
   （`alloc_order`/`free_order` + `max_order`）；`km_slab` 不 include
   `km_buddy.h` 或 `km_pmm.h`。
3. **提供两个现成适配器：**
   - `km_buddy_page_provider()` → `km_buddy_alloc/free`；
   - `km_pmm_page_provider()` → `km_pmm_alloc_pages/free_pages`；
   - 用户也可以自己填 provider，接入其它页分配器。
4. **`km_slab` 是通用多 size class 的 kmalloc 风格分配器。** 固定 class
   16..2048；大于 2048 的请求按 order 回退到页后端。
5. **对象元数据放在宿主提供的 arena。** 每页不使用内嵌 header；对象页只存
   对象内容。slab 描述符、分配位图、freelist 后继数组、大对象记录都在 arena。
6. **空 slab 同步归还页后端。** 不在阶段 4 缓存 empty slab，不做后台
   shrink/reclaim。
7. **释放校验靠元数据扫描，不解引用任意指针。** 从活跃 slab 范围和大对象
   记录中定位指针；错误对齐/内部指针/非归属指针/立即 double free 可拒绝。
8. **大对象释放保留 tombstone**，直到记录槽需要复用；跨复用 double-free
   检测仍有明确限制。
9. **对象地址经 `km_host_phys_to_virt` 返回。** 阶段 4 需要宿主 direct map；
   底座保留 PA 0 避免 NULL 对象地址。

## 后果

- 用户可以选择：
  - 直接用 `km_pmm` 按任意连续页数分配；
  - 直接用 `km_buddy` 按 order 分配；
  - 用 `km_slab` 分配小对象，并选择 buddy 或 bitmap 作为页后端；
  - 也可自定义页 provider。
- slab 的页后端替换不需要改 slab 主体，只需提供函数指针；
- 元数据容量由 `max_slabs`/`max_large`/slab order 显式决定，宿主需要先计算；
- 空 slab 不缓存导致分配/释放抖动；后续若做 shrink/缓存，需要增加 empty
  list/回收策略；
- 指针校验与活跃 slab 数线性相关；大对象回退有记录表容量限制；
- 没有 per-CPU/并发保护/zone/compaction；这些留到后续阶段；
- 没有专用 `kmem_cache` 接口；当前所有小对象共享固定 class 表。

## 待定

- 是否需要按用户需求提供 per-cache（`kmem_cache` 风格）API；
- 空 slab 缓存/回收策略与阶段 5 的并发/per-CPU 交互；
- 统一页分配器 ops 是否值得作为独立公共接口，或只保留 provider 适配器。
