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
    table->root_owned = false;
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

static km_status_t update_page_impl(const struct km_pgtable *table,
                                    const struct km_pgtable_page_ops *pages,
                                    uint64_t va, uint64_t pa,
                                    const struct km_pte_attrs *attrs)
{
    const struct km_page_geometry *geometry = table->format->geometry;
    const struct km_page_backend_ops *ops = table->format->ops;
    uint64_t base_page = base_page_bytes(geometry);
    uint64_t new_entry;
    uint64_t *current_table;
    unsigned level;
    km_status_t status;

    if (!modify_args_valid(table, pages) || attrs == NULL)
        return KM_ERR_INVALID;
    if (ops->encode == NULL)
        return KM_ERR_INVALID;
    if ((va & (base_page - 1U)) != 0 || (pa & (base_page - 1U)) != 0)
        return KM_ERR_ALIGN;
    if (ops->validate_va(geometry, va) != KM_OK)
        return KM_ERR_INVALID;

    /* 修改前校验并编码新叶项，保证清除旧项后不会再失败。 */
    status = ops->encode(geometry, 0, KM_PTE_LEAF, pa, attrs, &new_entry);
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

        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        if (ops->decode(geometry, entry, level, &decoded) != KM_OK)
            return KM_ERR_INVALID;

        if (decoded.kind == KM_PTE_ABSENT)
            return KM_ERR_NOT_ALLOCATED;

        if (decoded.kind == KM_PTE_TABLE) {
            if (level == 0 || decoded.pa == 0 ||
                (decoded.pa & (base_page - 1U)) != 0)
                return KM_ERR_INVALID;
            current_table = (uint64_t *)km_host_phys_to_virt(decoded.pa);
            if (current_table == NULL)
                return KM_ERR_INVALID;
            level--;
            continue;
        }

        if (decoded.kind == KM_PTE_LEAF) {
            if (level != 0)
                return KM_ERR_BUSY;

            /* break：先让旧翻译失效，再安装新叶项。 */
            *entry_ptr = 0;
            if (pages->flush_tlb != NULL)
                pages->flush_tlb(pages->ctx, va, base_page);

            /* make：安装新叶项并刷新当前 CPU 的 TLB 视图。 */
            *entry_ptr = new_entry;
            if (pages->flush_tlb != NULL)
                pages->flush_tlb(pages->ctx, va, base_page);
            return KM_OK;
        }

        return KM_ERR_INVALID;
    }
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

km_status_t km_pgtable_update_page(struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t va, uint64_t pa,
                                   const struct km_pte_attrs *attrs)
{
    if (table == NULL)
        return KM_ERR_INVALID;
    return update_page_impl(table, pages, va, pa, attrs);
}

/* ── 根表生命周期 ─────────────────────────────────────────── */

static bool format_ops_valid(const struct km_page_format *format)
{
    if (format == NULL || format->geometry == NULL || format->ops == NULL)
        return false;
    if (format->ops->decode == NULL || format->ops->validate_va == NULL)
        return false;
    return geometry_valid(format->geometry);
}

km_status_t km_pgtable_alloc_root(struct km_pgtable *table,
                                  const struct km_page_format *format,
                                  const struct km_pgtable_page_ops *pages)
{
    const struct km_page_geometry *geometry;
    uint64_t root_pa = 0;
    uint64_t *root;
    km_status_t status;

    if (table == NULL || !format_ops_valid(format))
        return KM_ERR_INVALID;
    if (format->ops->encode == NULL || pages == NULL ||
        pages->alloc_table == NULL || pages->free_table == NULL)
        return KM_ERR_INVALID;

    geometry = format->geometry;
    status = pages->alloc_table(pages->ctx, (size_t)geometry->root_bytes,
                                (size_t)geometry->root_align, &root_pa);
    if (status != KM_OK)
        return status;
    if (root_pa == 0 || (root_pa & (geometry->root_align - 1U)) != 0) {
        pages->free_table(pages->ctx, root_pa, (size_t)geometry->root_bytes);
        return KM_ERR_INVALID;
    }
    root = (uint64_t *)km_host_phys_to_virt(root_pa);
    if (root == NULL) {
        pages->free_table(pages->ctx, root_pa, (size_t)geometry->root_bytes);
        return KM_ERR_INVALID;
    }
    zero_table_bytes(root, (size_t)geometry->root_bytes);

    table->format = format;
    table->root_pa = root_pa;
    table->root_owned = true;
    return KM_OK;
}

static km_status_t destroy_entries(const struct km_page_geometry *geometry,
                                   const struct km_page_backend_ops *ops,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t *table, unsigned level)
{
    size_t count = (size_t)1U << geometry->level[level].index_bits;
    uint64_t base_page = base_page_bytes(geometry);
    km_status_t status;

    for (size_t i = 0; i < count; i++) {
        uint64_t entry = table[i];
        struct km_pte_decoded decoded;

        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        status = ops->decode(geometry, entry, level, &decoded);
        if (status != KM_OK)
            return status;

        if (decoded.kind == KM_PTE_ABSENT)
            continue;
        if (decoded.kind == KM_PTE_LEAF) {
            table[i] = 0;
            continue;
        }
        if (decoded.kind != KM_PTE_TABLE || level == 0)
            return KM_ERR_INVALID;
        if (decoded.pa == 0 || (decoded.pa & (base_page - 1U)) != 0)
            return KM_ERR_INVALID;
        {
            uint64_t *child = (uint64_t *)km_host_phys_to_virt(decoded.pa);
            if (child == NULL)
                return KM_ERR_INVALID;
            status = destroy_entries(geometry, ops, pages, child, level - 1U);
            if (status != KM_OK)
                return status;
            pages->free_table(pages->ctx, decoded.pa,
                              table_bytes_for(geometry, level - 1U));
            table[i] = 0;
        }
    }
    return KM_OK;
}

km_status_t km_pgtable_destroy(struct km_pgtable *table,
                               const struct km_pgtable_page_ops *pages)
{
    const struct km_page_geometry *geometry;
    uint64_t *root;
    km_status_t status;

    if (table == NULL || !format_ops_valid(table->format))
        return KM_ERR_INVALID;
    if (pages == NULL || pages->free_table == NULL)
        return KM_ERR_INVALID;
    geometry = table->format->geometry;
    if (table->root_pa == 0 ||
        (table->root_pa & (geometry->root_align - 1U)) != 0)
        return KM_ERR_INVALID;
    root = (uint64_t *)km_host_phys_to_virt(table->root_pa);
    if (root == NULL)
        return KM_ERR_INVALID;

    status = destroy_entries(geometry, table->format->ops, pages, root,
                             geometry->levels - 1U);
    if (status != KM_OK)
        return status;

    if (table->root_owned) {
        pages->free_table(pages->ctx, table->root_pa,
                          (size_t)geometry->root_bytes);
        table->root_pa = 0;
        table->root_owned = false;
    } else {
        zero_table_bytes(root, (size_t)geometry->root_bytes);
    }
    return KM_OK;
}

/* ── 范围 map/unmap ───────────────────────────────────────── */

static km_status_t validate_base_range(const struct km_page_geometry *geometry,
                                       const struct km_page_backend_ops *ops,
                                       uint64_t va, uint64_t size)
{
    uint64_t base_page = base_page_bytes(geometry);
    uint64_t end;

    if (size == 0 || (size & (base_page - 1U)) != 0 || (va & (base_page - 1U)) != 0)
        return KM_ERR_INVALID;
    if (size > ~(uint64_t)0 - va)
        return KM_ERR_INVALID;
    end = va + size;
    for (uint64_t pa = va; pa < end; pa += base_page) {
        if (ops->validate_va(geometry, pa) != KM_OK)
            return KM_ERR_INVALID;
    }
    return KM_OK;
}

km_status_t km_pgtable_map_range(struct km_pgtable *table,
                                 const struct km_pgtable_page_ops *pages,
                                 uint64_t va, uint64_t pa, uint64_t size,
                                 const struct km_pte_attrs *attrs)
{
    const struct km_page_geometry *geometry;
    const struct km_page_backend_ops *ops;
    uint64_t base_page;
    uint64_t offset;
    uint64_t end;
    km_status_t status;

    if (!modify_args_valid(table, pages) || attrs == NULL)
        return KM_ERR_INVALID;
    geometry = table->format->geometry;
    ops = table->format->ops;
    if (ops->encode == NULL)
        return KM_ERR_INVALID;
    base_page = base_page_bytes(geometry);
    if (size == 0)
        return KM_ERR_INVALID;
    if ((size & (base_page - 1U)) != 0 || (va & (base_page - 1U)) != 0 ||
        (pa & (base_page - 1U)) != 0)
        return KM_ERR_ALIGN;
    if (size > ~(uint64_t)0 - va || size > ~(uint64_t)0 - pa)
        return KM_ERR_INVALID;
    status = validate_base_range(geometry, ops, va, size);
    if (status != KM_OK)
        return status;

    end = va + size;
    for (uint64_t probe = va; probe < end; probe += base_page) {
        struct km_pgtable_walk_result result;

        status = km_pgtable_walk(table, probe, &result);
        if (status != KM_OK)
            return status;
        if (result.mapped)
            return KM_ERR_BUSY;
    }

    for (offset = 0; offset < size; offset += base_page) {
        status = km_pgtable_map_page(table, pages, va + offset, pa + offset, attrs);
        if (status != KM_OK) {
            for (uint64_t undo = 0; undo < offset; undo += base_page) {
                (void)km_pgtable_unmap_page(table, pages, va + undo);
            }
            return status;
        }
    }
    return KM_OK;
}

struct pg_path {
    uint64_t *tables[KM_PGTABLE_MAX_LEVELS];
    unsigned indexes[KM_PGTABLE_MAX_LEVELS];
    unsigned leaf_level;
    struct km_pte_decoded leaf;
    bool mapped;
};

struct pg_split_flush {
    uint64_t va;
    uint64_t size;
};

/* 找到 va 所在的叶项；不拆分、不修改页表。 */
static km_status_t find_leaf_path(const struct km_pgtable *table,
                                  const struct km_page_geometry *geometry,
                                  const struct km_page_backend_ops *ops, uint64_t va,
                                  struct pg_path *path)
{
    uint64_t table_pa = table->root_pa;
    uint64_t *entries;
    int level;

    path->mapped = false;
    entries = (uint64_t *)km_host_phys_to_virt(table_pa);
    if (entries == NULL)
        return KM_ERR_INVALID;

    for (level = (int)geometry->levels - 1; level >= 0; level--) {
        unsigned index = level_index(&geometry->level[level], va);
        uint64_t entry = entries[index];
        struct km_pte_decoded decoded;

        path->tables[level] = entries;
        path->indexes[level] = index;
        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        if (ops->decode(geometry, entry, (unsigned)level, &decoded) != KM_OK)
            return KM_ERR_INVALID;
        if (decoded.kind == KM_PTE_ABSENT)
            return KM_OK;
        if (decoded.kind == KM_PTE_TABLE) {
            uint64_t base_page = base_page_bytes(geometry);

            if (level == 0 || decoded.pa == 0 ||
                (decoded.pa & (base_page - 1U)) != 0)
                return KM_ERR_INVALID;
            table_pa = decoded.pa;
            entries = (uint64_t *)km_host_phys_to_virt(table_pa);
            if (entries == NULL)
                return KM_ERR_INVALID;
            continue;
        }
        if (decoded.kind == KM_PTE_LEAF) {
            uint64_t leaf_size;

            if (!geometry->level[level].can_leaf)
                return KM_ERR_INVALID;
            leaf_size = (uint64_t)1U << geometry->level[level].index_shift;
            if (decoded.pa == 0 || (decoded.pa & (leaf_size - 1U)) != 0)
                return KM_ERR_INVALID;
            path->leaf = decoded;
            path->leaf_level = (unsigned)level;
            path->mapped = true;
            return KM_OK;
        }
        return KM_ERR_INVALID;
    }
    return KM_OK;
}

/* 把 path 指向的大叶一路拆到 level 0；失败时由调用者 rollback_undo。 */
static km_status_t split_path_to_base(const struct km_pgtable *table,
                                      const struct km_pgtable_page_ops *pages,
                                      uint64_t va, struct pg_path *path,
                                      struct pg_undo *undo, size_t undo_cap,
                                      size_t *undo_count)
{
    const struct km_page_geometry *geometry = table->format->geometry;
    const struct km_page_backend_ops *ops = table->format->ops;

    while (path->leaf_level > 0) {
        unsigned level = path->leaf_level;
        uint64_t *entry_ptr = &path->tables[level][path->indexes[level]];
        struct pg_child child;
        struct km_pte_decoded child_leaf;
        unsigned child_level = level - 1U;
        unsigned index;
        km_status_t status;

        if (*undo_count >= undo_cap)
            return KM_ERR_CAPACITY;
        status = split_leaf(geometry, ops, pages, level, &path->leaf, &child);
        if (status != KM_OK)
            return status;
        undo[*undo_count].entry = entry_ptr;
        undo[*undo_count].old_entry = *entry_ptr;
        undo[*undo_count].child_pa = child.pa;
        undo[*undo_count].child_bytes = child.bytes;
        (*undo_count)++;
        *entry_ptr = child.table_entry;

        path->tables[child_level] = child.ptr;
        index = level_index(&geometry->level[child_level], va);
        path->indexes[child_level] = index;
        child_leaf.kind = KM_PTE_ABSENT;
        child_leaf.pa = 0;
        if (ops->decode(geometry, child.ptr[index], child_level, &child_leaf) != KM_OK ||
            child_leaf.kind != KM_PTE_LEAF)
            return KM_ERR_INVALID;
        path->leaf = child_leaf;
        path->leaf_level = child_level;
    }
    return KM_OK;
}

static bool leaf_fully_in_range(uint64_t base, uint64_t size, uint64_t start,
                                uint64_t end)
{
    if (base >= end)
        return false;
    return base >= start && size <= end - base;
}

static bool range_low_bits(const struct km_page_geometry *geometry, uint64_t va,
                           uint64_t size, uint64_t *low_start, uint64_t *low_end)
{
    uint64_t limit;
    uint64_t low;

    if (geometry->va_bits == 0 || geometry->va_bits >= 64U)
        return false;
    limit = (uint64_t)1U << geometry->va_bits;
    low = va & (limit - 1U);
    if (size > limit - low)
        return false;
    *low_start = low;
    *low_end = low + size;
    return true;
}

/* 验证 range 内所有相交的叶项都已完整包含在 range 中（大页边界）。 */
static km_status_t validate_cover(const struct km_page_geometry *geometry,
                                  const struct km_page_backend_ops *ops,
                                  uint64_t *table, unsigned level,
                                  uint64_t block_base, uint64_t start, uint64_t end)
{
    uint64_t entry_size = (uint64_t)1U << geometry->level[level].index_shift;
    uint64_t table_span = entry_size << geometry->level[level].index_bits;
    uint64_t table_end = block_base + table_span;
    uint64_t lo, hi;
    unsigned first, last;

    lo = start > block_base ? start : block_base;
    hi = end < table_end ? end : table_end;
    if (lo >= hi)
        return KM_OK;
    first = (unsigned)((lo - block_base) >> geometry->level[level].index_shift);
    last = (unsigned)((hi - 1U - block_base) >> geometry->level[level].index_shift);

    for (unsigned i = first; i <= last; i++) {
        uint64_t entry = table[i];
        uint64_t entry_base = block_base + (uint64_t)i * entry_size;
        struct km_pte_decoded decoded;
        km_status_t status;

        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        status = ops->decode(geometry, entry, level, &decoded);
        if (status != KM_OK)
            return status;
        if (decoded.kind == KM_PTE_ABSENT)
            continue;
        if (decoded.kind == KM_PTE_TABLE) {
            uint64_t *child;
            uint64_t base_page = base_page_bytes(geometry);

            if (level == 0 || decoded.pa == 0 ||
                (decoded.pa & (base_page - 1U)) != 0)
                return KM_ERR_INVALID;
            child = (uint64_t *)km_host_phys_to_virt(decoded.pa);
            if (child == NULL)
                return KM_ERR_INVALID;
            status = validate_cover(geometry, ops, child, level - 1U, entry_base,
                                    start, end);
            if (status != KM_OK)
                return status;
            continue;
        }
        if (decoded.kind == KM_PTE_LEAF) {
            uint64_t leaf_size = entry_size;

            if (!geometry->level[level].can_leaf ||
                decoded.pa == 0 || (decoded.pa & (leaf_size - 1U)) != 0)
                return KM_ERR_INVALID;
            if (!leaf_fully_in_range(entry_base, leaf_size, start, end))
                return KM_ERR_INVALID;
            continue;
        }
        return KM_ERR_INVALID;
    }
    return KM_OK;
}

/* 清掉 range 中完整覆盖的叶项；表页暂不释放。 */
static km_status_t clear_cover(const struct km_page_geometry *geometry,
                               const struct km_page_backend_ops *ops,
                               uint64_t *table, unsigned level, uint64_t block_base,
                               uint64_t start, uint64_t end, bool *cleared)
{
    uint64_t entry_size = (uint64_t)1U << geometry->level[level].index_shift;
    uint64_t table_span = entry_size << geometry->level[level].index_bits;
    uint64_t table_end = block_base + table_span;
    uint64_t lo, hi;
    unsigned first, last;

    lo = start > block_base ? start : block_base;
    hi = end < table_end ? end : table_end;
    if (lo >= hi)
        return KM_OK;
    first = (unsigned)((lo - block_base) >> geometry->level[level].index_shift);
    last = (unsigned)((hi - 1U - block_base) >> geometry->level[level].index_shift);

    for (unsigned i = first; i <= last; i++) {
        uint64_t entry = table[i];
        uint64_t entry_base = block_base + (uint64_t)i * entry_size;
        struct km_pte_decoded decoded;
        km_status_t status;

        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        status = ops->decode(geometry, entry, level, &decoded);
        if (status != KM_OK)
            return status;
        if (decoded.kind == KM_PTE_ABSENT)
            continue;
        if (decoded.kind == KM_PTE_TABLE) {
            uint64_t *child;

            if (level == 0)
                return KM_ERR_INVALID;
            child = (uint64_t *)km_host_phys_to_virt(decoded.pa);
            if (child == NULL)
                return KM_ERR_INVALID;
            status = clear_cover(geometry, ops, child, level - 1U, entry_base,
                                 start, end, cleared);
            if (status != KM_OK)
                return status;
            continue;
        }
        if (decoded.kind == KM_PTE_LEAF) {
            if (!geometry->level[level].can_leaf ||
                !leaf_fully_in_range(entry_base, entry_size, start, end))
                return KM_ERR_INVALID;
            table[i] = 0;
            *cleared = true;
            continue;
        }
        return KM_ERR_INVALID;
    }
    return KM_OK;
}

/* 回收 range 路径上变空的中间表；不触碰叶页。 */
static km_status_t sweep_empty_range(const struct km_page_geometry *geometry,
                                     const struct km_page_backend_ops *ops,
                                     const struct km_pgtable_page_ops *pages,
                                     uint64_t *table, unsigned level,
                                     uint64_t block_base, uint64_t start,
                                     uint64_t end)
{
    uint64_t entry_size = (uint64_t)1U << geometry->level[level].index_shift;
    uint64_t table_span = entry_size << geometry->level[level].index_bits;
    uint64_t table_end = block_base + table_span;
    uint64_t lo, hi;
    unsigned first, last;

    lo = start > block_base ? start : block_base;
    hi = end < table_end ? end : table_end;
    if (lo >= hi)
        return KM_OK;
    first = (unsigned)((lo - block_base) >> geometry->level[level].index_shift);
    last = (unsigned)((hi - 1U - block_base) >> geometry->level[level].index_shift);

    for (unsigned i = first; i <= last; i++) {
        uint64_t entry = table[i];
        uint64_t entry_base = block_base + (uint64_t)i * entry_size;
        struct km_pte_decoded decoded;
        km_status_t status;

        decoded.kind = KM_PTE_ABSENT;
        decoded.pa = 0;
        status = ops->decode(geometry, entry, level, &decoded);
        if (status != KM_OK)
            return status;
        if (decoded.kind != KM_PTE_TABLE)
            continue;
        if (level == 0)
            return KM_ERR_INVALID;
        {
            uint64_t *child = (uint64_t *)km_host_phys_to_virt(decoded.pa);

            if (child == NULL)
                return KM_ERR_INVALID;
            status = sweep_empty_range(geometry, ops, pages, child, level - 1U,
                                       entry_base, start, end);
            if (status != KM_OK)
                return status;
            if (table_is_empty(child, geometry, level - 1U)) {
                pages->free_table(pages->ctx, decoded.pa,
                                  table_bytes_for(geometry, level - 1U));
                table[i] = 0;
            }
        }
    }
    return KM_OK;
}

km_status_t km_pgtable_unmap_range(struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t va, uint64_t size)
{
    const struct km_page_geometry *geometry;
    const struct km_page_backend_ops *ops;
    struct pg_undo undo[3U * KM_PGTABLE_MAX_LEVELS];
    struct pg_split_flush split_flush[2];
    size_t undo_count = 0;
    size_t split_flush_count = 0;
    uint64_t range_end;
    uint64_t low_start = 0;
    uint64_t low_end = 0;
    struct pg_path path;
    bool cleared = false;
    km_status_t status;

    if (!modify_args_valid(table, pages))
        return KM_ERR_INVALID;
    geometry = table->format->geometry;
    ops = table->format->ops;
    if (ops->encode == NULL)
        return KM_ERR_INVALID;
    if (size == 0)
        return KM_ERR_INVALID;
    if ((size & (base_page_bytes(geometry) - 1U)) != 0 ||
        (va & (base_page_bytes(geometry) - 1U)) != 0)
        return KM_ERR_ALIGN;
    if (size > ~(uint64_t)0 - va)
        return KM_ERR_INVALID;
    status = validate_base_range(geometry, ops, va, size);
    if (status != KM_OK)
        return status;
    range_end = va + size;
    if (!range_low_bits(geometry, va, size, &low_start, &low_end))
        return KM_ERR_INVALID;

    /* 只拆两个边界所在的（部分覆盖的）大页；中间完全覆盖的大页不动。 */
    status = find_leaf_path(table, geometry, ops, va, &path);
    if (status != KM_OK)
        return status;
    if (path.mapped) {
        uint64_t leaf_size = (uint64_t)1U << geometry->level[path.leaf_level].index_shift;
        uint64_t leaf_base = va & ~(leaf_size - 1U);

        if (!leaf_fully_in_range(leaf_base, leaf_size, va, range_end)) {
            if (split_flush_count >= sizeof(split_flush) / sizeof(split_flush[0])) {
                status = KM_ERR_CAPACITY;
                goto rollback;
            }
            split_flush[split_flush_count].va = leaf_base;
            split_flush[split_flush_count].size = leaf_size;
            split_flush_count++;
            status = split_path_to_base(table, pages, va, &path, undo,
                                        sizeof(undo) / sizeof(undo[0]), &undo_count);
            if (status != KM_OK)
                goto rollback;
        }
    }

    status = find_leaf_path(table, geometry, ops, range_end - 1U, &path);
    if (status != KM_OK)
        goto rollback;
    if (path.mapped) {
        uint64_t leaf_size = (uint64_t)1U << geometry->level[path.leaf_level].index_shift;
        uint64_t leaf_base = (range_end - 1U) & ~(leaf_size - 1U);

        if (!leaf_fully_in_range(leaf_base, leaf_size, va, range_end)) {
            if (split_flush_count >= sizeof(split_flush) / sizeof(split_flush[0])) {
                status = KM_ERR_CAPACITY;
                goto rollback;
            }
            split_flush[split_flush_count].va = leaf_base;
            split_flush[split_flush_count].size = leaf_size;
            split_flush_count++;
            status = split_path_to_base(table, pages, range_end - 1U, &path, undo,
                                        sizeof(undo) / sizeof(undo[0]), &undo_count);
            if (status != KM_OK)
                goto rollback;
        }
    }

    status = validate_cover(geometry, ops,
                            (uint64_t *)km_host_phys_to_virt(table->root_pa),
                            geometry->levels - 1U, 0, low_start, low_end);
    if (status != KM_OK)
        goto rollback;

    status = clear_cover(geometry, ops,
                         (uint64_t *)km_host_phys_to_virt(table->root_pa),
                         geometry->levels - 1U, 0, low_start, low_end, &cleared);
    if (status != KM_OK) {
        /* 校验已通过；这里只能是调用者并发修改页表或核心 bug。 */
        return status;
    }

    if (!cleared)
        return KM_OK;

    if (pages->flush_tlb != NULL) {
        pages->flush_tlb(pages->ctx, va, size);
        for (size_t i = 0; i < split_flush_count; i++)
            pages->flush_tlb(pages->ctx, split_flush[i].va, split_flush[i].size);
    }

    status = sweep_empty_range(geometry, ops, pages,
                               (uint64_t *)km_host_phys_to_virt(table->root_pa),
                               geometry->levels - 1U, 0, low_start, low_end);
    return status;

rollback:
    rollback_undo(pages, undo, undo_count);
    return status;
}
