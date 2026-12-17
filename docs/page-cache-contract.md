# `km_page_cache` 契约

> 状态：已实现（2026-12-17），随 km 0.2.0 的 STB 单头发布。可选模块，
> 不改变 `km_pmm` 的现有 API，也不增加 host port。
> 关联：[ADR 0010](adr/0010-explicit-page-cache-layer.md)、
> [阶段 5 契约](stage5-contract.md)、
> [实现日志](stage-logs/stage5-page-cache-api.md)。

## 1. 定位

`km_page_cache` 是调用者同步的本地页/页块缓存：

```text
km 核心（无锁、无 CPU 感知）
  km_page_cache
    ├─ pop/push       快路径，只要求串行化 cache
    └─ refill/drain   慢路径，要求同时串行化 cache + provider
  km_page_provider
    ├─ km_pmm_page_provider()
    └─ km_buddy_page_provider()
```

- 一个 cache 通常由宿主绑定到一个 CPU 或 locality 域；
- cache 不知道 CPU 编号、抢占、IRQ、scheduler；
- cache 不持有锁，不分配存储；`storage` 由宿主提供；
- cache 使用 `km_page_provider`，所以可以先接 PMM，后续再接 buddy；
- provider 的统计仍只统计中央分配器：cache 中的块不在
  `km_pmm_stats.free_pages` 中。

## 2. API 摘要

```c
struct km_page_cache_config {
    struct km_page_provider *provider;
    uint64_t *storage;
    size_t capacity;
    size_t refill_batch;
    size_t order;
};

km_status_t km_page_cache_init(struct km_page_cache *cache,
                               const struct km_page_cache_config *config);
km_status_t km_page_cache_pop(struct km_page_cache *cache, uint64_t *out_pa);
km_status_t km_page_cache_push(struct km_page_cache *cache, uint64_t pa);
km_status_t km_page_cache_refill(struct km_page_cache *cache);
km_status_t km_page_cache_drain(struct km_page_cache *cache, size_t blocks);
size_t km_page_cache_count(const struct km_page_cache *cache);
km_status_t km_page_cache_get_stats(const struct km_page_cache *cache,
                                    struct km_page_cache_stats *out);
```

语义要点：

- 一个 cache 有固定 `provider`、`order`、`capacity` 和 `refill_batch`；
- 每个条目是一个 `2^order` 页的连续块；
- `pop` 空返回 `KM_ERR_EMPTY`，`push` 满返回 `KM_ERR_FULL`，PA 0 合法；
- `refill` 最多补 `refill_batch` 个块；如果 provider 只成功了一部分，至少
  补到一个块时返回 `KM_OK`；一个都没有时返回 provider 的错误；
- `refill` 在 cache 已满时返回 `KM_ERR_FULL`，不调用 provider；
- `drain(cache, n)` 最多还 `n` 个块，超过当前数量时只 drain 到空；
- `order > provider->max_order`、`order > KM_PAGE_PROVIDER_MAX_ORDER`、
  零容量、零 refill batch、`refill_batch > capacity`、缺 storage/provider
  回调都会在 init 被拒绝；
- `init` 失败会把 cache 清成不可用状态；
- 与 `km_pmm` 一样，`km_page_cache` 没有内部锁，也不是线程安全的。

## 3. 锁序（强制约定）

宿主必须自己提供 cache 锁和 provider/中央锁。推荐且本仓库 demo 使用：

```text
快路径：
  cache lock
    km_page_cache_pop() / push()
  cache unlock

慢路径：
  先释放 cache lock
  provider/central lock
    cache lock
      km_page_cache_refill() / drain()
    cache unlock
  provider/central unlock
```

也就是：**慢路径永远 central -> cache，绝不允许 cache -> central。**

OOM 回收也是这个顺序：持有 central lock 的宿主逐个锁其它 CPU 的 cache，
drain 后再回填本地 cache。如果某条路径拿着 cache lock 等 central lock，
就会和 OOM 回收路径形成 ABBA 死锁。

本契约不负责：

- 选择哪个 cache 属于当前 CPU；
- 禁止迁移/关中断；
- IRQ 上下文的锁策略；
- provider 的中央锁；
- OOM 时从哪些 CPU cache 回收多少块。

这些都由宿主根据 kt/裸机/IRQ 模型决定。demo 的完整实现和注释在
[`task_lab_demo/kt-demo/host/demo_main.c`](../../task_lab_demo/kt-demo/host/demo_main.c)。

## 4. 容量、统计与 OOM

- `km_page_cache_stats.cached_blocks` 是本 cache 当前块数；
- `allocations`/`frees` 计数快路径成功 pop/push；
- `refill_calls`/`refill_blocks` 统计慢路径补块；`refill_failures` 是返回
  非 `KM_OK` 的 refill 调用次数；
- `drain_calls`/`drain_blocks` 统计回灌；
- 全局物理空闲页口径：

```text
total free pages =
    provider free pages
  + Σ(cache.cached_blocks << cache.order)
```

- 中央 provider 耗尽时，宿主需要在持有 central lock 时按 central -> cache
  顺序 drain 其它 cache，再重试本地 refill；
- 每个 cache 的容量和全系统需要缓存的总页数由宿主选择，km 不设全局默认。

## 5. 测试

`make test-page-cache` 运行 5 项单核测试：

```text
[PASS] page_cache.init-errors
[PASS] page_cache.empty-full
[PASS] page_cache.refill-drain
[PASS] page_cache.uninitialized
[PASS] page_cache.pmm-provider
```

覆盖：参数校验、空/满、LIFO、PA 0、order、部分 refill 失败、drain 截断、
未初始化用法的拒绝，以及 `km_pmm_page_provider` 的真实统计恢复。
`make check-single-header` 和 `make test-all` 也会跑到新单头/新测试。

## 6. demo 验证

`task_lab_demo/kt-demo` 已把原来手写的 cache 替换为 `km_page_cache`，
并实现了 central -> cache 慢路径和 OOM 回收：

```text
4 CPU:
  km-pmm ops=592 free=1024 refills=12 central_calls=25 remote_free=4
  km-oom held=928 PASS

8 CPU:
  km-pmm ops=1184 free=1024 refills=24 central_calls=49 remote_free=8
  km-oom held=800 PASS
```

OOM 测试会先填满其它 CPU 的 cache、再拿走中央 PMM 剩余全部页，然后在
CPU0 的 cache 为空时分配，确认宿主能按 central -> cache 顺序回收其它 cache
并成功分配，最后归还全部页并检查统计恢复。

## 7. 当前限制

- 只做页/页块缓存；per-CPU slab 对象缓存另设计；
- cache 里的页不进入 provider 统计，需要宿主汇总；
- 中央 PMM 仍由外部单锁串行化；本层只把每次操作抢中央锁降为批量
  refill/drain 时才抢锁；
- 不包含 CPU 选择、IRQ、抢占或 kt 依赖；宿主必须遵守锁序和上下文约定。
