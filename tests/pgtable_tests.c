/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "km/backends/aarch64.h"
#include "km/backends/riscv64.h"
#include "km/backends/x86_64.h"
#include "km/host.h"
#include "km/page.h"
#include "km/pgtable.h"
#include "string.h"

/* 测试叶项的“物理地址”只用于 walk 结果，不需要真实可访问。 */
#define FAKE_PA_4K  0x12345000ULL
#define FAKE_PA_4K2 0x22345000ULL
#define FAKE_PA_4K3 0x32345000ULL
#define FAKE_PA_4K4 0x42345000ULL
#define FAKE_PA_2M  0x00200000ULL
#define FAKE_PA_1G  0x40000000ULL

static km_status_t encode_entry(const struct km_page_format *format, unsigned level,
                                enum km_pte_kind kind, uint64_t pa,
                                const struct km_pte_attrs *attrs, uint64_t *out)
{
    return format->ops->encode(format->geometry, level, kind, pa, attrs, out);
}

static struct km_pte_attrs attrs_make(bool read, bool write, bool execute, bool user,
                                      bool global, bool accessed, bool dirty)
{
    struct km_pte_attrs attrs;

    attrs.read = read;
    attrs.write = write;
    attrs.execute = execute;
    attrs.user = user;
    attrs.global = global;
    attrs.accessed = accessed;
    attrs.dirty = dirty;
    return attrs;
}

static bool geometry_has(const struct km_page_geometry *geometry)
{
    return geometry != NULL && geometry->levels > 0 &&
           geometry->levels <= KM_PGTABLE_MAX_LEVELS && geometry->entry_bits == 64;
}

static bool test_formats(void)
{
    const struct km_page_format *x86 = &km_page_format_x86_64_4level;
    const struct km_page_format *arm = &km_page_format_aarch64_4k;
    const struct km_page_format *rv = &km_page_format_riscv64_sv39;
    const struct km_page_format *rvx4 = &km_page_format_riscv64_sv39x4;

    TEST_CHECK(x86->name != NULL && arm->name != NULL && rv->name != NULL &&
                   rvx4->name != NULL,
               "format names are missing");
    TEST_CHECK(geometry_has(x86->geometry) && geometry_has(arm->geometry) &&
                   geometry_has(rv->geometry) && geometry_has(rvx4->geometry),
               "format geometry is missing");
    TEST_CHECK(x86->ops->decode != NULL && x86->ops->encode != NULL &&
                   x86->ops->validate_va != NULL,
               "x86 ops are incomplete");

    TEST_CHECK(x86->geometry->levels == 4 && arm->geometry->levels == 4,
               "x86/aarch64 should be 4-level");
    TEST_CHECK(rv->geometry->levels == 3 && rvx4->geometry->levels == 3,
               "Sv39/Sv39x4 should be 3-level");
    TEST_CHECK(x86->geometry->root_bytes == 4096 &&
                   arm->geometry->root_bytes == 4096 &&
                   rv->geometry->root_bytes == 4096,
               "normal root table should be 4 KiB");
    TEST_CHECK(x86->geometry->va_bits == 48 && arm->geometry->va_bits == 48,
               "x86/aarch64 VA width is wrong");
    TEST_CHECK(rv->geometry->va_bits == 39 && rvx4->geometry->va_bits == 41,
               "RISC-V VA width is wrong");
    TEST_CHECK(rv->geometry->level[2].index_bits == 9,
               "Sv39 root index is not 9 bits");
    TEST_CHECK(rvx4->geometry->level[2].index_bits == 11 &&
                   rvx4->geometry->root_bytes == 16384 &&
                   rvx4->geometry->root_align == 16384,
               "Sv39x4 root geometry is wrong");
    TEST_CHECK(x86->geometry->level[3].can_leaf == false &&
                   arm->geometry->level[3].can_leaf == false,
               "root level unexpectedly allows a leaf");
    TEST_CHECK(x86->geometry->level[0].index_shift == 12 &&
                   x86->geometry->level[3].index_shift == 39,
               "x86 level shifts are wrong");
    return true;
}

static bool test_x86(void)
{
    static uint64_t root[512] KM_ALIGNED(4096);
    static uint64_t pdpt[512] KM_ALIGNED(4096);
    static uint64_t pd[512] KM_ALIGNED(4096);
    static uint64_t pt[512] KM_ALIGNED(4096);
    const struct km_page_format *format = &km_page_format_x86_64_4level;
    const struct km_pte_attrs page_attrs =
        attrs_make(true, true, true, true, false, true, true);
    const struct km_pte_attrs block_attrs =
        attrs_make(true, true, false, false, true, true, true);
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    km_status_t status;

    memset(root, 0, sizeof(root));
    memset(pdpt, 0, sizeof(pdpt));
    memset(pd, 0, sizeof(pd));
    memset(pt, 0, sizeof(pt));

    status = encode_entry(format, 3, KM_PTE_TABLE, km_host_virt_to_phys(pdpt), NULL, &entry);
    TEST_CHECK(status == KM_OK, "x86 PML4 table encode failed");
    root[0] = entry;
    status = encode_entry(format, 2, KM_PTE_TABLE, km_host_virt_to_phys(pd), NULL, &entry);
    TEST_CHECK(status == KM_OK, "x86 PDPT table encode failed");
    pdpt[0] = entry;
    status = encode_entry(format, 1, KM_PTE_TABLE, km_host_virt_to_phys(pt), NULL, &entry);
    TEST_CHECK(status == KM_OK, "x86 PD table encode failed");
    pd[2] = entry;
    status = encode_entry(format, 1, KM_PTE_LEAF, FAKE_PA_2M, &block_attrs, &entry);
    TEST_CHECK(status == KM_OK, "x86 2M leaf encode failed");
    pd[1] = entry;
    status = encode_entry(format, 0, KM_PTE_LEAF, FAKE_PA_4K, &page_attrs, &entry);
    TEST_CHECK(status == KM_OK, "x86 4K leaf encode failed");
    pt[4] = entry;

    TEST_CHECK((pd[1] & (1ULL << 7)) != 0, "x86 huge bit is not set");
    TEST_CHECK((pd[1] & (1ULL << 63)) != 0, "x86 non-executable leaf is missing NX");
    TEST_CHECK((pt[4] & 0x000FFFFFFFFFF000ULL) == FAKE_PA_4K,
               "x86 PTE address bits are wrong");
    TEST_CHECK((pt[4] & ((1ULL << 0) | (1ULL << 1) | (1ULL << 2))) ==
                   ((1ULL << 0) | (1ULL << 1) | (1ULL << 2)),
               "x86 PTE permission bits are wrong");

    status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
    TEST_CHECK(status == KM_OK, "x86 pgtable init failed");
    status = km_pgtable_walk(&table, 0x404123ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped, "x86 4K walk failed");
    TEST_CHECK(result.leaf_pa == FAKE_PA_4K && result.leaf_size == 4096 &&
                   result.va_base == 0x404000ULL && result.pa == FAKE_PA_4K + 0x123ULL &&
                   result.level == 0,
               "x86 4K walk result is wrong");
    TEST_CHECK(result.attrs.read && result.attrs.write && result.attrs.execute &&
                   result.attrs.user && !result.attrs.global && result.attrs.accessed &&
                   result.attrs.dirty,
               "x86 4K attributes are wrong");

    status = km_pgtable_walk(&table, 0x201234ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped, "x86 2M walk failed");
    TEST_CHECK(result.leaf_pa == FAKE_PA_2M && result.leaf_size == 0x200000 &&
                   result.pa == FAKE_PA_2M + 0x1234ULL && result.level == 1 &&
                   !result.attrs.user && !result.attrs.execute && result.attrs.global,
               "x86 2M walk result is wrong");

    status = km_pgtable_walk(&table, 0x600000ULL, &result);
    TEST_CHECK(status == KM_OK && !result.mapped, "x86 absent walk should be unmapped");
    status = km_pgtable_walk(&table, 0x0001000000000000ULL, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "x86 non-canonical VA was not rejected");
    return true;
}

static bool test_aarch64(void)
{
    static uint64_t root[512] KM_ALIGNED(4096);
    static uint64_t l1[512] KM_ALIGNED(4096);
    static uint64_t l2[512] KM_ALIGNED(4096);
    static uint64_t l3[512] KM_ALIGNED(4096);
    const struct km_page_format *format = &km_page_format_aarch64_4k;
    const struct km_pte_attrs page_attrs =
        attrs_make(true, true, true, true, false, true, false);
    const struct km_pte_attrs block_attrs =
        attrs_make(true, true, false, false, true, true, false);
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    km_status_t status;

    memset(root, 0, sizeof(root));
    memset(l1, 0, sizeof(l1));
    memset(l2, 0, sizeof(l2));
    memset(l3, 0, sizeof(l3));

    status = encode_entry(format, 3, KM_PTE_TABLE, km_host_virt_to_phys(l1), NULL, &entry);
    TEST_CHECK(status == KM_OK, "aarch64 L0 table encode failed");
    root[0] = entry;
    status = encode_entry(format, 2, KM_PTE_TABLE, km_host_virt_to_phys(l2), NULL, &entry);
    TEST_CHECK(status == KM_OK, "aarch64 L1 table encode failed");
    l1[0] = entry;
    status = encode_entry(format, 1, KM_PTE_TABLE, km_host_virt_to_phys(l3), NULL, &entry);
    TEST_CHECK(status == KM_OK, "aarch64 L2 table encode failed");
    l2[2] = entry;
    status = encode_entry(format, 1, KM_PTE_LEAF, FAKE_PA_2M, &block_attrs, &entry);
    TEST_CHECK(status == KM_OK, "aarch64 block encode failed");
    l2[1] = entry;
    status = encode_entry(format, 0, KM_PTE_LEAF, FAKE_PA_4K2, &page_attrs, &entry);
    TEST_CHECK(status == KM_OK, "aarch64 page encode failed");
    l3[4] = entry;

    TEST_CHECK((l3[4] & 3ULL) == 3ULL, "aarch64 page descriptor type is wrong");
    TEST_CHECK((l2[1] & 3ULL) == 1ULL, "aarch64 block descriptor type is wrong");
    TEST_CHECK((l3[4] & (1ULL << 54)) == 0, "aarch64 user execute UXN is set");
    TEST_CHECK((l2[1] & (1ULL << 54)) != 0, "aarch64 non-executable UXN is missing");

    status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
    TEST_CHECK(status == KM_OK, "aarch64 pgtable init failed");
    status = km_pgtable_walk(&table, 0x404123ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped, "aarch64 page walk failed");
    TEST_CHECK(result.leaf_pa == FAKE_PA_4K2 && result.leaf_size == 4096 &&
                   result.pa == FAKE_PA_4K2 + 0x123ULL && result.level == 0 &&
                   result.attrs.user && result.attrs.write && result.attrs.execute,
               "aarch64 page walk result is wrong");
    status = km_pgtable_walk(&table, 0x201234ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 0x200000 &&
                   result.pa == FAKE_PA_2M + 0x1234ULL && !result.attrs.user &&
                   !result.attrs.execute,
               "aarch64 block walk result is wrong");
    status = km_pgtable_walk(&table, 0x600000ULL, &result);
    TEST_CHECK(status == KM_OK && !result.mapped, "aarch64 absent walk should be unmapped");
    status = km_pgtable_walk(&table, 0x0001000000000000ULL, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "aarch64 non-canonical VA was not rejected");
    return true;
}

static bool test_riscv_sv39(void)
{
    static uint64_t root[512] KM_ALIGNED(4096);
    static uint64_t l1[512] KM_ALIGNED(4096);
    static uint64_t l0[512] KM_ALIGNED(4096);
    const struct km_page_format *format = &km_page_format_riscv64_sv39;
    const struct km_pte_attrs page_attrs =
        attrs_make(true, true, true, true, false, true, true);
    const struct km_pte_attrs block_attrs =
        attrs_make(true, true, false, false, true, true, true);
    const struct km_pte_attrs exec_attrs =
        attrs_make(false, false, true, true, false, true, false);
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    uint64_t ppn_mask = (1ULL << 44) - 1U;
    km_status_t status;

    memset(root, 0, sizeof(root));
    memset(l1, 0, sizeof(l1));
    memset(l0, 0, sizeof(l0));

    status = encode_entry(format, 2, KM_PTE_TABLE, km_host_virt_to_phys(l1), NULL, &entry);
    TEST_CHECK(status == KM_OK, "Sv39 root table encode failed");
    TEST_CHECK(entry == (((km_host_virt_to_phys(l1) >> 12) << 10) | 1ULL),
               "Sv39 table PPN encoding is wrong");
    root[0] = entry;
    status = encode_entry(format, 1, KM_PTE_TABLE, km_host_virt_to_phys(l0), NULL, &entry);
    TEST_CHECK(status == KM_OK, "Sv39 L1 table encode failed");
    l1[2] = entry;
    status = encode_entry(format, 0, KM_PTE_LEAF, FAKE_PA_4K3, &page_attrs, &entry);
    TEST_CHECK(status == KM_OK, "Sv39 page encode failed");
    l0[4] = entry;
    TEST_CHECK((((entry >> 10) & ppn_mask) << 12) == FAKE_PA_4K3,
               "Sv39 PPN position is wrong");
    TEST_CHECK((entry & 1ULL) != 0 && (entry & (1ULL << 1)) != 0 &&
                   (entry & (1ULL << 2)) != 0 && (entry & (1ULL << 3)) != 0,
               "Sv39 leaf permission bits are wrong");
    status = encode_entry(format, 1, KM_PTE_LEAF, FAKE_PA_2M, &block_attrs, &entry);
    TEST_CHECK(status == KM_OK, "Sv39 2M leaf encode failed");
    l1[1] = entry;
    status = encode_entry(format, 1, KM_PTE_LEAF, 0x00600000ULL, &exec_attrs, &entry);
    TEST_CHECK(status == KM_OK, "Sv39 execute-only leaf encode failed");
    l1[3] = entry;

    status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
    TEST_CHECK(status == KM_OK, "Sv39 pgtable init failed");
    status = km_pgtable_walk(&table, 0x404123ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 4096 &&
                   result.pa == FAKE_PA_4K3 + 0x123ULL && result.level == 0,
               "Sv39 4K walk failed");
    status = km_pgtable_walk(&table, 0x201234ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 0x200000 &&
                   result.pa == FAKE_PA_2M + 0x1234ULL && result.level == 1,
               "Sv39 2M walk failed");
    status = km_pgtable_walk(&table, 0x600123ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && !result.attrs.read &&
                   !result.attrs.write && result.attrs.execute &&
                   result.pa == 0x00600123ULL,
               "Sv39 execute-only walk failed");
    status = km_pgtable_walk(&table, 0x800000ULL, &result);
    TEST_CHECK(status == KM_OK && !result.mapped, "Sv39 absent walk should be unmapped");
    status = km_pgtable_walk(&table, 1ULL << 39, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "Sv39 non-canonical VA was not rejected");
    return true;
}

static bool test_riscv_sv39x4(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    static uint64_t l1[512] KM_ALIGNED(4096);
    static uint64_t l0[512] KM_ALIGNED(4096);
    const struct km_page_format *format = &km_page_format_riscv64_sv39x4;
    const struct km_pte_attrs page_attrs =
        attrs_make(true, true, false, true, false, true, false);
    const struct km_pte_attrs block_attrs =
        attrs_make(true, true, false, false, false, true, false);
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    km_status_t status;

    memset(root, 0, sizeof(root));
    memset(l1, 0, sizeof(l1));
    memset(l0, 0, sizeof(l0));

    TEST_CHECK((km_host_virt_to_phys(root) & 0x3FFFU) == 0,
               "Sv39x4 root allocation is not 16 KiB aligned");
    status = encode_entry(format, 2, KM_PTE_TABLE, km_host_virt_to_phys(l1), NULL, &entry);
    TEST_CHECK(status == KM_OK, "Sv39x4 root table encode failed");
    root[1] = entry;
    status = encode_entry(format, 2, KM_PTE_LEAF, FAKE_PA_1G, &block_attrs, &entry);
    TEST_CHECK(status == KM_OK, "Sv39x4 1G leaf encode failed");
    root[2] = entry;
    status = encode_entry(format, 1, KM_PTE_TABLE, km_host_virt_to_phys(l0), NULL, &entry);
    TEST_CHECK(status == KM_OK, "Sv39x4 L1 table encode failed");
    l1[0] = entry;
    status = encode_entry(format, 0, KM_PTE_LEAF, FAKE_PA_4K4, &page_attrs, &entry);
    TEST_CHECK(status == KM_OK, "Sv39x4 page encode failed");
    l0[1] = entry;

    status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
    TEST_CHECK(status == KM_OK, "Sv39x4 pgtable init failed");
    status = km_pgtable_walk(&table, 0x40001234ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 4096 &&
                   result.level == 0 && result.pa == FAKE_PA_4K4 + 0x234ULL,
               "Sv39x4 4K walk failed");
    status = km_pgtable_walk(&table, 0x80001234ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == (1ULL << 30) &&
                   result.level == 2 && result.pa == FAKE_PA_1G + 0x1234ULL,
               "Sv39x4 root 1G leaf walk failed");
    status = km_pgtable_walk(&table, 1ULL << 41, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "Sv39x4 GPA above 41 bits was not rejected");
    return true;
}

static bool test_invalid(void)
{
    static uint64_t x86_root[512] KM_ALIGNED(4096);
    static uint64_t arm_root[512] KM_ALIGNED(4096);
    static uint64_t rv_root[512] KM_ALIGNED(4096);
    static const struct km_page_geometry bad_geometry = {
        .levels = KM_PGTABLE_MAX_LEVELS + 1U,
        .page_shift = 12,
        .entry_bits = 64,
        .va_bits = 48,
        .root_bytes = 4096,
        .root_align = 4096,
    };
    const struct km_page_format *x86 = &km_page_format_x86_64_4level;
    const struct km_page_format *arm = &km_page_format_aarch64_4k;
    const struct km_page_format *rv = &km_page_format_riscv64_sv39;
    struct km_page_format bad_format;
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    km_status_t status;

    TEST_CHECK(km_pgtable_init(NULL, x86, 0x1000) == KM_ERR_INVALID,
               "pgtable init(NULL table) was not rejected");
    TEST_CHECK(km_pgtable_init(&table, NULL, 0x1000) == KM_ERR_INVALID,
               "pgtable init(NULL format) was not rejected");
    TEST_CHECK(km_pgtable_init(&table, x86, 0x1001) == KM_ERR_ALIGN,
               "pgtable init misaligned root was not rejected");
    bad_format.name = "bad";
    bad_format.geometry = &bad_geometry;
    bad_format.ops = x86->ops;
    TEST_CHECK(km_pgtable_init(&table, &bad_format, 0x1000) == KM_ERR_INVALID,
               "geometry with too many levels was not rejected");
    TEST_CHECK(km_pgtable_init(&table, x86, 0) == KM_OK,
               "zero root initialization should be representable");
    TEST_CHECK(km_pgtable_walk(&table, 0, &result) == KM_ERR_INVALID,
               "walk with zero root was not rejected");
    TEST_CHECK(km_pgtable_walk(NULL, 0, &result) == KM_ERR_INVALID,
               "walk(NULL table) was not rejected");
    status = km_pgtable_init(&table, x86, 0x1000);
    TEST_CHECK(status == KM_OK, "pgtable init for null walk tests failed");
    TEST_CHECK(km_pgtable_walk(&table, 0, NULL) == KM_ERR_INVALID,
               "walk(NULL out) was not rejected");

    memset(x86_root, 0, sizeof(x86_root));
    x86_root[0] = (1ULL << 0) | (1ULL << 1) | (1ULL << 2) | (1ULL << 7);
    status = km_pgtable_init(&table, x86, km_host_virt_to_phys(x86_root));
    TEST_CHECK(status == KM_OK, "x86 invalid-root init failed");
    status = km_pgtable_walk(&table, 0, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "x86 huge leaf at PML4 was not rejected");

    memset(arm_root, 0, sizeof(arm_root));
    arm_root[0] = 1ULL; /* valid but no table bit: invalid block at L0 */
    status = km_pgtable_init(&table, arm, km_host_virt_to_phys(arm_root));
    TEST_CHECK(status == KM_OK, "aarch64 invalid-root init failed");
    status = km_pgtable_walk(&table, 0, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "aarch64 block at L0 was not rejected");

    memset(rv_root, 0, sizeof(rv_root));
    rv_root[0] = (1ULL << 0) | (1ULL << 2); /* V + W without R */
    status = km_pgtable_init(&table, rv, km_host_virt_to_phys(rv_root));
    TEST_CHECK(status == KM_OK, "riscv invalid-root init failed");
    status = km_pgtable_walk(&table, 0, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "RISC-V W without R was not rejected");

    (void)entry;
    return true;
}

void pgtable_tests_run(void)
{
    test_run("pgtable.formats", test_formats);
    test_run("pgtable.x86_64", test_x86);
    test_run("pgtable.aarch64", test_aarch64);
    test_run("pgtable.riscv64-sv39", test_riscv_sv39);
    test_run("pgtable.riscv64-sv39x4", test_riscv_sv39x4);
    test_run("pgtable.invalid", test_invalid);
}
