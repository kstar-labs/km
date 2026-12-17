/* SPDX-License-Identifier: MIT */

#include "km/memmap.h"

/*
 * 阶段 2a 桩：由学习者实现。
 *
 * 当前只返回 KM_ERR_UNIMPLEMENTED，让阶段 2 测试能编译、运行并以 FAIL
 * 暴露“尚未实现”。实现时替换本文件，不要改公共头的契约去迁就测试。
 */
km_status_t km_memmap_normalize(const struct km_mem_range *raw, size_t raw_count,
                                struct km_mem_range *out, size_t out_capacity,
                                size_t *out_count)
{
    (void)raw;
    (void)raw_count;
    (void)out;
    (void)out_capacity;
    if (out_count != NULL)
        *out_count = 0;
    return KM_ERR_UNIMPLEMENTED;
}
