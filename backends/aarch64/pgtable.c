/* SPDX-License-Identifier: MIT */

#include "km/backends/aarch64.h"

/* AArch64 4 KiB granule 描述符位（avatar-next include/arch/aarch64/mmu.h）。 */
#define A64_PTE_VALID  (1ULL << 0)
#define A64_PTE_TABLE  (1ULL << 1)
#define A64_PTE_AP_EL0 (1ULL << 6)
#define A64_PTE_AP_RO  (1ULL << 7)
#define A64_PTE_SH     (3ULL << 8)
#define A64_PTE_AF     (1ULL << 10)
#define A64_PTE_NG     (1ULL << 11)
#define A64_PTE_DBM    (1ULL << 51)
#define A64_PTE_PXN    (1ULL << 53)
#define A64_PTE_UXN    (1ULL << 54)
#define A64_PTE_ADDR_MASK 0x0000FFFFFFFFF000ULL
#define A64_ATTR_IDX_NORMAL (1ULL << 2)

static const struct km_page_geometry aarch64_geometry = {
    .levels = 4,
    .page_shift = 12,
    .entry_bits = 64,
    .va_bits = 48,
    .root_bytes = 4096,
    .root_align = 4096,
    .level = {
        { .index_shift = 12, .index_bits = 9, .can_leaf = true },  /* L3: 4K */
        { .index_shift = 21, .index_bits = 9, .can_leaf = true },  /* L2: 2M block */
        { .index_shift = 30, .index_bits = 9, .can_leaf = true },  /* L1: 1G block */
        { .index_shift = 39, .index_bits = 9, .can_leaf = false }, /* L0: table only */
    },
};

static km_status_t aarch64_decode(const struct km_page_geometry *geometry, uint64_t entry,
                                  unsigned level, struct km_pte_decoded *out)
{
    uint64_t leaf_size;

    if (geometry == NULL || out == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    *out = (struct km_pte_decoded){ 0 };
    out->kind = KM_PTE_ABSENT;

    if ((entry & A64_PTE_VALID) == 0)
        return KM_OK;

    if (level == 0) {
        /* 最低层是 page descriptor，类型位必须是 11。 */
        if ((entry & A64_PTE_TABLE) == 0)
            return KM_ERR_INVALID;
        out->kind = KM_PTE_LEAF;
    } else if ((entry & A64_PTE_TABLE) != 0) {
        out->kind = KM_PTE_TABLE;
        out->pa = entry & A64_PTE_ADDR_MASK;
        return KM_OK;
    } else {
        out->kind = KM_PTE_LEAF;
    }

    if (!geometry->level[level].can_leaf)
        return KM_ERR_INVALID;

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    out->pa = (entry & A64_PTE_ADDR_MASK) & ~(leaf_size - 1U);
    out->attrs.read = true;
    out->attrs.write = (entry & A64_PTE_AP_RO) == 0;
    out->attrs.user = (entry & A64_PTE_AP_EL0) != 0;
    out->attrs.execute = out->attrs.user ? ((entry & A64_PTE_UXN) == 0)
                                         : ((entry & A64_PTE_PXN) == 0);
    out->attrs.global = (entry & A64_PTE_NG) == 0;
    out->attrs.accessed = (entry & A64_PTE_AF) != 0;
    out->attrs.dirty = (entry & A64_PTE_DBM) != 0;
    return KM_OK;
}

static km_status_t aarch64_encode(const struct km_page_geometry *geometry, unsigned level,
                                  enum km_pte_kind kind, uint64_t pa,
                                  const struct km_pte_attrs *attrs, uint64_t *out_entry)
{
    uint64_t leaf_size;
    uint64_t flags;

    if (geometry == NULL || out_entry == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    if ((pa & ~A64_PTE_ADDR_MASK) != 0)
        return KM_ERR_INVALID;

    if (kind == KM_PTE_TABLE) {
        if (level == 0 || (pa & 0xFFFU) != 0)
            return KM_ERR_INVALID;
        *out_entry = (pa & A64_PTE_ADDR_MASK) | A64_PTE_VALID | A64_PTE_TABLE;
        return KM_OK;
    }

    if (kind != KM_PTE_LEAF || attrs == NULL || !geometry->level[level].can_leaf)
        return KM_ERR_INVALID;
    if (!attrs->read)
        return KM_ERR_INVALID; /* AArch64 stage-1 没有通用的 read-disable */

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    if ((pa & (leaf_size - 1U)) != 0)
        return KM_ERR_INVALID;

    flags = A64_PTE_VALID | A64_PTE_SH | A64_PTE_AF | A64_ATTR_IDX_NORMAL;
    if (level == 0)
        flags |= A64_PTE_TABLE; /* page descriptor: bits[1:0] = 11 */
    if (attrs->user)
        flags |= A64_PTE_AP_EL0;
    if (!attrs->write)
        flags |= A64_PTE_AP_RO;
    if (!attrs->global)
        flags |= A64_PTE_NG;
    if (attrs->dirty)
        flags |= A64_PTE_DBM;
    if (!attrs->execute) {
        flags |= A64_PTE_PXN | A64_PTE_UXN;
    } else if (attrs->user) {
        flags |= A64_PTE_PXN;
    } else {
        flags |= A64_PTE_UXN;
    }

    *out_entry = (pa & A64_PTE_ADDR_MASK) | flags;
    return KM_OK;
}

static km_status_t aarch64_validate_va(const struct km_page_geometry *geometry, uint64_t va)
{
    uint64_t high;
    uint64_t top_mask;

    if (geometry == NULL || geometry->va_bits == 0 || geometry->va_bits >= 64U)
        return KM_ERR_INVALID;
    high = va >> (geometry->va_bits - 1U);
    top_mask = ~(uint64_t)0 >> (geometry->va_bits - 1U);
    if (high != 0 && high != top_mask)
        return KM_ERR_INVALID;
    return KM_OK;
}

static const struct km_page_backend_ops aarch64_ops = {
    .decode = aarch64_decode,
    .encode = aarch64_encode,
    .validate_va = aarch64_validate_va,
};

const struct km_page_format km_page_format_aarch64_4k = {
    .name = "aarch64-4k",
    .geometry = &aarch64_geometry,
    .ops = &aarch64_ops,
};


/* ── AArch64 stage-2（IPA -> PA，avatar 的 3 级 L1/L2/L3 配置）──── */

#define S2_VALID  (1ULL << 0)
#define S2_TABLE  (1ULL << 1)
#define S2_PAGE   (3ULL << 0)
#define S2_AF     (1ULL << 10)
#define S2_SH     (3ULL << 8)
#define S2_MATTR_NORM (0xFULL << 2)
#define S2_XN     (1ULL << 54)
#define S2_AP_RO  (1ULL << 6)
#define S2_AP_RW  (3ULL << 6)

static const struct km_page_geometry aarch64_stage2_geometry = {
    .levels = 3,
    .page_shift = 12,
    .entry_bits = 64,
    .va_bits = 32,
    .root_bytes = 4096,
    .root_align = 4096,
    .level = {
        { .index_shift = 12, .index_bits = 9, .can_leaf = true },  /* L3 page */
        { .index_shift = 21, .index_bits = 9, .can_leaf = false }, /* L2 table only */
        { .index_shift = 30, .index_bits = 2, .can_leaf = false }, /* L1 root, 4 entries */
    },
};

static km_status_t aarch64_stage2_decode(const struct km_page_geometry *geometry,
                                         uint64_t entry, unsigned level,
                                         struct km_pte_decoded *out)
{
    uint64_t leaf_size;

    if (geometry == NULL || out == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    *out = (struct km_pte_decoded){ 0 };
    out->kind = KM_PTE_ABSENT;

    if ((entry & S2_VALID) == 0)
        return KM_OK;

    if (level == 0) {
        if ((entry & S2_TABLE) == 0)
            return KM_ERR_INVALID;
        out->kind = KM_PTE_LEAF;
    } else if ((entry & S2_TABLE) != 0) {
        out->kind = KM_PTE_TABLE;
        out->pa = entry & A64_PTE_ADDR_MASK;
        return KM_OK;
    } else {
        return KM_ERR_INVALID;
    }

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    out->pa = (entry & A64_PTE_ADDR_MASK) & ~(leaf_size - 1U);
    out->attrs.read = (entry & S2_AP_RO) != 0;
    out->attrs.write = (entry & (1ULL << 7)) != 0;
    out->attrs.execute = (entry & S2_XN) == 0;
    out->attrs.user = false;
    out->attrs.global = false;
    out->attrs.accessed = (entry & S2_AF) != 0;
    out->attrs.dirty = false;
    return KM_OK;
}

static km_status_t aarch64_stage2_encode(const struct km_page_geometry *geometry,
                                         unsigned level, enum km_pte_kind kind,
                                         uint64_t pa, const struct km_pte_attrs *attrs,
                                         uint64_t *out_entry)
{
    uint64_t leaf_size;
    uint64_t flags;

    if (geometry == NULL || out_entry == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    if ((pa & ~A64_PTE_ADDR_MASK) != 0 || (pa & 0xFFFU) != 0)
        return KM_ERR_INVALID;

    if (kind == KM_PTE_TABLE) {
        if (level == 0)
            return KM_ERR_INVALID;
        *out_entry = (pa & A64_PTE_ADDR_MASK) | S2_VALID | S2_TABLE;
        return KM_OK;
    }

    if (kind != KM_PTE_LEAF || attrs == NULL || !geometry->level[level].can_leaf)
        return KM_ERR_INVALID;
    if (!attrs->read)
        return KM_ERR_INVALID;
    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    if ((pa & (leaf_size - 1U)) != 0)
        return KM_ERR_INVALID;

    flags = S2_VALID | S2_PAGE | S2_AF | S2_SH | S2_MATTR_NORM;
    flags |= attrs->write ? S2_AP_RW : S2_AP_RO;
    if (!attrs->execute)
        flags |= S2_XN;
    *out_entry = (pa & A64_PTE_ADDR_MASK) | flags;
    return KM_OK;
}

static km_status_t aarch64_stage2_validate_va(const struct km_page_geometry *geometry,
                                               uint64_t va)
{
    if (geometry == NULL || geometry->va_bits == 0 || geometry->va_bits >= 64U)
        return KM_ERR_INVALID;
    if ((va >> geometry->va_bits) != 0)
        return KM_ERR_INVALID;
    return KM_OK;
}

static const struct km_page_backend_ops aarch64_stage2_ops = {
    .decode = aarch64_stage2_decode,
    .encode = aarch64_stage2_encode,
    .validate_va = aarch64_stage2_validate_va,
};

const struct km_page_format km_page_format_aarch64_stage2 = {
    .name = "aarch64-stage2-l1l2l3",
    .geometry = &aarch64_stage2_geometry,
    .ops = &aarch64_stage2_ops,
};
