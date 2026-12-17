/* SPDX-License-Identifier: MIT */

#ifndef KM_PAGE_CACHE_H
#define KM_PAGE_CACHE_H

#include "km/page_provider.h"
#include "km/status.h"
#include "km/types.h"

/*
 * km_page_cache：可选的页/页块本地缓存层。
 *
 * 它是一块“内存侧”的数据结构：不知道当前 CPU、不持有锁、不区分任务/IRQ
 * 上下文，也不依赖 kt。宿主通常为每个 CPU（或每个 locality 域）准备一个
 * km_page_cache，并负责：
 *
 *   1. 把“当前执行上下文”映射到某个 cache；
 *   2. 保护 cache 状态；
 *   3. 保护 provider（例如 km_pmm）这个共享中央分配器；
 *   4. 在中央 provider 耗尽时做跨 cache 回收。
 *
 * ---------------------------------------------------------------------------
 * 锁与调用约定（非常重要）
 * ---------------------------------------------------------------------------
 * km_page_cache 的所有函数都不加锁，调用者必须提供外部串行化：
 *
 *   - km_page_cache_pop() / km_page_cache_push()：
 *       只需要串行化这个 cache。通常持有一个 per-cache lock。
 *       热路径调用。
 *
 *   - km_page_cache_refill() / km_page_cache_drain()：
 *       需要同时串行化 cache 和 provider。通常持有：
 *         provider 的中央锁 + 目标 cache 锁。
 *
 *   推荐的锁序是：
 *
 *       快路径：cache lock -> pop/push -> cache unlock
 *
 *       慢路径：释放 cache lock
 *               -> central/provider lock
 *               -> cache lock
 *               -> refill/drain
 *               -> cache unlock
 *               -> central/provider unlock
 *
 *   也就是慢路径统一为 **central -> cache**，不要在持有 cache lock 时等待
 *   central lock。原因：中央 provider 耗尽时，宿主可能已经持有 central lock，
 *   然后逐个锁其它 CPU 的 cache 做回收（同样 central -> cache）。如果另一条
 *   路径变成 cache -> central，就会与这条回收路径形成 ABBA 死锁。
 *
 *   如果分配可能发生在 IRQ 中，宿主必须用 irqsave 版本的锁；如果任务可以
 *   迁移，宿主必须在选择 cache、加 cache lock 之前禁止迁移，或保证任务
 *   绑定。km 不检查这些条件，也不会替宿主关中断/禁止抢占。
 *
 * ---------------------------------------------------------------------------
 * 容量、批量与统计口径
 * ---------------------------------------------------------------------------
 *   - 每个 cache 固定绑定一个 km_page_provider + 一个 order；一个条目代表
 *     一个 2^order 页的连续页块。
 *   - storage 由宿主提供，长度为 capacity 个 uint64_t；km 不分配存储。
 *   - refill_batch 表示一次 refill 最多从 provider 申请多少个块，且必须
 *     1 <= refill_batch <= capacity。
 *   - provider 的 alloc_order() 失败时，refill 可以只补到部分块；只要至少
 *     补到一个块，refill 返回 KM_OK，宿主可继续 pop。
 *   - cache 里的块不在 provider 的统计里（例如 km_pmm_stats.free_pages 只
 *     统计中央 PMM）。总数需要宿主自己算：
 *          central free pages + Σ(cache.count << order)
 *   - km_page_cache_stats 只描述这个 cache；不负责汇总多个 cache。
 */

struct km_page_cache_config {
    struct km_page_provider *provider;
    uint64_t *storage;
    size_t capacity;       /* storage 可容纳的块数 */
    size_t refill_batch;   /* 每次 refill 最多补多少块 */
    size_t order;          /* 每块 2^order 页；PMM 单页缓存用 0 */
};

struct km_page_cache_stats {
    uint64_t capacity;
    uint64_t cached_blocks;
    uint64_t allocations;      /* 成功 pop 的次数 */
    uint64_t frees;            /* 成功 push 的次数 */
    uint64_t refill_calls;
    uint64_t refill_blocks;    /* 累计从 provider 补进来的块数 */
    uint64_t refill_failures;  /* 返回非 KM_OK 的 refill 调用次数 */
    uint64_t empty_misses;     /* pop 时 cache 为空 */
    uint64_t full_misses;      /* push 时 cache 已满 */
    uint64_t drain_calls;
    uint64_t drain_blocks;     /* 累计归还 provider 的块数 */
};

struct km_page_cache {
    struct km_page_provider *provider;
    uint64_t *storage;
    size_t capacity;
    size_t refill_batch;
    size_t count;
    size_t order;
    struct km_page_cache_stats stats;
};

/*
 * 初始化 cache。
 *
 *  - 参数非法时返回 KM_ERR_INVALID，并把 cache 清成不可用状态；
 *  - 成功时 cache 为空，capacity/refill_batch/order 固定；
 *  - provider 的 alloc_order/free_order 必须非空；
 *  - order 必须不超过 provider->max_order 且不超过
 *    KM_PAGE_PROVIDER_MAX_ORDER；
 *  - storage 必须由宿主保持有效直到 cache 不再使用。
 */
km_status_t km_page_cache_init(struct km_page_cache *cache,
                               const struct km_page_cache_config *config);

/*
 * 快路径：从本地 cache 取一个块/放回一个块。
 * 调用者只需串行化 cache。
 *
 *  - pop：cache 为空返回 KM_ERR_EMPTY；
 *  - push：cache 已满返回 KM_ERR_FULL，输入块不被接受；
 *  - 物理地址 0 是合法值，不用 0 做失败哨兵；
 *  - 这里不会访问 provider，也不会自动 refill/drain。
 */
km_status_t km_page_cache_pop(struct km_page_cache *cache, uint64_t *out_pa);
km_status_t km_page_cache_push(struct km_page_cache *cache, uint64_t pa);

/*
 * 慢路径：向 provider 批量补块/把块批量还给 provider。
 *
 * 调用者必须同时串行化 cache 和 provider（推荐持 central -> cache 两把锁）。
 * 函数本身不加锁。refill 在一个 cache 已满时返回 KM_ERR_FULL，不做任何
 * provider 调用；drain 的 blocks 大于 count 时只 drain 到 count 为止。
 */
km_status_t km_page_cache_refill(struct km_page_cache *cache);
km_status_t km_page_cache_drain(struct km_page_cache *cache, size_t blocks);

/* 当前缓存块数；cache 为 NULL 时返回 0。 */
size_t km_page_cache_count(const struct km_page_cache *cache);

/* 读取一致快照；调用者仍需保证没有并发写者。 */
km_status_t km_page_cache_get_stats(const struct km_page_cache *cache,
                                    struct km_page_cache_stats *out);

#endif /* KM_PAGE_CACHE_H */
