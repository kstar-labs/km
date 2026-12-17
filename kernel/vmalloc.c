/* SPDX-License-Identifier: MIT */

#include "km/vmalloc.h"

static void vmalloc_zero_bytes(void *ptr, size_t bytes)
{
    uint8_t *p = (uint8_t *)ptr;

    while (bytes-- > 0U)
        *p++ = 0U;
}

struct vmalloc_layout {
    uint64_t page_size;
    uint64_t page_count;
    size_t metadata_bytes;
};

static bool vmalloc_table_valid(const struct km_pgtable *table)
{
    if (table == NULL || table->format == NULL || table->format->geometry == NULL ||
        table->format->ops == NULL)
        return false;
    if (table->format->ops->decode == NULL || table->format->ops->encode == NULL ||
        table->format->ops->validate_va == NULL)
        return false;
    if (table->root_pa == 0U || table->format->geometry->root_align == 0U ||
        (table->root_pa & (table->format->geometry->root_align - 1U)) != 0U)
        return false;
    return true;
}

static km_status_t vmalloc_layout(const struct km_vmalloc_config *config,
                                  struct vmalloc_layout *out)
{
    const struct km_page_geometry *geometry;
    const struct km_page_backend_ops *ops;
    uint64_t page_shift;
    uint64_t page_size;
    uint64_t page_count;
    uint64_t last_page;
    uint64_t bytes64;
    uint64_t entry;

    if (config == NULL || out == NULL)
        return KM_ERR_INVALID;
    if (!vmalloc_table_valid(config->table))
        return KM_ERR_INVALID;
    if (config->page_ops == NULL || config->page_ops->alloc_table == NULL ||
        config->page_ops->free_table == NULL || config->page_ops->flush_tlb == NULL)
        return KM_ERR_INVALID;
    if (config->provider == NULL || config->provider->alloc_order == NULL ||
        config->provider->free_order == NULL)
        return KM_ERR_INVALID;
    if (config->attrs == NULL)
        return KM_ERR_INVALID;

    geometry = config->table->format->geometry;
    ops = config->table->format->ops;
    page_shift = geometry->page_shift;
    if (page_shift < 1U || page_shift >= 63U)
        return KM_ERR_INVALID;
    page_size = (uint64_t)1U << page_shift;
    if (config->va_size == 0U || (config->va_size & (page_size - 1U)) != 0U ||
        (config->va_base & (page_size - 1U)) != 0U)
        return KM_ERR_ALIGN;
    if (config->va_size > ~(uint64_t)0 - config->va_base)
        return KM_ERR_INVALID;
    if (config->guard_pages == 0U)
        return KM_ERR_INVALID;
    if (ops->validate_va(geometry, config->va_base) != KM_OK)
        return KM_ERR_INVALID;
    last_page = config->va_base + config->va_size - page_size;
    if (ops->validate_va(geometry, last_page) != KM_OK)
        return KM_ERR_INVALID;

    page_count = config->va_size >> page_shift;
    if (page_count <= config->guard_pages ||
        page_count > ~(uint64_t)0 - 7U)
        return KM_ERR_INVALID;

    /* 提前校验叶项 attrs 对所选格式是否可编码。 */
    if (ops->encode(geometry, 0U, KM_PTE_LEAF, 0U, config->attrs, &entry) != KM_OK)
        return KM_ERR_INVALID;

    bytes64 = (page_count + 7U) / 8U;
    if (bytes64 > (uint64_t)(~(size_t)0))
        return KM_ERR_CAPACITY;

    out->page_size = page_size;
    out->page_count = page_count;
    out->metadata_bytes = (size_t)bytes64;
    return KM_OK;
}

km_status_t km_vmalloc_metadata_size(const struct km_vmalloc_config *config,
                                     size_t *out_bytes)
{
    struct vmalloc_layout layout;
    km_status_t status;

    if (out_bytes == NULL)
        return KM_ERR_INVALID;
    status = vmalloc_layout(config, &layout);
    if (status != KM_OK)
        return status;
    *out_bytes = layout.metadata_bytes;
    return KM_OK;
}

km_status_t km_vmalloc_init(struct km_vmalloc *vm,
                            const struct km_vmalloc_config *config)
{
    struct vmalloc_layout layout;
    km_status_t status;

    if (vm == NULL)
        return KM_ERR_INVALID;
    vmalloc_zero_bytes(vm, sizeof(*vm));
    status = vmalloc_layout(config, &layout);
    if (status != KM_OK)
        return status;
    if (config->metadata == NULL ||
        config->metadata_size < layout.metadata_bytes)
        return KM_ERR_CAPACITY;

    vm->table = config->table;
    vm->page_ops = *config->page_ops;
    vm->provider = *config->provider;
    vm->attrs = *config->attrs;
    vm->va_base = config->va_base;
    vm->va_size = config->va_size;
    vm->page_size = layout.page_size;
    vm->page_count = layout.page_count;
    vm->guard_pages = config->guard_pages;
    vm->metadata = (uint8_t *)config->metadata;
    vm->metadata_bytes = layout.metadata_bytes;
    vmalloc_zero_bytes(vm->metadata, vm->metadata_bytes);
    return KM_OK;
}

static bool vmalloc_page_used(const struct km_vmalloc *vm, uint64_t page)
{
    return (vm->metadata[page >> 3] & (uint8_t)(1U << (page & 7U))) != 0U;
}

static void vmalloc_page_set(struct km_vmalloc *vm, uint64_t page)
{
    vm->metadata[page >> 3] |= (uint8_t)(1U << (page & 7U));
}

static void vmalloc_page_clear(struct km_vmalloc *vm, uint64_t page)
{
    vm->metadata[page >> 3] &= (uint8_t)~(1U << (page & 7U));
}

static void vmalloc_set_range(struct km_vmalloc *vm, uint64_t start,
                              uint64_t count, bool used)
{
    for (uint64_t i = 0U; i < count; i++) {
        if (used)
            vmalloc_page_set(vm, start + i);
        else
            vmalloc_page_clear(vm, start + i);
    }
}

static bool vmalloc_range_used(const struct km_vmalloc *vm, uint64_t start,
                               uint64_t count)
{
    for (uint64_t i = 0U; i < count; i++) {
        if (!vmalloc_page_used(vm, start + i))
            return false;
    }
    return true;
}

static bool vmalloc_find_free_run(const struct km_vmalloc *vm, uint64_t need,
                                  uint64_t *out_start)
{
    if (need == 0U || need > vm->page_count)
        return false;
    for (uint64_t start = 0U; start + need <= vm->page_count; start++) {
        uint64_t i;

        for (i = 0U; i < need; i++) {
            if (vmalloc_page_used(vm, start + i))
                break;
        }
        if (i == need) {
            *out_start = start;
            return true;
        }
    }
    return false;
}

static uint64_t vmalloc_va_of(const struct km_vmalloc *vm, uint64_t page)
{
    return vm->va_base + page * vm->page_size;
}

static km_status_t vmalloc_check_unmapped(struct km_vmalloc *vm, uint64_t start,
                                          uint64_t count)
{
    for (uint64_t i = 0U; i < count; i++) {
        struct km_pgtable_walk_result walk;
        km_status_t status;

        status = km_pgtable_walk(vm->table, vmalloc_va_of(vm, start + i), &walk);
        if (status != KM_OK)
            return status;
        if (walk.mapped)
            return KM_ERR_BUSY;
    }
    return KM_OK;
}

/*
 * 撤销已经映射的数据页并归还叶页。仅用于分配失败回滚。
 * 若 walk/unmap 出现不应有的错误，保守地不再归还该页（避免释放仍映射的页）。
 */
static void vmalloc_unwind_data(struct km_vmalloc *vm, uint64_t start,
                                uint64_t count)
{
    for (uint64_t i = count; i > 0U; i--) {
        uint64_t page = start + i - 1U;
        uint64_t va = vmalloc_va_of(vm, page);
        struct km_pgtable_walk_result walk;
        km_status_t status;

        status = km_pgtable_walk(vm->table, va, &walk);
        if (status != KM_OK || !walk.mapped)
            continue;
        status = km_pgtable_unmap_page(vm->table, &vm->page_ops, va);
        if (status != KM_OK)
            continue;
        vm->provider.free_order(vm->provider.ctx, walk.leaf_pa, 0U);
    }
}

km_status_t km_vmalloc_alloc(struct km_vmalloc *vm, uint64_t size,
                             uint64_t *out_va)
{
    uint64_t data_pages;
    uint64_t total_pages;
    uint64_t start;
    uint64_t i;
    km_status_t status;

    if (vm == NULL || out_va == NULL || vm->metadata == NULL ||
        vm->table == NULL || vm->page_ops.alloc_table == NULL ||
        vm->page_ops.free_table == NULL || vm->page_ops.flush_tlb == NULL ||
        vm->provider.alloc_order == NULL || vm->provider.free_order == NULL)
        return KM_ERR_INVALID;
    if (size == 0U || size > ~(uint64_t)0 - (vm->page_size - 1U)) {
        vm->stats.failed_allocations++;
        return KM_ERR_INVALID;
    }

    data_pages = (size + vm->page_size - 1U) / vm->page_size;
    if (data_pages == 0U || data_pages > ~(uint64_t)0 - vm->guard_pages) {
        vm->stats.failed_allocations++;
        return KM_ERR_NOMEM;
    }
    total_pages = data_pages + vm->guard_pages;
    if (!vmalloc_find_free_run(vm, total_pages, &start)) {
        vm->stats.failed_allocations++;
        return KM_ERR_NOMEM;
    }

    status = vmalloc_check_unmapped(vm, start, total_pages);
    if (status != KM_OK) {
        vm->stats.failed_allocations++;
        return status;
    }

    vmalloc_set_range(vm, start, total_pages, true);
    for (i = 0U; i < data_pages; i++) {
        uint64_t pa = 0U;

        status = vm->provider.alloc_order(vm->provider.ctx, 0U, &pa);
        if (status != KM_OK)
            goto fail;
        status = km_pgtable_map_page(vm->table, &vm->page_ops,
                                     vmalloc_va_of(vm, start + i), pa,
                                     &vm->attrs);
        if (status != KM_OK) {
            vm->provider.free_order(vm->provider.ctx, pa, 0U);
            goto fail;
        }
    }

    vm->stats.allocations++;
    vm->stats.live_allocations++;
    vm->stats.mapped_pages += data_pages;
    vm->stats.reserved_va_pages += total_pages;
    *out_va = vmalloc_va_of(vm, start);
    return KM_OK;

fail:
    vmalloc_unwind_data(vm, start, i);
    vmalloc_set_range(vm, start, total_pages, false);
    vm->stats.failed_allocations++;
    return status;
}

km_status_t km_vmalloc_free(struct km_vmalloc *vm, uint64_t va, uint64_t size)
{
    uint64_t data_pages;
    uint64_t total_pages;
    uint64_t start;
    uint64_t offset;
    uint64_t i;

    if (vm == NULL || vm->metadata == NULL || vm->table == NULL ||
        vm->page_size == 0U || size == 0U)
        return KM_ERR_INVALID;
    if (size > ~(uint64_t)0 - (vm->page_size - 1U))
        return KM_ERR_INVALID;
    data_pages = (size + vm->page_size - 1U) / vm->page_size;
    if (data_pages == 0U || data_pages > ~(uint64_t)0 - vm->guard_pages)
        return KM_ERR_INVALID;
    total_pages = data_pages + vm->guard_pages;

    if (va < vm->va_base || (va & (vm->page_size - 1U)) != 0U)
        return KM_ERR_INVALID;
    offset = va - vm->va_base;
    if ((offset / vm->page_size) > vm->page_count)
        return KM_ERR_INVALID;
    start = offset / vm->page_size;
    if (start > vm->page_count || total_pages > vm->page_count - start)
        return KM_ERR_INVALID;
    if (!vmalloc_range_used(vm, start, total_pages))
        return KM_ERR_NOT_ALLOCATED;

    /*
     * 检查分配边界：free 必须从整个分配的第一个数据页开始。前一个页
     * 如果存在，必须是未映射页（guard 或尚未使用的 VA）。否则调用者
     * 可能传错了 va 并且正在切进另一个分配的数据区。
     */
    if (start > 0U) {
        struct km_pgtable_walk_result walk;
        km_status_t status;

        status = km_pgtable_walk(vm->table,
                                 vmalloc_va_of(vm, start - 1U), &walk);
        if (status != KM_OK || walk.mapped)
            return KM_ERR_INVALID;
    }

    /* 校验数据页都是基础页映射，guard 页都未映射。 */
    for (i = 0U; i < data_pages; i++) {
        struct km_pgtable_walk_result walk;
        km_status_t status;

        status = km_pgtable_walk(vm->table, vmalloc_va_of(vm, start + i), &walk);
        if (status != KM_OK || !walk.mapped || walk.level != 0U)
            return KM_ERR_INVALID;
    }
    for (i = data_pages; i < total_pages; i++) {
        struct km_pgtable_walk_result walk;
        km_status_t status;

        status = km_pgtable_walk(vm->table, vmalloc_va_of(vm, start + i), &walk);
        if (status != KM_OK || walk.mapped)
            return KM_ERR_INVALID;
    }

    for (i = 0U; i < data_pages; i++) {
        uint64_t page_va = vmalloc_va_of(vm, start + i);
        struct km_pgtable_walk_result walk;
        km_status_t status;

        status = km_pgtable_walk(vm->table, page_va, &walk);
        if (status != KM_OK || !walk.mapped)
            return KM_ERR_INVALID;
        status = km_pgtable_unmap_page(vm->table, &vm->page_ops, page_va);
        if (status != KM_OK)
            return status;
        vm->provider.free_order(vm->provider.ctx, walk.leaf_pa, 0U);
    }

    vmalloc_set_range(vm, start, total_pages, false);
    vm->stats.frees++;
    vm->stats.live_allocations--;
    vm->stats.mapped_pages -= data_pages;
    vm->stats.reserved_va_pages -= total_pages;
    return KM_OK;
}

void km_vmalloc_get_stats(const struct km_vmalloc *vm,
                          struct km_vmalloc_stats *out)
{
    if (vm == NULL || out == NULL)
        return;
    *out = vm->stats;
}
