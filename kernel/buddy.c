/* SPDX-License-Identifier: MIT */

#include "km/buddy.h"

#include "memmap_internal.h"

/*
 * 阶段 3b：order 化的 buddy 物理页分配器。
 *
 * 表示方式：
 *   - 每个 managed 页有一个 1 字节的标记数组；
 *   - 自由块起点记 0..MAX_ORDER（即它是该 order 的自由 block 起点）；
 *   - 已分配块起点记 0x80|order（用于把释放绑定到“当初分配的块”）；
 *   - 其它页记 KM_BUDDY_MARK_NONE；
 *   - 另用 used / reserved 位图记录页级状态（used = allocated 或 reserved）。
 *
 * 自由块的拆分/合并不需要链表：分配时从满足 order 的最小空闲 block 选择
 * 地址最低者，逐级拆开；释放时检查 buddy 标记并逐级合并。这样元数据大小
 * 随页数线性增长（约 1.25 byte/page），且能拒绝错误 order 或子块释放。
 *
 * 约束：单核、无锁；分配顺序/释放顺序由调用者保证；不访问页内容。
 */

#define KM_BUDDY_MARK_NONE 0xFFU
#define KM_BUDDY_MARK_ALLOC 0x80U

struct km_buddy_range {
    uint64_t start;
    uint64_t end;
    uint64_t base_page;
};

struct km_buddy_reserved_entry {
    uint64_t start;
    uint64_t end;
    const char *tag;
};

struct km_buddy_state {
    struct km_buddy_range *ranges;
    uint8_t *orders;
    uint8_t *used;
    uint8_t *reserved;
    struct km_buddy_reserved_entry *reserved_entries;
    size_t range_count;
    size_t reserved_count;
    size_t reserved_capacity;
    uint64_t managed_pages;
    uint64_t free_pages;
    uint64_t allocated_pages;
    uint64_t reserved_pages;
    uint64_t free_blocks[KM_BUDDY_MAX_ORDER + 1];
};

struct km_buddy_plan {
    size_t range_count;
    uint64_t total_pages;
};

struct km_buddy_layout {
    size_t ranges_offset;
    size_t orders_offset;
    size_t used_offset;
    size_t reserved_offset;
    size_t entries_offset;
    size_t bitmap_bytes;
    size_t total_size;
};

static void zero_bytes(void *dst, size_t count)
{
    uint8_t *p = (uint8_t *)dst;

    while (count-- > 0)
        *p++ = 0;
}

static bool size_add(size_t *value, size_t add)
{
    if (*value > ~(size_t)0 - add)
        return false;
    *value += add;
    return true;
}

static bool size_mul(size_t a, size_t b, size_t *out)
{
    if (a != 0 && b > ~(size_t)0 / a)
        return false;
    *out = a * b;
    return true;
}

static bool size_align_up(size_t *value)
{
    const size_t mask = (size_t)KM_BUDDY_ARENA_ALIGN - 1U;

    if (*value > ~(size_t)0 - mask)
        return false;
    *value = (*value + mask) & ~mask;
    return true;
}

static bool align_up_u64(uint64_t value, uint64_t *out)
{
    const uint64_t mask = KM_PAGE_SIZE - 1U;

    if ((value & mask) == 0) {
        *out = value;
        return true;
    }
    if (value > ~(uint64_t)0 - mask)
        return false;
    *out = (value + mask) & ~mask;
    return true;
}

static bool align_reserved(uint64_t start, uint64_t end, uint64_t *aligned_start,
                           uint64_t *aligned_end)
{
    const uint64_t mask = KM_PAGE_SIZE - 1U;
    uint64_t s;
    uint64_t e;

    if (start >= end)
        return false;
    s = start & ~mask;
    if (!align_up_u64(end, &e))
        return false;
    if (s >= e)
        return false;
    *aligned_start = s;
    *aligned_end = e;
    return true;
}

static bool find_range(const struct km_buddy_state *state, uint64_t pa, size_t *out_index)
{
    for (size_t i = 0; i < state->range_count; i++) {
        if (pa >= state->ranges[i].start && pa < state->ranges[i].end) {
            if (out_index != NULL)
                *out_index = i;
            return true;
        }
    }
    return false;
}

static uint64_t page_index_of(const struct km_buddy_range *range, uint64_t pa)
{
    return range->base_page + (pa - range->start) / KM_PAGE_SIZE;
}

static bool bitmap_get(const uint8_t *bitmap, uint64_t bit)
{
    return (bitmap[bit >> 3U] & (uint8_t)(1U << (bit & 7U))) != 0;
}

static void bitmap_set(uint8_t *bitmap, uint64_t bit)
{
    bitmap[bit >> 3U] |= (uint8_t)(1U << (bit & 7U));
}

static void bitmap_clear(uint8_t *bitmap, uint64_t bit)
{
    bitmap[bit >> 3U] &= (uint8_t)~(uint8_t)(1U << (bit & 7U));
}

static bool range_covered(const struct km_mem_range *usable, size_t usable_count, uint64_t start,
                          uint64_t end)
{
    struct km_memmap_iter iter;
    uint64_t group_start;
    uint64_t group_end;

    if (km_memmap_iter_init(&iter, usable, usable_count) != KM_OK)
        return false;
    while (km_memmap_iter_next(&iter, &group_start, &group_end)) {
        if (group_start <= start && end <= group_end)
            return true;
    }
    return false;
}

static km_status_t plan_make(const struct km_buddy_config *config, struct km_buddy_plan *plan)
{
    struct km_memmap_iter iter;
    uint64_t start;
    uint64_t end;
    uint64_t total = 0;
    size_t ranges = 0;

    if (config == NULL || plan == NULL)
        return KM_ERR_INVALID;
    if (config->usable_count > 0 && config->usable == NULL)
        return KM_ERR_INVALID;
    if (config->reserved_count > 0 && config->reserved == NULL)
        return KM_ERR_INVALID;
    if (config->reserved_count > config->reserved_capacity)
        return KM_ERR_CAPACITY;

    if (km_memmap_iter_init(&iter, config->usable, config->usable_count) != KM_OK)
        return KM_ERR_INVALID;

    while (km_memmap_iter_next(&iter, &start, &end)) {
        uint64_t pages = (end - start) / KM_PAGE_SIZE;

        if (pages == 0)
            continue;
        if (total > ~(uint64_t)0 - pages)
            return KM_ERR_INVALID;
        total += pages;
        ranges++;
    }

    if (total == 0 || ranges == 0)
        return KM_ERR_INVALID;

    for (size_t i = 0; i < config->reserved_count; i++) {
        uint64_t aligned_start;
        uint64_t aligned_end;

        if (!align_reserved(config->reserved[i].start, config->reserved[i].end, &aligned_start,
                            &aligned_end))
            return KM_ERR_INVALID;
        if (!range_covered(config->usable, config->usable_count, aligned_start, aligned_end))
            return KM_ERR_RANGE;
    }

    plan->range_count = ranges;
    plan->total_pages = total;
    return KM_OK;
}

static km_status_t layout_compute(const struct km_buddy_plan *plan, size_t reserved_capacity,
                                  struct km_buddy_layout *layout)
{
    size_t offset;
    size_t bytes;
    size_t pages;

    if ((uint64_t)(size_t)plan->total_pages != plan->total_pages)
        return KM_ERR_CAPACITY;

    pages = (size_t)plan->total_pages;

    offset = sizeof(struct km_buddy_state);
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->ranges_offset = offset;
    if (!size_mul(plan->range_count, sizeof(struct km_buddy_range), &bytes))
        return KM_ERR_CAPACITY;
    if (!size_add(&offset, bytes))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->orders_offset = offset;
    if (!size_add(&offset, pages))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->bitmap_bytes = pages / 8U + ((pages % 8U) != 0U);

    layout->used_offset = offset;
    if (!size_add(&offset, layout->bitmap_bytes))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->reserved_offset = offset;
    if (!size_add(&offset, layout->bitmap_bytes))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->entries_offset = offset;
    if (!size_mul(reserved_capacity, sizeof(struct km_buddy_reserved_entry), &bytes))
        return KM_ERR_CAPACITY;
    if (!size_add(&offset, bytes))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->total_size = offset;
    return KM_OK;
}

static bool find_free_block(const struct km_buddy_state *state, size_t order, uint64_t *out_pa,
                            uint64_t *out_index)
{
    for (size_t r = 0; r < state->range_count; r++) {
        const struct km_buddy_range *range = &state->ranges[r];
        uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

        for (uint64_t off = 0; off < pages; off++) {
            uint64_t index = range->base_page + off;

            if (state->orders[index] == (uint8_t)order) {
                *out_pa = range->start + off * KM_PAGE_SIZE;
                *out_index = index;
                return true;
            }
        }
    }
    return false;
}

/*
 * 尝试把 order 的两个 buddy 自由块合成 order+1。
 * 成功时删除两个旧标记，写入新标记；不更新 free_blocks 计数。
 */
static bool merge_free(struct km_buddy_state *state, size_t order, uint64_t pa, uint64_t *out_pa)
{
    const uint64_t block_pages = (uint64_t)1ULL << order;
    const uint64_t block_bytes = block_pages * KM_PAGE_SIZE;
    uint64_t buddy_pa;
    uint64_t parent_pa;
    uint64_t parent_bytes;
    uint64_t own_index;
    uint64_t buddy_index;
    uint64_t parent_index;
    size_t own_range;
    size_t buddy_range;
    size_t parent_range;

    if (order >= KM_BUDDY_MAX_ORDER)
        return false;

    if (!find_range(state, pa, &own_range))
        return false;
    own_index = page_index_of(&state->ranges[own_range], pa);
    if (state->orders[own_index] != (uint8_t)order)
        return false;

    buddy_pa = pa ^ block_bytes;
    if (!find_range(state, buddy_pa, &buddy_range))
        return false;
    buddy_index = page_index_of(&state->ranges[buddy_range], buddy_pa);
    if (state->orders[buddy_index] != (uint8_t)order)
        return false;

    parent_pa = pa < buddy_pa ? pa : buddy_pa;
    parent_bytes = block_bytes << 1U;
    if (!find_range(state, parent_pa, &parent_range))
        return false;
    if (state->ranges[parent_range].end - parent_pa < parent_bytes)
        return false;
    parent_index = page_index_of(&state->ranges[parent_range], parent_pa);

    state->orders[own_index] = KM_BUDDY_MARK_NONE;
    state->orders[buddy_index] = KM_BUDDY_MARK_NONE;
    state->orders[parent_index] = (uint8_t)(order + 1U);
    if (out_pa != NULL)
        *out_pa = parent_pa;
    return true;
}

/*
 * 从 used/reserved 位图重建所有自由块。运行时 reserve 会调用它：
 * 保留页把若干自由块切开，重建后仍保证自由块互不重叠、同 order buddy 已合并。
 * 已分配标记（0x80|order）保持不动。
 */
static void rebuild_free(struct km_buddy_state *state)
{
    for (size_t r = 0; r < state->range_count; r++) {
        const struct km_buddy_range *range = &state->ranges[r];
        uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

        for (uint64_t off = 0; off < pages; off++) {
            uint64_t index = range->base_page + off;

            if (state->orders[index] <= KM_BUDDY_MAX_ORDER)
                state->orders[index] = KM_BUDDY_MARK_NONE;
        }
    }

    for (size_t r = 0; r < state->range_count; r++) {
        const struct km_buddy_range *range = &state->ranges[r];
        uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

        for (uint64_t off = 0; off < pages; off++) {
            uint64_t index = range->base_page + off;

            if (!bitmap_get(state->used, index) && !bitmap_get(state->reserved, index))
                state->orders[index] = 0;
        }
    }

    for (size_t order = 0; order < KM_BUDDY_MAX_ORDER; order++) {
        for (size_t r = 0; r < state->range_count; r++) {
            const struct km_buddy_range *range = &state->ranges[r];
            uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

            for (uint64_t off = 0; off < pages; off++) {
                uint64_t index = range->base_page + off;
                uint64_t pa;

                if (state->orders[index] != (uint8_t)order)
                    continue;
                pa = range->start + off * KM_PAGE_SIZE;
                (void)merge_free(state, order, pa, NULL);
            }
        }
    }

    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++)
        state->free_blocks[order] = 0;

    for (size_t r = 0; r < state->range_count; r++) {
        const struct km_buddy_range *range = &state->ranges[r];
        uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

        for (uint64_t off = 0; off < pages; off++) {
            uint8_t marker = state->orders[range->base_page + off];

            if (marker <= KM_BUDDY_MAX_ORDER)
                state->free_blocks[marker]++;
        }
    }

    state->free_pages = 0;
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++)
        state->free_pages += state->free_blocks[order] << order;
}

static km_status_t reserve_mark(struct km_buddy_state *state, uint64_t start, uint64_t end,
                                const char *tag)
{
    uint64_t aligned_start;
    uint64_t aligned_end;
    uint64_t pages;
    uint64_t first_page;
    size_t range_index;

    if (state == NULL)
        return KM_ERR_INVALID;
    if (!align_reserved(start, end, &aligned_start, &aligned_end))
        return KM_ERR_INVALID;

    if (!find_range(state, aligned_start, &range_index))
        return KM_ERR_RANGE;
    if (aligned_end > state->ranges[range_index].end)
        return KM_ERR_RANGE;

    if (state->reserved_count >= state->reserved_capacity)
        return KM_ERR_CAPACITY;

    first_page = page_index_of(&state->ranges[range_index], aligned_start);
    pages = (aligned_end - aligned_start) / KM_PAGE_SIZE;

    for (uint64_t i = 0; i < pages; i++) {
        if (bitmap_get(state->used, first_page + i) &&
            !bitmap_get(state->reserved, first_page + i))
            return KM_ERR_BUSY;
    }

    for (uint64_t i = 0; i < pages; i++) {
        if (!bitmap_get(state->used, first_page + i)) {
            bitmap_set(state->used, first_page + i);
            bitmap_set(state->reserved, first_page + i);
            state->reserved_pages++;
        }
    }

    state->reserved_entries[state->reserved_count].start = aligned_start;
    state->reserved_entries[state->reserved_count].end = aligned_end;
    state->reserved_entries[state->reserved_count].tag = tag;
    state->reserved_count++;
    return KM_OK;
}

km_status_t km_buddy_metadata_size(const struct km_buddy_config *config, size_t *out_bytes)
{
    struct km_buddy_plan plan;
    struct km_buddy_layout layout;
    km_status_t status;

    if (config == NULL || out_bytes == NULL)
        return KM_ERR_INVALID;

    status = plan_make(config, &plan);
    if (status != KM_OK)
        return status;
    status = layout_compute(&plan, config->reserved_capacity, &layout);
    if (status != KM_OK)
        return status;

    *out_bytes = layout.total_size;
    return KM_OK;
}

km_status_t km_buddy_init(struct km_buddy *buddy, const struct km_buddy_config *config,
                          void *arena, size_t arena_size)
{
    struct km_buddy_plan plan;
    struct km_buddy_layout layout;
    struct km_buddy_state *state;
    struct km_memmap_iter iter;
    uint64_t start;
    uint64_t end;
    uint64_t base_page = 0;
    uint64_t orders_bytes;
    size_t range_index = 0;
    km_status_t status;

    if (buddy == NULL)
        return KM_ERR_INVALID;
    buddy->state = NULL;
    if (config == NULL || arena == NULL)
        return KM_ERR_INVALID;
    if (((uintptr_t)arena & (KM_BUDDY_ARENA_ALIGN - 1U)) != 0)
        return KM_ERR_ALIGN;

    status = plan_make(config, &plan);
    if (status != KM_OK)
        return status;
    status = layout_compute(&plan, config->reserved_capacity, &layout);
    if (status != KM_OK)
        return status;
    if (arena_size < layout.total_size)
        return KM_ERR_CAPACITY;

    if ((uint64_t)(size_t)plan.total_pages != plan.total_pages)
        return KM_ERR_CAPACITY;
    orders_bytes = plan.total_pages;

    state = (struct km_buddy_state *)arena;
    zero_bytes(state, sizeof(*state));
    state->ranges = (struct km_buddy_range *)(void *)((uint8_t *)arena + layout.ranges_offset);
    state->orders = (uint8_t *)arena + layout.orders_offset;
    state->used = (uint8_t *)arena + layout.used_offset;
    state->reserved = (uint8_t *)arena + layout.reserved_offset;
    state->reserved_entries =
        (struct km_buddy_reserved_entry *)(void *)((uint8_t *)arena + layout.entries_offset);
    state->range_count = plan.range_count;
    state->reserved_count = 0;
    state->reserved_capacity = config->reserved_capacity;
    state->managed_pages = plan.total_pages;
    state->free_pages = 0;
    state->allocated_pages = 0;
    state->reserved_pages = 0;

    for (uint64_t i = 0; i < orders_bytes; i++)
        state->orders[i] = KM_BUDDY_MARK_NONE;
    zero_bytes(state->used, layout.bitmap_bytes);
    zero_bytes(state->reserved, layout.bitmap_bytes);

    status = km_memmap_iter_init(&iter, config->usable, config->usable_count);
    if (status != KM_OK)
        return status;
    while (km_memmap_iter_next(&iter, &start, &end)) {
        if (range_index >= plan.range_count)
            return KM_ERR_INVALID;
        state->ranges[range_index].start = start;
        state->ranges[range_index].end = end;
        state->ranges[range_index].base_page = base_page;
        base_page += (end - start) / KM_PAGE_SIZE;
        range_index++;
    }
    if (range_index != plan.range_count || base_page != plan.total_pages)
        return KM_ERR_INVALID;

    for (size_t i = 0; i < config->reserved_count; i++) {
        status = reserve_mark(state, config->reserved[i].start, config->reserved[i].end,
                              config->reserved[i].tag);
        if (status != KM_OK)
            return status;
    }

    rebuild_free(state);
    buddy->state = state;
    return KM_OK;
}

km_status_t km_buddy_reserve(struct km_buddy *buddy, uint64_t start, uint64_t end,
                             const char *tag)
{
    km_status_t status;

    if (buddy == NULL || buddy->state == NULL)
        return KM_ERR_INVALID;
    status = reserve_mark((struct km_buddy_state *)buddy->state, start, end, tag);
    if (status != KM_OK)
        return status;
    rebuild_free((struct km_buddy_state *)buddy->state);
    return KM_OK;
}

km_status_t km_buddy_alloc(struct km_buddy *buddy, size_t order, uint64_t *out_pa)
{
    struct km_buddy_state *state;
    uint64_t block_pages;

    if (buddy == NULL || buddy->state == NULL || out_pa == NULL)
        return KM_ERR_INVALID;
    if (order > KM_BUDDY_MAX_ORDER)
        return KM_ERR_INVALID;

    state = (struct km_buddy_state *)buddy->state;
    block_pages = (uint64_t)1ULL << order;

    for (size_t selected = order; selected <= KM_BUDDY_MAX_ORDER; selected++) {
        uint64_t block_pa;
        uint64_t block_index;

        if (!find_free_block(state, selected, &block_pa, &block_index))
            continue;

        state->orders[block_index] = KM_BUDDY_MARK_NONE;
        state->free_blocks[selected]--;

        for (size_t level = selected; level > order; level--) {
            size_t child = level - 1U;
            uint64_t upper = block_index + ((uint64_t)1ULL << child);

            state->orders[upper] = (uint8_t)child;
            state->free_blocks[child]++;
        }

        state->orders[block_index] = (uint8_t)(KM_BUDDY_MARK_ALLOC | order);
        for (uint64_t i = 0; i < block_pages; i++)
            bitmap_set(state->used, block_index + i);

        state->allocated_pages += block_pages;
        state->free_pages -= block_pages;
        *out_pa = block_pa;
        return KM_OK;
    }

    return KM_ERR_NOMEM;
}

km_status_t km_buddy_free(struct km_buddy *buddy, uint64_t pa, size_t order)
{
    struct km_buddy_state *state;
    uint64_t block_pages;
    uint64_t block_bytes;
    uint64_t first_page;
    uint64_t cur_pa;
    size_t cur_order;
    size_t range_index;
    uint8_t expected_marker;

    if (buddy == NULL || buddy->state == NULL)
        return KM_ERR_INVALID;
    if (order > KM_BUDDY_MAX_ORDER)
        return KM_ERR_INVALID;

    state = (struct km_buddy_state *)buddy->state;
    block_pages = (uint64_t)1ULL << order;
    block_bytes = block_pages * KM_PAGE_SIZE;

    if (pa > ~(uint64_t)0 - block_bytes)
        return KM_ERR_INVALID;
    if ((pa & (block_bytes - 1U)) != 0)
        return KM_ERR_ALIGN;

    if (!find_range(state, pa, &range_index))
        return KM_ERR_RANGE;
    if (state->ranges[range_index].end - pa < block_bytes)
        return KM_ERR_RANGE;

    first_page = page_index_of(&state->ranges[range_index], pa);

    for (uint64_t i = 0; i < block_pages; i++) {
        if (bitmap_get(state->reserved, first_page + i))
            return KM_ERR_RESERVED;
    }

    expected_marker = (uint8_t)(KM_BUDDY_MARK_ALLOC | order);
    if (state->orders[first_page] != expected_marker)
        return KM_ERR_NOT_ALLOCATED;
    for (uint64_t i = 0; i < block_pages; i++) {
        if (!bitmap_get(state->used, first_page + i))
            return KM_ERR_NOT_ALLOCATED;
    }

    for (uint64_t i = 0; i < block_pages; i++)
        bitmap_clear(state->used, first_page + i);

    state->orders[first_page] = (uint8_t)order;
    state->free_blocks[order]++;
    state->allocated_pages -= block_pages;
    state->free_pages += block_pages;

    cur_pa = pa;
    cur_order = order;
    while (cur_order < KM_BUDDY_MAX_ORDER) {
        uint64_t parent_pa;

        if (!merge_free(state, cur_order, cur_pa, &parent_pa))
            break;
        state->free_blocks[cur_order] -= 2;
        state->free_blocks[cur_order + 1U]++;
        cur_pa = parent_pa;
        cur_order++;
    }

    return KM_OK;
}

km_status_t km_buddy_check(const struct km_buddy *buddy)
{
    struct km_buddy_state *state;
    uint64_t managed = 0;
    uint64_t free_pages = 0;
    uint64_t allocated_pages = 0;
    uint64_t reserved_pages = 0;
    uint64_t free_marker_pages = 0;
    uint64_t allocated_marker_pages = 0;
    uint64_t counts[KM_BUDDY_MAX_ORDER + 1];

    if (buddy == NULL || buddy->state == NULL)
        return KM_ERR_INVALID;

    state = (struct km_buddy_state *)buddy->state;
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++)
        counts[order] = 0;

    for (size_t r = 0; r < state->range_count; r++) {
        const struct km_buddy_range *range = &state->ranges[r];
        uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

        for (uint64_t off = 0; off < pages; off++) {
            uint64_t index = range->base_page + off;
            bool used = bitmap_get(state->used, index);
            bool reserved = bitmap_get(state->reserved, index);

            managed++;
            if (reserved && !used)
                return KM_ERR_INVALID;
            if (!used && !reserved)
                free_pages++;
            else if (used && !reserved)
                allocated_pages++;
            else
                reserved_pages++;
        }
    }

    if (state->managed_pages != managed || state->free_pages != free_pages ||
        state->allocated_pages != allocated_pages || state->reserved_pages != reserved_pages)
        return KM_ERR_INVALID;

    for (size_t r = 0; r < state->range_count; r++) {
        const struct km_buddy_range *range = &state->ranges[r];
        uint64_t pages = (range->end - range->start) / KM_PAGE_SIZE;

        for (uint64_t off = 0; off < pages; off++) {
            uint64_t index = range->base_page + off;
            uint64_t pa = range->start + off * KM_PAGE_SIZE;
            uint8_t marker = state->orders[index];
            uint64_t block_pages;
            uint64_t block_bytes;
            size_t order;

            if (marker == KM_BUDDY_MARK_NONE)
                continue;

            if (marker <= KM_BUDDY_MAX_ORDER) {
                order = marker;
                block_pages = (uint64_t)1ULL << order;
                block_bytes = block_pages * KM_PAGE_SIZE;
                if ((pa & (block_bytes - 1U)) != 0)
                    return KM_ERR_INVALID;
                if (range->end - pa < block_bytes)
                    return KM_ERR_INVALID;
                for (uint64_t i = 0; i < block_pages; i++) {
                    uint64_t inner = index + i;

                    if (i > 0 && state->orders[inner] != KM_BUDDY_MARK_NONE)
                        return KM_ERR_INVALID;
                    if (bitmap_get(state->used, inner) ||
                        bitmap_get(state->reserved, inner))
                        return KM_ERR_INVALID;
                }
                counts[order]++;
                free_marker_pages += block_pages;
                if (order < KM_BUDDY_MAX_ORDER) {
                    uint64_t buddy_pa = pa ^ block_bytes;
                    size_t buddy_range;

                    if (find_range(state, buddy_pa, &buddy_range)) {
                        uint64_t buddy_index =
                            page_index_of(&state->ranges[buddy_range], buddy_pa);

                        if (state->orders[buddy_index] == marker)
                            return KM_ERR_INVALID;
                    }
                }
            } else if ((marker & KM_BUDDY_MARK_ALLOC) != 0) {
                order = (size_t)(marker & ~KM_BUDDY_MARK_ALLOC);
                if (order > KM_BUDDY_MAX_ORDER)
                    return KM_ERR_INVALID;
                block_pages = (uint64_t)1ULL << order;
                block_bytes = block_pages * KM_PAGE_SIZE;
                if ((pa & (block_bytes - 1U)) != 0)
                    return KM_ERR_INVALID;
                if (range->end - pa < block_bytes)
                    return KM_ERR_INVALID;
                for (uint64_t i = 0; i < block_pages; i++) {
                    uint64_t inner = index + i;

                    if (i > 0 && state->orders[inner] != KM_BUDDY_MARK_NONE)
                        return KM_ERR_INVALID;
                    if (!bitmap_get(state->used, inner) ||
                        bitmap_get(state->reserved, inner))
                        return KM_ERR_INVALID;
                }
                allocated_marker_pages += block_pages;
            } else {
                return KM_ERR_INVALID;
            }
        }
    }

    if (free_marker_pages != free_pages ||
        allocated_marker_pages != allocated_pages)
        return KM_ERR_INVALID;
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++) {
        if (state->free_blocks[order] != counts[order])
            return KM_ERR_INVALID;
    }

    return KM_OK;
}

km_status_t km_buddy_get_stats(const struct km_buddy *buddy, struct km_buddy_stats *out)
{
    struct km_buddy_state *state;

    if (buddy == NULL || buddy->state == NULL || out == NULL)
        return KM_ERR_INVALID;

    state = (struct km_buddy_state *)buddy->state;
    out->managed_pages = state->managed_pages;
    out->free_pages = state->free_pages;
    out->allocated_pages = state->allocated_pages;
    out->reserved_pages = state->reserved_pages;
    out->range_count = (uint64_t)state->range_count;
    out->reserved_entry_count = (uint64_t)state->reserved_count;
    for (size_t order = 0; order <= KM_BUDDY_MAX_ORDER; order++)
        out->free_blocks[order] = state->free_blocks[order];
    return KM_OK;
}
