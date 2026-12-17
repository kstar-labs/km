/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "km/buddy.h"
#include "km/page.h"
#include "km/page_provider.h"
#include "km/pmm.h"
#include "km/slab.h"
#include "string.h"

/* 真实 QEMU RAM 中的合成区间：0x08000000 在 256 MiB guest 内且不被内核使用。 */
#define SLAB_MEM_A 0x08000000ULL
#define SLAB_BUDDY_ARENA_BYTES 4096U
#define SLAB_PMM_ARENA_BYTES 4096U
#define SLAB_META_ARENA_BYTES 16384U

static bool pointer_in_range(const void *ptr, uint64_t start, uint64_t end, size_t bytes)
{
    uintptr_t p = (uintptr_t)ptr;

    return p >= (uintptr_t)start && p <= (uintptr_t)end &&
           (uintptr_t)end - p >= bytes;
}

static km_status_t init_buddy_region(struct km_buddy *buddy, uint64_t start, size_t pages,
                                     uint8_t *arena, size_t arena_size)
{
    const struct km_mem_range usable[] = { { start, start + pages * KM_PAGE_SIZE } };
    struct km_buddy_config config;
    size_t required = 0;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    status = km_buddy_metadata_size(&config, &required);
    if (status != KM_OK)
        return status;
    if (required > arena_size)
        return KM_ERR_CAPACITY;
    return km_buddy_init(buddy, &config, arena, arena_size);
}

static km_status_t init_pmm_region(struct km_pmm *pmm, uint64_t start, size_t pages,
                                   uint8_t *arena, size_t arena_size)
{
    const struct km_mem_range usable[] = { { start, start + pages * KM_PAGE_SIZE } };
    struct km_pmm_config config;
    size_t required = 0;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    status = km_pmm_metadata_size(&config, &required);
    if (status != KM_OK)
        return status;
    if (required > arena_size)
        return KM_ERR_CAPACITY;
    return km_pmm_init(pmm, &config, arena, arena_size);
}

static km_status_t init_slab_with(struct km_slab *slab, const struct km_page_provider *pages,
                                  size_t slab_order, size_t max_order, size_t max_slabs,
                                  size_t max_large, void *arena, size_t arena_size)
{
    struct km_slab_config config;
    size_t required = 0;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.pages = *pages;
    config.slab_order = slab_order;
    config.max_order = max_order;
    config.max_slabs = max_slabs;
    config.max_large = max_large;
    status = km_slab_metadata_size(&config, &required);
    if (status != KM_OK)
        return status;
    if (required > arena_size)
        return KM_ERR_CAPACITY;
    return km_slab_init(slab, &config, arena, arena_size);
}

static uint64_t next_rand(uint64_t *state)
{
    *state = *state * 6364136223846793005ULL + 1442695040888963407ULL;
    return *state;
}

static size_t class_size_for(size_t size)
{
    size_t class_size = KM_SLAB_MIN_ALIGN;

    while (class_size < size)
        class_size <<= 1U;
    return class_size;
}

static size_t span_for_size(size_t size)
{
    size_t pages;
    size_t blocks = 1;

    if (size <= KM_SLAB_MAX_SMALL)
        return class_size_for(size);
    pages = (size + KM_PAGE_SIZE - 1U) / KM_PAGE_SIZE;
    while (blocks < pages)
        blocks <<= 1U;
    return blocks * KM_PAGE_SIZE;
}

static uint64_t slab_class_allocated_sum(const struct km_slab_stats *stats)
{
    uint64_t total = 0;

    for (size_t i = 0; i < KM_SLAB_CLASS_COUNT; i++)
        total += stats->classes[i].allocated_objects;
    return total;
}

static uint64_t slab_class_partial_sum(const struct km_slab_stats *stats)
{
    uint64_t total = 0;

    for (size_t i = 0; i < KM_SLAB_CLASS_COUNT; i++)
        total += stats->classes[i].partial_slabs;
    return total;
}

static uint64_t slab_class_full_sum(const struct km_slab_stats *stats)
{
    uint64_t total = 0;

    for (size_t i = 0; i < KM_SLAB_CLASS_COUNT; i++)
        total += stats->classes[i].full_slabs;
    return total;
}

static uint64_t buddy_free_pages(const struct km_buddy *buddy)
{
    struct km_buddy_stats stats;

    if (km_buddy_get_stats(buddy, &stats) != KM_OK)
        return 0;
    return stats.free_pages;
}

static bool test_metadata_size(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab_config config;
    struct km_slab slab;
    struct km_slab_stats stats;
    size_t required = 0;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 64, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "buddy provider failed");

    memset(&config, 0, sizeof(config));
    config.pages = pages;
    config.slab_order = 0;
    config.max_order = 3;
    config.max_slabs = 8;
    config.max_large = 4;
    status = km_slab_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "slab metadata_size failed");
    TEST_CHECK(required > 0 && required <= sizeof(slab_arena), "slab metadata size is wrong");
    status = km_slab_init(&slab, &config, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "slab init failed");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK, "slab get_stats failed");
    TEST_CHECK(stats.slab_count == 0 && stats.slab_pages == 0, "new slab allocator is not empty");
    TEST_CHECK(stats.large_active == 0 && stats.large_pages == 0,
               "new slab allocator has large allocations");
    TEST_CHECK(stats.classes[0].object_size == 16,
               "first size class is not 16");
    TEST_CHECK(stats.classes[KM_SLAB_CLASS_COUNT - 1U].object_size == 2048,
               "last size class is not 2048");
    TEST_CHECK(buddy_free_pages(&buddy) == 64, "slab init consumed buddy pages");
    return true;
}

static bool test_init_errors(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_page_provider saved;
    struct km_slab_config config;
    struct km_slab slab;
    struct km_slab_stats stats;
    size_t required = 0;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 64, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "buddy provider failed");
    TEST_CHECK(km_buddy_page_provider(NULL, &pages) == KM_ERR_INVALID,
               "buddy provider(NULL buddy) was not rejected");
    TEST_CHECK(km_buddy_page_provider(&buddy, NULL) == KM_ERR_INVALID,
               "buddy provider(NULL out) was not rejected");
    TEST_CHECK(km_pmm_page_provider(NULL, &pages) == KM_ERR_INVALID,
               "pmm provider(NULL pmm) was not rejected");
    TEST_CHECK(km_pmm_page_provider(NULL, NULL) == KM_ERR_INVALID,
               "pmm provider(NULL out) was not rejected");

    memset(&config, 0, sizeof(config));
    config.pages = pages;
    config.slab_order = 0;
    config.max_order = 3;
    config.max_slabs = 8;
    config.max_large = 4;

    TEST_CHECK(km_slab_metadata_size(NULL, &required) == KM_ERR_INVALID,
               "slab metadata_size(NULL config) was not rejected");
    TEST_CHECK(km_slab_metadata_size(&config, NULL) == KM_ERR_INVALID,
               "slab metadata_size(NULL out) was not rejected");
    TEST_CHECK(km_slab_init(NULL, &config, slab_arena, sizeof(slab_arena)) == KM_ERR_INVALID,
               "slab init(NULL slab) was not rejected");

    memset(&slab, 0, sizeof(slab));
    slab.state = (void *)0x1234;
    status = km_slab_init(&slab, NULL, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_ERR_INVALID && slab.state == NULL,
               "slab init(NULL config) did not clear state");
    slab.state = (void *)0x1234;
    status = km_slab_init(&slab, &config, NULL, sizeof(slab_arena));
    TEST_CHECK(status == KM_ERR_INVALID && slab.state == NULL,
               "slab init(NULL arena) did not clear state");

    status = km_slab_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK && required > 0 && required < sizeof(slab_arena),
               "slab metadata_size did not produce bounded size");
    slab.state = (void *)0x1234;
    status = km_slab_init(&slab, &config, slab_arena, required - 1U);
    TEST_CHECK(status == KM_ERR_CAPACITY && slab.state == NULL,
               "slab init too-small did not clear state");
    slab.state = (void *)0x1234;
    status = km_slab_init(&slab, &config, slab_arena + 1, sizeof(slab_arena) - 1U);
    TEST_CHECK(status == KM_ERR_ALIGN && slab.state == NULL,
               "slab init misaligned did not clear state");

    saved = config.pages;
    config.pages.alloc_order = NULL;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "provider without alloc callback was not rejected");
    config.pages = saved;
    config.pages.free_order = NULL;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "provider without free callback was not rejected");
    config.pages = saved;

    config.slab_order = 1;
    config.max_order = 0;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "slab_order > max_order was not rejected");
    config.slab_order = 0;
    config.max_order = 4;
    config.pages.max_order = 3;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "max_order > provider max_order was not rejected");
    config.pages = saved;
    config.max_order = KM_SLAB_MAX_ORDER + 1U;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "max_order above module limit was not rejected");
    config.max_order = 3;
    config.max_slabs = 0;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "max_slabs == 0 was not rejected");
    config.max_slabs = 8;
    config.slab_order = 3;
    config.max_order = 3;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_INVALID,
               "slab with too many object slots was not rejected");
    config.slab_order = 0;
    config.max_slabs = ~(size_t)0 / 2U + 1U;
    TEST_CHECK(km_slab_metadata_size(&config, &required) == KM_ERR_CAPACITY,
               "overflowing slab metadata size was not rejected");
    config.max_slabs = 8;

    memset(&slab, 0, sizeof(slab));
    status = km_slab_init(&slab, &config, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "valid slab init failed");
    status = km_slab_get_stats(NULL, &stats);
    TEST_CHECK(status == KM_ERR_INVALID, "slab get_stats(NULL slab) was not rejected");
    status = km_slab_get_stats(&slab, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "slab get_stats(NULL out) was not rejected");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK, "valid slab get_stats failed");

    {
        void *ptr = (void *)0x1234;

        status = km_slab_alloc(&slab, 0, &ptr);
        TEST_CHECK(status == KM_ERR_INVALID && ptr == (void *)0x1234,
                   "zero-size slab alloc was not rejected");
        ptr = (void *)0x1234;
        status = km_slab_alloc(&slab, ((size_t)KM_PAGE_SIZE << 3U) + 1U, &ptr);
        TEST_CHECK(status == KM_ERR_INVALID && ptr == (void *)0x1234,
                   "oversized slab alloc was not rejected");
        status = km_slab_alloc(&slab, 1, NULL);
        TEST_CHECK(status == KM_ERR_INVALID, "slab alloc(NULL out) was not rejected");
        status = km_slab_alloc(NULL, 1, &ptr);
        TEST_CHECK(status == KM_ERR_INVALID, "slab alloc(NULL slab) was not rejected");
    }
    return true;
}

static bool test_classes(void)
{
    const size_t requested[] = { 1, 16, 32, 64, 128, 256, 512, 1024, 2048 };
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    struct km_slab_stats stats;
    void *ptrs[KM_ARRAY_SIZE(requested)];
    uint64_t free_before;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 8, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "classes: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "classes: provider failed");
    status = init_slab_with(&slab, &pages, 0, 3, 8, 2, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "classes: slab init failed");
    free_before = buddy_free_pages(&buddy);

    for (size_t i = 0; i < KM_ARRAY_SIZE(requested); i++) {
        size_t size = requested[i];
        size_t class_size = class_size_for(size);

        memset(&ptrs[i], 0, sizeof(ptrs[i]));
        status = km_slab_alloc(&slab, size, &ptrs[i]);
        TEST_CHECK(status == KM_OK, "class alloc failed");
        TEST_CHECK(ptrs[i] != NULL, "class alloc returned NULL");
        TEST_CHECK(((uintptr_t)ptrs[i] & (class_size - 1U)) == 0,
                   "class alloc is not class-aligned");
        TEST_CHECK(pointer_in_range(ptrs[i], SLAB_MEM_A,
                                    SLAB_MEM_A + 8U * KM_PAGE_SIZE, size),
                   "class alloc is outside backing range");
        memset(ptrs[i], (int)(0xA0U + i), size);
    }

    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK, "classes: get_stats failed");
    TEST_CHECK(stats.slab_count == 8, "classes: expected 8 slabs");
    TEST_CHECK(stats.slab_pages == 8, "classes: expected 8 slab pages");
    TEST_CHECK(stats.large_active == 0, "classes: unexpected large allocation");
    TEST_CHECK(slab_class_allocated_sum(&stats) == 9, "classes: allocated object sum is wrong");
    TEST_CHECK(slab_class_partial_sum(&stats) == 8, "classes: partial slab count is wrong");
    TEST_CHECK(slab_class_full_sum(&stats) == 0, "classes: unexpected full slab");
    TEST_CHECK(stats.classes[0].allocated_objects == 2,
               "classes: class 16 should hold two requested objects");
    TEST_CHECK(buddy_free_pages(&buddy) == free_before - 8,
               "classes: buddy pages were not consumed by slabs");

    for (size_t i = 0; i < KM_ARRAY_SIZE(requested); i++) {
        const uint8_t *p = (const uint8_t *)ptrs[i];
        size_t size = requested[i];
        uint8_t pattern = (uint8_t)(0xA0U + i);

        for (size_t j = 0; j < size; j++)
            TEST_CHECK(p[j] == pattern, "class object contents overlap/corrupt");
    }

    for (size_t i = 0; i < KM_ARRAY_SIZE(requested); i++) {
        status = km_slab_free(&slab, ptrs[i]);
        TEST_CHECK(status == KM_OK, "class free failed");
    }
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK, "classes: final get_stats failed");
    TEST_CHECK(stats.slab_count == 0 && stats.slab_pages == 0,
               "classes: empty slabs were not returned");
    TEST_CHECK(slab_class_allocated_sum(&stats) == 0,
               "classes: objects remain allocated after frees");
    TEST_CHECK(buddy_free_pages(&buddy) == free_before,
               "classes: buddy pages were not returned");
    return true;
}

static bool test_empty_return(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    struct km_slab_stats stats;
    void *ptr = NULL;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 2, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "empty-return: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "empty-return: provider failed");
    status = init_slab_with(&slab, &pages, 0, 0, 4, 0, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "empty-return: slab init failed");
    TEST_CHECK(buddy_free_pages(&buddy) == 2, "empty-return: buddy not initially free");

    status = km_slab_alloc(&slab, 64, &ptr);
    TEST_CHECK(status == KM_OK && ptr != NULL, "empty-return: alloc failed");
    TEST_CHECK(buddy_free_pages(&buddy) == 1, "empty-return: slab did not take page");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.slab_count == 1 && stats.slab_pages == 1,
               "empty-return: slab stats after alloc are wrong");

    status = km_slab_free(&slab, ptr);
    TEST_CHECK(status == KM_OK, "empty-return: free failed");
    TEST_CHECK(buddy_free_pages(&buddy) == 2, "empty-return: empty slab was not returned");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.slab_count == 0 && stats.slab_pages == 0,
               "empty-return: slab stats after empty return are wrong");

    ptr = (void *)0x1234;
    status = km_slab_alloc(&slab, 2049, &ptr);
    TEST_CHECK(status == KM_ERR_CAPACITY && ptr == (void *)0x1234,
               "large alloc with max_large == 0 was not rejected");
    return true;
}

static bool test_reuse(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    void *p0 = NULL;
    void *p1 = NULL;
    void *p2 = NULL;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 4, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "reuse: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "reuse: provider failed");
    status = init_slab_with(&slab, &pages, 0, 0, 4, 0, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "reuse: slab init failed");

    status = km_slab_alloc(&slab, 32, &p0);
    TEST_CHECK(status == KM_OK && p0 != NULL, "reuse: first alloc failed");
    status = km_slab_alloc(&slab, 32, &p1);
    TEST_CHECK(status == KM_OK && p1 != NULL, "reuse: second alloc failed");
    TEST_CHECK(p0 != p1, "reuse: two live objects overlap");
    memset(p0, 0x11, 32);
    memset(p1, 0x22, 32);

    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_OK, "reuse: free p0 failed");
    status = km_slab_alloc(&slab, 32, &p2);
    TEST_CHECK(status == KM_OK && p2 == p0, "reuse: LIFO free list did not reuse p0");
    for (size_t i = 0; i < 32; i++)
        TEST_CHECK(((uint8_t *)p2)[i] == 0x11, "reuse: allocator cleared/reused wrong object");
    for (size_t i = 0; i < 32; i++)
        TEST_CHECK(((uint8_t *)p1)[i] == 0x22, "reuse: live object was corrupted");

    status = km_slab_free(&slab, p2);
    TEST_CHECK(status == KM_OK, "reuse: free p2 failed");
    status = km_slab_free(&slab, p1);
    TEST_CHECK(status == KM_OK, "reuse: free p1 failed");
    return true;
}

static bool test_slab_capacity(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    void *p0 = NULL;
    void *p1 = NULL;
    void *p2 = NULL;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 8, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "slab-capacity: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "slab-capacity: provider failed");
    status = init_slab_with(&slab, &pages, 0, 0, 1, 0, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "slab-capacity: slab init failed");

    status = km_slab_alloc(&slab, 16, &p0);
    TEST_CHECK(status == KM_OK, "slab-capacity: first class alloc failed");
    p1 = (void *)0x1234;
    status = km_slab_alloc(&slab, 32, &p1);
    TEST_CHECK(status == KM_ERR_CAPACITY && p1 == (void *)0x1234,
               "slab descriptor table exhaustion was not rejected");
    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_OK, "slab-capacity: free first class failed");
    status = km_slab_alloc(&slab, 32, &p2);
    TEST_CHECK(status == KM_OK && p2 != NULL,
               "slab-capacity: descriptor was not reused after empty return");
    status = km_slab_free(&slab, p2);
    TEST_CHECK(status == KM_OK, "slab-capacity: free second class failed");
    return true;
}

static bool test_free_errors(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    struct km_slab dead = { 0 };
    struct km_slab_stats stats;
    uint8_t local = 0;
    void *p0 = NULL;
    void *p1 = NULL;
    void *p2 = NULL;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 4, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "free-errors: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "free-errors: provider failed");
    status = init_slab_with(&slab, &pages, 0, 2, 2, 2, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "free-errors: slab init failed");

    status = km_slab_alloc(&slab, 32, &p0);
    TEST_CHECK(status == KM_OK, "free-errors: alloc p0 failed");
    status = km_slab_alloc(&slab, 32, &p1);
    TEST_CHECK(status == KM_OK, "free-errors: alloc p1 failed");

    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_OK, "free-errors: free p0 failed");
    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "double free of live slab object was not rejected");
    status = km_slab_free(&slab, (uint8_t *)p1 + 1);
    TEST_CHECK(status == KM_ERR_ALIGN, "interior object pointer was not rejected");
    status = km_slab_free(&slab, &local);
    TEST_CHECK(status == KM_ERR_INVALID, "unowned pointer was not rejected");
    status = km_slab_free(&slab, NULL);
    TEST_CHECK(status == KM_OK, "free(NULL) was not a no-op");
    status = km_slab_free(NULL, p1);
    TEST_CHECK(status == KM_ERR_INVALID, "free(NULL slab) was not rejected");
    status = km_slab_free(&dead, p1);
    TEST_CHECK(status == KM_ERR_INVALID, "free(uninitialized slab) was not rejected");

    status = km_slab_free(&slab, p1);
    TEST_CHECK(status == KM_OK, "free-errors: free p1 failed");
    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_ERR_INVALID,
               "stale pointer after empty slab return was not rejected");

    status = km_slab_alloc(&slab, 32, &p2);
    TEST_CHECK(status == KM_OK && p2 != NULL, "allocator unusable after free errors");
    status = km_slab_free(&slab, p2);
    TEST_CHECK(status == KM_OK, "free-errors: cleanup free failed");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.slab_count == 0 && stats.large_active == 0,
               "free-errors: final stats are not empty");
    return true;
}

static bool test_large(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    struct km_slab_stats stats;
    void *p0 = NULL;
    void *p1 = NULL;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 64, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "large: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "large: provider failed");
    status = init_slab_with(&slab, &pages, 0, 3, 4, 4, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "large: slab init failed");

    status = km_slab_alloc(&slab, 2049, &p0);
    TEST_CHECK(status == KM_OK && p0 != NULL, "large: order 0 fallback failed");
    status = km_slab_alloc(&slab, (size_t)KM_PAGE_SIZE << 3U, &p1);
    TEST_CHECK(status == KM_OK && p1 != NULL, "large: maximum size fallback failed");
    TEST_CHECK(((uintptr_t)p0 & (KM_PAGE_SIZE - 1U)) == 0, "large p0 is not page aligned");
    TEST_CHECK(((uintptr_t)p1 & (KM_PAGE_SIZE - 1U)) == 0, "large p1 is not page aligned");
    TEST_CHECK(pointer_in_range(p0, SLAB_MEM_A, SLAB_MEM_A + 64U * KM_PAGE_SIZE, 2049),
               "large p0 outside backing range");
    TEST_CHECK(pointer_in_range(p1, SLAB_MEM_A, SLAB_MEM_A + 64U * KM_PAGE_SIZE,
                                (size_t)KM_PAGE_SIZE << 3U),
               "large p1 outside backing range");
    ((uint8_t *)p0)[0] = 0x11;
    ((uint8_t *)p0)[2048] = 0x22;
    ((uint8_t *)p1)[0] = 0x33;
    ((uint8_t *)p1)[((size_t)KM_PAGE_SIZE << 3U) - 1U] = 0x44;
    TEST_CHECK(((uint8_t *)p0)[0] == 0x11 && ((uint8_t *)p0)[2048] == 0x22,
               "large p0 data path failed");
    TEST_CHECK(((uint8_t *)p1)[0] == 0x33 &&
                   ((uint8_t *)p1)[((size_t)KM_PAGE_SIZE << 3U) - 1U] == 0x44,
               "large p1 data path failed");

    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.slab_count == 0 && stats.large_active == 2,
               "large: stats after allocations are wrong");
    TEST_CHECK(stats.large_pages == 9, "large: large_pages is wrong");

    status = km_slab_alloc(&slab, ((size_t)KM_PAGE_SIZE << 3U) + 1U, &p1);
    TEST_CHECK(status == KM_ERR_INVALID, "size above max_order was not rejected");
    status = km_slab_free(&slab, (uint8_t *)p0 + KM_PAGE_SIZE);
    TEST_CHECK(status == KM_ERR_INVALID, "interior large pointer was not rejected");

    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_OK, "large: free p0 failed");
    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "large double free was not rejected by tombstone");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.large_active == 1 &&
                   stats.large_freed_records == 1,
               "large: stats after first free are wrong");
    status = km_slab_free(&slab, p1);
    TEST_CHECK(status == KM_OK, "large: free p1 failed");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.large_active == 0 && stats.large_pages == 0,
               "large: final stats are wrong");
    TEST_CHECK(buddy_free_pages(&buddy) == 64, "large: buddy pages were not returned");
    return true;
}

static bool test_large_capacity(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    void *p0 = NULL;
    void *p1 = NULL;
    void *p2 = NULL;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 16, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "large-capacity: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "large-capacity: provider failed");
    status = init_slab_with(&slab, &pages, 0, 2, 4, 1, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "large-capacity: slab init failed");

    status = km_slab_alloc(&slab, 2049, &p0);
    TEST_CHECK(status == KM_OK && p0 != NULL, "large-capacity: first large alloc failed");
    p1 = (void *)0x1234;
    status = km_slab_alloc(&slab, 2049, &p1);
    TEST_CHECK(status == KM_ERR_CAPACITY && p1 == (void *)0x1234,
               "large record table exhaustion was not rejected");
    status = km_slab_free(&slab, p0);
    TEST_CHECK(status == KM_OK, "large-capacity: free failed");
    status = km_slab_alloc(&slab, (size_t)KM_PAGE_SIZE << 2U, &p2);
    TEST_CHECK(status == KM_OK && p2 != NULL, "large tombstone record was not reusable");
    status = km_slab_free(&slab, p2);
    TEST_CHECK(status == KM_OK, "large-capacity: cleanup free failed");
    TEST_CHECK(buddy_free_pages(&buddy) == 16, "large-capacity: pages were not returned");
    return true;
}

static bool test_provider_pmm(void)
{
    static uint8_t pmm_arena[SLAB_PMM_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_pmm pmm;
    struct km_page_provider pages;
    struct km_pmm_stats pmm_stats;
    struct km_slab slab;
    struct km_slab_stats stats;
    uint64_t free_before;
    void *small = NULL;
    void *large = NULL;
    km_status_t status;

    status = init_pmm_region(&pmm, SLAB_MEM_A, 32, pmm_arena, sizeof(pmm_arena));
    TEST_CHECK(status == KM_OK, "pmm-provider: pmm init failed");
    status = km_pmm_page_provider(&pmm, &pages);
    TEST_CHECK(status == KM_OK, "pmm-provider: provider failed");
    status = init_slab_with(&slab, &pages, 0, 2, 4, 2, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "pmm-provider: slab init failed");
    status = km_pmm_get_stats(&pmm, &pmm_stats);
    TEST_CHECK(status == KM_OK, "pmm-provider: pmm get_stats failed");
    free_before = pmm_stats.free_pages;

    status = km_slab_alloc(&slab, 64, &small);
    TEST_CHECK(status == KM_OK && small != NULL, "pmm-provider: small alloc failed");
    status = km_slab_alloc(&slab, 4097, &large);
    TEST_CHECK(status == KM_OK && large != NULL, "pmm-provider: large alloc failed");
    memset(small, 0x5A, 64);
    memset(large, 0xA5, 4097);
    TEST_CHECK(((uint8_t *)small)[0] == 0x5A && ((uint8_t *)large)[4096] == 0xA5,
               "pmm-provider: object memory is not accessible");

    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.large_active == 1 && stats.large_pages == 2,
               "pmm-provider: slab stats are wrong");
    status = km_pmm_get_stats(&pmm, &pmm_stats);
    TEST_CHECK(status == KM_OK && pmm_stats.free_pages < free_before,
               "pmm-provider: pmm did not provide pages");

    status = km_slab_free(&slab, small);
    TEST_CHECK(status == KM_OK, "pmm-provider: small free failed");
    status = km_slab_free(&slab, large);
    TEST_CHECK(status == KM_OK, "pmm-provider: large free failed");
    status = km_pmm_get_stats(&pmm, &pmm_stats);
    TEST_CHECK(status == KM_OK && pmm_stats.free_pages == free_before,
               "pmm-provider: pages were not returned to pmm");
    return true;
}

static bool test_oom(void)
{
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    struct km_slab_stats stats;
    void *ptrs[4];
    void *extra = (void *)0x1234;
    km_status_t status;

    status = init_buddy_region(&buddy, SLAB_MEM_A, 2, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "oom: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "oom: provider failed");
    status = init_slab_with(&slab, &pages, 0, 0, 4, 0, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "oom: slab init failed");

    for (size_t i = 0; i < KM_ARRAY_SIZE(ptrs); i++) {
        ptrs[i] = NULL;
        status = km_slab_alloc(&slab, 2048, &ptrs[i]);
        TEST_CHECK(status == KM_OK && ptrs[i] != NULL, "oom: expected allocation failed");
    }
    status = km_slab_alloc(&slab, 2048, &extra);
    TEST_CHECK(status == KM_ERR_NOMEM && extra == (void *)0x1234,
               "oom: provider exhaustion was not reported");
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.slab_count == 2 &&
                   slab_class_allocated_sum(&stats) == 4,
               "oom: stats before cleanup are wrong");
    TEST_CHECK(buddy_free_pages(&buddy) == 0, "oom: buddy still has free pages");

    for (size_t i = 0; i < KM_ARRAY_SIZE(ptrs); i++) {
        status = km_slab_free(&slab, ptrs[i]);
        TEST_CHECK(status == KM_OK, "oom: cleanup free failed");
    }
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK && stats.slab_count == 0, "oom: slabs were not returned");
    TEST_CHECK(buddy_free_pages(&buddy) == 2, "oom: buddy pages were not returned");
    return true;
}

struct stress_block {
    uint8_t *ptr;
    size_t size;
    size_t span;
};

static bool ranges_overlap(const void *a, size_t a_bytes, const void *b, size_t b_bytes)
{
    uintptr_t ua = (uintptr_t)a;
    uintptr_t ub = (uintptr_t)b;

    return ua < ub + b_bytes && ub < ua + a_bytes;
}

static bool test_stress(void)
{
    static const size_t sizes[] = {
        1, 16, 33, 64, 127, 256, 511, 1024, 2048, 2049, 4096, 8192,
    };
    static uint8_t buddy_arena[SLAB_BUDDY_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t slab_arena[SLAB_META_ARENA_BYTES] KM_ALIGNED(16);
    const uint64_t start = SLAB_MEM_A;
    const size_t region_pages = 64;
    const uint64_t end = start + region_pages * KM_PAGE_SIZE;
    struct km_buddy buddy;
    struct km_page_provider pages;
    struct km_slab slab;
    struct km_slab_stats stats;
    struct stress_block blocks[64];
    size_t nblocks = 0;
    uint64_t rng = 0x1234ABCDULL;
    km_status_t status;

    status = init_buddy_region(&buddy, start, region_pages, buddy_arena, sizeof(buddy_arena));
    TEST_CHECK(status == KM_OK, "stress: buddy init failed");
    status = km_buddy_page_provider(&buddy, &pages);
    TEST_CHECK(status == KM_OK, "stress: provider failed");
    status = init_slab_with(&slab, &pages, 0, 3, 16, 8, slab_arena, sizeof(slab_arena));
    TEST_CHECK(status == KM_OK, "stress: slab init failed");

    for (size_t iter = 0; iter < 500U; iter++) {
        uint64_t r = next_rand(&rng);

        if (nblocks == 0 || (nblocks < KM_ARRAY_SIZE(blocks) && (r & 1U) != 0U)) {
            size_t size = sizes[(size_t)(next_rand(&rng) % KM_ARRAY_SIZE(sizes))];
            uint8_t *ptr = NULL;
            size_t span;

            status = km_slab_alloc(&slab, size, (void **)&ptr);
            if (status == KM_OK) {
                TEST_CHECK(ptr != NULL, "stress: alloc returned NULL");
                TEST_CHECK(pointer_in_range(ptr, start, end, size),
                           "stress: alloc is outside backing range");
                if (size <= KM_SLAB_MAX_SMALL) {
                    size_t class_size = class_size_for(size);

                    TEST_CHECK(((uintptr_t)ptr & (class_size - 1U)) == 0,
                               "stress: small object alignment is wrong");
                    span = class_size;
                } else {
                    TEST_CHECK(((uintptr_t)ptr & (KM_PAGE_SIZE - 1U)) == 0,
                               "stress: large object alignment is wrong");
                    span = span_for_size(size);
                }
                for (size_t i = 0; i < nblocks; i++)
                    TEST_CHECK(!ranges_overlap(ptr, span, blocks[i].ptr, blocks[i].span),
                               "stress: allocations overlap");
                ptr[0] = (uint8_t)iter;
                ptr[size - 1U] = (uint8_t)(iter >> 8U);
                blocks[nblocks].ptr = ptr;
                blocks[nblocks].size = size;
                blocks[nblocks].span = span;
                nblocks++;
            } else {
                TEST_CHECK(status == KM_ERR_NOMEM || status == KM_ERR_CAPACITY,
                           "stress: alloc returned unexpected error");
            }
        } else if (nblocks > 0) {
            size_t index = (size_t)(next_rand(&rng) % nblocks);

            status = km_slab_free(&slab, blocks[index].ptr);
            TEST_CHECK(status == KM_OK, "stress: free failed");
            blocks[index] = blocks[nblocks - 1];
            nblocks--;
        }

        status = km_slab_get_stats(&slab, &stats);
        TEST_CHECK(status == KM_OK, "stress: get_stats failed");
        {
            size_t active_small = 0;
            size_t active_large = 0;
            uint64_t large_pages = 0;

            for (size_t i = 0; i < nblocks; i++) {
                if (blocks[i].size <= KM_SLAB_MAX_SMALL) {
                    active_small++;
                } else {
                    active_large++;
                    large_pages += blocks[i].span / KM_PAGE_SIZE;
                }
            }
            TEST_CHECK(slab_class_allocated_sum(&stats) == active_small,
                       "stress: small-object stats are wrong");
            TEST_CHECK(stats.large_active == active_large, "stress: large_active is wrong");
            TEST_CHECK(stats.large_pages == large_pages, "stress: large_pages is wrong");
            TEST_CHECK(stats.slab_pages == stats.slab_count,
                       "stress: slab page accounting is wrong");
            if (active_small == 0)
                TEST_CHECK(stats.slab_count == 0, "stress: empty slabs are still held");
            else
                TEST_CHECK(stats.slab_count > 0, "stress: active objects have no slabs");
        }
    }

    while (nblocks > 0) {
        status = km_slab_free(&slab, blocks[nblocks - 1U].ptr);
        TEST_CHECK(status == KM_OK, "stress: cleanup free failed");
        nblocks--;
    }
    status = km_slab_get_stats(&slab, &stats);
    TEST_CHECK(status == KM_OK, "stress: final get_stats failed");
    TEST_CHECK(stats.slab_count == 0 && stats.large_active == 0 &&
                   stats.large_pages == 0,
               "stress: final allocator stats are not empty");
    TEST_CHECK(buddy_free_pages(&buddy) == region_pages,
               "stress: final buddy pages were not returned");
    return true;
}

void slab_tests_run(void)
{
    test_run("slab.metadata-size", test_metadata_size);
    test_run("slab.init-errors", test_init_errors);
    test_run("slab.classes", test_classes);
    test_run("slab.empty-return", test_empty_return);
    test_run("slab.reuse", test_reuse);
    test_run("slab.slab-capacity", test_slab_capacity);
    test_run("slab.free-errors", test_free_errors);
    test_run("slab.large", test_large);
    test_run("slab.large-capacity", test_large_capacity);
    test_run("slab.provider-pmm", test_provider_pmm);
    test_run("slab.oom", test_oom);
    test_run("slab.stress", test_stress);
}
