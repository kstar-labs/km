/* SPDX-License-Identifier: MIT */

#ifndef KM_BUDDY_H
#define KM_BUDDY_H

#include "km/config.h"
#include "km/memmap.h"
#include "km/page.h"
#include "km/status.h"
#include "km/types.h"

/*
 * 阶段 3：按 order 管理的 buddy 物理页分配器。
 *
 * 与阶段 2 的 bitmap PMM 并列存在：
 *   - km_pmm：按“任意连续页数”分配，简单、低开销的位图实现；
 *   - km_buddy：按 2^order 页分配，支持拆分/合并，适合 slab/VM 等上层。
 * 两者共享 memmap 归一化、status、reserved 语义，但不共享实例状态。
 *
 * 本阶段同样只做单核、无锁、非 IRQ 的内存抽象；不访问页内容，不清零页，
 * 不依赖架构指令或宿主 direct map。
 */

#define KM_BUDDY_ARENA_ALIGN 16U
#define KM_BUDDY_MAX_ORDER   KM_CONFIG_BUDDY_MAX_ORDER

KM_STATIC_ASSERT(KM_BUDDY_MAX_ORDER < 127U, "buddy marker needs an order range below 127");
KM_STATIC_ASSERT(KM_BUDDY_MAX_ORDER <= 30U, "buddy block size must fit in 64-bit arithmetic");

/* 初始/运行时保留区；区间和 tag 的约定与 stage 2 相同。 */
struct km_buddy_reserved {
    uint64_t start;
    uint64_t end;
    const char *tag;
};

struct km_buddy_config {
    const struct km_mem_range *usable; /* 原始可用区间，PMM 内部归一化 */
    size_t usable_count;
    const struct km_buddy_reserved *reserved;
    size_t reserved_count;
    size_t reserved_capacity;
};

/*
 * 统计快照。
 *
 * 恒有：
 *   managed_pages == free_pages + allocated_pages + reserved_pages
 *   free_pages == sum(free_blocks[o] * (1 << o), o = 0..MAX_ORDER)
 *
 * free_blocks[o] 是当前 order o 的空闲 block 数（只统计自由块标记，不统计
 * 已分配 block）。它是诊断/不变量校验用的可观测结果。
 */
struct km_buddy_stats {
    uint64_t managed_pages;
    uint64_t free_pages;
    uint64_t allocated_pages;
    uint64_t reserved_pages;
    uint64_t range_count;
    uint64_t reserved_entry_count;
    uint64_t free_blocks[KM_BUDDY_MAX_ORDER + 1];
};

/* 调用者持有的句柄；state 指向 arena 内的内部状态。 */
struct km_buddy {
    void *state;
};

/*
 * km_buddy_metadata_size - 计算该配置所需 arena 字节数
 *
 * 语义与 km_pmm_metadata_size() 相同：返回值足够，init 要求 arena_size
 * 不小于该值；配置非法时返回对应参数错误。
 */
km_status_t km_buddy_metadata_size(const struct km_buddy_config *config, size_t *out_bytes);

/*
 * km_buddy_init - 初始化 buddy 实例
 *
 *  - arena 按 KM_BUDDY_ARENA_ALIGN 对齐，否则 KM_ERR_ALIGN；
 *  - 归一化 usable 后至少一页；初始保留区先被标记，再据此构造自由块；
 *  - 所有初始 state 的 free block 按 2^order 对齐、合并在同一个归一化
 *    可用区间内；不能跨空洞或保留页；
 *  - 失败时 pmm->state 置 NULL。
 */
km_status_t km_buddy_init(struct km_buddy *buddy, const struct km_buddy_config *config,
                          void *arena, size_t arena_size);

/*
 * km_buddy_alloc - 分配 2^order 个连续、按 (2^order * KM_PAGE_SIZE) 对齐的页
 *
 * 分配策略是契约的一部分：
 *   1. 在所有 order >= 请求 order 的空闲块中，选择最小的足够 order；
 *   2. 同一 order 内选择物理地址最低的块；
 *   3. 若选中更大的块，逐级拆成两个 buddy，保留一半空闲，继续拆下半块，
 *      直到请求 order。
 *
 * 成功返回 KM_OK 并写 *out_pa；找不到返回 KM_ERR_NOMEM；order > max、
 * pmm/out 为空、order 参数非法返回 KM_ERR_INVALID。失败时 *out_pa 不变。
 * 新分配的页内容不初始化。
 */
km_status_t km_buddy_alloc(struct km_buddy *buddy, size_t order, uint64_t *out_pa);

/*
 * km_buddy_free - 释放一个先前按相同 order 分配的 block
 *
 *  - order > max、空参数：KM_ERR_INVALID；
 *  - pa 必须按 block 大小对齐，否则 KM_ERR_ALIGN；
 *  - 完整 block 必须在 managed 页内且不能跨空洞，否则 KM_ERR_RANGE；
 *  - block 内有保留页：KM_ERR_RESERVED；
 *  - block 起始页不是该 order 的已分配 block，或页状态不全是 allocated：
 *    KM_ERR_NOT_ALLOCATED（错误 order、子 block、重复释放等都走这里）；
 *  - 成功后尽可能与同一 order 的 buddy 合并，直到不能合并或达到
 *    KM_BUDDY_MAX_ORDER；不会跨归一化范围或保留页合并；
 *  - 任何错误都不改变状态。
 */
km_status_t km_buddy_free(struct km_buddy *buddy, uint64_t pa, size_t order);

/*
 * km_buddy_reserve - 运行时新增保留区
 *
 *  - 校验/对齐/容量/重叠规则与 stage 2 相同；
 *  - 覆盖已分配页返回 KM_ERR_BUSY，覆盖已保留页允许；
 *  - 新保留区可能切开空闲块；实现会重建空闲块结构，但不得影响已分配
 *    block 的边界/所有权；
 *  - 成功时占一个记录槽；tag 静态生命周期或 NULL；不支持 unreserve。
 */
km_status_t km_buddy_reserve(struct km_buddy *buddy, uint64_t start, uint64_t end,
                             const char *tag);

/* 读取统计快照；参数/未初始化返回 KM_ERR_INVALID。 */
km_status_t km_buddy_get_stats(const struct km_buddy *buddy, struct km_buddy_stats *out);

/*
 * km_buddy_check - 完整扫描内部状态，验证 buddy 不变量（调试/测试用）
 *
 * 不修改状态。检查：
 *   - managed/free/allocated/reserved 与页位图一致；
 *   - 每个自由/已分配标记的 order、对齐、所在范围、内部页状态；
 *   - 标记之间无重叠；自由块已尽量合并；
 *   - free_blocks[] 与标记计数和 free_pages 一致。
 *
 * 返回 KM_OK；句柄无效或不变量破坏返回 KM_ERR_INVALID。
 */
km_status_t km_buddy_check(const struct km_buddy *buddy);

#endif /* KM_BUDDY_H */
