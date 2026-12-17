/* SPDX-License-Identifier: MIT */

#include "km/backends/x86_64.h"

/* x86_64 4-level PTE 位布局（avatar-next include/arch/x86_64/mmu.h）。 */
#define X86_PTE_PRESENT  (1ULL << 0)
#define X86_PTE_WRITABLE (1ULL << 1)
#define X86_PTE_USER     (1ULL << 2)
#define X86_PTE_ACCESSED (1ULL << 5)
#define X86_PTE_DIRTY    (1ULL << 6)
#define X86_PTE_HUGE     (1ULL << 7)
#define X86_PTE_GLOBAL   (1ULL << 8)
#define X86_PTE_NX       (1ULL << 63)
#define X86_PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

static const struct km_page_geometry x86_geometry = {
    .levels = 4,
    .page_shift = 12,
    .entry_bits = 64,
    .va_bits = 48,
    .root_bytes = 4096,
    .root_align = 4096,
    .level = {
        { .index_shift = 12, .index_bits = 9, .can_leaf = true },  /* PT */
        { .index_shift = 21, .index_bits = 9, .can_leaf = true },  /* PD */
        { .index_shift = 30, .index_bits = 9, .can_leaf = true },  /* PDPT */
        { .index_shift = 39, .index_bits = 9, .can_leaf = false }, /* PML4 */
    },
};

static void decode_attrs(uint64_t entry, struct km_pte_attrs *attrs)
{
    attrs->read = true;
    attrs->write = (entry & X86_PTE_WRITABLE) != 0;
    attrs->execute = (entry & X86_PTE_NX) == 0;
    attrs->user = (entry & X86_PTE_USER) != 0;
    attrs->global = (entry & X86_PTE_GLOBAL) != 0;
    attrs->accessed = (entry & X86_PTE_ACCESSED) != 0;
    attrs->dirty = (entry & X86_PTE_DIRTY) != 0;
}

static km_status_t x86_decode(const struct km_page_geometry *geometry, uint64_t entry,
                              unsigned level, struct km_pte_decoded *out)
{
    uint64_t leaf_size;

    if (geometry == NULL || out == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    *out = (struct km_pte_decoded){ 0 };
    out->kind = KM_PTE_ABSENT;

    if ((entry & X86_PTE_PRESENT) == 0)
        return KM_OK;

    if (level == 0) {
        out->kind = KM_PTE_LEAF;
    } else if ((entry & X86_PTE_HUGE) != 0) {
        out->kind = KM_PTE_LEAF;
    } else {
        out->kind = KM_PTE_TABLE;
        out->pa = entry & X86_PTE_ADDR_MASK;
        return KM_OK;
    }

    if (!geometry->level[level].can_leaf)
        return KM_ERR_INVALID;

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    out->pa = (entry & X86_PTE_ADDR_MASK) & ~(leaf_size - 1U);
    decode_attrs(entry, &out->attrs);
    return KM_OK;
}

static km_status_t x86_encode(const struct km_page_geometry *geometry, unsigned level,
                              enum km_pte_kind kind, uint64_t pa,
                              const struct km_pte_attrs *attrs, uint64_t *out_entry)
{
    uint64_t leaf_size;
    uint64_t flags;

    if (geometry == NULL || out_entry == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    if ((pa & ~X86_PTE_ADDR_MASK) != 0)
        return KM_ERR_INVALID;

    if (kind == KM_PTE_TABLE) {
        if (level == 0 || (pa & 0xFFFU) != 0)
            return KM_ERR_INVALID;
        /* avatar 的 table entry 带 present/writable/user。 */
        *out_entry = (pa & X86_PTE_ADDR_MASK) | X86_PTE_PRESENT |
                     X86_PTE_WRITABLE | X86_PTE_USER;
        return KM_OK;
    }

    if (kind != KM_PTE_LEAF || attrs == NULL || !geometry->level[level].can_leaf)
        return KM_ERR_INVALID;
    if (!attrs->read)
        return KM_ERR_INVALID; /* x86 leaf 的 present 总是可读 */

    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    if ((pa & (leaf_size - 1U)) != 0)
        return KM_ERR_INVALID;

    flags = X86_PTE_PRESENT;
    if (attrs->write)
        flags |= X86_PTE_WRITABLE;
    if (attrs->user)
        flags |= X86_PTE_USER;
    if (!attrs->execute)
        flags |= X86_PTE_NX;
    if (attrs->global)
        flags |= X86_PTE_GLOBAL;
    if (attrs->accessed)
        flags |= X86_PTE_ACCESSED;
    if (attrs->dirty)
        flags |= X86_PTE_DIRTY;
    if (level > 0)
        flags |= X86_PTE_HUGE;

    *out_entry = (pa & X86_PTE_ADDR_MASK) | flags;
    return KM_OK;
}

static km_status_t x86_validate_va(const struct km_page_geometry *geometry, uint64_t va)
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

static const struct km_page_backend_ops x86_ops = {
    .decode = x86_decode,
    .encode = x86_encode,
    .validate_va = x86_validate_va,
};

const struct km_page_format km_page_format_x86_64_4level = {
    .name = "x86_64-4level",
    .geometry = &x86_geometry,
    .ops = &x86_ops,
};


/* ── x86_64 EPT（guest physical -> host physical）──────────────── */

#define EPT_READ   (1ULL << 0)
#define EPT_WRITE  (1ULL << 1)
#define EPT_EXEC   (1ULL << 2)
#define EPT_LARGE  (1ULL << 7)
#define EPT_MT_WB  (6ULL << 3)
#define EPT_RWX    (EPT_READ | EPT_WRITE | EPT_EXEC)

static const struct km_page_geometry ept_geometry = {
    .levels = 4,
    .page_shift = 12,
    .entry_bits = 64,
    .va_bits = 48,
    .root_bytes = 4096,
    .root_align = 4096,
    .level = {
        { .index_shift = 12, .index_bits = 9, .can_leaf = true },
        { .index_shift = 21, .index_bits = 9, .can_leaf = true },
        { .index_shift = 30, .index_bits = 9, .can_leaf = true },
        { .index_shift = 39, .index_bits = 9, .can_leaf = false },
    },
};

static km_status_t ept_decode(const struct km_page_geometry *geometry, uint64_t entry,
                              unsigned level, struct km_pte_decoded *out)
{
    uint64_t leaf_size;

    if (geometry == NULL || out == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    *out = (struct km_pte_decoded){ 0 };
    out->kind = KM_PTE_ABSENT;

    if ((entry & EPT_RWX) == 0)
        return KM_OK;

    if (level == 0) {
        out->kind = KM_PTE_LEAF;
    } else if ((entry & EPT_LARGE) != 0) {
        out->kind = KM_PTE_LEAF;
    } else {
        out->kind = KM_PTE_TABLE;
        out->pa = entry & X86_PTE_ADDR_MASK;
        return KM_OK;
    }

    if (!geometry->level[level].can_leaf)
        return KM_ERR_INVALID;
    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    out->pa = (entry & X86_PTE_ADDR_MASK) & ~(leaf_size - 1U);
    out->attrs.read = (entry & EPT_READ) != 0;
    out->attrs.write = (entry & EPT_WRITE) != 0;
    out->attrs.execute = (entry & EPT_EXEC) != 0;
    return KM_OK;
}

static km_status_t ept_encode(const struct km_page_geometry *geometry, unsigned level,
                              enum km_pte_kind kind, uint64_t pa,
                              const struct km_pte_attrs *attrs, uint64_t *out_entry)
{
    uint64_t leaf_size;

    if (geometry == NULL || out_entry == NULL || level >= geometry->levels)
        return KM_ERR_INVALID;
    if ((pa & ~X86_PTE_ADDR_MASK) != 0 || (pa & 0xFFFU) != 0)
        return KM_ERR_INVALID;

    if (kind == KM_PTE_TABLE) {
        if (level == 0)
            return KM_ERR_INVALID;
        *out_entry = (pa & X86_PTE_ADDR_MASK) | EPT_RWX;
        return KM_OK;
    }

    if (kind != KM_PTE_LEAF || attrs == NULL || !geometry->level[level].can_leaf)
        return KM_ERR_INVALID;
    if (!attrs->read && !attrs->write && !attrs->execute)
        return KM_ERR_INVALID;
    leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    if ((pa & (leaf_size - 1U)) != 0)
        return KM_ERR_INVALID;

    *out_entry = (pa & X86_PTE_ADDR_MASK) | EPT_MT_WB;
    if (attrs->read)
        *out_entry |= EPT_READ;
    if (attrs->write)
        *out_entry |= EPT_WRITE;
    if (attrs->execute)
        *out_entry |= EPT_EXEC;
    if (level > 0)
        *out_entry |= EPT_LARGE;
    return KM_OK;
}

static km_status_t ept_validate_va(const struct km_page_geometry *geometry, uint64_t va)
{
    if (geometry == NULL || geometry->va_bits == 0 || geometry->va_bits >= 64U)
        return KM_ERR_INVALID;
    if ((va >> geometry->va_bits) != 0)
        return KM_ERR_INVALID;
    return KM_OK;
}

static const struct km_page_backend_ops ept_ops = {
    .decode = ept_decode,
    .encode = ept_encode,
    .validate_va = ept_validate_va,
};

const struct km_page_format km_page_format_x86_64_ept = {
    .name = "x86_64-ept-4level",
    .geometry = &ept_geometry,
    .ops = &ept_ops,
};
