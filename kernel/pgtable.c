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

/* ── map/unmap：页表页分配、清零、回滚、大页拆分 ─────────────── */

struct pg_undo {
    uint64_t *entry;
    uint64_t old_entry;
    uint64_t child_pa;
    size_t child_bytes;
};

struct pg_child {
    uint64_t pa;
    uint64_t *ptr;
    size_t bytes;
    uint64_t table_entry;
};

static uint64_t base_page_bytes(const struct km_page_geometry *geometry)
{
    return (uint64_t)1U << geometry->page_shift;
}

static size_t table_bytes_for(const struct km_page_geometry *geometry, unsigned level)
{
    return ((size_t)1U << geometry->level[level].index_bits) * sizeof(uint64_t);
}

static void zero_table_bytes(void *ptr, size_t bytes)
{
    uint8_t *p = (uint8_t *)ptr;

    while (bytes-- > 0)
        *p++ = 0;
}

static bool table_is_empty(const uint64_t *table, const struct km_page_geometry *geometry,
                           unsigned level)
{
    size_t count = (size_t)1U << geometry->level[level].index_bits;

    for (size_t i = 0; i < count; i++) {
        if (table[i] != 0)
            return false;
    }
    return true;
}

static bool modify_args_valid(const struct km_pgtable *table,
                              const struct km_pgtable_page_ops *pages)
{
    if (table == NULL || table->format == NULL || table->format->geometry == NULL ||
        table->format->ops == NULL || table->format->ops->decode == NULL ||
        table->format->ops->validate_va == NULL)
        return false;
    if (!geometry_valid(table->format->geometry))
        return false;
    if (table->root_pa == 0 ||
        (table->root_pa & (table->format->geometry->root_align - 1U)) != 0)
        return false;
    if (pages == NULL || pages->alloc_table == NULL || pages->free_table == NULL)
        return false;
    return true;
}

static km_status_t allocate_table(const struct km_page_geometry *geometry,
                                  const struct km_pgtable_page_ops *pages, unsigned level,
                                  struct pg_child *child)
{
    uint64_t align = base_page_bytes(geometry);
    uint64_t pa = 0;
    uint64_t *ptr;
    size_t bytes = table_bytes_for(geometry, level);
    km_status_t status;

    status = pages->alloc_table(pages->ctx, bytes, (size_t)align, &pa);
    if (status != KM_OK)
        return status;
    if (pa == 0 || (pa & (align - 1U)) != 0) {
        pages->free_table(pages->ctx, pa, bytes);
        return KM_ERR_INVALID;
    }
    ptr = (uint64_t *)km_host_phys_to_virt(pa);
    if (ptr == NULL) {
        pages->free_table(pages->ctx, pa, bytes);
        return KM_ERR_INVALID;
    }
    zero_table_bytes(ptr, bytes);
    child->pa = pa;
    child->ptr = ptr;
    child->bytes = bytes;
    child->table_entry = 0;
    return KM_OK;
}

static void rollback_undo(const struct km_pgtable_page_ops *pages, struct pg_undo *undo,
                          size_t count)
{
    while (count > 0) {
        const struct pg_undo *step = &undo[--count];

        *step->entry = step->old_entry;
        pages->free_table(pages->ctx, step->child_pa, step->child_bytes);
    }
}

/*
 * 把一个 level 层的大叶项拆成 level-1 层的完整表。返回可安装的父表项和
 * 新表信息；父表项本身不改，调用者记录 undo 后再替换。
 */
static km_status_t split_leaf(const struct km_page_geometry *geometry,
                              const struct km_page_backend_ops *ops,
                              const struct km_pgtable_page_ops *pages, unsigned level,
                              const struct km_pte_decoded *leaf, struct pg_child *child)
{
    uint64_t child_leaf_size;
    uint64_t parent_leaf_size;
    size_t count;
    km_status_t status;

    if (level == 0 || !geometry->level[level - 1U].can_leaf)
        return KM_ERR_INVALID;
    count = (size_t)1U << geometry->level[level - 1U].index_bits;
    child_leaf_size = (uint64_t)1U << geometry->level[level - 1U].index_shift;
    parent_leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
    if (count == 0 || (uint64_t)count * child_leaf_size != parent_leaf_size)
        return KM_ERR_INVALID;

    status = allocate_table(geometry, pages, level - 1U, child);
    if (status != KM_OK)
        return status;

    for (size_t i = 0; i < count; i++) {
        uint64_t leaf_entry;
        uint64_t pa = leaf->pa + (uint64_t)i * child_leaf_size;

        status = ops->encode(geometry, level - 1U, KM_PTE_LEAF, pa, &leaf->attrs,
                             &leaf_entry);
        if (status != KM_OK) {
            pages->free_table(pages->ctx, child->pa, child->bytes);
            return status;
        }
        child->ptr[i] = leaf_entry;
    }

    status = ops->encode(geometry, level, KM_PTE_TABLE, child->pa, NULL, &child->table_entry);
    if (status != KM_OK) {
        pages->free_table(pages->ctx, child->pa, child->bytes);
        return status;
    }
    return KM_OK;
}

static void note_split_flush(uint64_t va, const struct km_page_geometry *geometry,
                             unsigned level, uint64_t *flush_va, uint64_t *flush_size)
{
    uint64_t leaf_size = (uint64_t)1U << geometry->level[level].index_shift;

    if (leaf_size > *flush_size) {
        *flush_size = leaf_size;
        *flush_va = va & ~(leaf_size - 1U);
    }
}

static km_status_t map_page_impl(const struct km_pgtable *table,
                                 const struct km_pgtable_page_ops *pages,
                                 uint64_t va, uint64_t pa,
                                 const struct km_pte_attrs *attrs)
{
    const struct km_page_geometry *geometry = table->format->geometry;
    const struct km_page_backend_ops *ops = table->format->ops;
    uint64_t base_page = base_page_bytes(geometry);
    uint64_t leaf_entry;
    uint64_t flush_va = va;
    uint64_t flush_size = base_page;
    uint64_t *current_table;
    unsigned level;
    struct pg_undo undo[KM_PGTABLE_MAX_LEVELS];
    size_t undo_count = 0;
    km_status_t status;

    if (!modify_args_valid(table, pages) || attrs == NULL)
        return KM_ERR_INVALID;
    if (ops->encode == NULL)
        return KM_ERR_INVALID;
    if ((va & (base_page - 1U)) != 0 || (pa & (base_page - 1U)) != 0)
        return KM_ERR_ALIGN;
    if (ops->validate_va(geometry, va) != KM_OK)
        return KM_ERR_INVALID;

    /* 先验证目标页编码；这样后续阶段不会在已拆分/已建表后再因页项失败。 */
    status = ops->encode(geometry, 0, KM_PTE_LEAF, pa, attrs, &leaf_entry);
    if (status != KM_OK)
        return status;

    current_table = (uint64_t *)km_host_phys_to_virt(table->root_pa);
    if (current_table == NULL)
        return KM_ERR_INVALID;
    level = geometry->levels - 1U;

    for (;;) {
        uint64_t *entry_ptr = &current_table[level_index(&geometry->level[level], va)];
        uint64_t entry = *entry_ptr;
        struct km_pte_decoded decoded;
        uint64_t child_pa;

        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        if (ops->decode(geometry, entry, level, &decoded) != KM_OK)
            goto fail_invalid;

        if (decoded.kind == KM_PTE_ABSENT) {
            if (level == 0) {
                *entry_ptr = leaf_entry;
                break;
            }
            {
                struct pg_child child;
                struct pg_undo *undo_step;

                status = allocate_table(geometry, pages, level - 1U, &child);
                if (status != KM_OK)
                    goto fail_status;
                status = ops->encode(geometry, level, KM_PTE_TABLE, child.pa, NULL,
                                     &child.table_entry);
                if (status != KM_OK) {
                    pages->free_table(pages->ctx, child.pa, child.bytes);
                    goto fail_status;
                }
                if (undo_count >= KM_PGTABLE_MAX_LEVELS) {
                    pages->free_table(pages->ctx, child.pa, child.bytes);
                    goto fail_invalid;
                }
                undo_step = &undo[undo_count++];
                undo_step->entry = entry_ptr;
                undo_step->old_entry = entry;
                undo_step->child_pa = child.pa;
                undo_step->child_bytes = child.bytes;
                *entry_ptr = child.table_entry;
                current_table = child.ptr;
                level--;
                continue;
            }
        }

        if (decoded.kind == KM_PTE_TABLE) {
            if (level == 0)
                goto fail_invalid;
            child_pa = decoded.pa;
            if ((child_pa & (base_page - 1U)) != 0)
                goto fail_invalid;
            current_table = (uint64_t *)km_host_phys_to_virt(child_pa);
            if (current_table == NULL)
                goto fail_invalid;
            level--;
            continue;
        }

        if (decoded.kind == KM_PTE_LEAF) {
            if (level == 0) {
                if (undo_count == 0) {
                    rollback_undo(pages, undo, undo_count);
                    return KM_ERR_BUSY;
                }
                *entry_ptr = leaf_entry;
                break;
            }
            {
                struct pg_child child;
                struct pg_undo *undo_step;

                status = split_leaf(geometry, ops, pages, level, &decoded, &child);
                if (status != KM_OK)
                    goto fail_status;
                if (undo_count >= KM_PGTABLE_MAX_LEVELS) {
                    pages->free_table(pages->ctx, child.pa, child.bytes);
                    goto fail_invalid;
                }
                undo_step = &undo[undo_count++];
                undo_step->entry = entry_ptr;
                undo_step->old_entry = entry;
                undo_step->child_pa = child.pa;
                undo_step->child_bytes = child.bytes;
                *entry_ptr = child.table_entry;
                note_split_flush(va, geometry, level, &flush_va, &flush_size);
                current_table = child.ptr;
                level--;
                continue;
            }
        }

        goto fail_invalid;
    }

    if (pages->flush_tlb != NULL)
        pages->flush_tlb(pages->ctx, flush_va, flush_size);
    return KM_OK;

fail_invalid:
    rollback_undo(pages, undo, undo_count);
    return KM_ERR_INVALID;

fail_status:
    rollback_undo(pages, undo, undo_count);
    return status;
}

static km_status_t unmap_page_impl(const struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages, uint64_t va)
{
    const struct km_page_geometry *geometry = table->format->geometry;
    const struct km_page_backend_ops *ops = table->format->ops;
    uint64_t base_page = base_page_bytes(geometry);
    uint64_t flush_va = va;
    uint64_t flush_size = base_page;
    uint64_t *tables[KM_PGTABLE_MAX_LEVELS];
    uint64_t table_pas[KM_PGTABLE_MAX_LEVELS];
    unsigned indexes[KM_PGTABLE_MAX_LEVELS];
    struct pg_undo undo[KM_PGTABLE_MAX_LEVELS];
    size_t undo_count = 0;
    uint64_t *current_table;
    unsigned level;
    km_status_t status;

    if (!modify_args_valid(table, pages) || ops->encode == NULL)
        return KM_ERR_INVALID;
    if ((va & (base_page - 1U)) != 0)
        return KM_ERR_ALIGN;
    if (ops->validate_va(geometry, va) != KM_OK)
        return KM_ERR_INVALID;

    current_table = (uint64_t *)km_host_phys_to_virt(table->root_pa);
    if (current_table == NULL)
        return KM_ERR_INVALID;
    level = geometry->levels - 1U;
    tables[level] = current_table;
    table_pas[level] = table->root_pa;

    for (;;) {
        unsigned index = level_index(&geometry->level[level], va);
        uint64_t entry = current_table[index];
        struct km_pte_decoded decoded;

        indexes[level] = index;
        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        if (ops->decode(geometry, entry, level, &decoded) != KM_OK)
            goto fail_invalid;

        if (decoded.kind == KM_PTE_ABSENT) {
            rollback_undo(pages, undo, undo_count);
            return KM_ERR_NOT_ALLOCATED;
        }

        if (decoded.kind == KM_PTE_TABLE) {
            uint64_t child_pa = decoded.pa;

            if (level == 0 || (child_pa & (base_page - 1U)) != 0)
                goto fail_invalid;
            current_table = (uint64_t *)km_host_phys_to_virt(child_pa);
            if (current_table == NULL)
                goto fail_invalid;
            level--;
            tables[level] = current_table;
            table_pas[level] = child_pa;
            continue;
        }

        if (decoded.kind == KM_PTE_LEAF) {
            if (level == 0) {
                current_table[index] = 0;
                break;
            }
            {
                struct pg_child child;
                struct pg_undo *undo_step;

                status = split_leaf(geometry, ops, pages, level, &decoded, &child);
                if (status != KM_OK)
                    goto fail_status;
                if (undo_count >= KM_PGTABLE_MAX_LEVELS) {
                    pages->free_table(pages->ctx, child.pa, child.bytes);
                    goto fail_invalid;
                }
                undo_step = &undo[undo_count++];
                undo_step->entry = &current_table[index];
                undo_step->old_entry = entry;
                undo_step->child_pa = child.pa;
                undo_step->child_bytes = child.bytes;
                current_table[index] = child.table_entry;
                note_split_flush(va, geometry, level, &flush_va, &flush_size);
                level--;
                tables[level] = child.ptr;
                table_pas[level] = child.pa;
                current_table = child.ptr;
                continue;
            }
        }

        goto fail_invalid;
    }

    /* 先让 TLB 失效，再释放不再需要的表页。 */
    if (pages->flush_tlb != NULL)
        pages->flush_tlb(pages->ctx, flush_va, flush_size);

    for (unsigned l = 0; l + 1U < geometry->levels; l++) {
        if (!table_is_empty(tables[l], geometry, l))
            break;
        pages->free_table(pages->ctx, table_pas[l], table_bytes_for(geometry, l));
        tables[l + 1U][indexes[l + 1U]] = 0;
    }
    return KM_OK;

fail_invalid:
    rollback_undo(pages, undo, undo_count);
    return KM_ERR_INVALID;

fail_status:
    rollback_undo(pages, undo, undo_count);
    return status;
}

km_status_t km_pgtable_map_page(struct km_pgtable *table,
                                const struct km_pgtable_page_ops *pages,
                                uint64_t va, uint64_t pa,
                                const struct km_pte_attrs *attrs)
{
    if (table == NULL)
        return KM_ERR_INVALID;
    return map_page_impl(table, pages, va, pa, attrs);
}

km_status_t km_pgtable_unmap_page(struct km_pgtable *table,
                                  const struct km_pgtable_page_ops *pages,
                                  uint64_t va)
{
    if (table == NULL)
        return KM_ERR_INVALID;
    return unmap_page_impl(table, pages, va);
}
