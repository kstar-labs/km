/* SPDX-License-Identifier: MIT */

#ifndef KM_PAGE_H
#define KM_PAGE_H

#include "km/config.h"
#include "km/types.h"

/*
 * 页大小的唯一定义。
 *
 * 默认 4 KiB 是当前实验底座的配置，不是“所有架构都是 4 KiB”的假设。
 * 核心和宿主都通过这里的宏取页大小，不要在其他文件里写死 4096。
 */

#define KM_PAGE_SHIFT KM_CONFIG_PAGE_SHIFT
#define KM_PAGE_SIZE  ((uint64_t)1U << KM_PAGE_SHIFT)
#define KM_PAGE_MASK  (~(KM_PAGE_SIZE - 1U))

#endif /* KM_PAGE_H */
