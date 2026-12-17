/* SPDX-License-Identifier: MIT */

#ifndef KM_PAGE_H
#define KM_PAGE_H

/*
 * 页大小的唯一定义。
 *
 * 阶段 1 的 x86_64 底座使用 4 KiB 页；buddy/slab 从同一常量取页大小，
 * 不要把 4096 写死在多个文件里。
 */

#define KM_PAGE_SIZE  4096U
#define KM_PAGE_SHIFT 12U
#define KM_PAGE_MASK  (~((uint64_t)KM_PAGE_SIZE - 1U))

#endif /* KM_PAGE_H */
