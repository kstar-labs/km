/* SPDX-License-Identifier: MIT */

#ifndef KM_STATUS_H
#define KM_STATUS_H

/*
 * km 公共返回值。
 *
 * 不使用地址 0 作为失败哨兵：物理地址 0 也可能是合法页。需要返回地址的
 * API 用 out 参数，失败时返回非 KM_OK。
 */

typedef enum {
    KM_OK = 0,

    KM_ERR_INVALID = 1,       /* NULL/坏参数、非法区间、坏配置 */
    KM_ERR_ALIGN = 2,         /* 需要页对齐/arena 对齐的地址不满足 */
    KM_ERR_RANGE = 3,         /* 地址/区间不在 managed 页内，或跨过空洞 */
    KM_ERR_NOMEM = 4,         /* 没有满足连续的可用页 */
    KM_ERR_CAPACITY = 5,      /* arena、输出数组或保留区表容量不足 */
    KM_ERR_RESERVED = 6,      /* 试图释放保留页 */
    KM_ERR_NOT_ALLOCATED = 7, /* 释放未分配的页（包含重复释放） */
    KM_ERR_BUSY = 8,          /* 运行时 reserve 覆盖了已分配页 */
    KM_ERR_UNIMPLEMENTED = 9, /* 阶段 2 桩；实现后不应返回 */
    KM_ERR_EMPTY = 10,        /* 本地缓存为空（正常 fast-path miss） */
    KM_ERR_FULL = 11          /* 本地缓存已满（正常 fast-path miss） */
} km_status_t;

#endif /* KM_STATUS_H */
