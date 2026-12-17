/* SPDX-License-Identifier: MIT */

#ifndef KM_SLAB_H
#define KM_SLAB_H

#include "km/page_provider.h"
#include "km/status.h"
#include "km/types.h"

/*
 * 阶段 4：可选的对象缓存层（slab/kmalloc 风格）。
 *
 * 分层选择：
 *   - 用户可以直接用 km_buddy 或 km_pmm 分配页；
 *   - 也可以初始化 km_slab，通过 config.pages（km_page_provider）选择页后端；
 *     km_buddy_page_provider() 与 km_pmm_page_provider() 提供两种现成适配器。
 *
 * Sizes <= KM_SLAB_MAX_SMALL 用固定 size class 和小对象 slab；更大的 size
 * 直接按 order 向页后端回退。当前 API 对齐/清零契约：
 *   - 小对象的地址按所属 size class 对齐（最小 16 字节）；
 *   - 大对象页对齐；
 *   - 分配不清零页/对象内容。
 *
 * 当前阶段不做 per-CPU、后台 shrink/reclaim、NUMA；空 slab 在最后一个对象
 * 释放时同步归还页后端。大对象释放后保留一个 tombstone 记录，便于在记录被
 * 复用前识别重复释放；跨复用的 double-free 无法可靠检测，详见阶段日志。
 */

#define KM_SLAB_ARENA_ALIGN 16U
#define KM_SLAB_MIN_ALIGN 16U
#define KM_SLAB_MAX_SMALL 2048U
#define KM_SLAB_CLASS_COUNT 8U
#define KM_SLAB_MAX_OBJECTS 1024U
#define KM_SLAB_MAX_ORDER 20U

struct km_slab_config {
    struct km_page_provider pages;
    size_t slab_order; /* 小对象 slab 的 order（页数为 2^slab_order） */
    size_t max_order;  /* 大对象回退允许的最大 order，必须 >= slab_order */
    size_t max_slabs;  /* 同时活跃的 slab 描述符/元数据槽数量 */
    size_t max_large;  /* 大对象记录槽数量（含 freed tombstone） */
};

struct km_slab_class_stats {
    uint64_t object_size;
    uint64_t slab_count;
    uint64_t partial_slabs;
    uint64_t full_slabs;
    uint64_t total_objects;
    uint64_t allocated_objects;
    uint64_t free_objects;
};

struct km_slab_stats {
    uint64_t slab_count;
    uint64_t slab_pages;
    uint64_t large_active;
    uint64_t large_pages;
    uint64_t large_freed_records;
    struct km_slab_class_stats classes[KM_SLAB_CLASS_COUNT];
};

struct km_slab {
    void *state;
};

/*
 * km_slab_metadata_size - 计算 slab 元数据所需 arena 字节数
 *
 * 配置要求：
 *   - pages.alloc_order/pages.free_order 非空，pages.max_order 有效；
 *   - slab_order <= max_order <= pages.max_order <= KM_SLAB_MAX_ORDER；
 *   - max_slabs > 0；slab 页数至少能容纳 KM_SLAB_MAX_SMALL，且每个 slab
 *     的对象槽位不超过 KM_SLAB_MAX_OBJECTS；
 *   - max_large 可为 0（表示禁用大对象回退）。
 */
km_status_t km_slab_metadata_size(const struct km_slab_config *config, size_t *out_bytes);

/*
 * km_slab_init - 初始化 slab 分配器
 *
 * arena 按 KM_SLAB_ARENA_ALIGN 对齐；失败时 slab->state 置 NULL。
 * 初始化不向页后端申请页。
 */
km_status_t km_slab_init(struct km_slab *slab, const struct km_slab_config *config,
                         void *arena, size_t arena_size);

/*
 * km_slab_alloc - 分配对象
 *
 *  - size == 0 或 size 超过 max_order 可覆盖的字节数：KM_ERR_INVALID；
 *  - 页后端/内部元数据不足：返回对应错误（页后端 NOMEM、表满 CAPACITY）；
 *  - 成功写 *out_ptr；失败不修改 *out_ptr；
 *  - 当前不清零内容；
 *  - max_large == 0 时大对象请求返回 KM_ERR_CAPACITY。
 */
km_status_t km_slab_alloc(struct km_slab *slab, size_t size, void **out_ptr);

/*
 * km_slab_free - 释放对象
 *
 *  - ptr == NULL：成功 no-op（要求 slab 句柄有效）；
 *  - ptr 在某 slab 页范围内：必须按对象槽对齐，否则 KM_ERR_ALIGN；
 *    槽位未分配返回 KM_ERR_NOT_ALLOCATED（立即 double free）；
 *  - ptr 是大对象起点：归还页；释放记录保留为 tombstone，重复释放返回
 *    KM_ERR_NOT_ALLOCATED；
 *  - 其它指针：KM_ERR_INVALID，不修改状态；
 *  - 当归属 slab 的最后一个对象被释放时，slab 的页同步归还页后端；
 *    之后同一指针只能作为“未归属指针”被拒绝，若页已被复用则属于跨复用
 *    检测限制。
 *
 * 错误路径不修改对象/元数据（成功释放才更新状态）。
 */
km_status_t km_slab_free(struct km_slab *slab, void *ptr);

/* 读取统计快照；slab 未初始化/参数非法返回 KM_ERR_INVALID。 */
km_status_t km_slab_get_stats(const struct km_slab *slab, struct km_slab_stats *out);

#endif /* KM_SLAB_H */
