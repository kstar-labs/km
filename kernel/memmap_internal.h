/* SPDX-License-Identifier: MIT */

#ifndef KM_MEMMAP_INTERNAL_H
#define KM_MEMMAP_INTERNAL_H

#include "km/memmap.h"

/*
 * 阶段 2 内部用的归一化迭代器。
 *
 * 它把 raw 可用区间按 km_memmap_normalize() 的规则依次产出合并后的页区间，
 * 不需要把排序结果存到临时数组里。公共的 normalize() 和 PMM 的 metadata
 * 规划/初始化共用它，避免两份归一化算法漂移。
 */
struct km_memmap_iter {
    const struct km_mem_range *raw;
    size_t raw_count;
    uint64_t cursor;
    bool have_cursor;
};

km_status_t km_memmap_iter_init(struct km_memmap_iter *iter,
                                const struct km_mem_range *raw, size_t raw_count);

/*
 * 取下一个合并后的页区间。返回 false 表示已经没有区间。
 * iter 必须在 init 成功后才使用；所有 raw 区间已校验过 start <= end。
 */
bool km_memmap_iter_next(struct km_memmap_iter *iter, uint64_t *start, uint64_t *end);

#endif /* KM_MEMMAP_INTERNAL_H */
