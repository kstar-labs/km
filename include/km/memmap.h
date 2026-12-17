/* SPDX-License-Identifier: MIT */

#ifndef KM_MEMMAP_H
#define KM_MEMMAP_H

#include "km/page.h"
#include "km/status.h"
#include "km/types.h"

/*
 * 阶段 2a：可用物理内存区间归一化。
 *
 * 输入是主机从 boot 内存地图中筛出的“可用 RAM”区间（不可用/保留类型的
 * 区间不要传入；那些区间不在 managed 集合里）。这里不涉及架构相关的
 * E820/DT/Multiboot 类型编码；主机负责把平台类型映射成“可用/不可用”。
 *
 * 区间语义：[start, end)，字节地址。所有输出区间都被页对齐。
 */

struct km_mem_range {
    uint64_t start;
    uint64_t end;
};

/*
 * km_memmap_normalize - 把可用区间规范成可管理的页区间
 *
 * 规则：
 *  - start > end：KM_ERR_INVALID；start == end：忽略（不产生页）；
 *  - 每个输入区间按 KM_PAGE_SIZE 向内取整：start 向上、end 向下。
 *    只有完全落在输入区间内的整页才会被管理（部分页宁可不给，不能多给）；
 *  - 输出的区间严格递增、互不重叠、相邻区间会合并；
 *  - 容量不足返回 KM_ERR_CAPACITY；成功才写 *out_count；
 *  - raw_count == 0 是合法的，结果为 0 个区间；
 *  - raw 只有在 raw_count == 0 时可以为 NULL；out 只有在 out_capacity == 0
 *    时可以为 NULL；out_count 必须非 NULL；
 *  - raw 与 out 缓冲区不得重叠（函数可能原地排序，不能保证别名安全）；
 *  - 不分配内存，不访问页内容，不做锁；单核、非 IRQ 上下文使用。
 */
km_status_t km_memmap_normalize(const struct km_mem_range *raw, size_t raw_count,
                                struct km_mem_range *out, size_t out_capacity,
                                size_t *out_count);

#endif /* KM_MEMMAP_H */
