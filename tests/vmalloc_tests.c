/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "km/backends/x86_64.h"
#include "km/host.h"
#include "km/page.h"
#include "km/page_provider.h"
#include "km/pgtable.h"
#include "km/status.h"
#include "km/vmalloc.h"
#include "string.h"

/*
 * 阶段 6 的 vmalloc/VA 管理测试。
 *
 * 使用静态页表池和静态数据页 provider，验证：
 *   - 元数据大小、配置校验；
 *   - 连续 VA 区间、非连续物理页映射、guard 页；
 *   - 分配失败回滚（provider 失败、页表分配失败）；
 *   - free 校验、VA 复用和 TLB flush 顺序的计数。
 * 槽位/物理页均用小规模假内存，便于做泄漏和边界检查。
 */

#define VM_TABLE_POOL_PAGES 32U
#define VM_DATA_PAGES       32U
#define VM_PAGE_COUNT       64U
#define VM_VA_BASE          0xffff800000000000ULL
#define VM_VA_SIZE          (VM_PAGE_COUNT * KM_PAGE_SIZE)
#define VM_METADATA_BYTES   ((VM_PAGE_COUNT + 7U) / 8U)

static uint64_t g_root[512] KM_ALIGNED(4096);
static uint64_t g_tables[VM_TABLE_POOL_PAGES][512] KM_ALIGNED(4096);
static uint8_t g_data_pages[VM_DATA_PAGES][KM_PAGE_SIZE] KM_ALIGNED(4096);
static uint8_t g_metadata[VM_METADATA_BYTES];

/* 非按地址顺序取页，确保 vmalloc 映射的物理页不连续。 */
static const uint8_t g_provider_order[VM_DATA_PAGES] = {
    0, 7, 3, 11, 1, 9, 5, 13, 2, 6, 10, 14, 4, 8, 12, 15,
    16, 23, 19, 27, 17, 25, 21, 29, 18, 22, 26, 30, 20, 24, 28, 31,
};

struct vm_test_pool {
    bool used[VM_TABLE_POOL_PAGES];
    size_t live;
    size_t alloc_calls;
    size_t fail_at;
    size_t flush_calls;
    size_t bad_frees;
};

struct vm_test_provider {
    bool used[VM_DATA_PAGES];
    size_t alloc_calls;
    size_t allocs;
    size_t frees;
    size_t fail_at;
    size_t bad_frees;
};

struct vm_test_env {
    struct vm_test_pool pool;
    struct vm_test_provider provider;
    struct km_pgtable_page_ops table_ops;
    struct km_page_provider page_provider;
    struct km_pgtable table;
    struct km_vmalloc vm;
    struct km_vmalloc_config config;
};

static const struct km_pte_attrs g_vmalloc_attrs = {
    .read = true,
    .write = true,
    .execute = false,
    .user = false,
    .global = false,
    .accessed = true,
    .dirty = true,
};

static void pool_reset(struct vm_test_pool *pool)
{
    memset(pool, 0, sizeof(*pool));
}

static km_status_t pool_alloc(void *ctx, size_t bytes, size_t align, uint64_t *out_pa)
{
    struct vm_test_pool *pool = (struct vm_test_pool *)ctx;

    pool->alloc_calls++;
    if (pool->fail_at != 0U && pool->alloc_calls == pool->fail_at)
        return KM_ERR_NOMEM;
    if (bytes != KM_PAGE_SIZE || align == 0U || align > KM_PAGE_SIZE ||
        (align & (align - 1U)) != 0U)
        return KM_ERR_INVALID;
    for (size_t i = 0U; i < VM_TABLE_POOL_PAGES; i++) {
        if (pool->used[i])
            continue;
        pool->used[i] = true;
        pool->live++;
        *out_pa = km_host_virt_to_phys(g_tables[i]);
        return KM_OK;
    }
    return KM_ERR_NOMEM;
}

static void pool_free(void *ctx, uint64_t pa, size_t bytes)
{
    struct vm_test_pool *pool = (struct vm_test_pool *)ctx;

    if (bytes != KM_PAGE_SIZE) {
        pool->bad_frees++;
        return;
    }
    for (size_t i = 0U; i < VM_TABLE_POOL_PAGES; i++) {
        if (km_host_virt_to_phys(g_tables[i]) != pa)
            continue;
        if (!pool->used[i]) {
            pool->bad_frees++;
            return;
        }
        pool->used[i] = false;
        pool->live--;
        return;
    }
    pool->bad_frees++;
}

static void pool_flush(void *ctx, uint64_t va, uint64_t size)
{
    struct vm_test_pool *pool = (struct vm_test_pool *)ctx;

    (void)va;
    (void)size;
    pool->flush_calls++;
}

static void provider_reset(struct vm_test_provider *provider)
{
    memset(provider, 0, sizeof(*provider));
}

static km_status_t provider_alloc(void *ctx, size_t order, uint64_t *out_pa)
{
    struct vm_test_provider *provider = (struct vm_test_provider *)ctx;

    if (order != 0U)
        return KM_ERR_INVALID;
    provider->alloc_calls++;
    if (provider->fail_at != 0U && provider->alloc_calls == provider->fail_at)
        return KM_ERR_NOMEM;
    for (size_t i = 0U; i < VM_DATA_PAGES; i++) {
        uint8_t index = g_provider_order[i];

        if (provider->used[index])
            continue;
        provider->used[index] = true;
        provider->allocs++;
        *out_pa = km_host_virt_to_phys(g_data_pages[index]);
        return KM_OK;
    }
    return KM_ERR_NOMEM;
}

static void provider_free(void *ctx, uint64_t pa, size_t order)
{
    struct vm_test_provider *provider = (struct vm_test_provider *)ctx;

    if (order != 0U) {
        provider->bad_frees++;
        return;
    }
    for (size_t i = 0U; i < VM_DATA_PAGES; i++) {
        if (km_host_virt_to_phys(g_data_pages[i]) != pa)
            continue;
        if (!provider->used[i]) {
            provider->bad_frees++;
            return;
        }
        provider->used[i] = false;
        provider->frees++;
        return;
    }
    provider->bad_frees++;
}

static km_status_t env_prepare(struct vm_test_env *env)
{
    memset(g_root, 0, sizeof(g_root));
    memset(g_metadata, 0, sizeof(g_metadata));
    pool_reset(&env->pool);
    provider_reset(&env->provider);
    memset(&env->table_ops, 0, sizeof(env->table_ops));
    memset(&env->page_provider, 0, sizeof(env->page_provider));

    env->table_ops.ctx = &env->pool;
    env->table_ops.alloc_table = pool_alloc;
    env->table_ops.free_table = pool_free;
    env->table_ops.flush_tlb = pool_flush;

    env->page_provider.ctx = &env->provider;
    env->page_provider.max_order = 0U;
    env->page_provider.alloc_order = provider_alloc;
    env->page_provider.free_order = provider_free;

    if (km_pgtable_init(&env->table, &km_page_format_x86_64_4level,
                        km_host_virt_to_phys(g_root)) != KM_OK)
        return KM_ERR_INVALID;

    memset(&env->config, 0, sizeof(env->config));
    env->config.table = &env->table;
    env->config.page_ops = &env->table_ops;
    env->config.provider = &env->page_provider;
    env->config.attrs = &g_vmalloc_attrs;
    env->config.va_base = VM_VA_BASE;
    env->config.va_size = VM_VA_SIZE;
    env->config.guard_pages = 1U;
    env->config.metadata = g_metadata;
    env->config.metadata_size = sizeof(g_metadata);
    return KM_OK;
}

static bool metadata_clear(void)
{
    for (size_t i = 0U; i < sizeof(g_metadata); i++) {
        if (g_metadata[i] != 0U)
            return false;
    }
    return true;
}

static bool test_init_errors(void)
{
    struct vm_test_env env;
    struct km_vmalloc_config bad;
    size_t bytes = 0U;
    size_t expect_bytes = (VM_PAGE_COUNT + 7U) / 8U;

    TEST_CHECK(env_prepare(&env) == KM_OK, "vmalloc: env prepare failed");
    TEST_CHECK(km_vmalloc_metadata_size(&env.config, &bytes) == KM_OK &&
                   bytes == expect_bytes,
               "vmalloc: metadata size is wrong");
    TEST_CHECK(km_vmalloc_metadata_size(NULL, &bytes) == KM_ERR_INVALID,
               "vmalloc: NULL config accepted");
    TEST_CHECK(km_vmalloc_metadata_size(&env.config, NULL) == KM_ERR_INVALID,
               "vmalloc: NULL output accepted");

    TEST_CHECK(km_vmalloc_init(NULL, &env.config) == KM_ERR_INVALID,
               "vmalloc: NULL vm accepted");
    TEST_CHECK(km_vmalloc_init(&env.vm, NULL) == KM_ERR_INVALID,
               "vmalloc: NULL config accepted by init");

    bad = env.config;
    bad.table = NULL;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: NULL table accepted");
    bad = env.config;
    bad.page_ops = NULL;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: NULL page_ops accepted");
    bad = env.config;
    bad.provider = NULL;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: NULL provider accepted");
    bad = env.config;
    bad.attrs = NULL;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: NULL attrs accepted");
    bad = env.config;
    bad.va_base++;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: misaligned VA base accepted");
    bad = env.config;
    bad.va_size += 1U;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: misaligned VA size accepted");
    bad = env.config;
    bad.guard_pages = 0U;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: zero guard pages accepted");
    bad = env.config;
    bad.metadata = NULL;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: NULL metadata accepted");
    bad = env.config;
    bad.metadata_size = expect_bytes - 1U;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: undersized metadata accepted");

    /* flush 回调是 vmalloc 释放路径的必要条件。 */
    bad = env.config;
    env.table_ops.flush_tlb = NULL;
    TEST_CHECK(km_vmalloc_init(&env.vm, &bad) != KM_OK,
               "vmalloc: page_ops without flush accepted");
    env.table_ops.flush_tlb = pool_flush;

    TEST_CHECK(km_vmalloc_init(&env.vm, &env.config) == KM_OK,
               "vmalloc: valid init failed");
    return true;
}

static bool test_alloc_guard(void)
{
    struct vm_test_env env;
    struct km_vmalloc_stats stats;
    struct km_pgtable_walk_result walk;
    uint64_t va_first;
    uint64_t va_second;
    uint64_t expected_pa[3];
    uint64_t guard_va;
    km_status_t status;

    TEST_CHECK(env_prepare(&env) == KM_OK, "vmalloc: env prepare failed");
    TEST_CHECK(km_vmalloc_init(&env.vm, &env.config) == KM_OK,
               "vmalloc: init failed");

    status = km_vmalloc_alloc(&env.vm, 3U * KM_PAGE_SIZE, &va_first);
    TEST_CHECK(status == KM_OK && va_first == VM_VA_BASE,
               "vmalloc: first allocation VA is wrong");
    for (size_t i = 0U; i < 3U; i++) {
        expected_pa[i] = km_host_virt_to_phys(g_data_pages[g_provider_order[i]]);
    }
    TEST_CHECK(expected_pa[0] + KM_PAGE_SIZE != expected_pa[1] ||
                   expected_pa[1] + KM_PAGE_SIZE != expected_pa[2],
               "vmalloc: test provider did not give noncontiguous pages");
    for (size_t i = 0U; i < 3U; i++) {
        status = km_pgtable_walk(&env.table, va_first + i * KM_PAGE_SIZE, &walk);
        TEST_CHECK(status == KM_OK && walk.mapped && walk.level == 0U &&
                       walk.pa == expected_pa[i],
                   "vmalloc: data page walk is wrong");
    }
    guard_va = va_first + 3U * KM_PAGE_SIZE;
    status = km_pgtable_walk(&env.table, guard_va, &walk);
    TEST_CHECK(status == KM_OK && !walk.mapped, "vmalloc: guard page is mapped");
    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.allocations == 1U && stats.live_allocations == 1U &&
                   stats.mapped_pages == 3U && stats.reserved_va_pages == 4U,
               "vmalloc: first stats are wrong");

    status = km_vmalloc_alloc(&env.vm, 2U * KM_PAGE_SIZE, &va_second);
    TEST_CHECK(status == KM_OK && va_second == VM_VA_BASE + 4U * KM_PAGE_SIZE,
               "vmalloc: second allocation starts after guard is wrong");
    status = km_pgtable_walk(&env.table, va_second + 2U * KM_PAGE_SIZE, &walk);
    TEST_CHECK(status == KM_OK && !walk.mapped, "vmalloc: second guard mapped");

    /* 错误边界/大小不能破坏正在使用的分配。 */
    status = km_vmalloc_free(&env.vm, va_first + KM_PAGE_SIZE, KM_PAGE_SIZE);
    TEST_CHECK(status != KM_OK, "vmalloc: free accepted an interior VA");
    status = km_vmalloc_free(&env.vm, va_first, 2U * KM_PAGE_SIZE);
    TEST_CHECK(status != KM_OK, "vmalloc: free accepted a wrong size");
    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.live_allocations == 2U && stats.mapped_pages == 5U,
               "vmalloc: failed free corrupted stats");

    status = km_vmalloc_free(&env.vm, va_first, 3U * KM_PAGE_SIZE);
    TEST_CHECK(status == KM_OK, "vmalloc: first free failed");
    for (size_t i = 0U; i < 2U; i++) {
        status = km_pgtable_walk(&env.table, va_first + i * KM_PAGE_SIZE, &walk);
        TEST_CHECK(status == KM_OK && !walk.mapped,
                   "vmalloc: freed page still mapped");
    }
    status = km_pgtable_walk(&env.table, va_second, &walk);
    TEST_CHECK(status == KM_OK && walk.mapped, "vmalloc: second allocation lost");

    status = km_vmalloc_free(&env.vm, va_second, 2U * KM_PAGE_SIZE);
    TEST_CHECK(status == KM_OK, "vmalloc: second free failed");
    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.allocations == 2U && stats.frees == 2U &&
                   stats.live_allocations == 0U && stats.mapped_pages == 0U &&
                   stats.reserved_va_pages == 0U,
               "vmalloc: final stats are wrong");
    TEST_CHECK(env.provider.allocs == 5U && env.provider.frees == 5U &&
                   env.provider.bad_frees == 0U,
               "vmalloc: data page provider accounting is wrong");
    TEST_CHECK(env.pool.live == 0U && env.pool.bad_frees == 0U,
               "vmalloc: page table pages leaked");
    TEST_CHECK(env.pool.flush_calls >= 10U,
               "vmalloc: expected TLB flush calls were not made");
    TEST_CHECK(metadata_clear(), "vmalloc: metadata not clear after free");
    return true;
}

static bool test_rollback(void)
{
    struct vm_test_env env;
    struct km_vmalloc_stats stats;
    struct km_pgtable_walk_result walk;
    uint64_t va;
    km_status_t status;

    TEST_CHECK(env_prepare(&env) == KM_OK, "vmalloc: env prepare failed");
    TEST_CHECK(km_vmalloc_init(&env.vm, &env.config) == KM_OK,
               "vmalloc: init failed");

    /* provider 在第 3 次申请时失败，前两页和中间表必须回滚。 */
    env.provider.fail_at = 3U;
    status = km_vmalloc_alloc(&env.vm, 4U * KM_PAGE_SIZE, &va);
    TEST_CHECK(status == KM_ERR_NOMEM, "vmalloc: injected provider failure");
    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.failed_allocations == 1U && stats.live_allocations == 0U &&
                   stats.mapped_pages == 0U && stats.reserved_va_pages == 0U,
               "vmalloc: provider rollback stats are wrong");
    TEST_CHECK(env.provider.alloc_calls == 3U && env.provider.allocs == 2U &&
                   env.provider.frees == 2U,
               "vmalloc: provider rollback leaked pages");
    TEST_CHECK(env.pool.live == 0U && env.pool.bad_frees == 0U,
               "vmalloc: provider rollback leaked table pages");
    status = km_pgtable_walk(&env.table, VM_VA_BASE, &walk);
    TEST_CHECK(status == KM_OK && !walk.mapped,
               "vmalloc: provider rollback left a mapping");
    TEST_CHECK(metadata_clear(), "vmalloc: provider rollback left bitmap set");

    env.provider.fail_at = 0U;
    status = km_vmalloc_alloc(&env.vm, 4U * KM_PAGE_SIZE, &va);
    TEST_CHECK(status == KM_OK && va == VM_VA_BASE,
               "vmalloc: retry after provider rollback failed");
    TEST_CHECK(km_vmalloc_free(&env.vm, va, 4U * KM_PAGE_SIZE) == KM_OK,
               "vmalloc: free after provider rollback failed");

    /* 页表页申请失败：map_page 失败前 provider 已分配一页，必须一并回滚。 */
    TEST_CHECK(env.pool.live == 0U, "vmalloc: tables not empty before injection");
    env.pool.fail_at = env.pool.alloc_calls + 2U;
    status = km_vmalloc_alloc(&env.vm, 4U * KM_PAGE_SIZE, &va);
    TEST_CHECK(status == KM_ERR_NOMEM, "vmalloc: injected table failure");
    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.failed_allocations == 2U && stats.live_allocations == 0U,
               "vmalloc: table rollback stats are wrong");
    TEST_CHECK(env.provider.allocs == env.provider.frees &&
                   env.provider.bad_frees == 0U,
               "vmalloc: table rollback leaked data pages");
    TEST_CHECK(env.pool.live == 0U && env.pool.bad_frees == 0U,
               "vmalloc: table rollback leaked table pages");
    TEST_CHECK(metadata_clear(), "vmalloc: table rollback left bitmap set");

    env.pool.fail_at = 0U;
    status = km_vmalloc_alloc(&env.vm, 4U * KM_PAGE_SIZE, &va);
    TEST_CHECK(status == KM_OK && va == VM_VA_BASE,
               "vmalloc: retry after table rollback failed");
    TEST_CHECK(km_vmalloc_free(&env.vm, va, 4U * KM_PAGE_SIZE) == KM_OK,
               "vmalloc: free after table rollback failed");
    return true;
}

static bool test_reuse(void)
{
    struct vm_test_env env;
    struct km_vmalloc_stats stats;
    uint64_t vas[8];
    uint64_t reuse_va;
    km_status_t status;

    TEST_CHECK(env_prepare(&env) == KM_OK, "vmalloc: env prepare failed");
    TEST_CHECK(km_vmalloc_init(&env.vm, &env.config) == KM_OK,
               "vmalloc: init failed");

    for (size_t i = 0U; i < 6U; i++) {
        status = km_vmalloc_alloc(&env.vm, KM_PAGE_SIZE, &vas[i]);
        TEST_CHECK(status == KM_OK &&
                       vas[i] == VM_VA_BASE + (2U * i) * KM_PAGE_SIZE,
                   "vmalloc: sequential allocation placement is wrong");
    }
    TEST_CHECK(km_vmalloc_free(&env.vm, vas[1], KM_PAGE_SIZE) == KM_OK &&
                   km_vmalloc_free(&env.vm, vas[3], KM_PAGE_SIZE) == KM_OK &&
                   km_vmalloc_free(&env.vm, vas[5], KM_PAGE_SIZE) == KM_OK,
               "vmalloc: freeing alternate blocks failed");

    /* first-fit 应先用第一个被释放的 2 页槽（数据 + guard）。 */
    status = km_vmalloc_alloc(&env.vm, KM_PAGE_SIZE, &reuse_va);
    TEST_CHECK(status == KM_OK && reuse_va == vas[1],
               "vmalloc: first-fit did not reuse freed VA");
    vas[6] = reuse_va;
    status = km_vmalloc_alloc(&env.vm, KM_PAGE_SIZE, &reuse_va);
    TEST_CHECK(status == KM_OK && reuse_va == vas[3],
               "vmalloc: second reuse placement is wrong");
    vas[7] = reuse_va;

    for (size_t i = 0U; i < 8U; i++) {
        if (i == 1U || i == 3U || i == 5U)
            continue;
        TEST_CHECK(km_vmalloc_free(&env.vm, vas[i], KM_PAGE_SIZE) == KM_OK,
                   "vmalloc: final free failed");
    }

    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.live_allocations == 0U && stats.mapped_pages == 0U &&
                   stats.reserved_va_pages == 0U,
               "vmalloc: reuse test leaked VA");
    TEST_CHECK(env.provider.allocs == env.provider.frees &&
                   env.provider.bad_frees == 0U,
               "vmalloc: reuse test leaked data pages");
    TEST_CHECK(env.pool.live == 0U && env.pool.bad_frees == 0U,
               "vmalloc: reuse test leaked table pages");
    TEST_CHECK(metadata_clear(), "vmalloc: reuse test left metadata set");

    status = km_vmalloc_free(&env.vm, vas[1], KM_PAGE_SIZE);
    TEST_CHECK(status == KM_ERR_NOT_ALLOCATED,
               "vmalloc: duplicate free was not rejected as NOT_ALLOCATED");
    return true;
}

#define VM_STRESS_SLOTS 8U

struct vm_stress_slot {
    uint64_t va;
    uint64_t size;
    bool used;
};

static bool test_stress(void)
{
    struct vm_test_env env;
    struct vm_stress_slot slots[VM_STRESS_SLOTS];
    struct km_vmalloc_stats stats;
    uint32_t rng = 0x12345678U;
    size_t live = 0U;

    TEST_CHECK(env_prepare(&env) == KM_OK, "vmalloc: env prepare failed");
    TEST_CHECK(km_vmalloc_init(&env.vm, &env.config) == KM_OK,
               "vmalloc: init failed");
    memset(slots, 0, sizeof(slots));

    for (uint32_t iter = 0U; iter < 300U; iter++) {
        bool do_alloc;

        rng = rng * 1664525U + 1013904223U;
        if (live == 0U)
            do_alloc = true;
        else if (live == VM_STRESS_SLOTS)
            do_alloc = false;
        else
            do_alloc = (rng & 1U) != 0U;

        if (do_alloc) {
            uint64_t size = (1U + ((rng >> 8) & 1U)) * (uint64_t)KM_PAGE_SIZE;
            size_t start = (size_t)((rng >> 16) % VM_STRESS_SLOTS);
            size_t pick = VM_STRESS_SLOTS;
            uint64_t va;
            km_status_t status;

            for (size_t k = 0U; k < VM_STRESS_SLOTS; k++) {
                size_t i = (start + k) % VM_STRESS_SLOTS;

                if (!slots[i].used) {
                    pick = i;
                    break;
                }
            }
            if (pick == VM_STRESS_SLOTS)
                continue;
            status = km_vmalloc_alloc(&env.vm, size, &va);
            TEST_CHECK(status == KM_OK, "vmalloc: stress alloc failed");
            slots[pick].used = true;
            slots[pick].va = va;
            slots[pick].size = size;
            live++;
        } else {
            size_t start = (size_t)((rng >> 16) % VM_STRESS_SLOTS);
            size_t pick = VM_STRESS_SLOTS;
            km_status_t status;

            for (size_t k = 0U; k < VM_STRESS_SLOTS; k++) {
                size_t i = (start + k) % VM_STRESS_SLOTS;

                if (slots[i].used) {
                    pick = i;
                    break;
                }
            }
            TEST_CHECK(pick != VM_STRESS_SLOTS, "vmalloc: stress free had no slot");
            status = km_vmalloc_free(&env.vm, slots[pick].va, slots[pick].size);
            TEST_CHECK(status == KM_OK, "vmalloc: stress free failed");
            slots[pick].used = false;
            live--;
        }
    }

    for (size_t i = 0U; i < VM_STRESS_SLOTS; i++) {
        if (!slots[i].used)
            continue;
        TEST_CHECK(km_vmalloc_free(&env.vm, slots[i].va, slots[i].size) == KM_OK,
                   "vmalloc: stress final free failed");
    }
    km_vmalloc_get_stats(&env.vm, &stats);
    TEST_CHECK(stats.live_allocations == 0U && stats.mapped_pages == 0U &&
                   stats.reserved_va_pages == 0U,
               "vmalloc: stress leaked VA or mappings");
    TEST_CHECK(env.provider.allocs == env.provider.frees &&
                   env.provider.bad_frees == 0U,
               "vmalloc: stress leaked provider pages");
    TEST_CHECK(env.pool.live == 0U && env.pool.bad_frees == 0U,
               "vmalloc: stress leaked page table pages");
    TEST_CHECK(metadata_clear(), "vmalloc: stress left metadata set");
    return true;
}

void vmalloc_tests_run(void)
{
    test_run("vmalloc.init-errors", test_init_errors);
    test_run("vmalloc.alloc-guard", test_alloc_guard);
    test_run("vmalloc.rollback", test_rollback);
    test_run("vmalloc.reuse", test_reuse);
    test_run("vmalloc.stress", test_stress);
}
