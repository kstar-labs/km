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
    const struct km_page_format *ept = &km_page_format_x86_64_ept;
    const struct km_page_format *arm2 = &km_page_format_aarch64_stage2;

    TEST_CHECK(x86->name != NULL && arm->name != NULL && rv->name != NULL &&
                   rvx4->name != NULL && ept->name != NULL && arm2->name != NULL,
               "format names are missing");
    TEST_CHECK(geometry_has(x86->geometry) && geometry_has(arm->geometry) &&
                   geometry_has(rv->geometry) && geometry_has(rvx4->geometry) &&
                   geometry_has(ept->geometry) && geometry_has(arm2->geometry),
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
    TEST_CHECK(ept->geometry->levels == 4 && ept->geometry->va_bits == 48 &&
                   ept->geometry->level[2].can_leaf &&
                   !ept->geometry->level[3].can_leaf,
               "x86 EPT geometry is wrong");
    TEST_CHECK(arm2->geometry->levels == 3 && arm2->geometry->va_bits == 32 &&
                   arm2->geometry->level[2].index_bits == 2 &&
                   !arm2->geometry->level[1].can_leaf &&
                   !arm2->geometry->level[2].can_leaf,
               "AArch64 stage-2 geometry is wrong");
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

static bool test_x86_ept(void)
{
    static uint64_t root[512] KM_ALIGNED(4096);
    static uint64_t pdpt[512] KM_ALIGNED(4096);
    static uint64_t pd[512] KM_ALIGNED(4096);
    static uint64_t pt[512] KM_ALIGNED(4096);
    const struct km_page_format *format = &km_page_format_x86_64_ept;
    const struct km_pte_attrs page_attrs =
        attrs_make(true, true, true, false, false, false, false);
    const struct km_pte_attrs block_attrs =
        attrs_make(true, true, false, false, false, false, false);
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    km_status_t status;

    memset(root, 0, sizeof(root));
    memset(pdpt, 0, sizeof(pdpt));
    memset(pd, 0, sizeof(pd));
    memset(pt, 0, sizeof(pt));

    status = encode_entry(format, 3, KM_PTE_TABLE, km_host_virt_to_phys(pdpt), NULL, &entry);
    TEST_CHECK(status == KM_OK && (entry & 7ULL) == 7ULL, "EPT table encode failed");
    root[0] = entry;
    status = encode_entry(format, 2, KM_PTE_TABLE, km_host_virt_to_phys(pd), NULL, &entry);
    TEST_CHECK(status == KM_OK, "EPT PDPT table encode failed");
    pdpt[0] = entry;
    status = encode_entry(format, 1, KM_PTE_TABLE, km_host_virt_to_phys(pt), NULL, &entry);
    TEST_CHECK(status == KM_OK, "EPT PD table encode failed");
    pd[2] = entry;
    status = encode_entry(format, 1, KM_PTE_LEAF, FAKE_PA_2M, &block_attrs, &entry);
    TEST_CHECK(status == KM_OK && (entry & (1ULL << 7)) != 0, "EPT 2M leaf encode failed");
    pd[1] = entry;
    status = encode_entry(format, 0, KM_PTE_LEAF, FAKE_PA_4K, &page_attrs, &entry);
    TEST_CHECK(status == KM_OK, "EPT 4K leaf encode failed");
    pt[4] = entry;

    status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
    TEST_CHECK(status == KM_OK, "EPT pgtable init failed");
    status = km_pgtable_walk(&table, 0x404123ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 4096 &&
                   result.pa == FAKE_PA_4K + 0x123ULL && result.attrs.read &&
                   result.attrs.write && result.attrs.execute,
               "EPT 4K walk failed");
    status = km_pgtable_walk(&table, 0x201234ULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 0x200000 &&
                   result.pa == FAKE_PA_2M + 0x1234ULL && !result.attrs.execute,
               "EPT 2M walk failed");
    status = km_pgtable_walk(&table, 0x1000000000000ULL, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "EPT GPA above 48 bits was not rejected");
    return true;
}

static bool test_aarch64_stage2(void)
{
    static uint64_t root[512] KM_ALIGNED(4096);
    static uint64_t l1[512] KM_ALIGNED(4096);
    static uint64_t l0[512] KM_ALIGNED(4096);
    const struct km_page_format *format = &km_page_format_aarch64_stage2;
    const struct km_pte_attrs page_attrs =
        attrs_make(true, true, true, false, false, true, false);
    struct km_pgtable table;
    struct km_pgtable_walk_result result;
    uint64_t entry;
    km_status_t status;

    memset(root, 0, sizeof(root));
    memset(l1, 0, sizeof(l1));
    memset(l0, 0, sizeof(l0));

    status = encode_entry(format, 2, KM_PTE_TABLE, km_host_virt_to_phys(l1), NULL, &entry);
    TEST_CHECK(status == KM_OK, "stage2 root table encode failed");
    root[0] = entry;
    status = encode_entry(format, 1, KM_PTE_TABLE, km_host_virt_to_phys(l0), NULL, &entry);
    TEST_CHECK(status == KM_OK, "stage2 L2 table encode failed");
    l1[0] = entry;
    status = encode_entry(format, 0, KM_PTE_LEAF, FAKE_PA_4K4, &page_attrs, &entry);
    TEST_CHECK(status == KM_OK && (entry & 3ULL) == 3ULL, "stage2 page encode failed");
    l0[1] = entry;
    TEST_CHECK(format->ops->encode(format->geometry, 1, KM_PTE_LEAF, FAKE_PA_2M,
                                   &page_attrs, &entry) == KM_ERR_INVALID,
               "stage2 block at L2 was not rejected");

    status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
    TEST_CHECK(status == KM_OK, "stage2 pgtable init failed");
    status = km_pgtable_walk(&table, 0x1ABCULL, &result);
    TEST_CHECK(status == KM_OK && result.mapped && result.leaf_size == 4096 &&
                   result.pa == FAKE_PA_4K4 + 0xABCULL && result.attrs.read &&
                   result.attrs.write && result.attrs.execute,
               "stage2 page walk failed");
    status = km_pgtable_walk(&table, 0x100000000ULL, &result);
    TEST_CHECK(status == KM_ERR_INVALID, "stage2 IPA above 32 bits was not rejected");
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


/* ── 页表页分配/map/unmap/大页拆分测试 ───────────────────────── */

#define TEST_TABLE_POOL 24U

static uint64_t test_tables[TEST_TABLE_POOL][512] KM_ALIGNED(16384);
static uint8_t test_tables_used[TEST_TABLE_POOL];
static uint8_t test_tables_pages[TEST_TABLE_POOL];

struct test_pool {
    size_t live;
    size_t alloc_calls;
    size_t fail_at;
    size_t bad_frees;
    size_t flush_calls;
    uint64_t flush_va;
    uint64_t flush_size;
};

static void pool_reset(struct test_pool *pool)
{
    memset(test_tables_used, 0, sizeof(test_tables_used));
    memset(test_tables_pages, 0, sizeof(test_tables_pages));
    memset(pool, 0, sizeof(*pool));
}

static km_status_t pool_alloc(void *ctx, size_t bytes, size_t align, uint64_t *out_pa)
{
    struct test_pool *pool = (struct test_pool *)ctx;
    size_t pages;

    pool->alloc_calls++;
    if (pool->fail_at != 0 && pool->alloc_calls == pool->fail_at)
        return KM_ERR_NOMEM;
    if (bytes == 0 || (bytes % KM_PAGE_SIZE) != 0 ||
        align == 0 || (align & (align - 1U)) != 0)
        return KM_ERR_INVALID;
    pages = bytes / KM_PAGE_SIZE;
    if (pages > TEST_TABLE_POOL)
        return KM_ERR_INVALID;

    for (size_t i = 0; i + pages <= TEST_TABLE_POOL; i++) {
        bool free_run = true;

        if ((km_host_virt_to_phys(test_tables[i]) & (align - 1U)) != 0)
            continue;
        for (size_t j = 0; j < pages; j++) {
            if (test_tables_used[i + j]) {
                free_run = false;
                break;
            }
        }
        if (!free_run)
            continue;
        for (size_t j = 0; j < pages; j++)
            test_tables_used[i + j] = 1;
        test_tables_pages[i] = (uint8_t)pages;
        pool->live++;
        *out_pa = km_host_virt_to_phys(test_tables[i]);
        return KM_OK;
    }
    return KM_ERR_NOMEM;
}

static void pool_free(void *ctx, uint64_t pa, size_t bytes)
{
    struct test_pool *pool = (struct test_pool *)ctx;

    if (bytes == 0 || (bytes % KM_PAGE_SIZE) != 0) {
        pool->bad_frees++;
        return;
    }
    for (size_t i = 0; i < TEST_TABLE_POOL; i++) {
        size_t pages = test_tables_pages[i];

        if (!test_tables_used[i] || pages == 0)
            continue;
        if (km_host_virt_to_phys(test_tables[i]) != pa)
            continue;
        if (pages != bytes / KM_PAGE_SIZE) {
            pool->bad_frees++;
            return;
        }
        for (size_t j = 0; j < pages; j++)
            test_tables_used[i + j] = 0;
        test_tables_pages[i] = 0;
        pool->live--;
        return;
    }
    pool->bad_frees++;
}

static void pool_flush(void *ctx, uint64_t va, uint64_t size)
{
    struct test_pool *pool = (struct test_pool *)ctx;

    pool->flush_calls++;
    pool->flush_va = va;
    pool->flush_size = size;
}

static const struct km_page_format *const all_formats[] = {
    &km_page_format_x86_64_4level,
    &km_page_format_x86_64_ept,
    &km_page_format_aarch64_4k,
    &km_page_format_aarch64_stage2,
    &km_page_format_riscv64_sv39,
    &km_page_format_riscv64_sv39x4,
};

static const struct km_pte_attrs map_attrs = {
    .read = true, .write = true, .execute = true, .user = true,
    .global = true, .accessed = true, .dirty = true,
};

static bool test_map_unmap(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    const uint64_t va = 0x1000;
    const uint64_t pa = 0x12345000;

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        km_status_t status;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;

        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "map: pgtable init failed");
        status = km_pgtable_map_page(&table, &ops, va, pa, &map_attrs);
        TEST_CHECK(status == KM_OK, "map: map_page failed");
        TEST_CHECK(pool.live == format->geometry->levels - 1U,
                   "map: intermediate table count is wrong");
        TEST_CHECK(pool.flush_calls == 1 && pool.flush_size == KM_PAGE_SIZE,
                   "map: TLB flush for base page is wrong");

        status = km_pgtable_walk(&table, va + 0x123, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 0 &&
                       result.pa == pa + 0x123 && result.leaf_size == KM_PAGE_SIZE,
                   "map: walk after map failed");

        status = km_pgtable_map_page(&table, &ops, va, pa, &map_attrs);
        TEST_CHECK(status == KM_ERR_BUSY, "map: existing leaf was not BUSY");
        TEST_CHECK(pool.flush_calls == 1 &&
                       pool.live == format->geometry->levels - 1U,
                   "map: conflict changed state");

        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_OK, "map: unmap_page failed");
        TEST_CHECK(pool.live == 0, "map: empty intermediate tables leaked");
        TEST_CHECK(pool.bad_frees == 0, "map: free of unknown table page");
        TEST_CHECK(pool.flush_calls == 2, "map: unmap did not flush TLB");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "map: page still mapped after unmap");
        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_ERR_NOT_ALLOCATED,
                   "map: unmapping absent page was not NOT_ALLOCATED");
        TEST_CHECK(pool.flush_calls == 2, "map: absent unmap flushed TLB");
    }
    return true;
}

static bool test_map_rollback(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    const uint64_t va = 0x1000;
    const uint64_t pa = 0x12345000;

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        km_status_t status;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        pool.fail_at = 2;
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;

        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "rollback: pgtable init failed");
        status = km_pgtable_map_page(&table, &ops, va, pa, &map_attrs);
        TEST_CHECK(status == KM_ERR_NOMEM, "rollback: injected allocation failure");
        TEST_CHECK(pool.live == 0, "rollback: intermediate tables leaked");
        TEST_CHECK(pool.flush_calls == 0, "rollback: failed map flushed TLB");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "rollback: failed map left a mapping");

        pool.fail_at = 0;
        status = km_pgtable_map_page(&table, &ops, va, pa, &map_attrs);
        TEST_CHECK(status == KM_OK, "rollback: retry map failed");
        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_OK && pool.live == 0,
                   "rollback: retry cleanup failed");
    }
    return true;
}

static uint64_t *pool_new_table(struct test_pool *pool,
                                const struct km_pgtable_page_ops *ops)
{
    uint64_t pa;
    uint64_t *table;

    if (ops->alloc_table(ops->ctx, KM_PAGE_SIZE, KM_PAGE_SIZE, &pa) != KM_OK)
        return NULL;
    table = km_host_phys_to_virt(pa);
    if (table == NULL)
        return NULL;
    memset(table, 0, KM_PAGE_SIZE);
    (void)pool;
    return table;
}

/* 在 level 1 建一个 2 MiB 大页，VA 0x0000..0x1fffff；上层路径也建好。 */
static bool build_2m_leaf(const struct km_page_format *format, uint64_t *root,
                          const struct km_pgtable_page_ops *ops)
{
    const struct km_page_geometry *geometry = format->geometry;
    const struct km_page_backend_ops *backend = format->ops;
    const struct km_pte_attrs huge_attrs =
        attrs_make(true, true, false, false, false, true, true);
    uint64_t *table = root;
    uint64_t entry;
    unsigned level;

    if (!geometry->level[1].can_leaf)
        return false;
    for (level = geometry->levels - 1U; level > 1U; level--) {
        uint64_t *child = pool_new_table(NULL, ops);
        if (child == NULL)
            return false;
        if (backend->encode(geometry, level, KM_PTE_TABLE,
                            km_host_virt_to_phys(child), NULL, &entry) != KM_OK)
            return false;
        table[0] = entry;
        table = child;
    }
    if (backend->encode(geometry, 1, KM_PTE_LEAF, 0x00200000ULL, &huge_attrs,
                        &entry) != KM_OK)
        return false;
    table[0] = entry;
    return true;
}

/* 在 level 2 建一个 1 GiB 大页，VA 0x00000000..0x3fffffff。 */
static bool build_1g_leaf(const struct km_page_format *format, uint64_t *root,
                          const struct km_pgtable_page_ops *ops)
{
    const struct km_page_geometry *geometry = format->geometry;
    const struct km_page_backend_ops *backend = format->ops;
    const struct km_pte_attrs huge_attrs =
        attrs_make(true, true, false, false, false, true, true);
    uint64_t *table = root;
    uint64_t entry;
    unsigned level;

    if (!geometry->level[2].can_leaf)
        return false;
    for (level = geometry->levels - 1U; level > 2U; level--) {
        uint64_t *child = pool_new_table(NULL, ops);
        if (child == NULL)
            return false;
        if (backend->encode(geometry, level, KM_PTE_TABLE,
                            km_host_virt_to_phys(child), NULL, &entry) != KM_OK)
            return false;
        table[0] = entry;
        table = child;
    }
    if (backend->encode(geometry, 2, KM_PTE_LEAF, 0x40000000ULL, &huge_attrs,
                        &entry) != KM_OK)
        return false;
    table[0] = entry;
    return true;
}

static bool test_huge_split(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    const uint64_t va = 0x1000;
    const uint64_t new_pa = 0x12345000;

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        size_t prebuild_live;
        km_status_t status;

        if (!format->geometry->level[1].can_leaf)
            continue;
        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "huge: init failed");
        TEST_CHECK(build_2m_leaf(format, root, &ops), "huge: build 2M leaf failed");
        prebuild_live = pool.live;
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK, "huge: setup walk status failed");
        TEST_CHECK(result.mapped, "huge: setup walk not mapped");
        TEST_CHECK(result.level == 1, "huge: setup walk level is wrong");
        TEST_CHECK(result.leaf_size == 0x200000,
                   "huge: setup walk leaf size is wrong");
        TEST_CHECK(result.pa == 0x00201000, "huge: setup walk PA is wrong");

        pool.fail_at = pool.alloc_calls + 1U;
        status = km_pgtable_map_page(&table, &ops, va, new_pa, &map_attrs);
        TEST_CHECK(status == KM_ERR_NOMEM, "huge: split failure was not reported");
        TEST_CHECK(pool.live == prebuild_live, "huge: failed split leaked a table");
        TEST_CHECK(pool.flush_calls == 0, "huge: failed split flushed TLB");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 1,
                   "huge: failed split changed the original leaf");
        pool.fail_at = 0;

        status = km_pgtable_map_page(&table, &ops, va, new_pa, &map_attrs);
        TEST_CHECK(status == KM_OK, "huge: map into huge failed");
        TEST_CHECK(pool.live == prebuild_live + 1U,
                   "huge: split did not allocate exactly one table");
        TEST_CHECK(pool.flush_calls == 1 && pool.flush_size == 0x200000 &&
                       pool.flush_va == 0,
                   "huge: split TLB flush range is wrong");
        status = km_pgtable_walk(&table, va + 0x123, &result);
        TEST_CHECK(status == KM_OK && result.level == 0 &&
                       result.pa == new_pa + 0x123,
                   "huge: target page was not replaced");
        status = km_pgtable_walk(&table, 0x2000, &result);
        TEST_CHECK(status == KM_OK && result.level == 0 &&
                       result.pa == 0x00202000,
                   "huge: neighbor mapping was not preserved");
        status = km_pgtable_map_page(&table, &ops, va, new_pa, &map_attrs);
        TEST_CHECK(status == KM_ERR_BUSY, "huge: replaced base leaf not BUSY");

        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_OK, "huge: unmap target failed");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "huge: target still mapped after unmap");
        status = km_pgtable_walk(&table, 0x2000, &result);
        TEST_CHECK(status == KM_OK && result.mapped,
                   "huge: neighbor lost after unmap");

        /* 直接 unmap 一个被 2M 大页覆盖的基础页，验证 unmap 走拆分路径。 */
        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "huge: second init failed");
        TEST_CHECK(build_2m_leaf(format, root, &ops), "huge: second build failed");
        prebuild_live = pool.live;
        pool.fail_at = pool.alloc_calls + 1U;
        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_ERR_NOMEM, "huge: unmap split failure was not reported");
        TEST_CHECK(pool.live == prebuild_live, "huge: failed unmap split leaked a table");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 1,
                   "huge: failed unmap split changed the original leaf");
        pool.fail_at = 0;
        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_OK, "huge: unmap huge page failed");
        TEST_CHECK(pool.live == prebuild_live + 1U,
                   "huge: unmap split did not allocate one table");
        TEST_CHECK(pool.flush_calls == 1 && pool.flush_size == 0x200000,
                   "huge: unmap split flush range is wrong");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "huge: unmap split left target mapped");
        status = km_pgtable_walk(&table, 0x2000, &result);
        TEST_CHECK(status == KM_OK && result.mapped &&
                       result.pa == 0x00202000,
                   "huge: unmap split lost neighbor");
    }
    return true;
}


static bool test_root_lifecycle(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        const uint64_t va = 0x1000;
        const uint64_t pa = 0x12345000;
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        km_status_t status;

        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;

        status = km_pgtable_alloc_root(&table, format, &ops);
        TEST_CHECK(status == KM_OK, "root: alloc_root failed");
        TEST_CHECK(table.root_owned && table.root_pa != 0,
                   "root: ownership/root PA is wrong");
        TEST_CHECK((table.root_pa & (format->geometry->root_align - 1U)) == 0,
                   "root: allocated root is misaligned");
        TEST_CHECK(pool.live == 1, "root: alloc_root did not allocate one root");
        status = km_pgtable_map_page(&table, &ops, va, pa, &map_attrs);
        TEST_CHECK(status == KM_OK, "root: map under allocated root failed");
        TEST_CHECK(pool.live == 1U + format->geometry->levels - 1U,
                   "root: table allocation count is wrong");
        status = km_pgtable_destroy(&table, &ops);
        TEST_CHECK(status == KM_OK, "root: destroy failed");
        TEST_CHECK(pool.live == 0, "root: destroy leaked a table or root");
        TEST_CHECK(table.root_pa == 0 && !table.root_owned,
                   "root: owned root was not released");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "root: caller-owned init failed");
        status = km_pgtable_map_page(&table, &ops, va, pa, &map_attrs);
        TEST_CHECK(status == KM_OK, "root: map under caller root failed");
        status = km_pgtable_destroy(&table, &ops);
        TEST_CHECK(status == KM_OK, "root: caller-owned destroy failed");
        TEST_CHECK(pool.live == 0, "root: caller-owned destroy leaked tables");
        TEST_CHECK(table.root_pa != 0 && !table.root_owned,
                   "root: caller-owned root was removed");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "root: caller-owned root was not cleared");

        pool_reset(&pool);
        pool.fail_at = 1;
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_alloc_root(&table, format, &ops);
        TEST_CHECK(status == KM_ERR_NOMEM, "root: allocation failure was not reported");
        TEST_CHECK(pool.live == 0, "root: failed root allocation leaked a page");
        TEST_CHECK(pool.bad_frees == 0, "root: freed unknown table page");
    }
    return true;
}

static bool test_map_range(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    const uint64_t va = 0x1000;
    const uint64_t pa = 0x12345000;
    const uint64_t range_size = 4U * KM_PAGE_SIZE;

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        size_t live_before;
        size_t flush_before;
        km_status_t status;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-map: init failed");

        status = km_pgtable_map_range(&table, &ops, va, pa, range_size, &map_attrs);
        TEST_CHECK(status == KM_OK, "range-map: map_range failed");
        TEST_CHECK(pool.live == format->geometry->levels - 1U,
                   "range-map: table count is wrong");
        for (uint64_t off = 0; off < range_size; off += KM_PAGE_SIZE) {
            status = km_pgtable_walk(&table, va + off, &result);
            TEST_CHECK(status == KM_OK && result.mapped &&
                           result.pa == pa + off && result.level == 0,
                       "range-map: mapped page is wrong");
        }

        live_before = pool.live;
        flush_before = pool.flush_calls;
        status = km_pgtable_map_range(&table, &ops, va, pa, range_size, &map_attrs);
        TEST_CHECK(status == KM_ERR_BUSY, "range-map: existing range was not BUSY");
        TEST_CHECK(pool.live == live_before && pool.flush_calls == flush_before,
                   "range-map: conflict changed state");

        status = km_pgtable_unmap_range(&table, &ops, va, range_size);
        TEST_CHECK(status == KM_OK, "range-map: unmap_range failed");
        TEST_CHECK(pool.live == 0, "range-map: tables were not reclaimed");
        for (uint64_t off = 0; off < range_size; off += KM_PAGE_SIZE) {
            status = km_pgtable_walk(&table, va + off, &result);
            TEST_CHECK(status == KM_OK && !result.mapped,
                       "range-map: page still mapped after unmap_range");
        }
        status = km_pgtable_unmap_range(&table, &ops, va, range_size);
        TEST_CHECK(status == KM_OK, "range-map: absent range unmap failed");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-map: rollback init failed");
        pool.fail_at = format->geometry->levels;
        status = km_pgtable_map_range(&table, &ops, 0x1ff000, 0x40000000, 0x2000,
                                      &map_attrs);
        TEST_CHECK(status == KM_ERR_NOMEM, "range-map: injected failure was not reported");
        TEST_CHECK(pool.live == 0, "range-map: rollback leaked a table");
        status = km_pgtable_walk(&table, 0x1ff000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-map: rollback left first page mapped");
        status = km_pgtable_walk(&table, 0x200000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-map: rollback left second page mapped");

        pool.fail_at = 0;
        status = km_pgtable_map_range(&table, &ops, 0x1ff000, 0x40000000, 0x2000,
                                      &map_attrs);
        TEST_CHECK(status == KM_OK, "range-map: retry after rollback failed");
        status = km_pgtable_unmap_range(&table, &ops, 0x1ff000, 0x2000);
        TEST_CHECK(status == KM_OK && pool.live == 0,
                   "range-map: retry cleanup failed");
    }
    return true;
}

static bool test_unmap_range(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        size_t prebuild_live;
        km_status_t status;

        if (!format->geometry->level[1].can_leaf)
            continue;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: init failed");
        TEST_CHECK(build_2m_leaf(format, root, &ops), "range-unmap: build failed");
        prebuild_live = pool.live;

        status = km_pgtable_map_range(&table, &ops, 0x1000, 0x12345000,
                                      KM_PAGE_SIZE, &map_attrs);
        TEST_CHECK(status == KM_ERR_BUSY, "range-unmap: range-map over huge was not BUSY");
        TEST_CHECK(pool.live == prebuild_live && pool.flush_calls == 0,
                   "range-unmap: busy range-map changed state");

        status = km_pgtable_unmap_range(&table, &ops, 0x1000, 0x2000);
        TEST_CHECK(status == KM_OK, "range-unmap: partial unmap failed");
        TEST_CHECK(pool.live == prebuild_live + 1U,
                   "range-unmap: partial split table count is wrong");
        TEST_CHECK(pool.flush_calls == 2 && pool.flush_size == 0x200000,
                   "range-unmap: split TLB flush is wrong");
        status = km_pgtable_walk(&table, 0x1000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-unmap: target was not unmapped");
        status = km_pgtable_walk(&table, 0x2000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-unmap: second target was not unmapped");
        status = km_pgtable_walk(&table, 0x3000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 0 &&
                       result.pa == 0x00203000,
                   "range-unmap: neighbor mapping was not preserved");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: full init failed");
        TEST_CHECK(build_2m_leaf(format, root, &ops), "range-unmap: full build failed");
        status = km_pgtable_unmap_range(&table, &ops, 0, 0x200000);
        TEST_CHECK(status == KM_OK, "range-unmap: full huge unmap failed");
        TEST_CHECK(pool.live == 0, "range-unmap: full huge unmap leaked tables");
        status = km_pgtable_walk(&table, 0, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-unmap: full huge leaf still mapped");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: failure init failed");
        TEST_CHECK(build_2m_leaf(format, root, &ops), "range-unmap: failure build failed");
        prebuild_live = pool.live;
        pool.fail_at = pool.alloc_calls + 1U;
        status = km_pgtable_unmap_range(&table, &ops, 0x1000, KM_PAGE_SIZE);
        TEST_CHECK(status == KM_ERR_NOMEM, "range-unmap: split failure was not reported");
        TEST_CHECK(pool.live == prebuild_live && pool.flush_calls == 0,
                   "range-unmap: failed split changed state");
        status = km_pgtable_walk(&table, 0x1000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 1 &&
                       result.pa == 0x00201000,
                   "range-unmap: failed split lost the original mapping");
    }

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        size_t prebuild_live;
        km_status_t status;

        if (!format->geometry->level[2].can_leaf)
            continue;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: 1G init failed");
        TEST_CHECK(build_1g_leaf(format, root, &ops), "range-unmap: 1G build failed");
        prebuild_live = pool.live;
        pool.fail_at = pool.alloc_calls + 2U;
        status = km_pgtable_unmap_range(&table, &ops, 0x1000, KM_PAGE_SIZE);
        TEST_CHECK(status == KM_ERR_NOMEM, "range-unmap: 1G second split failure");
        TEST_CHECK(pool.live == prebuild_live && pool.flush_calls == 0,
                   "range-unmap: 1G rollback leaked/changed state");
        status = km_pgtable_walk(&table, 0x1000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 2 &&
                       result.pa == 0x40001000,
                   "range-unmap: 1G rollback lost original leaf");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: 1G success init failed");
        TEST_CHECK(build_1g_leaf(format, root, &ops), "range-unmap: 1G success build failed");
        prebuild_live = pool.live;
        status = km_pgtable_unmap_range(&table, &ops, 0x1000, KM_PAGE_SIZE);
        TEST_CHECK(status == KM_OK, "range-unmap: 1G partial unmap failed");
        TEST_CHECK(pool.live == prebuild_live + 2U,
                   "range-unmap: 1G split table count is wrong");
        TEST_CHECK(pool.flush_calls == 2 && pool.flush_size == 0x40000000,
                   "range-unmap: 1G split flush range is wrong");
        status = km_pgtable_walk(&table, 0x1000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-unmap: 1G target not cleared");
        status = km_pgtable_walk(&table, 0x2000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 0 &&
                       result.pa == 0x40002000,
                   "range-unmap: 1G neighbor not preserved");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: 1G full init failed");
        TEST_CHECK(build_1g_leaf(format, root, &ops), "range-unmap: 1G full build failed");
        status = km_pgtable_unmap_range(&table, &ops, 0, 0x40000000);
        TEST_CHECK(status == KM_OK && pool.live == 0,
                   "range-unmap: 1G full unmap failed/leaked");

        /* 跨 2M 边界：两侧都需拆分；第三次分配失败要回滚两次拆分。 */
        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: straddle init failed");
        TEST_CHECK(build_1g_leaf(format, root, &ops), "range-unmap: straddle build failed");
        prebuild_live = pool.live;
        pool.fail_at = pool.alloc_calls + 3U;
        status = km_pgtable_unmap_range(&table, &ops, 0x1ff000, 0x2000);
        TEST_CHECK(status == KM_ERR_NOMEM, "range-unmap: third split failure");
        TEST_CHECK(pool.live == prebuild_live && pool.flush_calls == 0,
                   "range-unmap: two-split rollback leaked/changed state");
        status = km_pgtable_walk(&table, 0x1ff000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 2 &&
                       result.pa == 0x401ff000,
                   "range-unmap: third split rollback lost 1G leaf");

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "range-unmap: straddle success init failed");
        TEST_CHECK(build_1g_leaf(format, root, &ops), "range-unmap: straddle success build failed");
        prebuild_live = pool.live;
        status = km_pgtable_unmap_range(&table, &ops, 0x1ff000, 0x2000);
        TEST_CHECK(status == KM_OK, "range-unmap: straddle unmap failed");
        TEST_CHECK(pool.live == prebuild_live + 3U,
                   "range-unmap: straddle split table count is wrong");
        TEST_CHECK(pool.flush_calls == 3 && pool.flush_size == 0x200000,
                   "range-unmap: straddle flush list is wrong");
        status = km_pgtable_walk(&table, 0x1ff000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-unmap: straddle first page not cleared");
        status = km_pgtable_walk(&table, 0x200000, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "range-unmap: straddle second page not cleared");
        status = km_pgtable_walk(&table, 0x1fe000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 0 &&
                       result.pa == 0x401fe000,
                   "range-unmap: straddle low neighbor lost");
        status = km_pgtable_walk(&table, 0x201000, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.level == 0 &&
                       result.pa == 0x40201000,
                   "range-unmap: straddle high neighbor lost");
    }
    return true;
}


static bool test_high_range(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    static const struct {
        const struct km_page_format *format;
        uint64_t va;
    } cases[] = {
        { &km_page_format_x86_64_4level, 0xffff800000001000ULL },
        { &km_page_format_aarch64_4k, 0xffff800000001000ULL },
        { &km_page_format_riscv64_sv39, 0xffffffc000001000ULL },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const struct km_page_format *format = cases[i].format;
        const uint64_t va = cases[i].va;
        const uint64_t pa = 0x12345000;
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        km_status_t status;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;
        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "high-range: init failed");
        status = km_pgtable_map_range(&table, &ops, va, pa, KM_PAGE_SIZE, &map_attrs);
        TEST_CHECK(status == KM_OK, "high-range: map_range failed");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && result.mapped && result.pa == pa,
                   "high-range: walk failed");
        status = km_pgtable_unmap_range(&table, &ops, va, KM_PAGE_SIZE);
        TEST_CHECK(status == KM_OK && pool.live == 0,
                   "high-range: unmap_range failed/leaked");
        status = km_pgtable_walk(&table, va, &result);
        TEST_CHECK(status == KM_OK && !result.mapped,
                   "high-range: high page still mapped");
    }
    return true;
}

static bool test_update_page(void)
{
    static uint64_t root[2048] KM_ALIGNED(16384);
    const uint64_t va = 0x1000;
    const uint64_t absent_va = 0x9000;
    const uint64_t pa1 = 0x12345000;
    const uint64_t pa2 = 0x22345000;

    for (size_t f = 0; f < sizeof(all_formats) / sizeof(all_formats[0]); f++) {
        const struct km_page_format *format = all_formats[f];
        struct test_pool pool;
        struct km_pgtable_page_ops ops;
        struct km_pgtable table;
        struct km_pgtable_walk_result result;
        km_status_t status;

        memset(root, 0, sizeof(root));
        pool_reset(&pool);
        ops.ctx = &pool;
        ops.alloc_table = pool_alloc;
        ops.free_table = pool_free;
        ops.flush_tlb = pool_flush;

        status = km_pgtable_init(&table, format, km_host_virt_to_phys(root));
        TEST_CHECK(status == KM_OK, "update: pgtable init failed");
        status = km_pgtable_map_page(&table, &ops, va, pa1, &map_attrs);
        TEST_CHECK(status == KM_OK, "update: initial map failed");
        TEST_CHECK(pool.flush_calls == 1, "update: initial map flush count wrong");

        status = km_pgtable_update_page(&table, &ops, va, pa2, &map_attrs);
        TEST_CHECK(status == KM_OK, "update: update_page failed");
        TEST_CHECK(pool.flush_calls == 3,
                   "update: BBM update should flush twice");
        status = km_pgtable_walk(&table, va + 0x34, &result);
        TEST_CHECK(status == KM_OK && result.mapped,
                   "update: walk after update failed");
        TEST_CHECK(result.pa == pa2 + 0x34, "update: new PA not visible");

        status = km_pgtable_update_page(&table, &ops, absent_va, pa1, &map_attrs);
        TEST_CHECK(status == KM_ERR_NOT_ALLOCATED,
                   "update: absent target was not NOT_ALLOCATED");
        TEST_CHECK(pool.flush_calls == 3,
                   "update: failed update flushed TLB");

        status = km_pgtable_unmap_page(&table, &ops, va);
        TEST_CHECK(status == KM_OK && pool.live == 0,
                   "update: cleanup after update failed");
    }
    return true;
}

void pgtable_tests_run(void)
{
    test_run("pgtable.formats", test_formats);
    test_run("pgtable.x86_64", test_x86);
    test_run("pgtable.aarch64", test_aarch64);
    test_run("pgtable.riscv64-sv39", test_riscv_sv39);
    test_run("pgtable.riscv64-sv39x4", test_riscv_sv39x4);
    test_run("pgtable.x86-ept", test_x86_ept);
    test_run("pgtable.aarch64-stage2", test_aarch64_stage2);
    test_run("pgtable.invalid", test_invalid);
    test_run("pgtable.map-unmap", test_map_unmap);
    test_run("pgtable.map-rollback", test_map_rollback);
    test_run("pgtable.huge-split", test_huge_split);
    test_run("pgtable.root-lifecycle", test_root_lifecycle);
    test_run("pgtable.map-range", test_map_range);
    test_run("pgtable.unmap-range", test_unmap_range);
    test_run("pgtable.high-range", test_high_range);
    test_run("pgtable.update-page", test_update_page);
}
