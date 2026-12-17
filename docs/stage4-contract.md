# 阶段 4 契约：slab/kmalloc 对象分配器

> 状态：**已实现（2026-12-17）；12 项阶段 4 测试通过。**
> 关联：[学习计划](../MEM_LEARNING_PLAN.md)、
> [阶段 3 契约](stage3-contract.md)、
> [ADR 0004](adr/0004-slab-page-provider-choice.md)、
> [阶段 4 日志](stage-logs/stage4-slab.md)。

## 1. 范围与分层

阶段 4 增加可选的**对象层**，页层仍由用户选择：

- `km_pmm`：任意连续页数；
- `km_buddy`：`2^order` 页；
- `km_slab`：16..2048 字节的小对象缓存，以及大对象向页后端的 order 回退；
- `km_slab` 通过 `km_page_provider` 取页/还页，不硬编码某个页分配器：
  - `km_buddy_page_provider()`；
  - `km_pmm_page_provider()`；
  - 也可以提供自定义函数指针适配器。

因此用户可以直接用页层，也可以用对象层；用对象层时仍可选择页后端。阶段 4
不提供 per-cache 专用对象接口，`km_slab` 是一个 kmalloc 风格的通用多 size
class 分配器。

## 2. 公共 API 摘要

```c
struct km_page_provider {
    void *ctx;
    size_t max_order;
    km_status_t (*alloc_order)(void *ctx, size_t order, uint64_t *out_pa);
    void (*free_order)(void *ctx, uint64_t pa, size_t order);
};

km_status_t km_slab_metadata_size(const struct km_slab_config *config,
                                  size_t *out_bytes);
km_status_t km_slab_init(struct km_slab *slab,
                         const struct km_slab_config *config,
                         void *arena, size_t arena_size);
km_status_t km_slab_alloc(struct km_slab *slab, size_t size, void **out_ptr);
km_status_t km_slab_free(struct km_slab *slab, void *ptr);
km_status_t km_slab_get_stats(const struct km_slab *slab,
                              struct km_slab_stats *out);
```

`km_slab_config` 包含：页后端、slab 的 order、大对象允许的最大 order、
活跃 slab 描述符数量上限 `max_slabs`、大对象记录槽数量 `max_large`。

## 3. 对象语义

### 3.1 size class

固定 size class（字节）：

```text
16, 32, 64, 128, 256, 512, 1024, 2048
```

- `1..2048` 的请求向上取整到最近 class；最小对象对齐 16 字节；
- 对象地址按所属 class 的大小（2 的幂）对齐；slab 页来自宿主 direct map，
  页基址按页对齐；
- `size > 2048` 走页回退：页数为 `ceil(size / KM_PAGE_SIZE)`，向上取到
  `2^order` 页，交给页后端；
- 大对象地址页对齐；API 不提供超过页对齐的额外大对齐保证；
- `size == 0` 返回 `KM_ERR_INVALID`；超过 `max_order` 可覆盖的字节数也返回
  `KM_ERR_INVALID`；
- **不清零**对象或页内容；`km_slab_alloc` 成功后对象内容未定义（可能保留旧值）。

### 3.2 slab、freelist 与状态

- 一个 slab 是从页后端取得的 `2^slab_order` 页，按 class 切成 `object_count`
  个槽位；
- 每个 slab 在 arena 中保存描述符、每对象分配位图和 freelist 后继数组；
- 分配优先从 partial（未满且非空）slab 取，否则向页后端取新 slab；
- 一个对象释放后，slab 可能处于：
  - partial：还有空闲对象；
  - full：没有空闲对象；
  - empty：最后一个对象释放，同步把整块页归还页后端，描述符回收。
- 当前不缓存 empty slab，也不做后台 shrink/reclaim；这保证所有对象释放后
  页和 slab 的活跃账本能回到零；
- 分配不清零；释放也不写对象内容（元数据在 arena 中，不在对象页里）。

### 3.3 大对象回退与 tombstone

- `size > 2048` 使用页后端的 order 块；
- 大对象记录槽分 `unused/active/freed` 三种状态；
- 释放后记录先保留为 `freed` tombstone，以在记录复用前识别重复释放；
- 记录槽优先用 unused，否则复用最旧的 freed 槽（实现取第一个）；
- `max_large == 0` 时大对象请求返回 `KM_ERR_CAPACITY`；
- 记录全部 active 时返回 `KM_ERR_CAPACITY`；页后端失败返回其错误；
- 跨复用的 double-free 无法可靠检测，这是明确限制。

### 3.4 `kfree` 指针校验

`km_slab_free(slab, ptr)`：

- `ptr == NULL`：验证句柄后 no-op，返回 `KM_OK`；
- 先扫描活跃 slab 的 VA 范围，再扫描大对象记录；
- 指针在某 slab 页范围内：
  - 不在对象槽起点：`KM_ERR_ALIGN`；
  - 槽位空闲：`KM_ERR_NOT_ALLOCATED`（立即 double free）；
  - 槽位已分配：释放并更新 freelist/位图/统计；
- 指针恰好是大对象起点：
  - active：归还页并标记 freed；
  - freed tombstone：`KM_ERR_NOT_ALLOCATED`；
- 其它指针：`KM_ERR_INVALID`，不修改状态；
- 当前 API 没有调用者传入的 size class 参数，因此不存在“传错 size class”；
  对象的 class 由 slab 元数据唯一确定；
- 扫描元数据而不是解引用任意指针；`kfree` 不会因为无效指针访问未知页；
- 最后一个对象释放后 slab 被归还，此后同一指针若不是任何 active slab/
  tombstone 的一部分，按未归属指针拒绝（`KM_ERR_INVALID`）；如果页已被复用，
  属于跨复用检测限制。

## 4. 页后端选择

- `km_buddy_page_provider()`：要求 buddy 实例已初始化，`max_order =
  KM_BUDDY_MAX_ORDER`；
- `km_pmm_page_provider()`：通过 `km_pmm_alloc_pages(pmm, 2^order, ...)`/
  `free_pages` 适配，`max_order` 为提供者上限；
- provider 的 `alloc_order` 失败返回页分配器错误；`free_order` 只接收成功
  分配过的块，返回 void；
- slab 只要求页块连续、页对齐；不要求 buddy 的 `2^order` 严格对齐，因此
  bitmap 页后端也可用；
- slab 用 `km_host_phys_to_virt()` 把页物理地址转换为返回给调用者的对象
  地址；宿主必须保证 direct map 覆盖这些页；
- 底座保留 PA 0（`null-page`），避免 PA 0 经恒等 direct map 变成 NULL 对象
  地址。其它宿主也应保证返回地址非 NULL。

## 5. 元数据与 arena

arena 布局（16 字节对齐）：

```text
state | slab descriptors | per-slab allocation bitmaps | per-slab freelist next |
large records
```

- 每 slab 描述符含页/VA、class、对象数、空闲数、freelist 头、列表指针；
- 位图和 freelist 后继数组按最大对象槽数（由最小 class 16 推导）预分配；
- 元数据容量随 `max_slabs`、`max_large`、slab 页数增长；初始化前用
  `km_slab_metadata_size()` 计算；
- 公共错误：配置非法 `KM_ERR_INVALID`，arena 对齐 `KM_ERR_ALIGN`，arena
  不足/内部描述符表满/大对象记录表满 `KM_ERR_CAPACITY`，页后端 OOM
  `KM_ERR_NOMEM`。

## 6. 统计

`struct km_slab_stats` 提供：

- 全局活跃 slab 数、slab 占用页数；
- 活跃大对象数、大对象页数、freed tombstone 数；
- 每个 class 的对象大小、slab 数、partial/full slab 数、total/allocated/
  free 对象数。

当前 empty slab 会被立即归还，因此没有持久 empty slab 计数。

## 7. 测试矩阵（12 项）

| 测试 | 覆盖 |
|---|---|
| `slab.metadata-size` | 元数据大小、arena、初始化空账本、size class 表 |
| `slab.init-errors` | NULL/对齐/容量/非法 provider/order/容量溢出、state 清空 |
| `slab.classes` | 各 size class 对齐、内容隔离、partial/full 统计、全部归还 |
| `slab.empty-return` | 空 slab 同步还页、禁用大对象回退 |
| `slab.reuse` | freelist LIFO 复用、不清零、相邻对象不串 |
| `slab.slab-capacity` | slab 描述符表耗尽、empty 后描述符复用 |
| `slab.free-errors` | 立即 double free、内部指针、非归属指针、NULL、stale 指针 |
| `slab.large` | 大对象 order 回退、最大 size、对齐、还页、tombstone |
| `slab.large-capacity` | 大对象记录槽耗尽与 tombstone 复用 |
| `slab.provider-pmm` | 用 bitmap PMM 作为 slab 页后端 |
| `slab.oom` | 小页后端耗尽、OOM 后释放恢复 |
| `slab.stress` | 固定 seed 混合请求、重叠检查、统计对账、最终零账本 |

测试对象内存位于真实 QEMU RAM 的合成区间（0x08000000），通过宿主 identity
direct map 写入/检查，因此同时覆盖了“slab 元数据在 arena、对象在 direct
map 页”的实际路径。

## 8. 当前限制

- 单核、无锁、非 IRQ（阶段 5）；
- 无 per-CPU 缓存、后台 shrink/reclaim、NUMA；
- 空 slab 不缓存，释放最后一个对象时同步还页；频繁“分配一个对象再释放”的
  场景会有抖动；
- 没有专用的 per-cache API（`kmem_cache` 风格）；当前是一个固定 class 的
  通用 allocator；
- 无构造函数/析构函数、无 KASAN/KFENCE/redzone、无泄漏追踪器；
- 大对象只保证页对齐；不支持更大对齐请求；
- `kfree` 靠扫描活跃 slab/大对象记录定位，开销与活跃 slab 数量线性相关；
- 跨复用 double-free 检测受限；大对象 tombstone 只在记录槽复用前有效。
