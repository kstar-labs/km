/* SPDX-License-Identifier: MIT */

#include "km/pgtable.h"

#include "km/host.h"

/*
 * 通用 page walk。核心不包含任何 PML4/PUD/Sv39 位定义或索引宏：
 * 每级的 shift / index bits 来自 geometry，页项语义来自后端 decode。
 */

static bool geometry_valid(const struct km_page_geometry *geometry)
{
    if (geometry == NULL)
        return false;
    if (geometry->levels == 0 || geometry->levels > KM_PGTABLE_MAX_LEVELS)
        return false;
    if (geometry->entry_bits != 64U)
        return false;
    if (geometry->root_bytes == 0 || geometry->root_align == 0)
        return false;
    if ((geometry->root_align & (geometry->root_align - 1U)) != 0)
        return false;

    for (unsigned level = 0; level < geometry->levels; level++) {
        const struct km_page_level *desc = &geometry->level[level];

        if (desc->index_bits == 0 || desc->index_bits > 32U)
            return false;
        if (desc->index_shift >= 64U ||
            (unsigned)desc->index_shift + (unsigned)desc->index_bits > 64U)
            return false;
        if (level > 0) {
            unsigned prev_top = (unsigned)geometry->level[level - 1U].index_shift +
                                (unsigned)geometry->level[level - 1U].index_bits;

            if (desc->index_shift != prev_top)
                return false;
        }
    }
    return true;
}

static uint64_t level_index(const struct km_page_level *level, uint64_t va)
{
    uint64_t mask = ((uint64_t)1U << level->index_bits) - 1U;

    return (va >> level->index_shift) & mask;
}

km_status_t km_pgtable_init(struct km_pgtable *table, const struct km_page_format *format,
                            uint64_t root_pa)
{
    if (table == NULL || format == NULL || format->geometry == NULL || format->ops == NULL)
        return KM_ERR_INVALID;
    if (format->ops->decode == NULL || format->ops->encode == NULL ||
        format->ops->validate_va == NULL)
        return KM_ERR_INVALID;
    if (!geometry_valid(format->geometry))
        return KM_ERR_INVALID;
    if (format->geometry->root_align != 0 &&
        (root_pa & (format->geometry->root_align - 1U)) != 0)
        return KM_ERR_ALIGN;

    table->format = format;
    table->root_pa = root_pa;
    return KM_OK;
}

km_status_t km_pgtable_walk(const struct km_pgtable *table, uint64_t va,
                            struct km_pgtable_walk_result *out)
{
    const struct km_page_geometry *geometry;
    const struct km_page_backend_ops *ops;
    uint64_t table_pa;
    unsigned level;

    if (table == NULL || out == NULL || table->format == NULL ||
        table->format->geometry == NULL || table->format->ops == NULL ||
        table->format->ops->decode == NULL || table->format->ops->validate_va == NULL)
        return KM_ERR_INVALID;

    out->mapped = false;
    out->pa = 0;
    out->leaf_pa = 0;
    out->va_base = 0;
    out->leaf_size = 0;
    out->level = 0;
    out->attrs.read = false;
    out->attrs.write = false;
    out->attrs.execute = false;
    out->attrs.user = false;
    out->attrs.global = false;
    out->attrs.accessed = false;
    out->attrs.dirty = false;

    geometry = table->format->geometry;
    ops = table->format->ops;
    if (geometry->levels == 0 || geometry->levels > KM_PGTABLE_MAX_LEVELS)
        return KM_ERR_INVALID;
    if (ops->validate_va(geometry, va) != KM_OK)
        return KM_ERR_INVALID;
    if (table->root_pa == 0)
        return KM_ERR_INVALID;
    if ((table->root_pa & (geometry->root_align - 1U)) != 0)
        return KM_ERR_INVALID;

    table_pa = table->root_pa;
    level = geometry->levels;

    while (level > 0) {
        unsigned current = level - 1U;
        uint64_t *entries;
        uint64_t index;
        uint64_t entry;
        struct km_pte_decoded decoded;

        entries = (uint64_t *)km_host_phys_to_virt(table_pa);
        if (entries == NULL)
            return KM_ERR_INVALID;

        index = level_index(&geometry->level[current], va);
        entry = entries[index];
        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        decoded.attrs.read = false;
        decoded.attrs.write = false;
        decoded.attrs.execute = false;
        decoded.attrs.user = false;
        decoded.attrs.global = false;
        decoded.attrs.accessed = false;
        decoded.attrs.dirty = false;

        if (ops->decode(geometry, entry, current, &decoded) != KM_OK)
            return KM_ERR_INVALID;

        if (decoded.kind == KM_PTE_ABSENT)
            return KM_OK;

        if (decoded.kind == KM_PTE_TABLE) {
            uint64_t page_size = (uint64_t)1U << geometry->page_shift;

            if (current == 0)
                return KM_ERR_INVALID;
            if (decoded.pa == 0 || (decoded.pa & (page_size - 1U)) != 0)
                return KM_ERR_INVALID;
            table_pa = decoded.pa;
            level--;
            continue;
        }

        if (decoded.kind == KM_PTE_LEAF) {
            uint64_t leaf_size;
            uint64_t offset;

            if (!geometry->level[current].can_leaf)
                return KM_ERR_INVALID;
            leaf_size = (uint64_t)1U << geometry->level[current].index_shift;
            if (decoded.pa == 0 || (decoded.pa & (leaf_size - 1U)) != 0)
                return KM_ERR_INVALID;
            offset = va & (leaf_size - 1U);

            out->mapped = true;
            out->leaf_pa = decoded.pa;
            out->leaf_size = leaf_size;
            out->va_base = va & ~(leaf_size - 1U);
            out->pa = decoded.pa + offset;
            out->level = current;
            out->attrs = decoded.attrs;
            return KM_OK;
        }

        return KM_ERR_INVALID;
    }

    return KM_ERR_INVALID;
}
