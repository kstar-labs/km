/* SPDX-License-Identifier: MIT */

#include "km/pmm.h"

/*
 * 阶段 2b 桩：由学习者实现。
 *
 * 这里保留完整 API 形状，让阶段 2 测试先编译并明确失败；不要在这个文件里
 * 保留任何“看似能用”的半实现。实现完成后，KM_ERR_UNIMPLEMENTED 不应再
 * 由这些函数返回。
 */

km_status_t km_pmm_metadata_size(const struct km_pmm_config *config, size_t *out_bytes)
{
    (void)config;
    if (out_bytes != NULL)
        *out_bytes = 0;
    return KM_ERR_UNIMPLEMENTED;
}

km_status_t km_pmm_init(struct km_pmm *pmm, const struct km_pmm_config *config, void *arena,
                        size_t arena_size)
{
    (void)config;
    (void)arena;
    (void)arena_size;
    if (pmm != NULL)
        pmm->state = NULL;
    return KM_ERR_UNIMPLEMENTED;
}

km_status_t km_pmm_reserve(struct km_pmm *pmm, uint64_t start, uint64_t end, const char *tag)
{
    (void)pmm;
    (void)start;
    (void)end;
    (void)tag;
    return KM_ERR_UNIMPLEMENTED;
}

km_status_t km_pmm_alloc_pages(struct km_pmm *pmm, size_t pages, uint64_t *out_pa)
{
    (void)pmm;
    (void)pages;
    (void)out_pa;
    return KM_ERR_UNIMPLEMENTED;
}

km_status_t km_pmm_free_pages(struct km_pmm *pmm, uint64_t pa, size_t pages)
{
    (void)pmm;
    (void)pa;
    (void)pages;
    return KM_ERR_UNIMPLEMENTED;
}

km_status_t km_pmm_get_stats(const struct km_pmm *pmm, struct km_pmm_stats *out)
{
    (void)pmm;
    (void)out;
    return KM_ERR_UNIMPLEMENTED;
}
