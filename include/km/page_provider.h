/* SPDX-License-Identifier: MIT */

#ifndef KM_PAGE_PROVIDER_H
#define KM_PAGE_PROVIDER_H

#include "km/status.h"
#include "km/types.h"

/*
 * 页后端的极小抽象：slab 只通过它申请/归还 2^order 个连续页。
 *
 * 这是“用户可以选择页分配器”的接缝：
 *   - km_buddy_page_provider() 适配 km_buddy；
 *   - km_pmm_page_provider()   适配 km_pmm；
 *   - 也可以用自定义函数指针接入别的页分配器。
 *
 * 约定：
 *   - alloc_order 失败时返回页分配器的错误，且不写 *out_pa；
 *   - free_order 只能收到 alloc_order 成功返回的块，且必须成功；因此返回
 *     void（无效释放由提供者/调用者的契约排除）；
 *   - 页块至少页对齐、连续，实际对齐/其它保证由提供者决定；slab 不要求
 *     块按 2^order 对齐，只要求页级连续；
 *   - max_order 是提供者能接受的最高 order。
 */
struct km_page_provider {
    void *ctx;
    size_t max_order;
    km_status_t (*alloc_order)(void *ctx, size_t order, uint64_t *out_pa);
    void (*free_order)(void *ctx, uint64_t pa, size_t order);
};

struct km_buddy;
struct km_pmm;

/* 适配上已有实例；只填写 provider，不取得实例所有权。 */
km_status_t km_buddy_page_provider(struct km_buddy *buddy, struct km_page_provider *out);
km_status_t km_pmm_page_provider(struct km_pmm *pmm, struct km_page_provider *out);

#define KM_PAGE_PROVIDER_MAX_ORDER 30U

#endif /* KM_PAGE_PROVIDER_H */
