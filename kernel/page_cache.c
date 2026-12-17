/* SPDX-License-Identifier: MIT */

#include "km/page_cache.h"

/*
 * 实现本身不加锁，完全依赖调用者的外部串行化；锁序和嵌套规则见公共头。
 */

static void page_cache_zero(void *ptr, size_t bytes)
{
    uint8_t *p = (uint8_t *)ptr;

    while (bytes-- > 0)
        *p++ = 0;
}

static bool page_cache_ready(const struct km_page_cache *cache)
{
    return cache != NULL && cache->provider != NULL &&
           cache->storage != NULL && cache->capacity > 0U;
}

km_status_t km_page_cache_init(struct km_page_cache *cache,
                               const struct km_page_cache_config *config)
{
    if (cache == NULL)
        return KM_ERR_INVALID;

    page_cache_zero(cache, sizeof(*cache));
    if (config == NULL || config->provider == NULL ||
        config->provider->alloc_order == NULL ||
        config->provider->free_order == NULL ||
        config->storage == NULL ||
        config->capacity == 0U ||
        config->refill_batch == 0U ||
        config->refill_batch > config->capacity ||
        config->order > config->provider->max_order ||
        config->order > KM_PAGE_PROVIDER_MAX_ORDER)
        return KM_ERR_INVALID;

    cache->provider = config->provider;
    cache->storage = config->storage;
    cache->capacity = config->capacity;
    cache->refill_batch = config->refill_batch;
    cache->order = config->order;
    cache->stats.capacity = (uint64_t)config->capacity;
    return KM_OK;
}

km_status_t km_page_cache_pop(struct km_page_cache *cache, uint64_t *out_pa)
{
    if (!page_cache_ready(cache) || out_pa == NULL)
        return KM_ERR_INVALID;
    if (cache->count == 0U) {
        cache->stats.empty_misses++;
        return KM_ERR_EMPTY;
    }

    *out_pa = cache->storage[--cache->count];
    cache->stats.allocations++;
    cache->stats.cached_blocks = (uint64_t)cache->count;
    return KM_OK;
}

km_status_t km_page_cache_push(struct km_page_cache *cache, uint64_t pa)
{
    if (!page_cache_ready(cache))
        return KM_ERR_INVALID;
    if (cache->count >= cache->capacity) {
        cache->stats.full_misses++;
        return KM_ERR_FULL;
    }

    cache->storage[cache->count++] = pa;
    cache->stats.frees++;
    cache->stats.cached_blocks = (uint64_t)cache->count;
    return KM_OK;
}

km_status_t km_page_cache_refill(struct km_page_cache *cache)
{
    size_t room;
    size_t target;
    uint64_t added = 0U;
    km_status_t status = KM_OK;

    if (!page_cache_ready(cache))
        return KM_ERR_INVALID;

    cache->stats.refill_calls++;
    if (cache->count >= cache->capacity) {
        cache->stats.refill_failures++;
        return KM_ERR_FULL;
    }

    room = cache->capacity - cache->count;
    target = cache->refill_batch < room ? cache->refill_batch : room;

    for (size_t i = 0U; i < target; i++) {
        uint64_t pa = 0U;
        struct km_page_provider *provider = cache->provider;

        status = provider->alloc_order(provider->ctx, cache->order, &pa);
        if (status != KM_OK)
            break;
        cache->storage[cache->count++] = pa;
        added++;
    }

    cache->stats.refill_blocks += added;
    cache->stats.cached_blocks = (uint64_t)cache->count;
    if (added == 0U) {
        cache->stats.refill_failures++;
        return status;
    }
    return KM_OK;
}

km_status_t km_page_cache_drain(struct km_page_cache *cache, size_t blocks)
{
    uint64_t drained = 0U;

    if (!page_cache_ready(cache))
        return KM_ERR_INVALID;
    if (blocks == 0U)
        return KM_OK;

    cache->stats.drain_calls++;
    if (blocks > cache->count)
        blocks = cache->count;

    while (blocks-- > 0U) {
        uint64_t pa = cache->storage[--cache->count];
        struct km_page_provider *provider = cache->provider;

        provider->free_order(provider->ctx, pa, cache->order);
        drained++;
    }

    cache->stats.drain_blocks += drained;
    cache->stats.cached_blocks = (uint64_t)cache->count;
    return KM_OK;
}

size_t km_page_cache_count(const struct km_page_cache *cache)
{
    if (!page_cache_ready(cache))
        return 0U;
    return cache->count;
}

km_status_t km_page_cache_get_stats(const struct km_page_cache *cache,
                                    struct km_page_cache_stats *out)
{
    if (!page_cache_ready(cache) || out == NULL)
        return KM_ERR_INVALID;

    *out = cache->stats;
    out->capacity = (uint64_t)cache->capacity;
    out->cached_blocks = (uint64_t)cache->count;
    return KM_OK;
}
