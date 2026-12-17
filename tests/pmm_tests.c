/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "boot.h"
#include "km/memmap.h"
#include "km/page.h"
#include "km/pmm.h"
#include "km/status.h"
#include "multiboot.h"
#include "string.h"

#define TEST_A 0x10000000ULL
#define TEST_B 0x20000000ULL

static uint64_t test_bytes(size_t pages)
{
    return (uint64_t)pages * KM_PAGE_SIZE;
}

static bool block_within(uint64_t pa, size_t pages, uint64_t start, uint64_t end)
{
    uint64_t bytes = test_bytes(pages);

    return pa >= start && pa <= end && (end - pa) >= bytes;
}

static bool blocks_overlap(uint64_t a, size_t a_pages, uint64_t b, size_t b_pages)
{
    uint64_t a_end = a + test_bytes(a_pages);
    uint64_t b_end = b + test_bytes(b_pages);

    return a < b_end && b < a_end;
}

static bool stats_equal(const struct km_pmm *pmm, uint64_t managed, uint64_t free_pages,
                        uint64_t allocated, uint64_t reserved)
{
    struct km_pmm_stats stats;

    if (km_pmm_get_stats(pmm, &stats) != KM_OK)
        return false;
    return stats.managed_pages == managed && stats.free_pages == free_pages &&
           stats.allocated_pages == allocated && stats.reserved_pages == reserved;
}

static bool stats_extra(const struct km_pmm *pmm, uint64_t ranges, uint64_t entries)
{
    struct km_pmm_stats stats;

    if (km_pmm_get_stats(pmm, &stats) != KM_OK)
        return false;
    return stats.range_count == ranges && stats.reserved_entry_count == entries;
}

static km_status_t init_auto(struct km_pmm *pmm, const struct km_pmm_config *config, void *arena,
                             size_t arena_size)
{
    size_t required = 0;
    km_status_t status = km_pmm_metadata_size(config, &required);

    if (status != KM_OK)
        return status;
    if (required > arena_size)
        return KM_ERR_CAPACITY;
    return km_pmm_init(pmm, config, arena, arena_size);
}

static uint32_t next_rand(uint32_t *state)
{
    *state = *state * 1664525U + 1013904223U;
    return *state;
}

static bool test_memmap_normalize(void)
{
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range raw[] = {
        { A + 20U * P, A + 22U * P },
        { A + 4U * P, A + 5U * P },
        { A + 1U, A + 2U * P + 100U },
        { A + 2U * P + 100U, A + 5U * P - 100U },
        { A + 2U * P, A + 3U * P },
        { A, A + 1U },
        { A + 10U * P + 1U, A + 11U * P - 1U },
    };
    struct km_mem_range out[8];
    size_t out_count = 99;
    km_status_t status;

    status = km_memmap_normalize(raw, KM_ARRAY_SIZE(raw), out, KM_ARRAY_SIZE(out), &out_count);
    TEST_CHECK(status == KM_OK, "basic normalization failed");
    TEST_CHECK(out_count == 2, "expected two normalized ranges");
    TEST_CHECK(out[0].start == A + P && out[0].end == A + 5U * P,
               "merged range is wrong");
    TEST_CHECK(out[1].start == A + 20U * P && out[1].end == A + 22U * P,
               "separate range is wrong");

    status = km_memmap_normalize(raw, KM_ARRAY_SIZE(raw), out, 1, &out_count);
    TEST_CHECK(status == KM_ERR_CAPACITY, "normalize capacity was not checked");

    {
        const struct km_mem_range bad[] = { { A + 2U * P, A + P } };

        status = km_memmap_normalize(bad, 1, out, KM_ARRAY_SIZE(out), &out_count);
        TEST_CHECK(status == KM_ERR_INVALID, "reversed range was not rejected");
    }

    out_count = 7;
    status = km_memmap_normalize(NULL, 0, out, KM_ARRAY_SIZE(out), &out_count);
    TEST_CHECK(status == KM_OK, "empty input should succeed");
    TEST_CHECK(out_count == 0, "empty input should yield zero ranges");
    return true;
}

static bool test_pmm_metadata_size(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const struct km_mem_range usable[] = { { A, A + 8U * KM_PAGE_SIZE } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    size_t required = 0;
    km_status_t status;

    status = km_pmm_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "metadata_size failed");
    TEST_CHECK(required > 0, "metadata_size returned zero");
    TEST_CHECK(required <= sizeof(arena), "test arena is smaller than required metadata");

    status = km_pmm_init(&pmm, &config, arena, required);
    TEST_CHECK(status == KM_OK, "init with required size failed");
    TEST_CHECK(pmm.state != NULL, "successful init did not set state");
    TEST_CHECK(stats_equal(&pmm, 8, 8, 0, 0), "initial stats are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 0), "initial range/entry stats are wrong");
    return true;
}

static bool test_pmm_init_errors(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range usable[] = { { A, A + 8U * P } };
    const struct km_pmm_reserved reserved[] = { { A, A + P, "reserved" } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    struct km_pmm_stats stats;
    size_t required = 0;
    km_status_t status;

    status = km_pmm_metadata_size(NULL, &required);
    TEST_CHECK(status == KM_ERR_INVALID, "null config was not rejected");
    status = km_pmm_metadata_size(&config, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "null out pointer was not rejected");

    status = km_pmm_init(NULL, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_ERR_INVALID, "null pmm was not rejected");
    status = km_pmm_init(&pmm, NULL, arena, sizeof(arena));
    TEST_CHECK(status == KM_ERR_INVALID, "null config was not rejected by init");
    status = km_pmm_init(&pmm, &config, NULL, sizeof(arena));
    TEST_CHECK(status == KM_ERR_INVALID, "null arena was not rejected");

    status = km_pmm_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "metadata_size failed");
    pmm.state = (void *)(uintptr_t)1;
    status = km_pmm_init(&pmm, &config, arena, required - 1U);
    TEST_CHECK(status == KM_ERR_CAPACITY, "too-small arena was not rejected");
    TEST_CHECK(pmm.state == NULL, "failed init did not clear state");

    pmm.state = (void *)(uintptr_t)1;
    status = km_pmm_init(&pmm, &config, arena + 1U, required);
    TEST_CHECK(status == KM_ERR_ALIGN, "misaligned arena was not rejected");
    TEST_CHECK(pmm.state == NULL, "failed init did not clear state");

    status = km_pmm_init(&pmm, &config, arena, required);
    TEST_CHECK(status == KM_OK, "valid init failed");
    status = km_pmm_get_stats(NULL, &stats);
    TEST_CHECK(status == KM_ERR_INVALID, "null pmm stats was not rejected");
    status = km_pmm_get_stats(&pmm, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "null stats output was not rejected");

    {
        const struct km_pmm_config bad_capacity = {
            .usable = usable,
            .usable_count = 1,
            .reserved = reserved,
            .reserved_count = 1,
            .reserved_capacity = 0,
        };

        status = km_pmm_metadata_size(&bad_capacity, &required);
        TEST_CHECK(status == KM_ERR_CAPACITY, "reserved capacity too small was not rejected");
    }

    {
        const struct km_mem_range empty_range[] = { { A, A + 1U } };
        const struct km_pmm_config no_pages = {
            .usable = empty_range,
            .usable_count = 1,
            .reserved = NULL,
            .reserved_count = 0,
            .reserved_capacity = 0,
        };

        status = km_pmm_metadata_size(&no_pages, &required);
        TEST_CHECK(status == KM_ERR_INVALID, "map with no full pages was not rejected");
        pmm.state = (void *)(uintptr_t)1;
        status = km_pmm_init(&pmm, &no_pages, arena, sizeof(arena));
        TEST_CHECK(status == KM_ERR_INVALID, "init with no usable pages was not rejected");
        TEST_CHECK(pmm.state == NULL, "failed init did not clear state");
    }

    {
        const struct km_mem_range one_page[] = { { A, A + P } };
        const struct km_pmm_reserved outside[] = { { A + P, A + 2U * P, "outside" } };
        const struct km_pmm_config bad_reserved = {
            .usable = one_page,
            .usable_count = 1,
            .reserved = outside,
            .reserved_count = 1,
            .reserved_capacity = 1,
        };

        status = km_pmm_metadata_size(&bad_reserved, &required);
        TEST_CHECK(status == KM_ERR_RANGE, "reserved outside managed was not rejected");
    }

    {
        const struct km_mem_range two_pages[] = { { A, A + 2U * P } };
        const struct km_pmm_reserved empty_reserved[] = { { A, A, "empty" } };
        const struct km_pmm_config empty_config = {
            .usable = two_pages,
            .usable_count = 1,
            .reserved = empty_reserved,
            .reserved_count = 1,
            .reserved_capacity = 1,
        };

        status = km_pmm_metadata_size(&empty_config, &required);
        TEST_CHECK(status == KM_ERR_INVALID, "empty initial reserved range was not rejected");
    }
    return true;
}

static bool test_pmm_basic_alloc_free(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const uint64_t end = A + 5U * P;
    const struct km_mem_range usable[] = { { A, end } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa1 = 0;
    uint64_t pa2 = 0;
    uint64_t pa5 = 0;
    uint64_t sentinel = 0xDEADBEEFULL;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 5, 5, 0, 0), "initial stats are wrong");

    status = km_pmm_alloc_pages(&pmm, 1, &pa1);
    TEST_CHECK(status == KM_OK, "alloc 1 failed");
    TEST_CHECK((pa1 & (P - 1U)) == 0, "alloc 1 is not page aligned");
    TEST_CHECK(block_within(pa1, 1, A, end), "alloc 1 is outside usable range");
    TEST_CHECK(stats_equal(&pmm, 5, 4, 1, 0), "stats after alloc 1 are wrong");

    status = km_pmm_alloc_pages(&pmm, 2, &pa2);
    TEST_CHECK(status == KM_OK, "alloc 2 failed");
    TEST_CHECK(block_within(pa2, 2, A, end), "alloc 2 is outside usable range");
    TEST_CHECK(!blocks_overlap(pa1, 1, pa2, 2), "allocations overlap");
    TEST_CHECK(stats_equal(&pmm, 5, 2, 3, 0), "stats after alloc 2 are wrong");

    status = km_pmm_free_pages(&pmm, pa1, 1);
    TEST_CHECK(status == KM_OK, "free 1 failed");
    TEST_CHECK(stats_equal(&pmm, 5, 3, 2, 0), "stats after free 1 are wrong");
    status = km_pmm_free_pages(&pmm, pa2, 2);
    TEST_CHECK(status == KM_OK, "free 2 failed");
    TEST_CHECK(stats_equal(&pmm, 5, 5, 0, 0), "stats after freeing all are wrong");

    status = km_pmm_alloc_pages(&pmm, 5, &pa5);
    TEST_CHECK(status == KM_OK, "alloc 5 failed");
    TEST_CHECK(block_within(pa5, 5, A, end), "alloc 5 is outside usable range");
    TEST_CHECK(stats_equal(&pmm, 5, 0, 5, 0), "stats after alloc 5 are wrong");

    status = km_pmm_alloc_pages(&pmm, 1, &sentinel);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc beyond capacity should be NOMEM");
    TEST_CHECK(sentinel == 0xDEADBEEFULL, "failed alloc modified out_pa");
    TEST_CHECK(stats_equal(&pmm, 5, 0, 5, 0), "failed alloc changed stats");

    status = km_pmm_free_pages(&pmm, pa5, 5);
    TEST_CHECK(status == KM_OK, "free 5 failed");
    TEST_CHECK(stats_equal(&pmm, 5, 5, 0, 0), "stats after free 5 are wrong");

    status = km_pmm_alloc_pages(&pmm, 0, &pa1);
    TEST_CHECK(status == KM_ERR_INVALID, "zero-page alloc was not rejected");
    status = km_pmm_alloc_pages(&pmm, 6, &pa1);
    TEST_CHECK(status == KM_ERR_NOMEM, "oversized alloc should be NOMEM");
    status = km_pmm_alloc_pages(&pmm, 1, NULL);
    TEST_CHECK(status == KM_ERR_INVALID, "null out_pa was not rejected");
    status = km_pmm_alloc_pages(&pmm, (size_t)~(size_t)0, &pa1);
    TEST_CHECK(status == KM_ERR_INVALID, "overflowing alloc page count was not rejected");
    return true;
}

static bool test_pmm_raw_map(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range raw[] = {
        { A + 20U * P, A + 22U * P },
        { A + 1U, A + 2U * P + 100U },
        { A + 2U * P, A + 3U * P },
        { A + 2U * P + 100U, A + 5U * P - 100U },
        { A + 4U * P, A + 5U * P },
        { A, A + 1U },
        { A + 10U * P + 1U, A + 11U * P - 1U },
    };
    const struct km_pmm_config config = {
        .usable = raw,
        .usable_count = KM_ARRAY_SIZE(raw),
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa = 0;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 6, 6, 0, 0), "normalized stats are wrong");
    TEST_CHECK(stats_extra(&pmm, 2, 0), "normalized range count is wrong");

    status = km_pmm_alloc_pages(&pmm, 6, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "allocation across a hole must fail");
    status = km_pmm_alloc_pages(&pmm, 4, &pa);
    TEST_CHECK(status == KM_OK, "alloc 4 from merged range failed");
    TEST_CHECK(block_within(pa, 4, A + P, A + 5U * P), "alloc 4 is outside merged range");
    status = km_pmm_free_pages(&pmm, pa, 4);
    TEST_CHECK(status == KM_OK, "free 4 failed");

    status = km_pmm_free_pages(&pmm, A + 4U * P, 17);
    TEST_CHECK(status == KM_ERR_RANGE, "free across a hole was not rejected");
    return true;
}

static bool test_pmm_reserved_exclusion(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const uint64_t end = A + 4U * P;
    const struct km_mem_range usable[] = { { A, end } };
    const struct km_pmm_reserved reserved[] = { { A + 2U * P, A + 3U * P, "reserved-page" } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = reserved,
        .reserved_count = 1,
        .reserved_capacity = 4,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa = 0;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 4, 3, 0, 1), "initial stats are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 1), "initial range/entry stats are wrong");

    status = km_pmm_alloc_pages(&pmm, 2, &pa);
    TEST_CHECK(status == KM_OK, "alloc 2 failed");
    TEST_CHECK(pa == A, "only 2-page free run should start at A");
    TEST_CHECK(stats_equal(&pmm, 4, 1, 2, 1), "stats after alloc 2 are wrong");

    status = km_pmm_free_pages(&pmm, A + 2U * P, 1);
    TEST_CHECK(status == KM_ERR_RESERVED, "free of reserved page was not rejected");
    TEST_CHECK(stats_equal(&pmm, 4, 1, 2, 1), "failed reserved free changed stats");

    status = km_pmm_free_pages(&pmm, pa, 2);
    TEST_CHECK(status == KM_OK, "free 2 failed");
    status = km_pmm_alloc_pages(&pmm, 1, &pa);
    TEST_CHECK(status == KM_OK, "alloc 1 failed");
    TEST_CHECK(pa != A + 2U * P, "reserved page was allocated");
    TEST_CHECK(block_within(pa, 1, A, end), "alloc 1 is outside usable range");
    status = km_pmm_free_pages(&pmm, pa, 1);
    TEST_CHECK(status == KM_OK, "free 1 failed");
    status = km_pmm_alloc_pages(&pmm, 3, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc 3 should fail with split free pages");
    return true;
}

static bool test_pmm_initial_reserved_overlap(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range usable[] = { { A, A + 4U * P } };
    const struct km_pmm_reserved reserved[] = {
        { A + P, A + 2U * P, "r1" },
        { A + P, A + 3U * P, "r2" },
    };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = reserved,
        .reserved_count = KM_ARRAY_SIZE(reserved),
        .reserved_capacity = 2,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa = 0;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 4, 2, 0, 2), "overlapping initial reserves were double-counted");
    TEST_CHECK(stats_extra(&pmm, 1, 2), "initial reserved entry stats are wrong");

    status = km_pmm_alloc_pages(&pmm, 2, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc 2 should fail with split free pages");
    status = km_pmm_alloc_pages(&pmm, 1, &pa);
    TEST_CHECK(status == KM_OK, "alloc 1 failed");
    TEST_CHECK(pa != A + P && pa != A + 2U * P, "initially reserved page was allocated");
    status = km_pmm_free_pages(&pmm, pa, 1);
    TEST_CHECK(status == KM_OK, "free 1 failed");
    return true;
}

static bool test_pmm_free_errors(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const uint64_t end = A + 4U * P;
    const struct km_mem_range usable[] = { { A, end } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa[4];
    uint64_t window;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    for (size_t i = 0; i < KM_ARRAY_SIZE(pa); i++) {
        status = km_pmm_alloc_pages(&pmm, 1, &pa[i]);
        TEST_CHECK(status == KM_OK, "alloc all failed");
        TEST_CHECK(block_within(pa[i], 1, A, end), "allocated page is outside range");
        for (size_t j = 0; j < i; j++)
            TEST_CHECK(pa[i] != pa[j], "duplicate allocation");
    }
    TEST_CHECK(stats_equal(&pmm, 4, 0, 4, 0), "stats after allocating all are wrong");

    status = km_pmm_free_pages(&pmm, pa[0], 1);
    TEST_CHECK(status == KM_OK, "first free failed");
    TEST_CHECK(stats_equal(&pmm, 4, 1, 3, 0), "stats after first free are wrong");

    window = (pa[0] <= A + 2U * P) ? pa[0] : pa[0] - P;
    status = km_pmm_free_pages(&pmm, window, 2);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "mixed allocated/free range was not rejected");
    TEST_CHECK(stats_equal(&pmm, 4, 1, 3, 0), "mixed-range free changed stats");

    for (size_t i = 1; i < KM_ARRAY_SIZE(pa); i++) {
        status = km_pmm_free_pages(&pmm, pa[i], 1);
        TEST_CHECK(status == KM_OK, "cleanup free failed");
    }
    TEST_CHECK(stats_equal(&pmm, 4, 4, 0, 0), "stats after cleanup are wrong");

    status = km_pmm_free_pages(&pmm, pa[0], 1);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED, "double free was not rejected");
    status = km_pmm_free_pages(&pmm, A + 1U, 1);
    TEST_CHECK(status == KM_ERR_ALIGN, "unaligned free was not rejected");
    status = km_pmm_free_pages(&pmm, end, 1);
    TEST_CHECK(status == KM_ERR_RANGE, "out-of-range free was not rejected");
    status = km_pmm_free_pages(&pmm, A, 0);
    TEST_CHECK(status == KM_ERR_INVALID, "zero-page free was not rejected");
    status = km_pmm_free_pages(&pmm, A, (size_t)~(size_t)0);
    TEST_CHECK(status == KM_ERR_INVALID, "overflowing free range was not rejected");
    return true;
}

static bool test_pmm_reserve_overlap(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range usable[] = { { A, A + 4U * P } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 4,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa = 0;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 4, 4, 0, 0), "initial stats are wrong");

    status = km_pmm_reserve(&pmm, A, A, "empty");
    TEST_CHECK(status == KM_ERR_INVALID, "empty reserve was not rejected");

    status = km_pmm_reserve(&pmm, A + P + 1U, A + 2U * P - 1U, "r1");
    TEST_CHECK(status == KM_OK, "unaligned reserve failed");
    TEST_CHECK(stats_equal(&pmm, 4, 3, 0, 1), "stats after r1 are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 1), "entry stats after r1 are wrong");

    status = km_pmm_reserve(&pmm, A, A + 2U * P, "r2");
    TEST_CHECK(status == KM_OK, "overlapping reserve failed");
    TEST_CHECK(stats_equal(&pmm, 4, 2, 0, 2), "stats after r2 are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 2), "entry stats after r2 are wrong");

    status = km_pmm_reserve(&pmm, A + P, A + 2U * P, "r3");
    TEST_CHECK(status == KM_OK, "fully-overlapping reserve failed");
    TEST_CHECK(stats_equal(&pmm, 4, 2, 0, 2), "stats after r3 are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 3), "entry stats after r3 are wrong");

    status = km_pmm_reserve(&pmm, A + 2U * P, A + 4U * P, "r4");
    TEST_CHECK(status == KM_OK, "partial-overlap reserve failed");
    TEST_CHECK(stats_equal(&pmm, 4, 0, 0, 4), "stats after r4 are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 4), "entry stats after r4 are wrong");

    status = km_pmm_alloc_pages(&pmm, 1, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "alloc from fully reserved map should fail");

    status = km_pmm_free_pages(&pmm, A + P, 1);
    TEST_CHECK(status == KM_ERR_RESERVED, "free of reserved page was not rejected");

    status = km_pmm_reserve(&pmm, A, A + P, "r5");
    TEST_CHECK(status == KM_ERR_CAPACITY, "reserved table capacity was not enforced");
    TEST_CHECK(stats_equal(&pmm, 4, 0, 0, 4), "failed reserve changed stats");
    TEST_CHECK(stats_extra(&pmm, 1, 4), "failed reserve changed entry count");
    return true;
}

static bool test_pmm_reserve_busy(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range usable[] = { { A, A + 2U * P } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 2,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa = 0;
    uint64_t other;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    status = km_pmm_alloc_pages(&pmm, 1, &pa);
    TEST_CHECK(status == KM_OK, "alloc 1 failed");
    TEST_CHECK(pa == A || pa == A + P, "alloc returned an address outside two-page map");
    other = (pa == A) ? (A + P) : A;

    status = km_pmm_reserve(&pmm, pa, pa + P, "busy");
    TEST_CHECK(status == KM_ERR_BUSY, "reserving an allocated page was not rejected");
    TEST_CHECK(stats_equal(&pmm, 2, 1, 1, 0), "failed reserve changed stats");
    TEST_CHECK(stats_extra(&pmm, 1, 0), "failed reserve consumed an entry");

    status = km_pmm_reserve(&pmm, other, other + P, "free");
    TEST_CHECK(status == KM_OK, "reserving the free page failed");
    TEST_CHECK(stats_equal(&pmm, 2, 0, 1, 1), "stats after reserve are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 1), "entry stats after reserve are wrong");
    return true;
}

static bool test_pmm_reserve_errors(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range raw[] = {
        { A, A + 2U * P },
        { A + 3U * P, A + 5U * P },
    };
    const struct km_pmm_config config = {
        .usable = raw,
        .usable_count = KM_ARRAY_SIZE(raw),
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 4, 4, 0, 0), "initial stats are wrong");
    TEST_CHECK(stats_extra(&pmm, 2, 0), "initial range count is wrong");

    status = km_pmm_reserve(&pmm, A + P, A + 4U * P, "across-hole");
    TEST_CHECK(status == KM_ERR_RANGE, "reserve across a hole was not rejected");
    status = km_pmm_reserve(&pmm, A + 5U * P, A + 6U * P, "outside");
    TEST_CHECK(status == KM_ERR_RANGE, "reserve outside managed was not rejected");
    status = km_pmm_reserve(&pmm, A, A, "empty");
    TEST_CHECK(status == KM_ERR_INVALID, "empty reserve was not rejected");
    status = km_pmm_reserve(&pmm, A + P, A, "reversed");
    TEST_CHECK(status == KM_ERR_INVALID, "reversed reserve was not rejected");
    status = km_pmm_reserve(&pmm, A, A + P, "capacity");
    TEST_CHECK(status == KM_ERR_CAPACITY, "zero-capacity reserve was not rejected");
    TEST_CHECK(stats_equal(&pmm, 4, 4, 0, 0), "failed reserve changed stats");
    return true;
}

static bool test_pmm_zero_address(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range usable[] = { { 0, P } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm = { 0 };
    uint64_t pa = 123;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    TEST_CHECK(stats_equal(&pmm, 1, 1, 0, 0), "initial stats are wrong");
    status = km_pmm_alloc_pages(&pmm, 1, &pa);
    TEST_CHECK(status == KM_OK, "alloc at PA 0 should succeed");
    TEST_CHECK(pa == 0, "expected PA 0");
    TEST_CHECK(stats_equal(&pmm, 1, 0, 1, 0), "stats after alloc at PA 0 are wrong");
    status = km_pmm_free_pages(&pmm, 0, 1);
    TEST_CHECK(status == KM_OK, "free at PA 0 failed");
    return true;
}

static bool test_pmm_multiple_instances(void)
{
    static uint8_t arena1[4096] KM_ALIGNED(16);
    static uint8_t arena2[4096] KM_ALIGNED(16);
    const uint64_t A = TEST_A;
    const uint64_t B = TEST_B;
    const uint64_t P = KM_PAGE_SIZE;
    const struct km_mem_range usable1[] = { { A, A + 2U * P } };
    const struct km_mem_range usable2[] = { { B, B + 3U * P } };
    const struct km_pmm_config config1 = {
        .usable = usable1,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    const struct km_pmm_config config2 = {
        .usable = usable2,
        .usable_count = 1,
        .reserved = NULL,
        .reserved_count = 0,
        .reserved_capacity = 0,
    };
    struct km_pmm pmm1 = { 0 };
    struct km_pmm pmm2 = { 0 };
    uint64_t pa = 0;
    km_status_t status;

    status = init_auto(&pmm1, &config1, arena1, sizeof(arena1));
    TEST_CHECK(status == KM_OK, "init 1 failed");
    status = init_auto(&pmm2, &config2, arena2, sizeof(arena2));
    TEST_CHECK(status == KM_OK, "init 2 failed");
    TEST_CHECK(stats_equal(&pmm1, 2, 2, 0, 0), "initial stats 1 are wrong");
    TEST_CHECK(stats_equal(&pmm2, 3, 3, 0, 0), "initial stats 2 are wrong");

    status = km_pmm_alloc_pages(&pmm1, 2, &pa);
    TEST_CHECK(status == KM_OK, "alloc 2 from instance 1 failed");
    TEST_CHECK(block_within(pa, 2, A, A + 2U * P), "instance 1 alloc outside its map");
    TEST_CHECK(stats_equal(&pmm1, 2, 0, 2, 0), "stats 1 after alloc are wrong");
    TEST_CHECK(stats_equal(&pmm2, 3, 3, 0, 0), "instance 2 stats were affected");

    status = km_pmm_alloc_pages(&pmm2, 1, &pa);
    TEST_CHECK(status == KM_OK, "alloc 1 from instance 2 failed");
    TEST_CHECK(block_within(pa, 1, B, B + 3U * P), "instance 2 alloc outside its map");
    TEST_CHECK(stats_equal(&pmm2, 3, 2, 1, 0), "stats 2 after alloc are wrong");

    status = km_pmm_alloc_pages(&pmm1, 1, &pa);
    TEST_CHECK(status == KM_ERR_NOMEM, "instance 1 should be exhausted");
    return true;
}

static bool test_pmm_stress(void)
{
    static uint8_t arena[4096] KM_ALIGNED(16);
    enum { N_PAGES = 24, MAX_BLOCKS = 32 };
    const uint64_t A = TEST_A;
    const uint64_t P = KM_PAGE_SIZE;
    const uint64_t end = A + N_PAGES * P;
    const struct km_mem_range usable[] = { { A, end } };
    const struct km_pmm_reserved reserved[] = { { A + 7U * P, A + 9U * P, "stress-reserved" } };
    const struct km_pmm_config config = {
        .usable = usable,
        .usable_count = 1,
        .reserved = reserved,
        .reserved_count = 1,
        .reserved_capacity = 2,
    };
    struct km_pmm pmm = { 0 };
    struct test_block {
        uint64_t pa;
        size_t pages;
    } blocks[MAX_BLOCKS];
    uint8_t shadow[N_PAGES];
    size_t nblocks = 0;
    uint32_t rng = 0xC0FFEEU;
    km_status_t status;

    status = init_auto(&pmm, &config, arena, sizeof(arena));
    TEST_CHECK(status == KM_OK, "init failed");
    memset(shadow, 0, sizeof(shadow));
    shadow[7] = 1;
    shadow[8] = 1;
    TEST_CHECK(stats_equal(&pmm, N_PAGES, N_PAGES - 2, 0, 2), "initial stats are wrong");

    for (unsigned iteration = 0; iteration < 1000U; iteration++) {
        uint32_t r = next_rand(&rng);
        bool do_alloc = (r % 100U) < 60U || nblocks == 0;

        if (do_alloc && nblocks < MAX_BLOCKS) {
            size_t pages = (size_t)(next_rand(&rng) % 4U) + 1U;
            uint64_t pa = 0;

            status = km_pmm_alloc_pages(&pmm, pages, &pa);
            if (status == KM_OK) {
                size_t index;

                TEST_CHECK((pa & (P - 1U)) == 0, "stress alloc is not page aligned");
                TEST_CHECK(block_within(pa, pages, A, end), "stress alloc is outside range");
                index = (size_t)((pa - A) / P);
                TEST_CHECK(index + pages <= (size_t)N_PAGES, "stress alloc exceeds page array");
                for (size_t j = 0; j < pages; j++) {
                    TEST_CHECK(shadow[index + j] == 0, "stress alloc overlaps");
                    shadow[index + j] = 2;
                }
                blocks[nblocks].pa = pa;
                blocks[nblocks].pages = pages;
                nblocks++;
            } else {
                TEST_CHECK(status == KM_ERR_NOMEM, "stress alloc returned unexpected error");
            }
        } else if (nblocks > 0) {
            size_t index = (size_t)(next_rand(&rng) % nblocks);
            uint64_t pa = blocks[index].pa;
            size_t pages = blocks[index].pages;
            size_t page_index = (size_t)((pa - A) / P);

            status = km_pmm_free_pages(&pmm, pa, pages);
            TEST_CHECK(status == KM_OK, "stress free failed");
            for (size_t j = 0; j < pages; j++)
                shadow[page_index + j] = 0;
            blocks[index] = blocks[nblocks - 1];
            nblocks--;
        }

        {
            uint64_t free_pages = 0;
            uint64_t allocated_pages = 0;
            uint64_t reserved_pages = 0;

            for (size_t i = 0; i < N_PAGES; i++) {
                if (shadow[i] == 0)
                    free_pages++;
                else if (shadow[i] == 1)
                    reserved_pages++;
                else
                    allocated_pages++;
            }
            TEST_CHECK(stats_equal(&pmm, N_PAGES, free_pages, allocated_pages, reserved_pages),
                       "stress stats mismatch");
        }
    }

    while (nblocks > 0) {
        uint64_t pa = blocks[nblocks - 1].pa;
        size_t pages = blocks[nblocks - 1].pages;

        status = km_pmm_free_pages(&pmm, pa, pages);
        TEST_CHECK(status == KM_OK, "stress cleanup free failed");
        nblocks--;
    }
    TEST_CHECK(stats_equal(&pmm, N_PAGES, N_PAGES - 2, 0, 2), "stress final stats are wrong");
    TEST_CHECK(stats_extra(&pmm, 1, 1), "stress final entry stats are wrong");
    return true;
}

static bool test_pmm_boot_map(void)
{
    struct km_mem_range usable[BOOT_MAX_RANGES];
    struct km_pmm_reserved reserved[BOOT_MAX_RESERVED];
    struct km_pmm_config config;
    struct km_pmm pmm = { 0 };
    struct km_pmm_stats stats;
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

    status = km_pmm_metadata_size(&config, &required);
    TEST_CHECK(status == KM_OK, "boot map metadata_size failed");
    TEST_CHECK(required <= sizeof(g_boot_arena), "boot map metadata exceeds g_boot_arena");
    status = km_pmm_init(&pmm, &config, g_boot_arena, sizeof(g_boot_arena));
    TEST_CHECK(status == KM_OK, "boot map init failed");
    status = km_pmm_get_stats(&pmm, &stats);
    TEST_CHECK(status == KM_OK, "boot map get_stats failed");
    TEST_CHECK(stats.managed_pages > 0, "boot map managed_pages is zero");
    TEST_CHECK(stats.free_pages > 0, "boot map free_pages is zero");
    TEST_CHECK(stats.reserved_pages > 0, "boot map reserved_pages is zero");
    TEST_CHECK(stats.managed_pages ==
                   stats.free_pages + stats.allocated_pages + stats.reserved_pages,
               "boot map stats invariant is broken");

    status = km_pmm_alloc_pages(&pmm, 1, &bootstrap_pa);
    TEST_CHECK(status == KM_OK, "boot map alloc 1 failed");
    status = km_pmm_free_pages(&pmm, bootstrap_pa, 1);
    TEST_CHECK(status == KM_OK, "boot map free 1 failed");

    status = km_pmm_free_pages(&pmm, reserved_pa, 1);
    TEST_CHECK(status == KM_ERR_RESERVED, "boot map reserved page was not protected");
    return true;
}

void pmm_tests_run(void)
{
    test_run("pmm.memmap-normalize", test_memmap_normalize);
    test_run("pmm.metadata-size", test_pmm_metadata_size);
    test_run("pmm.init-errors", test_pmm_init_errors);
    test_run("pmm.basic-alloc-free", test_pmm_basic_alloc_free);
    test_run("pmm.raw-map", test_pmm_raw_map);
    test_run("pmm.reserved-exclusion", test_pmm_reserved_exclusion);
    test_run("pmm.free-errors", test_pmm_free_errors);
    test_run("pmm.reserve-overlap", test_pmm_reserve_overlap);
    test_run("pmm.reserve-busy", test_pmm_reserve_busy);
    test_run("pmm.reserve-errors", test_pmm_reserve_errors);
    test_run("pmm.initial-reserved-overlap", test_pmm_initial_reserved_overlap);
    test_run("pmm.zero-address", test_pmm_zero_address);
    test_run("pmm.multiple-instances", test_pmm_multiple_instances);
    test_run("pmm.stress", test_pmm_stress);
    test_run("pmm.boot-map", test_pmm_boot_map);
}
