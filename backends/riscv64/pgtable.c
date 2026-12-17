/* SPDX-License-Identifier: MIT */

#include "km/backends/riscv64.h"

/* RISC-V Sv39 PTE 位和 PPN 布局（avatar-next include/arch/riscv64/pte.h）。 */
#define RV_PTE_V (1ULL << 0)
#define RV_PTE_R (1ULL << 1)
#define RV_PTE_W (1ULL << 2)
#define RV_PTE_X (1ULL << 3)
#define RV_PTE_U (1ULL << 4)
#define RV_PTE_G (1ULL << 5)
#define RV_PTE_A (1ULL << 6)
#define RV_PTE_D (1ULL << 7)
#define RV_PTE_PPN_SHIFT 10
#define RV_PTE_PPN_MASK ((1ULL << 44) - 1U)

static const struct km_page_geometry riscv_sv39_geometry = {
    .levels = 3,
    .page_shift = 12,
    .entry_bits = 64,
    .va_bits = 39,
    .root_bytes = 4096,
    .root_align = 4096,
    .level = {
        { .index_shift = 12, .index_bits = 9, .can_leaf = true },
        { .index_shift = 21, .index_bits = 9, .can_leaf = true },
        { .index_shift = 30, .index_bits = 9, .can_leaf = true },
    },
};

static const struct km_page_geometry riscv_sv39x4_geometry = {
    .levels = 3,
    .page_shift = 12,
    .entry_bits = 64,
    .va_bits = 41,
    .root_bytes = 16384,
    .root_align = 16384,
    .level = {
        { .index_shift = 12, .index_bits = 9, .can_leaf = true },
        { .index_shift = 21, .index_bits = 9, .can_leaf = true },
        { .index_shift = 30, .index_bits = 11, .can_leaf = true },
    },
};

static uint64_t riscv_ppn(uint64_t entry)
{
    return (entry >> RV_PTE_PPN_SHIFT) & RV_PTE_PPN_MASK;
}

static km_status_t riscv_decode(const struct km_page_geometry *geometry, uint64_t entry,
                                unsigned level, struct km_pte_decoded *out)
{
    uint64_t pa;
    uint64_t leaf_size;

    if (geometry == NULL || out == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    *out = (struct km_pte_decoded){ 0 };
    out->kind = KM_PTE_ABSENT;

    if ((entry & RV_PTE_V) == 0)
        return KM_OK;

    if ((entry & (RV_PTE_R | RV_PTE_W | RV_PTE_X)) == 0) {
        out->kind = KM_PTE_TABLE;
        out->pa = riscv_ppn(entry) << 12U;
        return KM_OK;
    }

    if ((entry & RV_PTE_W) != 0 && (entry & RV_PTE_R) == 0)
        return KM_ERR_INVALID;
    if (!geometry->level[level].can_leaf)
        return KM_ERR_INVALID;

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    pa = riscv_ppn(entry) << 12U;
    if ((pa & (leaf_size - 1U)) != 0)
        return KM_ERR_INVALID;
    out->kind = KM_PTE_LEAF;
    out->pa = pa;
    out->attrs.read = (entry & RV_PTE_R) != 0;
    out->attrs.write = (entry & RV_PTE_W) != 0;
    out->attrs.execute = (entry & RV_PTE_X) != 0;
    out->attrs.user = (entry & RV_PTE_U) != 0;
    out->attrs.global = (entry & RV_PTE_G) != 0;
    out->attrs.accessed = (entry & RV_PTE_A) != 0;
    out->attrs.dirty = (entry & RV_PTE_D) != 0;
    return KM_OK;
}

static km_status_t riscv_encode(const struct km_page_geometry *geometry, unsigned level,
                                enum km_pte_kind kind, uint64_t pa,
                                const struct km_pte_attrs *attrs, uint64_t *out_entry)
{
    uint64_t ppn;
    uint64_t leaf_size;
    uint64_t flags;

    if (geometry == NULL || out_entry == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    if ((pa & ((1ULL << 12U) - 1U)) != 0)
        return KM_ERR_INVALID;
    ppn = pa >> 12U;
    if (ppn > RV_PTE_PPN_MASK)
        return KM_ERR_INVALID;

    if (kind == KM_PTE_TABLE) {
        if (level == 0)
            return KM_ERR_INVALID;
        *out_entry = (ppn << RV_PTE_PPN_SHIFT) | RV_PTE_V;
        return KM_OK;
    }

    if (kind != KM_PTE_LEAF || attrs == NULL || !geometry->level[level].can_leaf)
        return KM_ERR_INVALID;
    if (attrs->write && !attrs->read)
        return KM_ERR_INVALID;
    if (!attrs->read && !attrs->write && !attrs->execute)
        return KM_ERR_INVALID;

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    if ((pa & (leaf_size - 1U)) != 0)
        return KM_ERR_INVALID;

    flags = RV_PTE_V;
    if (attrs->read)
        flags |= RV_PTE_R;
    if (attrs->write)
        flags |= RV_PTE_W;
    if (attrs->execute)
        flags |= RV_PTE_X;
    if (attrs->user)
        flags |= RV_PTE_U;
    if (attrs->global)
        flags |= RV_PTE_G;
    if (attrs->accessed)
        flags |= RV_PTE_A;
    if (attrs->dirty)
        flags |= RV_PTE_D;
    *out_entry = (ppn << RV_PTE_PPN_SHIFT) | flags;
    return KM_OK;
}

static km_status_t riscv_validate_sv39(const struct km_page_geometry *geometry, uint64_t va)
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

static km_status_t riscv_validate_gstage(const struct km_page_geometry *geometry, uint64_t va)
{
    if (geometry == NULL || geometry->va_bits == 0 || geometry->va_bits >= 64U)
        return KM_ERR_INVALID;
    if ((va >> geometry->va_bits) != 0)
        return KM_ERR_INVALID;
    return KM_OK;
}

static const struct km_page_backend_ops riscv_ops = {
    .decode = riscv_decode,
    .encode = riscv_encode,
    .validate_va = riscv_validate_sv39,
};

static const struct km_page_backend_ops riscv_gstage_ops = {
    .decode = riscv_decode,
    .encode = riscv_encode,
    .validate_va = riscv_validate_gstage,
};

const struct km_page_format km_page_format_riscv64_sv39 = {
    .name = "riscv64-sv39",
    .geometry = &riscv_sv39_geometry,
    .ops = &riscv_ops,
};

const struct km_page_format km_page_format_riscv64_sv39x4 = {
    .name = "riscv64-sv39x4-gstage",
    .geometry = &riscv_sv39x4_geometry,
    .ops = &riscv_gstage_ops,
};
