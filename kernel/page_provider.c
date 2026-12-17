/* SPDX-License-Identifier: MIT */

#include "km/page_provider.h"

#include "km/buddy.h"
#include "km/pmm.h"

static km_status_t buddy_alloc_order(void *ctx, size_t order, uint64_t *out_pa)
{
    return km_buddy_alloc((struct km_buddy *)ctx, order, out_pa);
}

static void buddy_free_order(void *ctx, uint64_t pa, size_t order)
{
    (void)km_buddy_free((struct km_buddy *)ctx, pa, order);
}

km_status_t km_buddy_page_provider(struct km_buddy *buddy, struct km_page_provider *out)
{
    if (buddy == NULL || out == NULL)
        return KM_ERR_INVALID;
    out->ctx = buddy;
    out->max_order = KM_BUDDY_MAX_ORDER;
    out->alloc_order = buddy_alloc_order;
    out->free_order = buddy_free_order;
    return KM_OK;
}

static km_status_t pmm_alloc_order(void *ctx, size_t order, uint64_t *out_pa)
{
    if (order > 30U)
        return KM_ERR_INVALID;
    return km_pmm_alloc_pages((struct km_pmm *)ctx, (size_t)1U << order, out_pa);
}

static void pmm_free_order(void *ctx, uint64_t pa, size_t order)
{
    if (order > 30U)
        return;
    (void)km_pmm_free_pages((struct km_pmm *)ctx, pa, (size_t)1U << order);
}

km_status_t km_pmm_page_provider(struct km_pmm *pmm, struct km_page_provider *out)
{
    if (pmm == NULL || out == NULL)
        return KM_ERR_INVALID;
    out->ctx = pmm;
    out->max_order = KM_PAGE_PROVIDER_MAX_ORDER;
    out->alloc_order = pmm_alloc_order;
    out->free_order = pmm_free_order;
    return KM_OK;
}
