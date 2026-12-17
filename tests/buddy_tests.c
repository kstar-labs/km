/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "boot.h"
#include "km/buddy.h"
#include "km/memmap.h"
#include "km/page.h"
#include "km/status.h"
#include "multiboot.h"
#include "string.h"

#define TEST_A 0x10000000ULL
#define TEST_B 0x20000000ULL
#define TEST_ARENA_BYTES 4096U

static uint64_t test_bytes(size_t pages)
{
    return (uint64_t)pages * KM_PAGE_SIZE;
}

static bool block_within(uint64_t pa, size_t pages, uint64_t start, uint64_t end)
{
    uint64_t bytes = test_bytes(pages);

    return pa >= start && pa <= end && (end - pa) >= bytes;
}

static bool stats_match(const struct km_buddy *buddy, uint64_t managed, uint64_t free_pages,
                        uint64_t allocated, uint64_t reserved)
{
    struct km_buddy_stats stats;

    if (km_buddy_get_stats(buddy, &stats) != KM_OK)
        return false;
    return stats.managed_pages == managed && stats.free_pages == free_pages &&
           stats.allocated_pages == allocated && stats.reserved_pages == reserved;
}

static bool stats_consistent(const struct km_buddy *buddy)
{
    struct km_buddy_stats stats;
    uint64_t pages = 0;

    if (km_buddy_get_stats(buddy, &stats) != KM_OK)
        return false;
    if (stats.managed_pages != stats.free_pages + stats.allocated_pages + stats.reserved_pages)
        return false;
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++)
        pages += stats.free_blocks[order] << order;
    if (pages != stats.free_pages)
        return false;
    return km_buddy_check(buddy) == KM_OK;
}

static bool blocks_match(const struct km_buddy *buddy, const uint64_t *expected)
{
    struct km_buddy_stats stats;

    if (km_buddy_get_stats(buddy, &stats) != KM_OK)
        return false;
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++) {
        if (stats.free_blocks[order] != expected[order])
            return false;
    }
    return true;
}

static km_status_t init_auto(struct km_buddy *buddy, const struct km_buddy_config *config,
                             void *arena, size_t arena_size)
{
    size_t required = 0;
    km_status_t status = km_buddy_metadata_size(config, &required);

    if (status != KM_OK)
        return status;
    if (required > arena_size)
        return KM_ERR_CAPACITY;
    return km_buddy_init(buddy, config, arena, arena_size);
}

static uint32_t next_rand(uint32_t *state)
{
    *state = *state * 1664525U + 1013904223U;
    return *state;
}

static bool test_metadata_size(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy_stats stats;
    size_t required = 0;
    km_status_t status;

    TEST_CHECK(KM_BUDDY_MAX_ORDER >= 3U, "test requires KM_BUDDY_MAX_ORDER >= 3");
    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);

    status = km_buddy_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "buddy metadata_size failed");
    TEST_CHECK(required > 0 && required <= sizeof(arena), "buddy metadata size is wrong");
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "buddy init failed");

    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK, "buddy get_stats failed");
    TEST_CHECK(stats.managed_pages == 8, "managed pages is not 8");
    TEST_CHECK(stats.free_pages == 8, "initial free pages is not 8");
    TEST_CHECK(stats.allocated_pages == 0, "initial allocated pages is not 0");
    TEST_CHECK(stats.reserved_pages == 0, "initial reserved pages is not 0");
    TEST_CHECK(stats.range_count == 1, "range_count is not 1");
    TEST_CHECK(stats.reserved_entry_count == 0, "reserved_entry_count is not 0");
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++)
        TEST_CHECK(stats.free_blocks[order] == (order == 3U ? 1U : 0U),
                   "initial free_blocks counts are wrong");
    TEST_CHECK(stats_consistent(&buddy), "initial stats invariant is broken");
    TEST_CHECK(km_buddy_check(&buddy) == KM_OK, "initial km_buddy_check failed");
    return true;
}

static bool test_init_errors(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy_stats stats;
    size_t required = 0;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);

    status = km_buddy_metadata_size(NULL, &required);
    TEST_CHECK(status == KM_ERR_INVALID, "metadata_size(NULL config) was not rejected");
    status = km_buddy_metadata_size(&config, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "metadata_size(NULL out) was not rejected");
    status = km_buddy_init(NULL, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_ERR_INVALID, "init(NULL buddy) was not rejected");

    memset(&buddy, 0, sizeof(buddy));
    buddy.state = (void *)0x1234;
    status = km_buddy_init(&buddy, NULL, arena, sizeof(arena));
    TEST_CHECK(status == KM_ERR_INVALID && buddy.state == NULL,
               "init(NULL config) did not return INVALID/clear state");
    buddy.state = (void *)0x1234;
    status = km_buddy_init(&buddy, &config, NULL, sizeof(arena));
    TEST_CHECK(status == KM_ERR_INVALID && buddy.state == NULL,
               "init(NULL arena) did not return INVALID/clear state");

    status = km_buddy_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "metadata_size failed");
    TEST_CHECK(required > 0 && required < sizeof(arena), "required arena is not bounded");
    buddy.state = (void *)0x1234;
    status = km_buddy_init(&buddy, &config, arena, required - 1U);
    TEST_CHECK(status == KM_ERR_CAPACITY && buddy.state == NULL,
               "init too-small arena did not return CAPACITY/clear state");
    buddy.state = (void *)0x1234;
    status = km_buddy_init(&buddy, &config, arena + 1, sizeof(arena) - 1U);
    TEST_CHECK(status == KM_ERR_ALIGN && buddy.state == NULL,
               "init misaligned arena did not return ALIGN/clear state");

    memset(&buddy, 0, sizeof(buddy));
    status = km_buddy_init(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "valid buddy init failed");
    status = km_buddy_get_stats(NULL, &stats);
    TEST_CHECK(status == KM_ERR_INVALID, "get_stats(NULL buddy) was not rejected");
    status = km_buddy_get_stats(&buddy, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "get_stats(NULL out) was not rejected");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK, "get_stats failed");
    TEST_CHECK(km_buddy_check(&buddy) == KM_OK, "km_buddy_check failed after init");
    TEST_CHECK(km_buddy_check(NULL) == KM_ERR_INVALID, "km_buddy_check(NULL) was not rejected");

    {
        const struct km_mem_range one_page[] = { { A, A + P } };
        const struct km_buddy_reserved inside[] = { { A, A + P, "inside" } };
        struct km_buddy_config bad_capacity;

        memset(&bad_capacity, 0, sizeof(bad_capacity));
        bad_capacity.usable = one_page;
        bad_capacity.usable_count = KM_ARRAY_SIZE(one_page);
        bad_capacity.reserved = inside;
        bad_capacity.reserved_count = KM_ARRAY_SIZE(inside);
        bad_capacity.reserved_capacity = 0;
        status = km_buddy_metadata_size(&bad_capacity, &required);
        TEST_CHECK(status == KM_ERR_CAPACITY, "reserved capacity shortage was not rejected");
    }

    {
        const struct km_mem_range no_pages[] = { { A, A } };
        struct km_buddy_config empty_config;

        memset(&empty_config, 0, sizeof(empty_config));
        empty_config.usable = no_pages;
        empty_config.usable_count = KM_ARRAY_SIZE(no_pages);
        status = km_buddy_metadata_size(&empty_config, &required);
        TEST_CHECK(status == KM_ERR_INVALID, "no-page map was not rejected");
    }

    {
        const struct km_mem_range one_page[] = { { A, A + P } };
        const struct km_buddy_reserved outside[] = { { A + P, A + 2U * P, "outside" } };
        struct km_buddy_config bad_reserved;

        memset(&bad_reserved, 0, sizeof(bad_reserved));
        bad_reserved.usable = one_page;
        bad_reserved.usable_count = KM_ARRAY_SIZE(one_page);
        bad_reserved.reserved = outside;
        bad_reserved.reserved_count = KM_ARRAY_SIZE(outside);
        bad_reserved.reserved_capacity = 1;
        status = km_buddy_metadata_size(&bad_reserved, &required);
        TEST_CHECK(status == KM_ERR_RANGE, "reserved outside managed was not rejected");
    }

    {
        const struct km_mem_range two_pages[] = { { A, A + 2U * P } };
        const struct km_buddy_reserved empty_reserved[] = { { A, A, "empty" } };
        struct km_buddy_config empty_config;

        memset(&empty_config, 0, sizeof(empty_config));
        empty_config.usable = two_pages;
        empty_config.usable_count = KM_ARRAY_SIZE(two_pages);
        empty_config.reserved = empty_reserved;
        empty_config.reserved_count = KM_ARRAY_SIZE(empty_reserved);
        empty_config.reserved_capacity = 1;
        status = km_buddy_metadata_size(&empty_config, &required);
        TEST_CHECK(status == KM_ERR_INVALID, "empty initial reserved range was not rejected");
    }

    return true;
}

static bool test_alloc_split_coalesce(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    uint64_t expected[KM_BUDDY_MAX_ORDER + 1];
    uint64_t b0, b1, b2, b3, b4;
    uint64_t pa;
    size_t order = 0;
    km_status_t status;

    TEST_CHECK(KM_BUDDY_MAX_ORDER >= 3U, "test requires KM_BUDDY_MAX_ORDER >= 3");
    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "buddy init failed");

    memset(expected, 0, sizeof(expected));
    expected[3] = 1;
    status = km_buddy_alloc(&buddy, order, &b0);
    TEST_CHECK(status == KM_OK, "alloc order 0 #1 failed");
    TEST_CHECK(b0 == A, "alloc order 0 #1 returned wrong address");
    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[1] = 1;
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "split after order 0 #1 is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 7, 1, 0), "stats after order 0 #1 are wrong");
    TEST_CHECK(stats_consistent(&buddy), "stats invariant broken after order 0 #1");

    status = km_buddy_alloc(&buddy, 1, &b1);
    TEST_CHECK(status == KM_OK, "alloc order 1 #1 failed");
    TEST_CHECK(b1 == A + 2U * P, "alloc order 1 #1 returned wrong address");
    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "split after order 1 #1 is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 5, 3, 0), "stats after order 1 #1 are wrong");

    status = km_buddy_alloc(&buddy, 0, &b2);
    TEST_CHECK(status == KM_OK, "alloc order 0 #2 failed");
    TEST_CHECK(b2 == A + P, "alloc order 0 #2 returned wrong address");
    memset(expected, 0, sizeof(expected));
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free block after order 0 #2 is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 4, 4, 0), "stats after order 0 #2 are wrong");

    status = km_buddy_alloc(&buddy, 1, &b3);
    TEST_CHECK(status == KM_OK, "alloc order 1 #2 failed");
    TEST_CHECK(b3 == A + 4U * P, "alloc order 1 #2 returned wrong address");
    memset(expected, 0, sizeof(expected));
    expected[1] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "split after order 1 #2 is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 2, 6, 0), "stats after order 1 #2 are wrong");

    status = km_buddy_alloc(&buddy, 1, &b4);
    TEST_CHECK(status == KM_OK, "alloc order 1 #3 failed");
    TEST_CHECK(b4 == A + 6U * P, "alloc order 1 #3 returned wrong address");
    memset(expected, 0, sizeof(expected));
    TEST_CHECK(blocks_match(&buddy, expected), "free blocks after all allocations are wrong");
    TEST_CHECK(stats_match(&buddy, 8, 0, 8, 0), "stats after all allocations are wrong");
    TEST_CHECK(stats_consistent(&buddy), "stats invariant broken after all allocations");

    pa = 0x123456789ULL;
    status = km_buddy_alloc(&buddy, 0, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM && pa == 0x123456789ULL,
               "OOM alloc did not return NOMEM/leave out unchanged");
    status = km_buddy_alloc(&buddy, KM_BUDDY_MAX_ORDER + 1U, &pa);
    TEST_CHECK(status == KM_ERR_INVALID, "alloc above max order was not rejected");
    status = km_buddy_alloc(&buddy, 0, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "alloc(NULL out) was not rejected");
    status = km_buddy_alloc(NULL, 0, &pa);
    TEST_CHECK(status == KM_ERR_INVALID, "alloc(NULL buddy) was not rejected");

    status = km_buddy_free(&buddy, b0, 3);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "free with too-large order was not rejected");
    TEST_CHECK(stats_match(&buddy, 8, 0, 8, 0), "failed free changed stats");

    status = km_buddy_free(&buddy, b0, 0);
    TEST_CHECK(status == KM_OK, "free order 0 #1 failed");
    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free order 0 #1 coalesced wrongly");
    TEST_CHECK(stats_match(&buddy, 8, 1, 7, 0), "stats after free order 0 #1 are wrong");

    status = km_buddy_free(&buddy, b2, 0);
    TEST_CHECK(status == KM_OK, "free order 0 #2 failed");
    memset(expected, 0, sizeof(expected));
    expected[1] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free order 0 #2 coalesced wrongly");
    TEST_CHECK(stats_match(&buddy, 8, 2, 6, 0), "stats after free order 0 #2 are wrong");

    status = km_buddy_free(&buddy, b1, 1);
    TEST_CHECK(status == KM_OK, "free order 1 #1 failed");
    memset(expected, 0, sizeof(expected));
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free order 1 #1 coalesced wrongly");
    TEST_CHECK(stats_match(&buddy, 8, 4, 4, 0), "stats after free order 1 #1 are wrong");

    status = km_buddy_free(&buddy, b3, 1);
    TEST_CHECK(status == KM_OK, "free order 1 #2 failed");
    memset(expected, 0, sizeof(expected));
    expected[1] = 1;
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free order 1 #2 coalesced wrongly");
    TEST_CHECK(stats_match(&buddy, 8, 6, 2, 0), "stats after free order 1 #2 are wrong");

    status = km_buddy_free(&buddy, b4, 1);
    TEST_CHECK(status == KM_OK, "free order 1 #3 failed");
    memset(expected, 0, sizeof(expected));
    expected[3] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "final coalesce did not restore order 3 block");
    TEST_CHECK(stats_match(&buddy, 8, 8, 0, 0), "final stats after coalesce are wrong");
    TEST_CHECK(stats_consistent(&buddy), "final stats invariant is broken");
    return true;
}

static bool test_range_boundaries(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = {
        { A + 8U * P, A + 12U * P },
        { A, A + 4U * P },
    };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy_stats stats;
    uint64_t expected[KM_BUDDY_MAX_ORDER + 1];
    uint64_t p0, p1;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "range-boundary init failed");

    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK, "range-boundary get_stats failed");
    TEST_CHECK(stats.range_count == 2, "raw ranges were not normalized to two ranges");
    memset(expected, 0, sizeof(expected));
    expected[2] = 2;
    TEST_CHECK(blocks_match(&buddy, expected), "initial free blocks across a hole are wrong");

    status = km_buddy_alloc(&buddy, 2, &p0);
    TEST_CHECK(status == KM_OK && p0 == A, "first order 2 alloc is wrong");
    status = km_buddy_alloc(&buddy, 2, &p1);
    TEST_CHECK(status == KM_OK && p1 == A + 8U * P, "second order 2 alloc is wrong");
    status = km_buddy_alloc(&buddy, 2, &p0);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc across the hole was not rejected");

    status = km_buddy_free(&buddy, A, 2);
    TEST_CHECK(status == KM_OK, "free first range order 2 failed");
    status = km_buddy_free(&buddy, A + 8U * P, 2);
    TEST_CHECK(status == KM_OK, "free second range order 2 failed");
    memset(expected, 0, sizeof(expected));
    expected[2] = 2;
    TEST_CHECK(blocks_match(&buddy, expected), "free did not restore both order 2 blocks");

    status = km_buddy_alloc(&buddy, 3, &p0);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc with only split ranges succeeded");
    TEST_CHECK(stats_consistent(&buddy), "range-boundary stats invariant is broken");
    return true;
}

static bool test_initial_reserved(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    const struct km_buddy_reserved reserved[] = {
        { A + P, A + 2U * P, "page1" },
        { A + 4U * P, A + 6U * P, "pages4-5" },
    };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy_stats stats;
    uint64_t expected[KM_BUDDY_MAX_ORDER + 1];
    uint64_t pa;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    config.reserved = reserved;
    config.reserved_count = KM_ARRAY_SIZE(reserved);
    config.reserved_capacity = KM_ARRAY_SIZE(reserved);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "initial-reserved init failed");

    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[1] = 2;
    TEST_CHECK(blocks_match(&buddy, expected), "reserved regions did not split free blocks");
    TEST_CHECK(stats_match(&buddy, 8, 5, 0, 3), "initial-reserved stats are wrong");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK && stats.reserved_entry_count == 2,
               "initial-reserved entry count is wrong");

    status = km_buddy_alloc(&buddy, 1, &pa);
    TEST_CHECK(status == KM_OK && pa == A + 2U * P, "alloc above reserved gap is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 3, 2, 3), "stats after reserved-gap alloc are wrong");
    status = km_buddy_free(&buddy, A + 2U * P, 1);
    TEST_CHECK(status == KM_OK, "free above reserved gap failed");
    status = km_buddy_free(&buddy, A + P, 0);
    TEST_CHECK(status == KM_ERR_RESERVED, "free of reserved page was not rejected");
    status = km_buddy_alloc(&buddy, 2, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "order 2 succeeded across reserved page");

    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[1] = 2;
    TEST_CHECK(blocks_match(&buddy, expected), "reserved-gap free blocks changed");
    TEST_CHECK(stats_consistent(&buddy), "initial-reserved stats invariant is broken");
    return true;
}

static bool test_fragmentation(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 12U * P } };
    const struct km_buddy_reserved reserved[] = { { A + 4U * P, A + 5U * P, "hole" } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    uint64_t expected[KM_BUDDY_MAX_ORDER + 1];
    uint64_t pa;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    config.reserved = reserved;
    config.reserved_count = KM_ARRAY_SIZE(reserved);
    config.reserved_capacity = KM_ARRAY_SIZE(reserved);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "fragmentation init failed");

    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[1] = 1;
    expected[2] = 2;
    TEST_CHECK(blocks_match(&buddy, expected), "fragmentation initial block counts are wrong");
    TEST_CHECK(stats_match(&buddy, 12, 11, 0, 1), "fragmentation stats are wrong");

    status = km_buddy_alloc(&buddy, 3, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM,
               "order 3 succeeded with 11 free pages but no contiguous 8-page block");
    TEST_CHECK(stats_consistent(&buddy), "fragmentation stats invariant is broken");
    return true;
}

static bool test_reserve(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy_stats stats;
    uint64_t expected[KM_BUDDY_MAX_ORDER + 1];
    uint64_t pa;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    config.reserved_capacity = 4;
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "reserve init failed");

    status = km_buddy_reserve(&buddy, A + 2U * P, A + 4U * P, "pages2-3");
    TEST_CHECK(status == KM_OK, "runtime reserve pages2-3 failed");
    memset(expected, 0, sizeof(expected));
    expected[1] = 1;
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "reserve pages2-3 did not split correctly");
    TEST_CHECK(stats_match(&buddy, 8, 6, 0, 2), "stats after reserve pages2-3 are wrong");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK && stats.reserved_entry_count == 1,
               "entry count after reserve pages2-3 is wrong");

    status = km_buddy_reserve(&buddy, A + P, A + 3U * P, "overlap1-2");
    TEST_CHECK(status == KM_OK, "overlapping runtime reserve failed");
    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "overlap reserve did not rebuild correctly");
    TEST_CHECK(stats_match(&buddy, 8, 5, 0, 3), "stats after overlap reserve are wrong");

    status = km_buddy_reserve(&buddy, A, A + P, "page0");
    TEST_CHECK(status == KM_OK, "reserve page0 failed");
    memset(expected, 0, sizeof(expected));
    expected[2] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "reserve page0 free blocks are wrong");
    TEST_CHECK(stats_match(&buddy, 8, 4, 0, 4), "stats after reserve page0 are wrong");

    status = km_buddy_reserve(&buddy, A + 4U * P, A + 5U * P, "page4");
    TEST_CHECK(status == KM_OK, "reserve page4 failed");
    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[1] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "reserve page4 free blocks are wrong");
    TEST_CHECK(stats_match(&buddy, 8, 3, 0, 5), "stats after reserve page4 are wrong");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK && stats.reserved_entry_count == 4,
               "entry count after four reserves is wrong");

    status = km_buddy_reserve(&buddy, A + 5U * P, A + 6U * P, "capacity-full");
    TEST_CHECK(status == KM_ERR_CAPACITY,
               "reserve with full record capacity was not rejected");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK && stats.reserved_entry_count == 4,
               "failed capacity reserve changed entry count");
    TEST_CHECK(stats_match(&buddy, 8, 3, 0, 5), "failed capacity reserve changed stats");

    status = km_buddy_alloc(&buddy, 1, &pa);
    TEST_CHECK(status == KM_OK && pa == A + 6U * P, "alloc after reserves is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 1, 2, 5), "stats after reserve+alloc are wrong");
    status = km_buddy_alloc(&buddy, 0, &pa);
    TEST_CHECK(status == KM_OK && pa == A + 5U * P, "alloc from rebuilt order 0 is wrong");
    TEST_CHECK(stats_match(&buddy, 8, 0, 3, 5), "stats after reserve+two allocs are wrong");

    status = km_buddy_free(&buddy, A + 5U * P, 0);
    TEST_CHECK(status == KM_OK, "free rebuilt order 0 failed");
    status = km_buddy_free(&buddy, A + 6U * P, 1);
    TEST_CHECK(status == KM_OK, "free rebuilt order 1 failed");
    memset(expected, 0, sizeof(expected));
    expected[0] = 1;
    expected[1] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free after reserves did not restore blocks");

    status = km_buddy_free(&buddy, A + 2U * P, 0);
    TEST_CHECK(status == KM_ERR_RESERVED, "free of runtime-reserved page was not rejected");
    TEST_CHECK(stats_consistent(&buddy), "reserve stats invariant is broken");
    return true;
}

static bool test_reserve_busy(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 4U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    uint64_t expected[KM_BUDDY_MAX_ORDER + 1];
    uint64_t pa;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    config.reserved_capacity = 2;
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "reserve-busy init failed");

    status = km_buddy_alloc(&buddy, 1, &pa);
    TEST_CHECK(status == KM_OK && pa == A, "reserve-busy alloc failed");
    memset(expected, 0, sizeof(expected));
    expected[1] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "reserve-busy initial blocks are wrong");

    status = km_buddy_reserve(&buddy, A, A + 2U * P, "busy");
    TEST_CHECK(status == KM_ERR_BUSY, "reserve over allocated block was not rejected");
    TEST_CHECK(stats_match(&buddy, 4, 2, 2, 0), "failed busy reserve changed stats");

    status = km_buddy_reserve(&buddy, A + 2U * P, A + 4U * P, "free-block");
    TEST_CHECK(status == KM_OK, "reserve of free block failed");
    memset(expected, 0, sizeof(expected));
    TEST_CHECK(blocks_match(&buddy, expected), "free blocks after busy reserve are wrong");
    TEST_CHECK(stats_match(&buddy, 4, 0, 2, 2), "stats after busy reserve are wrong");

    status = km_buddy_alloc(&buddy, 0, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc succeeded with only reserved pages free");

    status = km_buddy_free(&buddy, A, 1);
    TEST_CHECK(status == KM_OK, "free after reserve failed");
    memset(expected, 0, sizeof(expected));
    expected[1] = 1;
    TEST_CHECK(blocks_match(&buddy, expected), "free did not restore block next to reserve");
    TEST_CHECK(stats_match(&buddy, 4, 2, 0, 2), "stats after free next to reserve are wrong");

    status = km_buddy_free(&buddy, A + 2U * P, 0);
    TEST_CHECK(status == KM_ERR_RESERVED, "free of reserved page was not rejected");
    TEST_CHECK(stats_consistent(&buddy), "reserve-busy stats invariant is broken");
    return true;
}

static bool test_free_errors(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy dead = { 0 };
    struct km_buddy_stats stats;
    uint64_t pa;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "free-errors init failed");
    status = km_buddy_alloc(&buddy, 2, &pa);
    TEST_CHECK(status == KM_OK && pa == A, "free-errors alloc order 2 failed");

    status = km_buddy_free(&buddy, A, 1);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "free with wrong order was not rejected");
    status = km_buddy_free(&buddy, A + P, 0);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "free of interior page was not rejected");
    TEST_CHECK(stats_match(&buddy, 8, 4, 4, 0), "failed free changed stats");

    status = km_buddy_free(&buddy, A, 2);
    TEST_CHECK(status == KM_OK, "free order 2 failed");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK && stats.free_blocks[3] == 1, "free did not coalesce to order 3");

    status = km_buddy_free(&buddy, A, 2);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "double free was not rejected");
    status = km_buddy_free(&buddy, A, 0);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "free of free block as order 0 was not rejected");
    status = km_buddy_free(&buddy, A, 3);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "free of free order 3 block was not rejected");

    status = km_buddy_free(&buddy, A + P, 1);
    TEST_CHECK(status == KM_ERR_ALIGN, "misaligned free was not rejected");
    status = km_buddy_free(&buddy, A, 4);
    TEST_CHECK(status == KM_ERR_RANGE, "block extending past range was not rejected");
    status = km_buddy_free(&buddy, A, KM_BUDDY_MAX_ORDER + 1U);
    TEST_CHECK(status == KM_ERR_INVALID, "free with order above max was not rejected");

    status = km_buddy_free(NULL, A, 0);
    TEST_CHECK(status == KM_ERR_INVALID, "free(NULL buddy) was not rejected");
    status = km_buddy_free(&dead, A, 0);
    TEST_CHECK(status == KM_ERR_INVALID, "free(uninitialized buddy) was not rejected");
    status = km_buddy_check(&dead);
    TEST_CHECK(status == KM_ERR_INVALID, "km_buddy_check(uninitialized) was not rejected");
    status = km_buddy_alloc(&buddy, 0, &pa);
    TEST_CHECK(status == KM_OK && pa == A, "alloc after error cases failed");
    status = km_buddy_free(&buddy, A, 0);
    TEST_CHECK(status == KM_OK, "free after error cases failed");
    TEST_CHECK(stats_consistent(&buddy), "free-errors stats invariant is broken");
    return true;
}

static bool test_zero_address(void)
{
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { 0, 8U * P } };
    struct km_buddy_config config;
    struct km_buddy buddy;
    uint64_t pa = 0x1234;
    km_status_t status;

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "zero-address init failed");

    status = km_buddy_alloc(&buddy, 0, &pa);
    TEST_CHECK(status == KM_OK && pa == 0, "PA 0 was not allocated");
    status = km_buddy_free(&buddy, 0, 0);
    TEST_CHECK(status == KM_OK, "PA 0 free failed");
    status = km_buddy_alloc(&buddy, 3, &pa);
    TEST_CHECK(status == KM_OK && pa == 0, "PA 0 order 3 block was not allocated");
    status = km_buddy_free(&buddy, 0, 3);
    TEST_CHECK(status == KM_OK, "PA 0 order 3 free failed");
    TEST_CHECK(stats_consistent(&buddy), "zero-address stats invariant is broken");
    return true;
}

static bool test_multiple_instances(void)
{
    const uint64_t A = TEST_A;
    const uint64_t B = TEST_B;
    const uint64_t P = KM_PAGE_SIZE;
    static uint8_t arena1[TEST_ARENA_BYTES] KM_ALIGNED(16);
    static uint8_t arena2[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable1[] = { { A, A + 4U * P } };
    const struct km_mem_range usable2[] = { { B, B + 8U * P } };
    struct km_buddy_config config1;
    struct km_buddy_config config2;
    struct km_buddy buddy1;
    struct km_buddy buddy2;
    uint64_t pa;
    km_status_t status;

    memset(&config1, 0, sizeof(config1));
    config1.usable = usable1;
    config1.usable_count = KM_ARRAY_SIZE(usable1);
    memset(&config2, 0, sizeof(config2));
    config2.usable = usable2;
    config2.usable_count = KM_ARRAY_SIZE(usable2);
    status = init_auto(&buddy1, &config1, arena1, sizeof(arena1));
    TEST_CHECK(status == KM_OK, "first instance init failed");
    status = init_auto(&buddy2, &config2, arena2, sizeof(arena2));
    TEST_CHECK(status == KM_OK, "second instance init failed");

    status = km_buddy_alloc(&buddy1, 2, &pa);
    TEST_CHECK(status == KM_OK && pa == A, "first instance alloc failed");
    TEST_CHECK(stats_match(&buddy1, 4, 0, 4, 0), "first instance stats after alloc are wrong");
    TEST_CHECK(stats_match(&buddy2, 8, 8, 0, 0), "second instance was affected by first alloc");

    status = km_buddy_alloc(&buddy2, 3, &pa);
    TEST_CHECK(status == KM_OK && pa == B, "second instance order 3 alloc failed");
    TEST_CHECK(stats_match(&buddy2, 8, 0, 8, 0), "second instance stats after alloc are wrong");
    status = km_buddy_alloc(&buddy1, 2, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "first instance OOM was not reported");

    status = km_buddy_free(&buddy1, A, 2);
    TEST_CHECK(status == KM_OK, "first instance free failed");
    TEST_CHECK(stats_match(&buddy1, 4, 4, 0, 0), "first instance stats after free are wrong");
    TEST_CHECK(stats_match(&buddy2, 8, 0, 8, 0), "second instance was affected by first free");
    status = km_buddy_free(&buddy2, B, 3);
    TEST_CHECK(status == KM_OK, "second instance free failed");
    TEST_CHECK(stats_consistent(&buddy1) && stats_consistent(&buddy2),
               "multiple-instance stats invariant is broken");
    return true;
}

static bool test_stress(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const size_t n_pages = 64;
    const size_t reserved_start = 20;
    const size_t reserved_pages = 4;
    static uint8_t arena[TEST_ARENA_BYTES] KM_ALIGNED(16);
    const struct km_mem_range usable[] = { { A, A + 64U * P } };
    const struct km_buddy_reserved reserved[] = {
        { A + 20U * P, A + 24U * P, "stress-reserved" },
    };
    struct km_buddy_config config;
    struct km_buddy buddy;
    struct km_buddy_stats initial_stats;
    struct km_buddy_stats stats;
    uint8_t shadow[64];
    struct {
        uint64_t pa;
        size_t order;
    } blocks[64];
    size_t nblocks = 0;
    uint32_t rng = 0xC0FFEEU;
    uint64_t allocated_pages = 0;
    km_status_t status;

    TEST_CHECK(KM_BUDDY_MAX_ORDER >= 3U, "stress requires KM_BUDDY_MAX_ORDER >= 3");
    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = KM_ARRAY_SIZE(usable);
    config.reserved = reserved;
    config.reserved_count = KM_ARRAY_SIZE(reserved);
    config.reserved_capacity = KM_ARRAY_SIZE(reserved);
    status = init_auto(&buddy, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "stress init failed");
    status = km_buddy_get_stats(&buddy, &initial_stats);
    TEST_CHECK(status == KM_OK, "stress initial get_stats failed");
    TEST_CHECK(stats_match(&buddy, n_pages, n_pages - reserved_pages, 0, reserved_pages),
               "stress initial stats are wrong");

    memset(shadow, 0, sizeof(shadow));
    for (size_t i = reserved_start; i < reserved_start + reserved_pages; i++)
        shadow[i] = 1;

    for (size_t iter = 0; iter < 1000U; iter++) {
        uint32_t r = next_rand(&rng);

        if ((r & 1U) != 0U || nblocks == 0) {
            size_t order = (size_t)(next_rand(&rng) % 4U);
            size_t pages = (size_t)1U << order;
            uint64_t pa = 0;

            status = km_buddy_alloc(&buddy, order, &pa);
            if (status == KM_OK) {
                size_t page_index;
                uint64_t bytes = test_bytes(pages);

                TEST_CHECK((pa & (bytes - 1U)) == 0, "stress alloc is not block aligned");
                TEST_CHECK(block_within(pa, pages, A, A + n_pages * P),
                           "stress alloc is outside managed range");
                page_index = (size_t)((pa - A) / P);
                TEST_CHECK(page_index + pages <= n_pages, "stress alloc exceeds shadow array");
                for (size_t j = 0; j < pages; j++) {
                    TEST_CHECK(shadow[page_index + j] == 0, "stress alloc overlaps");
                    shadow[page_index + j] = 2;
                }
                TEST_CHECK(nblocks < KM_ARRAY_SIZE(blocks), "stress block array overflow");
                blocks[nblocks].pa = pa;
                blocks[nblocks].order = order;
                nblocks++;
                allocated_pages += pages;
            } else {
                TEST_CHECK(status == KM_ERR_NOMEM, "stress alloc returned unexpected error");
            }
        } else {
            size_t index = (size_t)(next_rand(&rng) % nblocks);
            uint64_t pa = blocks[index].pa;
            size_t order = blocks[index].order;
            size_t pages = (size_t)1U << order;
            size_t page_index = (size_t)((pa - A) / P);

            status = km_buddy_free(&buddy, pa, order);
            TEST_CHECK(status == KM_OK, "stress free failed");
            for (size_t j = 0; j < pages; j++)
                shadow[page_index + j] = 0;
            blocks[index] = blocks[nblocks - 1];
            nblocks--;
            allocated_pages -= pages;
        }

        TEST_CHECK(stats_match(&buddy, n_pages, n_pages - reserved_pages - allocated_pages,
                               allocated_pages, reserved_pages),
                   "stress stats mismatch");
        TEST_CHECK(stats_consistent(&buddy), "stress stats invariant is broken");
    }

    while (nblocks > 0) {
        uint64_t pa = blocks[nblocks - 1].pa;
        size_t order = blocks[nblocks - 1].order;
        size_t pages = (size_t)1U << order;

        status = km_buddy_free(&buddy, pa, order);
        TEST_CHECK(status == KM_OK, "stress cleanup free failed");
        nblocks--;
        allocated_pages -= pages;
    }

    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK, "stress final get_stats failed");
    TEST_CHECK(stats_match(&buddy, n_pages, n_pages - reserved_pages, 0, reserved_pages),
               "stress final stats are wrong");
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++) {
        TEST_CHECK(stats.free_blocks[order] == initial_stats.free_blocks[order],
                   "stress final free block layout did not restore maximal coalescing");
    }
    TEST_CHECK(stats_consistent(&buddy), "stress final stats invariant is broken");
    return true;
}

static bool test_boot_map(void)
{
    struct km_mem_range usable[BOOT_MAX_RANGES];
    struct km_buddy_reserved reserved[BOOT_MAX_RESERVED];
    struct km_buddy_config config;
    struct km_buddy buddy = { 0 };
    struct km_buddy_stats stats;
    size_t usable_count = 0;
    size_t reserved_count = 0;
    size_t required = 0;
    uint64_t reserved_pa = 0;
    uint64_t bootstrap_pa = 0;
    bool found_kernel_image = false;
    km_status_t status;

    for (size_t i = 0; i < g_boot_info.range_count; i++) {
        if (g_boot_info.ranges[i].type != MULTIBOOT_MEMORY_AVAILABLE)
            continue;
        usable[usable_count].start = g_boot_info.ranges[i].start;
        usable[usable_count].end = g_boot_info.ranges[i].end;
        usable_count++;
    }
    for (size_t i = 0; i < g_boot_info.reserved_count; i++) {
        reserved[reserved_count].start = g_boot_info.reserved[i].start;
        reserved[reserved_count].end = g_boot_info.reserved[i].end;
        reserved[reserved_count].tag = g_boot_info.reserved[i].tag;
        if (strcmp(g_boot_info.reserved[i].tag, "kernel-image") == 0) {
            reserved_pa = g_boot_info.reserved[i].start;
            found_kernel_image = true;
        }
        reserved_count++;
    }

    TEST_CHECK(usable_count > 0, "boot map has no usable ranges");
    TEST_CHECK(reserved_count > 0, "boot map has no reserved candidates");
    TEST_CHECK(found_kernel_image, "kernel image is not in reserved candidates");

    memset(&config, 0, sizeof(config));
    config.usable = usable;
    config.usable_count = usable_count;
    config.reserved = reserved;
    config.reserved_count = reserved_count;
    config.reserved_capacity = reserved_count;

    status = km_buddy_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "boot map buddy metadata_size failed");
    TEST_CHECK(required <= sizeof(g_boot_arena), "boot map buddy metadata exceeds g_boot_arena");
    status = km_buddy_init(&buddy, &config, g_boot_arena, sizeof(g_boot_arena));
    TEST_CHECK(status == KM_OK, "boot map buddy init failed");
    status = km_buddy_get_stats(&buddy, &stats);
    TEST_CHECK(status == KM_OK, "boot map buddy get_stats failed");
    TEST_CHECK(stats.managed_pages > 0, "boot map buddy managed_pages is zero");
    TEST_CHECK(stats.free_pages > 0, "boot map buddy free_pages is zero");
    TEST_CHECK(stats.reserved_pages > 0, "boot map buddy reserved_pages is zero");
    TEST_CHECK(stats.reserved_entry_count == reserved_count,
               "boot map buddy reserved entry count is wrong");
    TEST_CHECK(stats_consistent(&buddy), "boot map buddy stats invariant is broken");

    status = km_buddy_alloc(&buddy, 0, &bootstrap_pa);
    TEST_CHECK(status == KM_OK, "boot map buddy alloc order 0 failed");
    status = km_buddy_free(&buddy, bootstrap_pa, 0);
    TEST_CHECK(status == KM_OK, "boot map buddy free order 0 failed");
    status = km_buddy_alloc(&buddy, 2, &bootstrap_pa);
    TEST_CHECK(status == KM_OK, "boot map buddy alloc order 2 failed");
    status = km_buddy_free(&buddy, bootstrap_pa, 2);
    TEST_CHECK(status == KM_OK, "boot map buddy free order 2 failed");

    status = km_buddy_free(&buddy, reserved_pa, 0);
    TEST_CHECK(status == KM_ERR_RESERVED, "boot map reserved page was not protected");
    return true;
}

void buddy_tests_run(void)
{
    test_run("buddy.metadata-size", test_metadata_size);
    test_run("buddy.init-errors", test_init_errors);
    test_run("buddy.alloc-split-coalesce", test_alloc_split_coalesce);
    test_run("buddy.range-boundaries", test_range_boundaries);
    test_run("buddy.initial-reserved", test_initial_reserved);
    test_run("buddy.fragmentation", test_fragmentation);
    test_run("buddy.reserve", test_reserve);
    test_run("buddy.reserve-busy", test_reserve_busy);
    test_run("buddy.free-errors", test_free_errors);
    test_run("buddy.zero-address", test_zero_address);
    test_run("buddy.multiple-instances", test_multiple_instances);
    test_run("buddy.stress", test_stress);
    test_run("buddy.boot-map", test_boot_map);
}
