/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "arch/x86_64/fault_probe.h"
#include "arch/x86_64/mmu.h"
#include "boot.h"
#include "km/backends/x86_64.h"
#include "km/host.h"
#include "km/mmu.h"
#include "km/page.h"
#include "km/page_provider.h"
#include "km/pgtable.h"
#include "km/status.h"
#include "km/vmalloc.h"
#include "string.h"
#include "trap.h"

/*
 * x86_64 真实激活与本地 TLB 测试。
 *
 * 用 km_pgtable 构造一个独立的 4-level 根：
 *   - 低 16 MiB 用 4 KiB 页恒等映射，覆盖内核镜像、BSS、栈、IDT、页表池；
 *   - 在 0x40000000 映射一个非恒等测试页；
 *   - 写 CR3 激活，验证 CR3、代码执行、恒等映射和测试页别名都正常。
 *
 * 随后继续在同一活动根下测试：
 *   - 真实 #PF 恢复探针；
 *   - unmap + x86 TLB flush 后旧映射必须不可访问；
 *   - km_pgtable_update_page 的 break-before-make 顺序与真实 TLB 失效。
 */

#define ACTIVATION_IDENTITY_BYTES (16ULL * 1024ULL * 1024ULL)
#define ACTIVATION_TEST_VA        0x0000000040000000ULL
#define ACTIVATION_UNMAPPED_VA    0x0000000050000000ULL
#define ACTIVATION_TABLE_PAGES    32U
#define PATTERN_A                 0x1122334455667788ULL
#define PATTERN_B                 0x8877665544332211ULL
#define ACTIVATION_VMALLOC_VA     0x0000000060000000ULL
#define ACTIVATION_VMALLOC_PAGES  32U
#define ACTIVATION_VMALLOC_META   ((ACTIVATION_VMALLOC_PAGES + 7U) / 8U)
#define PATTERN_VM_A              0x0f1e2d3c4b5a6978ULL
#define PATTERN_VM_B              0x8796a5b4c3d2e1f0ULL

static uint8_t g_table_pool[ACTIVATION_TABLE_PAGES][KM_PAGE_SIZE]
    KM_ALIGNED(4096);
static uint8_t g_test_page_a[KM_PAGE_SIZE] KM_ALIGNED(4096);
static uint8_t g_test_page_b[KM_PAGE_SIZE] KM_ALIGNED(4096);
static uint8_t g_vmalloc_pages[3][KM_PAGE_SIZE] KM_ALIGNED(4096);
static uint8_t g_vmalloc_metadata[ACTIVATION_VMALLOC_META];

struct activation_pool {
    bool used[ACTIVATION_TABLE_PAGES];
    size_t live;
    size_t bad_frees;
};

static struct activation_pool g_pool;
static struct km_pgtable g_root;
static struct km_pgtable_page_ops g_active_ops;
static bool g_root_ready;

static const struct km_pte_attrs activation_attrs = {
    .read = true,
    .write = true,
    .execute = true,
    .user = false,
    .global = false,
    .accessed = true,
    .dirty = true,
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

static void activation_flush_tlb(void *ctx, uint64_t va, uint64_t size)
{
    (void)ctx;
    km_mmu_flush_range(&arch_x86_64_native_mmu, va, size);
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
    root_pa = km_host_virt_to_phys(g_test_page_a);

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
    struct km_pgtable_page_ops setup_ops;
    struct km_pgtable_walk_result walk;
    uint64_t original_cr3;
    uint64_t active_cr3;
    uint64_t test_pa;
    volatile uint64_t *alias;
    volatile uint64_t *identity_word;
    km_status_t status;

    TEST_CHECK(g_boot_info.kernel_end_phys <= ACTIVATION_IDENTITY_BYTES,
               "x86-activation: kernel image/BSS exceeds identity window");
    test_pa = km_host_virt_to_phys(g_test_page_a);
    TEST_CHECK(test_pa >= KM_PAGE_SIZE &&
                   test_pa + KM_PAGE_SIZE <= ACTIVATION_IDENTITY_BYTES,
               "x86-activation: test page is outside identity window");
    TEST_CHECK(km_host_virt_to_phys(g_table_pool) + sizeof(g_table_pool) <=
                   ACTIVATION_IDENTITY_BYTES,
               "x86-activation: table pool is outside identity window");

    memset(&g_pool, 0, sizeof(g_pool));
    memset(&setup_ops, 0, sizeof(setup_ops));
    setup_ops.ctx = &g_pool;
    setup_ops.alloc_table = activation_alloc;
    setup_ops.free_table = activation_free;
    setup_ops.flush_tlb = NULL; /* not active yet */

    status = km_pgtable_alloc_root(&g_root, &km_page_format_x86_64_4level,
                                   &setup_ops);
    TEST_CHECK(status == KM_OK, "x86-activation: root allocation failed");

    /*
     * 新根不是当前根，所以构造期间不需要也绝不能 flush 当前 CPU 的 TLB。
     * 恒等映射覆盖内核/BSS/栈/页表池；非恒等测试 VA 单独映射一页。
     */
    status = km_pgtable_map_range(&g_root, &setup_ops, 0U, 0U,
                                  ACTIVATION_IDENTITY_BYTES, &activation_attrs);
    TEST_CHECK(status == KM_OK, "x86-activation: identity map failed");
    status = km_pgtable_map_page(&g_root, &setup_ops, ACTIVATION_TEST_VA,
                                 test_pa, &activation_attrs);
    TEST_CHECK(status == KM_OK, "x86-activation: test page map failed");

    status = km_pgtable_walk(&g_root, ACTIVATION_TEST_VA, &walk);
    TEST_CHECK(status == KM_OK && walk.mapped && walk.pa == test_pa,
               "x86-activation: page-walk after map failed");

    *((volatile uint64_t *)(void *)g_test_page_a) = PATTERN_A;
    original_cr3 = arch_read_cr3();
    TEST_CHECK(km_mmu_activate(&g_root, &arch_x86_64_native_mmu) == KM_OK,
               "x86-activation: CR3 activation failed");
    active_cr3 = arch_read_cr3();
    TEST_CHECK((active_cr3 & ~0xFFFULL) == g_root.root_pa,
               "x86-activation: CR3 does not contain the new root");
    TEST_CHECK(active_cr3 != original_cr3,
               "x86-activation: CR3 did not change");

    alias = (volatile uint64_t *)(uintptr_t)ACTIVATION_TEST_VA;
    identity_word = (volatile uint64_t *)(void *)g_test_page_a;
    TEST_CHECK(*alias == PATTERN_A,
               "x86-activation: non-identity test mapping read failed");
    *alias = PATTERN_B;
    TEST_CHECK(*identity_word == PATTERN_B,
               "x86-activation: write through test mapping did not reach page");

    /* TLB 原语的 smoke：flush_all/range 之后仍需读到当前映射。 */
    km_mmu_flush_range(&arch_x86_64_native_mmu, ACTIVATION_TEST_VA, KM_PAGE_SIZE);
    km_mmu_barrier(&arch_x86_64_native_mmu);
    km_mmu_flush_all(&arch_x86_64_native_mmu);
    TEST_CHECK(*alias == PATTERN_B,
               "x86-activation: mapping corrupted after TLB primitive calls");

    /* 后续测试会做 unmap/update，因此需要带真实 flush 的 ops。 */
    g_active_ops = setup_ops;
    g_active_ops.flush_tlb = activation_flush_tlb;

    /*
     * 保留新根作为当前页表一直到测试结束/退出，证明后续 test runner 输出
     * 和 host exit 也运行在新根下。
     */
    TEST_CHECK((arch_read_cr3() & ~0xFFFULL) == g_root.root_pa,
               "x86-activation: CR3 changed unexpectedly after TLB flush");
    g_root_ready = true;
    return true;
}

/*
 * 缺页探针：返回 true 表示访问触发并被 trap 恢复到 resume 标签。
 * 测试只使用只读探针；*out 必须有效。
 */
static bool probe_read(const volatile uint64_t *addr, uint64_t *out)
{
    bool faulted;

    trap_arm_page_fault((uint64_t)(uintptr_t)&arch_fault_probe_read64_resume);
    faulted = arch_fault_probe_read64(addr, out);
    trap_disarm_page_fault();
    return faulted;
}

struct bbm_probe {
    struct km_pgtable *table;
    uint64_t va;
    uint64_t expected_pa;
    unsigned flushes;
    bool break_seen;
    bool make_seen;
    bool error;
};

static km_status_t bbm_alloc(void *ctx, size_t bytes, size_t align,
                             uint64_t *out_pa)
{
    (void)ctx;
    return activation_alloc(&g_pool, bytes, align, out_pa);
}

static void bbm_free(void *ctx, uint64_t pa, size_t bytes)
{
    (void)ctx;
    activation_free(&g_pool, pa, bytes);
}

static void bbm_flush(void *ctx, uint64_t va, uint64_t size)
{
    struct bbm_probe *probe = (struct bbm_probe *)ctx;
    struct km_pgtable_walk_result walk;
    km_status_t status;

    status = km_pgtable_walk(probe->table, probe->va, &walk);
    if (status != KM_OK) {
        probe->error = true;
    } else if (probe->flushes == 0U) {
        /* break 刷新：旧叶项必须已经清除。 */
        if (walk.mapped)
            probe->error = true;
        else
            probe->break_seen = true;
    } else if (probe->flushes == 1U) {
        /* make 刷新：新叶项必须已经安装。 */
        if (!walk.mapped || walk.pa != probe->expected_pa)
            probe->error = true;
        else
            probe->make_seen = true;
    } else {
        probe->error = true;
    }
    probe->flushes++;
    km_mmu_flush_range(&arch_x86_64_native_mmu, va, size);
}

static bool test_x86_tlb(void)
{
    struct km_pgtable_walk_result walk;
    struct km_pgtable_page_ops bbm_ops;
    struct bbm_probe bbm;
    volatile uint64_t *alias;
    uint64_t value;
    uint64_t pa_a;
    uint64_t pa_b;
    km_status_t status;

    TEST_CHECK(g_root_ready, "x86-tlb: activation test did not activate root");
    alias = (volatile uint64_t *)(uintptr_t)ACTIVATION_TEST_VA;
    pa_a = km_host_virt_to_phys(g_test_page_a);
    pa_b = km_host_virt_to_phys(g_test_page_b);
    *((volatile uint64_t *)(void *)g_test_page_a) = PATTERN_A;
    *((volatile uint64_t *)(void *)g_test_page_b) = PATTERN_B;

    /* 1. 已映射地址不应缺页；未映射地址必须被 #PF 探针捕获。 */
    value = 0;
    TEST_CHECK(!probe_read(alias, &value) && value == PATTERN_A,
               "x86-tlb: mapped probe failed");
    TEST_CHECK(!trap_page_fault_hit(), "x86-tlb: mapped probe was marked faulted");
    value = 0;
    TEST_CHECK(probe_read((const volatile uint64_t *)(uintptr_t)ACTIVATION_UNMAPPED_VA,
                          &value),
               "x86-tlb: unmapped probe did not fault");
    TEST_CHECK(trap_page_fault_hit(), "x86-tlb: #PF recovery did not record fault");

    /* 2. 先让旧翻译进入 TLB；unmap + flush 后必须真的缺页。 */
    TEST_CHECK(!probe_read(alias, &value) && value == PATTERN_A,
               "x86-tlb: pre-unmap probe failed");
    status = km_pgtable_unmap_page(&g_root, &g_active_ops, ACTIVATION_TEST_VA);
    TEST_CHECK(status == KM_OK, "x86-tlb: unmap failed");
    value = 0;
    TEST_CHECK(probe_read(alias, &value),
               "x86-tlb: stale translation survived unmap + flush");
    TEST_CHECK(trap_page_fault_hit(),
               "x86-tlb: unmap flush did not reach the fault probe");

    /* 3. 重新映射 A；用带断言的 flush 回调验证 update_page 的 BBM 顺序。 */
    status = km_pgtable_map_page(&g_root, &g_active_ops, ACTIVATION_TEST_VA,
                                 pa_a, &activation_attrs);
    TEST_CHECK(status == KM_OK, "x86-tlb: remap A failed");
    value = 0;
    TEST_CHECK(!probe_read(alias, &value) && value == PATTERN_A,
               "x86-tlb: remapped A not readable");
    TEST_CHECK(!trap_page_fault_hit(), "x86-tlb: remap fault state wrong");

    memset(&bbm, 0, sizeof(bbm));
    bbm.table = &g_root;
    bbm.va = ACTIVATION_TEST_VA;
    bbm.expected_pa = pa_b;
    memset(&bbm_ops, 0, sizeof(bbm_ops));
    bbm_ops.ctx = &bbm;
    bbm_ops.alloc_table = bbm_alloc;
    bbm_ops.free_table = bbm_free;
    bbm_ops.flush_tlb = bbm_flush;

    status = km_pgtable_update_page(&g_root, &bbm_ops, ACTIVATION_TEST_VA,
                                    pa_b, &activation_attrs);
    TEST_CHECK(status == KM_OK, "x86-tlb: update_page A->B failed");
    TEST_CHECK(bbm.flushes == 2U && bbm.break_seen && bbm.make_seen && !bbm.error,
               "x86-tlb: update_page BBM order is wrong");

    status = km_pgtable_walk(&g_root, ACTIVATION_TEST_VA, &walk);
    TEST_CHECK(status == KM_OK && walk.mapped && walk.pa == pa_b,
               "x86-tlb: walk after BBM update failed");
    value = 0;
    TEST_CHECK(!probe_read(alias, &value) && value == PATTERN_B,
               "x86-tlb: TLB did not observe remapped B after BBM flush");
    TEST_CHECK(!trap_page_fault_hit(), "x86-tlb: unexpected fault after BBM flush");
    return true;
}

struct activation_vmalloc_provider {
    bool used[3];
    size_t allocs;
    size_t frees;
};

static km_status_t activation_vmalloc_alloc(void *ctx, size_t order,
                                            uint64_t *out_pa)
{
    struct activation_vmalloc_provider *provider =
        (struct activation_vmalloc_provider *)ctx;
    static const uint8_t pick_order[3] = {2U, 0U, 1U};

    if (order != 0U)
        return KM_ERR_INVALID;
    for (size_t i = 0U; i < 3U; i++) {
        uint8_t index = pick_order[i];

        if (provider->used[index])
            continue;
        provider->used[index] = true;
        provider->allocs++;
        *out_pa = km_host_virt_to_phys(g_vmalloc_pages[index]);
        return KM_OK;
    }
    return KM_ERR_NOMEM;
}

static void activation_vmalloc_free(void *ctx, uint64_t pa, size_t order)
{
    struct activation_vmalloc_provider *provider =
        (struct activation_vmalloc_provider *)ctx;

    if (order != 0U)
        return;
    for (size_t i = 0U; i < 3U; i++) {
        if (km_host_virt_to_phys(g_vmalloc_pages[i]) != pa)
            continue;
        if (!provider->used[i])
            return;
        provider->used[i] = false;
        provider->frees++;
        return;
    }
}

static bool metadata_is_zero(const uint8_t *bytes, size_t count)
{
    for (size_t i = 0U; i < count; i++) {
        if (bytes[i] != 0U)
            return false;
    }
    return true;
}

static bool test_x86_vmalloc(void)
{
    struct activation_vmalloc_provider state;
    struct km_page_provider provider;
    struct km_vmalloc_config config;
    struct km_vmalloc vm;
    volatile uint64_t *page0;
    volatile uint64_t *page1;
    volatile uint64_t *phys0;
    volatile uint64_t *phys1;
    uint64_t va;
    uint64_t guard_va;
    uint64_t value;
    size_t tables_before;
    km_status_t status;

    TEST_CHECK(g_root_ready, "x86-vmalloc: activation test did not activate root");
    memset(&state, 0, sizeof(state));
    memset(g_vmalloc_pages, 0, sizeof(g_vmalloc_pages));
    memset(g_vmalloc_metadata, 0, sizeof(g_vmalloc_metadata));

    *((volatile uint64_t *)(void *)g_vmalloc_pages[2]) = PATTERN_VM_A;
    *((volatile uint64_t *)(void *)g_vmalloc_pages[0]) = PATTERN_VM_B;

    memset(&provider, 0, sizeof(provider));
    provider.ctx = &state;
    provider.max_order = 0U;
    provider.alloc_order = activation_vmalloc_alloc;
    provider.free_order = activation_vmalloc_free;

    memset(&config, 0, sizeof(config));
    config.table = &g_root;
    config.page_ops = &g_active_ops;
    config.provider = &provider;
    config.attrs = &activation_attrs;
    config.va_base = ACTIVATION_VMALLOC_VA;
    config.va_size = (uint64_t)ACTIVATION_VMALLOC_PAGES * KM_PAGE_SIZE;
    config.guard_pages = 1U;
    config.metadata = g_vmalloc_metadata;
    config.metadata_size = sizeof(g_vmalloc_metadata);

    tables_before = g_pool.live;
    status = km_vmalloc_init(&vm, &config);
    TEST_CHECK(status == KM_OK, "x86-vmalloc: init failed");
    status = km_vmalloc_alloc(&vm, 2U * KM_PAGE_SIZE, &va);
    TEST_CHECK(status == KM_OK && va == ACTIVATION_VMALLOC_VA,
               "x86-vmalloc: noncontiguous allocation failed");

    page0 = (volatile uint64_t *)(uintptr_t)va;
    page1 = (volatile uint64_t *)(uintptr_t)(va + KM_PAGE_SIZE);
    phys0 = (volatile uint64_t *)(void *)g_vmalloc_pages[2];
    phys1 = (volatile uint64_t *)(void *)g_vmalloc_pages[0];
    TEST_CHECK(*phys0 == PATTERN_VM_A && *phys1 == PATTERN_VM_B,
               "x86-vmalloc: provider page patterns were not preserved");
    TEST_CHECK(*page0 == PATTERN_VM_A && *page1 == PATTERN_VM_B,
               "x86-vmalloc: virtual reads did not reach provider pages");
    *page0 = PATTERN_VM_B;
    TEST_CHECK(*phys0 == PATTERN_VM_B,
               "x86-vmalloc: virtual write did not reach physical page");

    guard_va = va + 2U * KM_PAGE_SIZE;
    value = 0U;
    TEST_CHECK(probe_read((const volatile uint64_t *)(uintptr_t)guard_va,
                          &value),
               "x86-vmalloc: guard page is mapped");

    status = km_vmalloc_free(&vm, va, 2U * KM_PAGE_SIZE);
    TEST_CHECK(status == KM_OK, "x86-vmalloc: free failed");
    TEST_CHECK(state.allocs == 2U && state.frees == 2U,
               "x86-vmalloc: provider pages were not returned");
    TEST_CHECK(g_pool.live == tables_before && g_pool.bad_frees == 0U,
               "x86-vmalloc: page table pages leaked");
    TEST_CHECK(metadata_is_zero(g_vmalloc_metadata,
                                sizeof(g_vmalloc_metadata)),
               "x86-vmalloc: metadata not clear after free");

    value = 0U;
    TEST_CHECK(probe_read(page0, &value),
               "x86-vmalloc: data VA still mapped after free");
    TEST_CHECK(probe_read(page1, &value),
               "x86-vmalloc: second data VA still mapped after free");
    TEST_CHECK(probe_read((const volatile uint64_t *)(uintptr_t)guard_va,
                          &value),
               "x86-vmalloc: guard VA mapped after free");
    return true;
}

void activation_tests_run(void)
{
    test_run("activation.mmu-api", test_mmu_api);
    test_run("activation.x86_64-cr3", test_x86_activation);
    test_run("activation.x86_64-tlb", test_x86_tlb);
    test_run("activation.x86_64-vmalloc", test_x86_vmalloc);
}
