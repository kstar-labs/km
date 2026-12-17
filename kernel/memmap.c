/* SPDX-License-Identifier: MIT */

#include "km/memmap.h"

#include "memmap_internal.h"

/*
 * 把输入区间向内对齐到完整页：
 *   start 向上、end 向下；没有完整页时返回 false。
 * 所有输入端点都已经是 start <= end；对齐运算本身不能溢出成“更大的页”。
 */
static bool align_inward(uint64_t start, uint64_t end, uint64_t *out_start, uint64_t *out_end)
{
    const uint64_t mask = KM_PAGE_SIZE - 1U;
    uint64_t aligned_start;
    uint64_t aligned_end;

    if (start >= end)
        return false;

    aligned_start = start;
    if ((aligned_start & mask) != 0) {
        if (aligned_start > ~(uint64_t)0 - mask)
            return false;
        aligned_start = (aligned_start + mask) & ~mask;
    }

    aligned_end = end & ~mask;
    if (aligned_start >= aligned_end)
        return false;

    *out_start = aligned_start;
    *out_end = aligned_end;
    return true;
}

km_status_t km_memmap_iter_init(struct km_memmap_iter *iter,
                                const struct km_mem_range *raw, size_t raw_count)
{
    if (iter == NULL)
        return KM_ERR_INVALID;
    if (raw_count > 0 && raw == NULL)
        return KM_ERR_INVALID;

    for (size_t i = 0; i < raw_count; i++) {
        if (raw[i].start > raw[i].end)
            return KM_ERR_INVALID;
    }

    iter->raw = raw;
    iter->raw_count = raw_count;
    iter->cursor = 0;
    iter->have_cursor = false;
    return KM_OK;
}

bool km_memmap_iter_next(struct km_memmap_iter *iter, uint64_t *start, uint64_t *end)
{
    uint64_t group_start = 0;
    uint64_t group_end;
    bool found = false;

    if (iter == NULL)
        return false;

    /*
     * 当前游标之前的所有输入区间都已经属于上一个合并组。找到下一个
     * 最小的对齐起点；它比游标严格大（相邻区间已经在上一组里被合并）。
     */
    for (size_t i = 0; i < iter->raw_count; i++) {
        uint64_t s;
        uint64_t e;

        if (!align_inward(iter->raw[i].start, iter->raw[i].end, &s, &e))
            continue;
        if (iter->have_cursor && s <= iter->cursor)
            continue;
        if (!found || s < group_start) {
            group_start = s;
            found = true;
        }
    }

    if (!found)
        return false;

    /*
     * 把起点落在当前组末尾以内的区间都并进来；继续扩展直到稳定。
     * 相邻（start == group_end）也算并进来。
     */
    group_end = group_start;
    for (;;) {
        bool changed = false;

        for (size_t i = 0; i < iter->raw_count; i++) {
            uint64_t s;
            uint64_t e;

            if (!align_inward(iter->raw[i].start, iter->raw[i].end, &s, &e))
                continue;
            if (s <= group_end && e > group_end) {
                group_end = e;
                changed = true;
            }
        }
        if (!changed)
            break;
    }

    iter->cursor = group_end;
    iter->have_cursor = true;
    if (start != NULL)
        *start = group_start;
    if (end != NULL)
        *end = group_end;
    return true;
}

km_status_t km_memmap_normalize(const struct km_mem_range *raw, size_t raw_count,
                                struct km_mem_range *out, size_t out_capacity,
                                size_t *out_count)
{
    struct km_memmap_iter iter;
    size_t produced = 0;
    km_status_t status;

    if (out_count == NULL)
        return KM_ERR_INVALID;
    if (raw_count > 0 && raw == NULL)
        return KM_ERR_INVALID;
    if (out_capacity > 0 && out == NULL)
        return KM_ERR_INVALID;

    status = km_memmap_iter_init(&iter, raw, raw_count);
    if (status != KM_OK)
        return status;

    for (;;) {
        uint64_t start;
        uint64_t end;

        if (!km_memmap_iter_next(&iter, &start, &end))
            break;
        if (produced >= out_capacity)
            return KM_ERR_CAPACITY;
        out[produced].start = start;
        out[produced].end = end;
        produced++;
    }

    *out_count = produced;
    return KM_OK;
}
