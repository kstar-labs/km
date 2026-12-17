/* SPDX-License-Identifier: MIT */

#include "km/slab.h"

#include "km/host.h"
#include "km/page.h"

/*
 * 阶段 4：固定 size class 的 slab 分配器。
 *
 * 小对象从 slab 页中按 class 切槽位；每个 slab 的位图/freelist 节点放在宿主
 * 提供的 arena 中，不占用对象页，也不需要访问页内容来维护元数据。只有返回给
 * 调用者的对象指针由宿主 direct-map port 转换得到。
 *
 * 当前简化：
 *   - slab 的最后一个对象释放时，同步把整块页归还页后端；不缓存 empty slab；
 *   - 大对象直接向页后端申请 2^order 页；
 *   - 大对象释放记录保留为 tombstone，直到记录槽需要复用；
 *   - 不做 per-CPU / 后台 shrink / NUMA。
 */

#define SLAB_DESC_UNUSED 0U
#define SLAB_DESC_PARTIAL 1U
#define SLAB_DESC_FULL 2U

#define SLAB_RECORD_UNUSED 0U
#define SLAB_RECORD_ACTIVE 1U
#define SLAB_RECORD_FREED 2U

#define SLAB_NO_OBJECT 0xFFFFU

static const size_t slab_class_sizes[KM_SLAB_CLASS_COUNT] = {
    16U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U,
};

struct km_slab_desc {
    uint64_t pa;
    uint8_t *va;
    struct km_slab_desc *next;
    struct km_slab_desc *prev;
    uint8_t *bitmap;
    uint16_t *free_next;
    uint16_t free_head;
    uint16_t free_count;
    uint16_t object_count;
    uint8_t class_index;
    uint8_t state;
};

struct km_large_record {
    uint64_t pa;
    uint8_t *va;
    size_t order;
    size_t pages;
    uint8_t state;
};

struct km_slab_state {
    struct km_page_provider pages;
    struct km_slab_desc *slabs;
    uint8_t *bitmaps;
    uint16_t *free_next;
    struct km_large_record *large;
    struct km_slab_desc *partial_heads[KM_SLAB_CLASS_COUNT];
    size_t slab_order;
    size_t max_order;
    size_t max_slabs;
    size_t max_large;
    size_t slab_bytes;
    size_t max_objects;
    size_t bitmap_bytes;
    size_t max_large_bytes;
    size_t class_objects[KM_SLAB_CLASS_COUNT];
};

struct km_slab_plan {
    size_t slab_bytes;
    size_t max_objects;
    size_t bitmap_bytes;
    size_t max_large_bytes;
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
    const size_t mask = (size_t)KM_SLAB_ARENA_ALIGN - 1U;

    if (*value > ~(size_t)0 - mask)
        return false;
    *value = (*value + mask) & ~mask;
    return true;
}

static bool bitmap_get(const uint8_t *bitmap, size_t bit)
{
    return (bitmap[bit >> 3U] & (uint8_t)(1U << (bit & 7U))) != 0;
}

static void bitmap_set(uint8_t *bitmap, size_t bit)
{
    bitmap[bit >> 3U] |= (uint8_t)(1U << (bit & 7U));
}

static void bitmap_clear(uint8_t *bitmap, size_t bit)
{
    bitmap[bit >> 3U] &= (uint8_t)~(uint8_t)(1U << (bit & 7U));
}

static km_status_t plan_make(const struct km_slab_config *config, struct km_slab_plan *plan)
{
    uint64_t slab_bytes64;
    uint64_t max_large_bytes64;
    size_t slab_bytes;
    size_t max_objects;
    size_t bitmap_bytes;

    if (config == NULL || plan == NULL)
        return KM_ERR_INVALID;
    if (config->pages.alloc_order == NULL || config->pages.free_order == NULL)
        return KM_ERR_INVALID;
    if (config->max_slabs == 0)
        return KM_ERR_INVALID;
    if (config->max_order > KM_SLAB_MAX_ORDER)
        return KM_ERR_INVALID;
    if (config->slab_order > config->max_order)
        return KM_ERR_INVALID;
    if (config->max_order > config->pages.max_order)
        return KM_ERR_INVALID;

    slab_bytes64 = (uint64_t)KM_PAGE_SIZE << config->slab_order;
    if ((uint64_t)(size_t)slab_bytes64 != slab_bytes64)
        return KM_ERR_INVALID;
    slab_bytes = (size_t)slab_bytes64;
    if (slab_bytes < KM_SLAB_MAX_SMALL)
        return KM_ERR_INVALID;

    max_objects = slab_bytes / KM_SLAB_MIN_ALIGN;
    if (max_objects == 0 || max_objects > KM_SLAB_MAX_OBJECTS)
        return KM_ERR_INVALID;
    bitmap_bytes = max_objects / 8U + ((max_objects % 8U) != 0U);

    max_large_bytes64 = (uint64_t)KM_PAGE_SIZE << config->max_order;
    if ((uint64_t)(size_t)max_large_bytes64 != max_large_bytes64)
        return KM_ERR_INVALID;

    plan->slab_bytes = slab_bytes;
    plan->max_objects = max_objects;
    plan->bitmap_bytes = bitmap_bytes;
    plan->max_large_bytes = (size_t)max_large_bytes64;
    return KM_OK;
}

static km_status_t layout_compute(const struct km_slab_plan *plan,
                                  const struct km_slab_config *config,
                                  size_t *out_slabs_offset, size_t *out_bitmaps_offset,
                                  size_t *out_free_next_offset, size_t *out_large_offset,
                                  size_t *out_total_size)
{
    size_t offset = sizeof(struct km_slab_state);
    size_t bytes;

    if (!size_align_up(&offset))
        return KM_ERR_CAPACITY;
    *out_slabs_offset = offset;
    if (!size_mul(config->max_slabs, sizeof(struct km_slab_desc), &bytes) ||
        !size_add(&offset, bytes) || !size_align_up(&offset))
        return KM_ERR_CAPACITY;

    *out_bitmaps_offset = offset;
    if (!size_mul(config->max_slabs, plan->bitmap_bytes, &bytes) ||
        !size_add(&offset, bytes) || !size_align_up(&offset))
        return KM_ERR_CAPACITY;

    *out_free_next_offset = offset;
    if (!size_mul(config->max_slabs, plan->max_objects, &bytes) ||
        !size_mul(bytes, sizeof(uint16_t), &bytes) ||
        !size_add(&offset, bytes) || !size_align_up(&offset))
        return KM_ERR_CAPACITY;

    *out_large_offset = offset;
    if (!size_mul(config->max_large, sizeof(struct km_large_record), &bytes) ||
        !size_add(&offset, bytes) || !size_align_up(&offset))
        return KM_ERR_CAPACITY;

    *out_total_size = offset;
    return KM_OK;
}

static void partial_insert(struct km_slab_state *state, struct km_slab_desc *desc)
{
    struct km_slab_desc *head = state->partial_heads[desc->class_index];

    desc->prev = NULL;
    desc->next = head;
    if (head != NULL)
        head->prev = desc;
    state->partial_heads[desc->class_index] = desc;
}

static void partial_remove(struct km_slab_state *state, struct km_slab_desc *desc)
{
    if (desc->prev != NULL)
        desc->prev->next = desc->next;
    else
        state->partial_heads[desc->class_index] = desc->next;
    if (desc->next != NULL)
        desc->next->prev = desc->prev;
    desc->prev = NULL;
    desc->next = NULL;
}

static uint16_t object_pop(struct km_slab_desc *desc)
{
    uint16_t object = desc->free_head;

    if (object == SLAB_NO_OBJECT)
        return object;
    desc->free_head = desc->free_next[object];
    bitmap_set(desc->bitmap, object);
    desc->free_count--;
    return object;
}

static void object_push(struct km_slab_desc *desc, uint16_t object)
{
    desc->free_next[object] = desc->free_head;
    desc->free_head = object;
    desc->free_count++;
    bitmap_clear(desc->bitmap, object);
}

static size_t class_index_for(size_t size)
{
    for (size_t i = 0; i < KM_SLAB_CLASS_COUNT; i++) {
        if (size <= slab_class_sizes[i])
            return i;
    }
    return KM_SLAB_CLASS_COUNT;
}

static void *object_pointer(const struct km_slab_desc *desc, size_t class_index,
                            size_t object)
{
    return (void *)(desc->va + object * slab_class_sizes[class_index]);
}

/*
 * 从页后端取一个 slab，分配到至少一个对象。调用者必须已经选好空描述符。
 */
static km_status_t slab_acquire(struct km_slab_state *state, size_t class_index,
                                uint8_t **out_pointer)
{
    struct km_slab_desc *desc = NULL;
    uint64_t pa = 0;
    uint8_t *va;
    uint16_t object;
    size_t count;
    km_status_t status;

    for (size_t i = 0; i < state->max_slabs; i++) {
        if (state->slabs[i].state == SLAB_DESC_UNUSED) {
            desc = &state->slabs[i];
            break;
        }
    }
    if (desc == NULL)
        return KM_ERR_CAPACITY;

    status = state->pages.alloc_order(state->pages.ctx, state->slab_order, &pa);
    if (status != KM_OK)
        return status;

    va = (uint8_t *)km_host_phys_to_virt(pa);
    if (va == NULL) {
        state->pages.free_order(state->pages.ctx, pa, state->slab_order);
        return KM_ERR_NOMEM;
    }

    count = state->class_objects[class_index];
    if (count == 0 || count > 0xFFFFU) {
        state->pages.free_order(state->pages.ctx, pa, state->slab_order);
        return KM_ERR_CAPACITY;
    }

    desc->pa = pa;
    desc->va = va;
    desc->class_index = (uint8_t)class_index;
    desc->object_count = (uint16_t)count;
    desc->free_count = (uint16_t)count;
    desc->free_head = 0;
    desc->next = NULL;
    desc->prev = NULL;
    desc->state = SLAB_DESC_UNUSED;
    desc->bitmap = state->bitmaps + (size_t)(desc - state->slabs) * state->bitmap_bytes;
    desc->free_next = state->free_next +
                      (size_t)(desc - state->slabs) * state->max_objects;

    zero_bytes(desc->bitmap, state->bitmap_bytes);
    for (size_t i = 0; i < count; i++)
        desc->free_next[i] = (i + 1U < count) ? (uint16_t)(i + 1U) : SLAB_NO_OBJECT;

    object = object_pop(desc);
    if (object == SLAB_NO_OBJECT) {
        state->pages.free_order(state->pages.ctx, pa, state->slab_order);
        desc->state = SLAB_DESC_UNUSED;
        return KM_ERR_CAPACITY;
    }

    if (desc->free_count == 0) {
        desc->state = SLAB_DESC_FULL;
    } else {
        desc->state = SLAB_DESC_PARTIAL;
        partial_insert(state, desc);
    }

    *out_pointer = (uint8_t *)object_pointer(desc, class_index, object);
    return KM_OK;
}

static km_status_t alloc_small(struct km_slab_state *state, size_t class_index,
                               void **out_pointer)
{
    struct km_slab_desc *desc = state->partial_heads[class_index];
    uint16_t object;

    if (desc == NULL)
        return slab_acquire(state, class_index, (uint8_t **)out_pointer);

    object = object_pop(desc);
    if (object == SLAB_NO_OBJECT)
        return KM_ERR_CAPACITY;
    if (desc->free_count == 0) {
        partial_remove(state, desc);
        desc->state = SLAB_DESC_FULL;
    }
    *out_pointer = object_pointer(desc, class_index, object);
    return KM_OK;
}

static size_t order_for_pages(size_t pages)
{
    size_t order = 0;
    size_t blocks = 1;

    while (blocks < pages) {
        blocks <<= 1U;
        order++;
    }
    return order;
}

static km_status_t alloc_large(struct km_slab_state *state, size_t size, void **out_pointer)
{
    struct km_large_record *record = NULL;
    size_t order;
    uint64_t pa = 0;
    uint8_t *va;
    km_status_t status;

    if (state->max_large == 0)
        return KM_ERR_CAPACITY;

    for (size_t i = 0; i < state->max_large; i++) {
        if (state->large[i].state == SLAB_RECORD_UNUSED) {
            record = &state->large[i];
            break;
        }
    }
    if (record == NULL) {
        for (size_t i = 0; i < state->max_large; i++) {
            if (state->large[i].state == SLAB_RECORD_FREED) {
                record = &state->large[i];
                break;
            }
        }
    }
    if (record == NULL)
        return KM_ERR_CAPACITY;

    order = order_for_pages((size + KM_PAGE_SIZE - 1U) / KM_PAGE_SIZE);
    if (order > state->max_order)
        return KM_ERR_INVALID;

    status = state->pages.alloc_order(state->pages.ctx, order, &pa);
    if (status != KM_OK)
        return status;

    va = (uint8_t *)km_host_phys_to_virt(pa);
    if (va == NULL) {
        state->pages.free_order(state->pages.ctx, pa, order);
        return KM_ERR_NOMEM;
    }

    record->pa = pa;
    record->va = va;
    record->order = order;
    record->pages = (size_t)1U << order;
    record->state = SLAB_RECORD_ACTIVE;
    *out_pointer = va;
    return KM_OK;
}

km_status_t km_slab_metadata_size(const struct km_slab_config *config, size_t *out_bytes)
{
    struct km_slab_plan plan;
    size_t slabs_offset;
    size_t bitmaps_offset;
    size_t free_next_offset;
    size_t large_offset;
    size_t total;
    km_status_t status;

    if (config == NULL || out_bytes == NULL)
        return KM_ERR_INVALID;
    status = plan_make(config, &plan);
    if (status != KM_OK)
        return status;
    status = layout_compute(&plan, config, &slabs_offset, &bitmaps_offset, &free_next_offset,
                            &large_offset, &total);
    if (status != KM_OK)
        return status;
    *out_bytes = total;
    return KM_OK;
}

km_status_t km_slab_init(struct km_slab *slab, const struct km_slab_config *config,
                         void *arena, size_t arena_size)
{
    struct km_slab_plan plan;
    struct km_slab_state *state;
    size_t slabs_offset;
    size_t bitmaps_offset;
    size_t free_next_offset;
    size_t large_offset;
    size_t total;
    km_status_t status;

    if (slab == NULL)
        return KM_ERR_INVALID;
    slab->state = NULL;
    if (config == NULL || arena == NULL)
        return KM_ERR_INVALID;
    if (((uintptr_t)arena & (KM_SLAB_ARENA_ALIGN - 1U)) != 0)
        return KM_ERR_ALIGN;

    status = plan_make(config, &plan);
    if (status != KM_OK)
        return status;
    status = layout_compute(&plan, config, &slabs_offset, &bitmaps_offset, &free_next_offset,
                            &large_offset, &total);
    if (status != KM_OK)
        return status;
    if (arena_size < total)
        return KM_ERR_CAPACITY;

    state = (struct km_slab_state *)arena;
    zero_bytes(state, sizeof(*state));
    state->pages = config->pages;
    state->slabs = (struct km_slab_desc *)(void *)((uint8_t *)arena + slabs_offset);
    state->bitmaps = (uint8_t *)arena + bitmaps_offset;
    state->free_next = (uint16_t *)(void *)((uint8_t *)arena + free_next_offset);
    state->large = (struct km_large_record *)(void *)((uint8_t *)arena + large_offset);
    state->slab_order = config->slab_order;
    state->max_order = config->max_order;
    state->max_slabs = config->max_slabs;
    state->max_large = config->max_large;
    state->slab_bytes = plan.slab_bytes;
    state->max_objects = plan.max_objects;
    state->bitmap_bytes = plan.bitmap_bytes;
    state->max_large_bytes = plan.max_large_bytes;

    for (size_t i = 0; i < KM_SLAB_CLASS_COUNT; i++)
        state->class_objects[i] = plan.slab_bytes / slab_class_sizes[i];
    for (size_t i = 0; i < config->max_slabs; i++)
        state->slabs[i].state = SLAB_DESC_UNUSED;
    for (size_t i = 0; i < config->max_large; i++)
        state->large[i].state = SLAB_RECORD_UNUSED;

    slab->state = state;
    return KM_OK;
}

km_status_t km_slab_alloc(struct km_slab *slab, size_t size, void **out_ptr)
{
    struct km_slab_state *state;
    size_t class_index;

    if (slab == NULL || slab->state == NULL || out_ptr == NULL)
        return KM_ERR_INVALID;
    if (size == 0)
        return KM_ERR_INVALID;

    state = (struct km_slab_state *)slab->state;
    if (size > state->max_large_bytes)
        return KM_ERR_INVALID;

    class_index = class_index_for(size);
    if (class_index < KM_SLAB_CLASS_COUNT)
        return alloc_small(state, class_index, out_ptr);
    return alloc_large(state, size, out_ptr);
}

km_status_t km_slab_free(struct km_slab *slab, void *ptr)
{
    struct km_slab_state *state;
    uintptr_t address;

    if (slab == NULL || slab->state == NULL)
        return KM_ERR_INVALID;
    if (ptr == NULL)
        return KM_OK;

    state = (struct km_slab_state *)slab->state;
    address = (uintptr_t)ptr;

    for (size_t i = 0; i < state->max_slabs; i++) {
        struct km_slab_desc *desc = &state->slabs[i];
        uintptr_t start;
        size_t offset;
        size_t class_size;
        size_t slot;

        if (desc->state == SLAB_DESC_UNUSED)
            continue;

        start = (uintptr_t)desc->va;
        if (address < start || address - start >= state->slab_bytes)
            continue;

        offset = (size_t)(address - start);
        class_size = slab_class_sizes[desc->class_index];
        if ((offset % class_size) != 0)
            return KM_ERR_ALIGN;
        slot = offset / class_size;
        if (slot >= desc->object_count)
            return KM_ERR_INVALID;
        if (!bitmap_get(desc->bitmap, slot))
            return KM_ERR_NOT_ALLOCATED;

        object_push(desc, (uint16_t)slot);
        if (desc->free_count == desc->object_count) {
            if (desc->state == SLAB_DESC_PARTIAL)
                partial_remove(state, desc);
            state->pages.free_order(state->pages.ctx, desc->pa, state->slab_order);
            desc->state = SLAB_DESC_UNUSED;
            desc->next = NULL;
            desc->prev = NULL;
            desc->va = NULL;
        } else if (desc->state == SLAB_DESC_FULL) {
            desc->state = SLAB_DESC_PARTIAL;
            partial_insert(state, desc);
        }
        return KM_OK;
    }

    for (size_t i = 0; i < state->max_large; i++) {
        struct km_large_record *record = &state->large[i];

        if (record->state == SLAB_RECORD_ACTIVE && (uintptr_t)record->va == address) {
            state->pages.free_order(state->pages.ctx, record->pa, record->order);
            record->state = SLAB_RECORD_FREED;
            return KM_OK;
        }
    }
    for (size_t i = 0; i < state->max_large; i++) {
        const struct km_large_record *record = &state->large[i];

        if (record->state == SLAB_RECORD_FREED && (uintptr_t)record->va == address)
            return KM_ERR_NOT_ALLOCATED;
    }

    return KM_ERR_INVALID;
}

km_status_t km_slab_get_stats(const struct km_slab *slab, struct km_slab_stats *out)
{
    struct km_slab_state *state;

    if (slab == NULL || slab->state == NULL || out == NULL)
        return KM_ERR_INVALID;

    state = (struct km_slab_state *)slab->state;
    zero_bytes(out, sizeof(*out));
    for (size_t i = 0; i < KM_SLAB_CLASS_COUNT; i++)
        out->classes[i].object_size = (uint64_t)slab_class_sizes[i];

    for (size_t i = 0; i < state->max_slabs; i++) {
        const struct km_slab_desc *desc = &state->slabs[i];
        struct km_slab_class_stats *stats;

        if (desc->state == SLAB_DESC_UNUSED)
            continue;
        stats = &out->classes[desc->class_index];
        stats->slab_count++;
        if (desc->state == SLAB_DESC_PARTIAL)
            stats->partial_slabs++;
        else if (desc->state == SLAB_DESC_FULL)
            stats->full_slabs++;
        stats->total_objects += desc->object_count;
        stats->free_objects += desc->free_count;
        stats->allocated_objects += desc->object_count - desc->free_count;
        out->slab_count++;
        out->slab_pages += (uint64_t)1U << state->slab_order;
    }

    for (size_t i = 0; i < state->max_large; i++) {
        const struct km_large_record *record = &state->large[i];

        if (record->state == SLAB_RECORD_ACTIVE) {
            out->large_active++;
            out->large_pages += record->pages;
        } else if (record->state == SLAB_RECORD_FREED) {
            out->large_freed_records++;
        }
    }

    return KM_OK;
}
