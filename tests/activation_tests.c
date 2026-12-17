/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "arch/x86_64/mmu.h"
#include "boot.h"
#include "km/backends/x86_64.h"
#include "km/host.h"
#include "km/mmu.h"
#include "km/page.h"
#include "km/pgtable.h"
#include "km/status.h"
#include "string.h"

/*
 * x86_64 真实激活测试。
 *
 * 用 km_pgtable 构造一个独立的 4-level 根：
 *   - 低 16 MiB 用 4 KiB 页恒等映射，覆盖内核镜像、BSS、栈、IDT、页表池；
 *   - 在 0x40000000 映射一个非恒等测试页；
 *   - 写 CR3 激活，验证 CR3、代码执行、恒等映射和测试页别名都正常。
 *
 * 这是阶段 6d 的第一个里程碑；本地 TLB 失效/BBM 的负向验证会在后续
 * 子步骤中继续，但复用的是同一套 km_mmu_ops。
 */

#define ACTIVATION_IDENTITY_BYTES (16ULL * 1024ULL * 1024ULL)
#define ACTIVATION_TEST_VA        0x0000000040000000ULL
#define ACTIVATION_TABLE_PAGES    32U

static uint8_t g_table_pool[ACTIVATION_TABLE_PAGES][KM_PAGE_SIZE]
    KM_ALIGNED(4096);
static uint8_t g_test_page[KM_PAGE_SIZE] KM_ALIGNED(4096);

struct activation_pool {
    bool used[ACTIVATION_TABLE_PAGES];
    size_t live;
    size_t bad_frees;
};

static km_status_t activation_alloc(void *ctx, size_t bytes, size_t align,
                                    uint64_t *out_pa)
{
    struct activation_pool *pool = (struct activation_pool *)ctx;

    if (bytes == 0U || bytes > KM_PAGE_SIZE || align == 0U ||
        align > KM_PAGE_SIZE || (align & (align - 1U)) != 0U)
        return KM_ERR_CAPACITY;

    for (size_t i = 0U; i < ACTIVATION_TABLE_PAGES; i++) {
        if (pool->used[i])
            continue;
        pool->used[i] = true;
        pool->live++;
        *out_pa = km_host_virt_to_phys(&g_table_pool[i][0]);
        return KM_OK;
    }
    return KM_ERR_NOMEM;
}

static void activation_free(void *ctx, uint64_t pa, size_t bytes)
{
    struct activation_pool *pool = (struct activation_pool *)ctx;

    if (bytes != KM_PAGE_SIZE || (pa & (KM_PAGE_SIZE - 1U)) != 0U) {
        pool->bad_frees++;
        return;
    }
    for (size_t i = 0U; i < ACTIVATION_TABLE_PAGES; i++) {
        if (km_host_virt_to_phys(&g_table_pool[i][0]) != pa)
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

static bool test_mmu_api(void)
{
    struct km_pgtable ept;
    uint64_t before;
    uint64_t root_pa;
    km_status_t status;

    /*
     * 用同一块可对齐的物理页伪造一个 EPT 根；这里只验证 x86 原生激活
     * 回调拒绝 EPT，不触碰页表内容或 CR3。
     */
    root_pa = km_host_virt_to_phys(g_test_page);

    TEST_CHECK(km_pgtable_init(&ept, &km_page_format_x86_64_ept, root_pa) == KM_OK,
               "mmu-api: EPT table init failed");
    TEST_CHECK(km_mmu_activate(NULL, &arch_x86_64_native_mmu) == KM_ERR_INVALID,
               "mmu-api: NULL table accepted");
    TEST_CHECK(km_mmu_activate(&ept, NULL) == KM_ERR_INVALID,
               "mmu-api: NULL mmu accepted");

    before = arch_read_cr3();
    status = km_mmu_activate(&ept, &arch_x86_64_native_mmu);
    TEST_CHECK(status == KM_ERR_UNIMPLEMENTED,
               "mmu-api: native x86 activation accepted EPT");
    TEST_CHECK(arch_read_cr3() == before,
               "mmu-api: failed activation modified CR3");
    return true;
}

static bool test_x86_activation(void)
{
    struct activation_pool pool;
    struct km_pgtable_page_ops setup_ops;
    struct km_pgtable table;
    struct km_pgtable_walk_result walk;
    const struct km_pte_attrs attrs = {
        .read = true,
        .write = true,
        .execute = true,
        .user = false,
        .global = false,
        .accessed = true,
        .dirty = true,
    };
    uint64_t original_cr3;
    uint64_t active_cr3;
    uint64_t test_pa;
    volatile uint64_t *alias;
    volatile uint64_t *identity_word;
    km_status_t status;

    TEST_CHECK(g_boot_info.kernel_end_phys <= ACTIVATION_IDENTITY_BYTES,
               "x86-activation: kernel image/BSS exceeds identity window");
    test_pa = km_host_virt_to_phys(g_test_page);
    TEST_CHECK(test_pa >= KM_PAGE_SIZE &&
                   test_pa + KM_PAGE_SIZE <= ACTIVATION_IDENTITY_BYTES,
               "x86-activation: test page is outside identity window");
    TEST_CHECK(km_host_virt_to_phys(g_table_pool) + sizeof(g_table_pool) <=
                   ACTIVATION_IDENTITY_BYTES,
               "x86-activation: table pool is outside identity window");

    memset(&pool, 0, sizeof(pool));
    memset(&setup_ops, 0, sizeof(setup_ops));
    setup_ops.ctx = &pool;
    setup_ops.alloc_table = activation_alloc;
    setup_ops.free_table = activation_free;
    setup_ops.flush_tlb = NULL; /* not active yet */

    status = km_pgtable_alloc_root(&table, &km_page_format_x86_64_4level,
                                   &setup_ops);
    TEST_CHECK(status == KM_OK, "x86-activation: root allocation failed");

    /*
     * 新根不是当前根，所以构造期间不需要也绝不能 flush 当前 CPU 的 TLB。
     * 恒等映射覆盖内核/BSS/栈/页表池；非恒等测试 VA 单独映射一页。
     */
    status = km_pgtable_map_range(&table, &setup_ops, 0U, 0U,
                                  ACTIVATION_IDENTITY_BYTES, &attrs);
    TEST_CHECK(status == KM_OK, "x86-activation: identity map failed");
    status = km_pgtable_map_page(&table, &setup_ops, ACTIVATION_TEST_VA,
                                 test_pa, &attrs);
    TEST_CHECK(status == KM_OK, "x86-activation: test page map failed");

    status = km_pgtable_walk(&table, ACTIVATION_TEST_VA, &walk);
    TEST_CHECK(status == KM_OK && walk.mapped && walk.pa == test_pa,
               "x86-activation: page-walk after map failed");

    *((volatile uint64_t *)(void *)g_test_page) = 0x1122334455667788ULL;
    original_cr3 = arch_read_cr3();
    TEST_CHECK(km_mmu_activate(&table, &arch_x86_64_native_mmu) == KM_OK,
               "x86-activation: CR3 activation failed");
    active_cr3 = arch_read_cr3();
    TEST_CHECK((active_cr3 & ~0xFFFULL) == table.root_pa,
               "x86-activation: CR3 does not contain the new root");
    TEST_CHECK(active_cr3 != original_cr3,
               "x86-activation: CR3 did not change");

    alias = (volatile uint64_t *)(uintptr_t)ACTIVATION_TEST_VA;
    identity_word = (volatile uint64_t *)(void *)g_test_page;
    TEST_CHECK(*alias == 0x1122334455667788ULL,
               "x86-activation: non-identity test mapping read failed");
    *alias = 0x8877665544332211ULL;
    TEST_CHECK(*identity_word == 0x8877665544332211ULL,
               "x86-activation: write through test mapping did not reach page");

    /* TLB 原语的 smoke：flush_all/range 之后仍需读到当前映射。 */
    km_mmu_flush_range(&arch_x86_64_native_mmu, ACTIVATION_TEST_VA, KM_PAGE_SIZE);
    km_mmu_barrier(&arch_x86_64_native_mmu);
    km_mmu_flush_all(&arch_x86_64_native_mmu);
    TEST_CHECK(*alias == 0x8877665544332211ULL,
               "x86-activation: mapping corrupted after TLB primitive calls");

    /*
     * 保留新根作为当前页表一直到测试结束/退出，证明后续 test runner 输出
     * 和 host exit 也运行在新根下。这里只读当前 CR3 供调试/断言。
     */
    TEST_CHECK((arch_read_cr3() & ~0xFFFULL) == table.root_pa,
               "x86-activation: CR3 changed unexpectedly after TLB flush");
    return true;
}

void activation_tests_run(void)
{
    test_run("activation.mmu-api", test_mmu_api);
    test_run("activation.x86_64-cr3", test_x86_activation);
}
