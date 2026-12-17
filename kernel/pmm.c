/* SPDX-License-Identifier: MIT */

#include "km/pmm.h"

#include "memmap_internal.h"

/*
 * 阶段 2b：一个最小但带完整失败语义的 bitmap PMM。
 *
 * 元数据全部位于调用者提供的 arena 中：
 *   [state][归一化范围表][used bitmap][reserved bitmap][保留记录表]
 * 对外只暴露 struct km_pmm 的 state 指针，内部布局不对调用者承诺。
 *
 * 分配/释放都是单核、无锁的。分配搜索策略是低地址优先的 first-fit，
 * 且一次分配不能跨越归一化范围（不能跨过内存地图的空洞）。
 */

struct km_pmm_range {
    uint64_t start;
    uint64_t end;
    uint64_t base_page; /* 本范围第一页在线性页号空间中的下标 */
};

struct km_pmm_reserved_entry {
    uint64_t start;
    uint64_t end;
    const char *tag;
};

struct km_pmm_state {
    struct km_pmm_range *ranges;
    uint8_t *used;      /* 已分配或保留 */
    uint8_t *reserved;  /* 仅保留 */
    struct km_pmm_reserved_entry *reserved_entries;
    size_t range_count;
    size_t reserved_count;
    size_t reserved_capacity;
    uint64_t managed_pages;
    uint64_t free_pages;
    uint64_t allocated_pages;
    uint64_t reserved_pages;
};

struct km_pmm_plan {
    size_t range_count;
    uint64_t total_pages;
};

struct km_pmm_layout {
    size_t ranges_offset;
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
    const size_t mask = (size_t)KM_PMM_ARENA_ALIGN - 1U;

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

/* 保留区向外对齐；空区间和端点溢出都算非法输入。 */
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

static uint64_t page_index_of(const struct km_pmm_range *range, uint64_t pa)
{
    return range->base_page + (pa - range->start) / KM_PAGE_SIZE;
}

static bool find_range(const struct km_pmm_state *state, uint64_t pa, size_t *out_index)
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

static km_status_t plan_make(const struct km_pmm_config *config, struct km_pmm_plan *plan)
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

static km_status_t layout_compute(const struct km_pmm_plan *plan, size_t reserved_capacity,
                                  struct km_pmm_layout *layout)
{
    size_t offset;
    size_t bytes;
    size_t pages;

    if ((uint64_t)(size_t)plan->total_pages != plan->total_pages)
        return KM_ERR_CAPACITY;

    pages = (size_t)plan->total_pages;
    layout->bitmap_bytes = pages / 8U + ((pages % 8U) != 0U);

    offset = sizeof(struct km_pmm_state);
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->ranges_offset = offset;
    if (!size_mul(plan->range_count, sizeof(struct km_pmm_range), &bytes))
        return KM_ERR_CAPACITY;
    if (!size_add(&offset, bytes))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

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
    if (!size_mul(reserved_capacity, sizeof(struct km_pmm_reserved_entry), &bytes))
        return KM_ERR_CAPACITY;
    if (!size_add(&offset, bytes))
        return KM_ERR_CAPACITY;
    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;

    layout->total_size = offset;
    return KM_OK;
}

static km_status_t reserve_apply(struct km_pmm_state *state, uint64_t start, uint64_t end,
                                 const char *tag)
{
    uint64_t aligned_start;
    uint64_t aligned_end;
    uint64_t first_page;
    uint64_t pages;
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
            state->free_pages--;
        }
    }

    state->reserved_entries[state->reserved_count].start = aligned_start;
    state->reserved_entries[state->reserved_count].end = aligned_end;
    state->reserved_entries[state->reserved_count].tag = tag;
    state->reserved_count++;
    return KM_OK;
}

km_status_t km_pmm_metadata_size(const struct km_pmm_config *config, size_t *out_bytes)
{
    struct km_pmm_plan plan;
    struct km_pmm_layout layout;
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

km_status_t km_pmm_init(struct km_pmm *pmm, const struct km_pmm_config *config, void *arena,
                        size_t arena_size)
{
    struct km_pmm_plan plan;
    struct km_pmm_layout layout;
    struct km_pmm_state *state;
    struct km_memmap_iter iter;
    uint64_t start;
    uint64_t end;
    uint64_t base_page = 0;
    size_t range_index = 0;
    km_status_t status;

    if (pmm == NULL)
        return KM_ERR_INVALID;
    pmm->state = NULL;
    if (config == NULL || arena == NULL)
        return KM_ERR_INVALID;
    if (((uintptr_t)arena & (KM_PMM_ARENA_ALIGN - 1U)) != 0)
        return KM_ERR_ALIGN;

    status = plan_make(config, &plan);
    if (status != KM_OK)
        return status;
    status = layout_compute(&plan, config->reserved_capacity, &layout);
    if (status != KM_OK)
        return status;
    if (arena_size < layout.total_size)
        return KM_ERR_CAPACITY;

    state = (struct km_pmm_state *)arena;
    zero_bytes(state, sizeof(*state));
    state->ranges = (struct km_pmm_range *)(void *)((uint8_t *)arena + layout.ranges_offset);
    state->used = (uint8_t *)arena + layout.used_offset;
    state->reserved = (uint8_t *)arena + layout.reserved_offset;
    state->reserved_entries =
        (struct km_pmm_reserved_entry *)(void *)((uint8_t *)arena + layout.entries_offset);
    state->range_count = plan.range_count;
    state->reserved_count = 0;
    state->reserved_capacity = config->reserved_capacity;
    state->managed_pages = plan.total_pages;
    state->free_pages = plan.total_pages;
    state->allocated_pages = 0;
    state->reserved_pages = 0;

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
        status = reserve_apply(state, config->reserved[i].start, config->reserved[i].end,
                               config->reserved[i].tag);
        if (status != KM_OK)
            return status;
    }

    pmm->state = state;
    return KM_OK;
}

km_status_t km_pmm_reserve(struct km_pmm *pmm, uint64_t start, uint64_t end, const char *tag)
{
    if (pmm == NULL || pmm->state == NULL)
        return KM_ERR_INVALID;
    return reserve_apply((struct km_pmm_state *)pmm->state, start, end, tag);
}

km_status_t km_pmm_alloc_pages(struct km_pmm *pmm, size_t pages, uint64_t *out_pa)
{
    struct km_pmm_state *state;
    const uint64_t max_pages = ~(uint64_t)0 / KM_PAGE_SIZE;
    uint64_t need;

    if (pmm == NULL || pmm->state == NULL || out_pa == NULL)
        return KM_ERR_INVALID;
    if (pages == 0)
        return KM_ERR_INVALID;
    if ((uint64_t)pages > max_pages)
        return KM_ERR_INVALID;

    state = (struct km_pmm_state *)pmm->state;
    need = (uint64_t)pages;

    for (size_t i = 0; i < state->range_count; i++) {
        const struct km_pmm_range *range = &state->ranges[i];
        uint64_t range_pages = (range->end - range->start) / KM_PAGE_SIZE;
        uint64_t run = 0;

        if (need > range_pages)
            continue;

        for (uint64_t j = 0; j < range_pages; j++) {
            if (bitmap_get(state->used, range->base_page + j)) {
                run = 0;
                continue;
            }
            run++;
            if (run == need) {
                uint64_t first = j + 1U - need;
                uint64_t pa = range->start + first * KM_PAGE_SIZE;

                for (uint64_t k = 0; k < need; k++)
                    bitmap_set(state->used, range->base_page + first + k);
                state->allocated_pages += need;
                state->free_pages -= need;
                *out_pa = pa;
                return KM_OK;
            }
        }
    }

    return KM_ERR_NOMEM;
}

km_status_t km_pmm_free_pages(struct km_pmm *pmm, uint64_t pa, size_t pages)
{
    struct km_pmm_state *state;
    const uint64_t max_pages = ~(uint64_t)0 / KM_PAGE_SIZE;
    uint64_t bytes;
    uint64_t end;
    uint64_t first_page;
    size_t range_index;

    if (pmm == NULL || pmm->state == NULL)
        return KM_ERR_INVALID;
    if (pages == 0)
        return KM_ERR_INVALID;
    if ((uint64_t)pages > max_pages)
        return KM_ERR_INVALID;

    bytes = (uint64_t)pages * KM_PAGE_SIZE;
    if (pa > ~(uint64_t)0 - bytes)
        return KM_ERR_INVALID;
    if ((pa & (KM_PAGE_SIZE - 1U)) != 0)
        return KM_ERR_ALIGN;

    end = pa + bytes;
    state = (struct km_pmm_state *)pmm->state;
    if (!find_range(state, pa, &range_index))
        return KM_ERR_RANGE;
    if (end > state->ranges[range_index].end)
        return KM_ERR_RANGE;

    first_page = page_index_of(&state->ranges[range_index], pa);

    for (uint64_t i = 0; i < pages; i++) {
        if (bitmap_get(state->reserved, first_page + i))
            return KM_ERR_RESERVED;
    }
    for (uint64_t i = 0; i < pages; i++) {
        if (!bitmap_get(state->used, first_page + i))
            return KM_ERR_NOT_ALLOCATED;
    }
    for (uint64_t i = 0; i < pages; i++)
        bitmap_clear(state->used, first_page + i);

    state->allocated_pages -= pages;
    state->free_pages += pages;
    return KM_OK;
}

km_status_t km_pmm_get_stats(const struct km_pmm *pmm, struct km_pmm_stats *out)
{
    struct km_pmm_state *state;

    if (pmm == NULL || pmm->state == NULL || out == NULL)
        return KM_ERR_INVALID;

    state = (struct km_pmm_state *)pmm->state;
    out->managed_pages = state->managed_pages;
    out->free_pages = state->free_pages;
    out->allocated_pages = state->allocated_pages;
    out->reserved_pages = state->reserved_pages;
    out->range_count = (uint64_t)state->range_count;
    out->reserved_entry_count = (uint64_t)state->reserved_count;
    return KM_OK;
}
