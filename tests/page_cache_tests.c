/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "km/memmap.h"
#include "km/page.h"
#include "km/page_cache.h"
#include "km/page_provider.h"
#include "km/pmm.h"
#include "km/status.h"
#include "string.h"

#define FAKE_MAX_FREES 16U
#define FAKE_MAX_ORDER 2U

struct fake_provider {
    uint64_t next_pa;
    uint64_t step;
    size_t remaining;
    size_t alloc_calls;
    size_t free_calls;
    size_t last_alloc_order;
    size_t last_free_order;
    uint64_t freed[FAKE_MAX_FREES];
    size_t freed_count;
    bool zero_next;
};

static km_status_t fake_alloc(void *ctx, size_t order, uint64_t *out_pa)
{
    struct fake_provider *fake = (struct fake_provider *)ctx;
    uint64_t pa;

    if (fake->remaining == 0U)
        return KM_ERR_NOMEM;

    pa = fake->zero_next ? 0U : fake->next_pa;
    fake->zero_next = false;
    *out_pa = pa;
    fake->next_pa += fake->step;
    fake->remaining--;
    fake->alloc_calls++;
    fake->last_alloc_order = order;
    return KM_OK;
}

static void fake_free(void *ctx, uint64_t pa, size_t order)
{
    struct fake_provider *fake = (struct fake_provider *)ctx;

    if (fake->freed_count < FAKE_MAX_FREES)
        fake->freed[fake->freed_count++] = pa;
    fake->free_calls++;
    fake->last_free_order = order;
}

static void fake_init(struct fake_provider *fake, struct km_page_provider *provider,
                      size_t remaining)
{
    memset(fake, 0, sizeof(*fake));
    fake->next_pa = 0x10000000ULL;
    fake->step = KM_PAGE_SIZE;
    fake->remaining = remaining;
    provider->ctx = fake;
    provider->max_order = FAKE_MAX_ORDER;
    provider->alloc_order = fake_alloc;
    provider->free_order = fake_free;
}

static bool fake_freed_contains(const struct fake_provider *fake, uint64_t pa)
{
    for (size_t i = 0U; i < fake->freed_count; i++) {
        if (fake->freed[i] == pa)
            return true;
    }
    return false;
}

static void cache_config_init(struct km_page_cache_config *config,
                              struct km_page_provider *provider, uint64_t *storage,
                              size_t capacity, size_t refill_batch, size_t order)
{
    memset(config, 0, sizeof(*config));
    config->provider = provider;
    config->storage = storage;
    config->capacity = capacity;
    config->refill_batch = refill_batch;
    config->order = order;
}

static bool test_init_errors(void)
{
    struct fake_provider fake;
    struct km_page_provider provider;
    struct km_page_cache_config config;
    struct km_page_cache cache;
    uint64_t storage[4];
    uint64_t pa = 0U;

    fake_init(&fake, &provider, 10U);
    cache_config_init(&config, &provider, storage, 4U, 2U, 0U);
    memset(&cache, 0xA5, sizeof(cache));

    TEST_CHECK(km_page_cache_init(NULL, &config) == KM_ERR_INVALID,
               "init-errors: NULL cache accepted");
    TEST_CHECK(km_page_cache_init(&cache, NULL) == KM_ERR_INVALID,
               "init-errors: NULL config accepted");

    config.provider = NULL;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: NULL provider accepted");
    config.provider = &provider;

    config.storage = NULL;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: NULL storage accepted");
    config.storage = storage;

    config.capacity = 0U;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: zero capacity accepted");
    config.capacity = 4U;

    config.refill_batch = 0U;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: zero refill_batch accepted");
    config.refill_batch = 2U;

    config.refill_batch = config.capacity + 1U;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: refill_batch > capacity accepted");
    config.refill_batch = 2U;

    config.order = provider.max_order + 1U;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: order > provider max accepted");
    config.order = 0U;

    provider.alloc_order = NULL;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: NULL alloc callback accepted");
    provider.alloc_order = fake_alloc;

    provider.free_order = NULL;
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_ERR_INVALID,
               "init-errors: NULL free callback accepted");
    provider.free_order = fake_free;

    TEST_CHECK(km_page_cache_count(&cache) == 0U,
               "init-errors: failed init left a non-empty cache");
    TEST_CHECK(km_page_cache_pop(&cache, &pa) == KM_ERR_INVALID,
               "init-errors: failed init left a usable cache");

    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_OK,
               "init-errors: valid config rejected");
    TEST_CHECK(km_page_cache_count(&cache) == 0U,
               "init-errors: new cache is not empty");
    return true;
}

static bool test_empty_full(void)
{
    struct fake_provider fake;
    struct km_page_provider provider;
    struct km_page_cache_config config;
    struct km_page_cache cache;
    struct km_page_cache_stats stats;
    uint64_t storage[4];
    uint64_t pa = 0U;
    const uint64_t values[4] = { 0x1000ULL, 0ULL, 0x3000ULL, 0x4000ULL };

    fake_init(&fake, &provider, 10U);
    cache_config_init(&config, &provider, storage, 4U, 2U, 0U);
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_OK,
               "empty-full: init failed");
    TEST_CHECK(km_page_cache_pop(&cache, &pa) == KM_ERR_EMPTY,
               "empty-full: empty pop did not return EMPTY");

    for (size_t i = 0U; i < 4U; i++) {
        TEST_CHECK(km_page_cache_push(&cache, values[i]) == KM_OK,
                   "empty-full: push failed");
    }
    TEST_CHECK(km_page_cache_count(&cache) == 4U,
               "empty-full: count is not capacity");
    TEST_CHECK(km_page_cache_push(&cache, 0x5000ULL) == KM_ERR_FULL,
               "empty-full: full push did not return FULL");

    /* refill on a full cache must not touch the provider. */
    TEST_CHECK(km_page_cache_refill(&cache) == KM_ERR_FULL,
               "empty-full: refill on full did not return FULL");
    TEST_CHECK(fake.alloc_calls == 0U,
               "empty-full: refill on full called provider");

    for (size_t i = 4U; i > 0U; i--) {
        TEST_CHECK(km_page_cache_pop(&cache, &pa) == KM_OK,
                   "empty-full: pop failed");
        TEST_CHECK(pa == values[i - 1U],
                   "empty-full: cache is not LIFO");
    }
    TEST_CHECK(km_page_cache_pop(&cache, &pa) == KM_ERR_EMPTY,
               "empty-full: pop after draining did not return EMPTY");

    TEST_CHECK(km_page_cache_get_stats(&cache, &stats) == KM_OK,
               "empty-full: stats failed");
    TEST_CHECK(stats.capacity == 4U && stats.cached_blocks == 0U,
               "empty-full: stats capacity/cached wrong");
    TEST_CHECK(stats.allocations == 4U && stats.frees == 4U,
               "empty-full: stats alloc/free count wrong");
    TEST_CHECK(stats.empty_misses == 2U && stats.full_misses == 1U,
               "empty-full: stats miss count wrong");
    TEST_CHECK(stats.refill_calls == 1U && stats.refill_failures == 1U &&
               stats.refill_blocks == 0U,
               "empty-full: stats refill count wrong");
    return true;
}

static bool test_refill_drain(void)
{
    struct fake_provider fake;
    struct km_page_provider provider;
    struct km_page_cache_config config;
    struct km_page_cache cache;
    struct km_page_cache_stats stats;
    uint64_t storage[8];

    fake_init(&fake, &provider, 10U);
    cache_config_init(&config, &provider, storage, 8U, 3U, 2U);
    TEST_CHECK(km_page_cache_init(&cache, &config) == KM_OK,
               "refill-drain: init failed");

    /* The first provider block is physical address 0; it must be accepted. */
    fake.zero_next = true;
    TEST_CHECK(km_page_cache_refill(&cache) == KM_OK,
               "refill-drain: first refill failed");
    TEST_CHECK(km_page_cache_count(&cache) == 3U,
               "refill-drain: first refill count wrong");
    TEST_CHECK(fake.alloc_calls == 3U && fake.last_alloc_order == 2U,
               "refill-drain: provider was not called with order 2");

    fake.remaining = 1U;
    TEST_CHECK(km_page_cache_refill(&cache) == KM_OK,
               "refill-drain: partial refill should succeed");
    TEST_CHECK(km_page_cache_count(&cache) == 4U,
               "refill-drain: partial refill count wrong");

    fake.remaining = 0U;
    TEST_CHECK(km_page_cache_refill(&cache) == KM_ERR_NOMEM,
               "refill-drain: exhausted refill did not return NOMEM");
    TEST_CHECK(km_page_cache_count(&cache) == 4U,
               "refill-drain: failed refill changed count");

    TEST_CHECK(km_page_cache_drain(&cache, 2U) == KM_OK,
               "refill-drain: drain 2 failed");
    TEST_CHECK(km_page_cache_count(&cache) == 2U,
               "refill-drain: drain 2 count wrong");
    TEST_CHECK(fake.free_calls == 2U && fake.last_free_order == 2U,
               "refill-drain: drain did not use provider/order");

    TEST_CHECK(km_page_cache_drain(&cache, 100U) == KM_OK,
               "refill-drain: drain all failed");
    TEST_CHECK(km_page_cache_count(&cache) == 0U,
               "refill-drain: drain all left blocks");
    TEST_CHECK(fake.free_calls == 4U && fake.freed_count == 4U,
               "refill-drain: provider free count wrong");
    TEST_CHECK(fake_freed_contains(&fake, 0U),
               "refill-drain: PA 0 was lost");

    TEST_CHECK(km_page_cache_get_stats(&cache, &stats) == KM_OK,
               "refill-drain: stats failed");
    TEST_CHECK(stats.refill_calls == 3U && stats.refill_blocks == 4U &&
               stats.refill_failures == 1U,
               "refill-drain: refill stats wrong");
    TEST_CHECK(stats.drain_calls == 2U && stats.drain_blocks == 4U,
               "refill-drain: drain stats wrong");
    TEST_CHECK(stats.allocations == 0U && stats.frees == 0U,
               "refill-drain: drain counted as alloc/free");
    return true;
}

static bool test_uninitialized(void)
{
    struct km_page_cache cache;
    struct km_page_cache_stats stats;
    uint64_t pa = 0U;

    memset(&cache, 0, sizeof(cache));
    TEST_CHECK(km_page_cache_count(&cache) == 0U,
               "uninitialized: count not zero");
    TEST_CHECK(km_page_cache_pop(&cache, &pa) == KM_ERR_INVALID,
               "uninitialized: pop accepted");
    TEST_CHECK(km_page_cache_push(&cache, 0U) == KM_ERR_INVALID,
               "uninitialized: push accepted");
    TEST_CHECK(km_page_cache_refill(&cache) == KM_ERR_INVALID,
               "uninitialized: refill accepted");
    TEST_CHECK(km_page_cache_drain(&cache, 1U) == KM_ERR_INVALID,
               "uninitialized: drain accepted");
    TEST_CHECK(km_page_cache_get_stats(&cache, &stats) == KM_ERR_INVALID,
               "uninitialized: get_stats accepted");
    TEST_CHECK(km_page_cache_get_stats(NULL, &stats) == KM_ERR_INVALID,
               "uninitialized: NULL cache stats accepted");
    return true;
}

static bool test_pmm_provider(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const struct km_mem_range usable[] = {
        { 0x10000000ULL, 0x10000000ULL + 16ULL * KM_PAGE_SIZE },
    };
    struct km_pmm_config pmm_config;
    struct km_pmm pmm;
    struct km_pmm_stats initial;
    struct km_pmm_stats stats;
    struct km_page_provider provider;
    struct km_page_cache_config cache_config;
    struct km_page_cache cache;
    uint64_t storage[4];
    uint64_t pa = 0U;
    size_t required = 0U;

    memset(&pmm_config, 0, sizeof(pmm_config));
    pmm_config.usable = usable;
    pmm_config.usable_count = KM_ARRAY_SIZE(usable);
    TEST_CHECK(km_pmm_metadata_size(&pmm_config, &required) == KM_OK &&
               required > 0U && required <= sizeof(arena),
               "pmm-provider: metadata size wrong");
    TEST_CHECK(km_pmm_init(&pmm, &pmm_config, arena, sizeof(arena)) == KM_OK,
               "pmm-provider: pmM init failed");
    TEST_CHECK(km_pmm_get_stats(&pmm, &initial) == KM_OK,
               "pmm-provider: initial stats failed");
    TEST_CHECK(km_pmm_page_provider(&pmm, &provider) == KM_OK,
               "pmm-provider: provider construct failed");

    cache_config_init(&cache_config, &provider, storage, 4U, 2U, 0U);
    TEST_CHECK(km_page_cache_init(&cache, &cache_config) == KM_OK,
               "pmm-provider: cache init failed");
    TEST_CHECK(km_page_cache_refill(&cache) == KM_OK,
               "pmm-provider: refill failed");
    TEST_CHECK(km_page_cache_count(&cache) == 2U,
               "pmm-provider: refill count wrong");
    TEST_CHECK(km_pmm_get_stats(&pmm, &stats) == KM_OK &&
               stats.allocated_pages == 2U &&
               stats.free_pages == initial.free_pages - 2U,
               "pmm-provider: provider stats after refill wrong");

    TEST_CHECK(km_page_cache_pop(&cache, &pa) == KM_OK,
               "pmm-provider: pop failed");
    TEST_CHECK(km_page_cache_push(&cache, pa) == KM_OK,
               "pmm-provider: push after pop failed");
    TEST_CHECK(km_page_cache_drain(&cache, 1U) == KM_OK,
               "pmm-provider: drain 1 failed");
    TEST_CHECK(km_page_cache_drain(&cache, 1U) == KM_OK,
               "pmm-provider: drain 2 failed");
    TEST_CHECK(km_pmm_get_stats(&pmm, &stats) == KM_OK &&
               stats.allocated_pages == initial.allocated_pages &&
               stats.free_pages == initial.free_pages,
               "pmm-provider: statistics did not recover");
    return true;
}

void page_cache_tests_run(void)
{
    test_run("page_cache.init-errors", test_init_errors);
    test_run("page_cache.empty-full", test_empty_full);
    test_run("page_cache.refill-drain", test_refill_drain);
    test_run("page_cache.uninitialized", test_uninitialized);
    test_run("page_cache.pmm-provider", test_pmm_provider);
}
