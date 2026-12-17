/* SPDX-License-Identifier: MIT */

#ifndef KM_VMALLOC_H
#define KM_VMALLOC_H

#include "km/page_provider.h"
#include "km/pgtable.h"
#include "km/status.h"
#include "km/types.h"

/*
 * km_vmalloc：可选的 VA 区域管理 + 非连续物理页映射层。
 *
 * 它建立在 km_pgtable 与 km_page_provider 之上：
 *   - 宿主提供一块专用 VA 区间、一个页表根和一个页表页分配回调；
 *   - 每次分配从 页 provider 逐页申请物理页（order 0），按页映射到
 *     连续 VA 区间；物理页不要求连续；
 *   - 每次分配在末尾保留 guard_pages 个基础页，guard 页始终不映射；
 *   - 释放时逐页 unmap，并在 page_ops->flush_tlb 返回后才把叶页还给
 *     provider；因此 SMP 宿主的 flush_tlb 必须包含跨 CPU shootdown，
 *     或由宿主保证该 VA 没有远端使用者。
 *
 * 调用约定：
 *   - 所有函数都不加锁；宿主必须串行化同一个 km_vmalloc 的分配/释放
 *     以及对应的页表/TLB 操作；
 *   - VA 区间必须专用于这个 vmalloc 实例，不能有其它映射；分配和释放
 *     会通过 walk 检查相应的映射状态；
 *   - km_vmalloc 不拥有 root；root 必须比 km_vmalloc 存活更久，且销毁前
 *     必须先释放该实例的所有区间；
 *   - free 必须传入与成功 alloc 相同的 (va, size)；size 会向上取整到
 *     基础页，实际数据页数为 ceil(size / page_size)，guard 页不计入 size；
 *   - 宿主提供的 metadata 缓冲区必须保持有效；它是内部位图，宿主不得修改。
 *
 * 这是阶段 6 的 vmalloc 基础设施；用户进程 VMA、缺页、COW、swap 仍不在此
 * 模块范围内。
 */

struct km_vmalloc_config {
    struct km_pgtable *table;                  /* 共享根；调用者所有 */
    const struct km_pgtable_page_ops *page_ops;/* 表页分配 + TLB flush */
    const struct km_page_provider *provider;   /* 数据叶页（order 0） */
    const struct km_pte_attrs *attrs;          /* 叶页权限/属性 */
    uint64_t va_base;                          /* 按基础页对齐 */
    uint64_t va_size;                          /* 基础页整数倍，>0 */
    uint64_t guard_pages;                      /* 每次分配末尾的 guard 页数，>=1 */
    void *metadata;                            /* 宿主提供的位图空间 */
    size_t metadata_size;
};

struct km_vmalloc_stats {
    uint64_t allocations;        /* 成功分配次数 */
    uint64_t frees;              /* 成功释放次数 */
    uint64_t live_allocations;
    uint64_t mapped_pages;       /* 当前映射的数据页（不含 guard） */
    uint64_t reserved_va_pages;  /* 当前保留的 VA 基础页（数据 + guard） */
    uint64_t failed_allocations; /* 进入 alloc 流程后失败的调用数 */
};

struct km_vmalloc {
    struct km_pgtable *table;
    struct km_pgtable_page_ops page_ops;
    struct km_page_provider provider;
    struct km_pte_attrs attrs;
    uint64_t va_base;
    uint64_t va_size;
    uint64_t page_size;
    uint64_t page_count;
    uint64_t guard_pages;
    uint8_t *metadata;
    size_t metadata_bytes;
    struct km_vmalloc_stats stats;
};

/*
 * 计算 metadata 所需的最小字节数（页位图）。
 *
 * 不要求 config->metadata 已经提供；但会检查表/格式、VA 区间、guard、
 * page_ops 和 provider 等配置是否合法，以及 VA 是否按格式 canonical。
 * out_bytes 在成功时写入。
 */
km_status_t km_vmalloc_metadata_size(const struct km_vmalloc_config *config,
                                     size_t *out_bytes);

/*
 * 初始化 vmalloc 实例并清零 metadata 位图。
 *
 * 参数非法、metadata 缓冲不足或 VA 不合法时返回错误；失败时把 vm 清空。
 * page_ops->alloc_table/free_table/flush_tlb 都必须非空：释放叶页前必须
 * 完成 TLB 失效，因此 vmalloc 不接受没有 flush 回调的 page_ops。
 */
km_status_t km_vmalloc_init(struct km_vmalloc *vm,
                            const struct km_vmalloc_config *config);

/*
 * 分配 size 字节的连续 VA 区间，并在其末尾保留 guard_pages 个未映射页。
 *
 * 成功时返回按基础页对齐的 VA；不返回 guard 页。数据页逐页从 provider
 * 申请，物理上不连续也合法。失败时（VA 不足、provider 失败或映射失败）
 * 已做的映射/物理页申请会回滚，VA 位图恢复。
 *
 * 调用者应保证 `size` 非零；size 向上取整。分配成功后的 `*out_va` 与
 * 实际保留范围（数据页 + guard）都由内部位图记录。
 */
km_status_t km_vmalloc_alloc(struct km_vmalloc *vm, uint64_t size,
                             uint64_t *out_va);

/*
 * 释放由 km_vmalloc_alloc 返回的区间。
 *
 * 传入的 size 必须与 alloc 时相同（或取整后等于同一数据页数）；free 会
 * 校验位图、映射状态和 guard 页，然后逐页 unmap 并归还物理页。
 * 任一校验失败时不修改当前分配。
 */
km_status_t km_vmalloc_free(struct km_vmalloc *vm, uint64_t va, uint64_t size);

void km_vmalloc_get_stats(const struct km_vmalloc *vm,
                          struct km_vmalloc_stats *out);

#endif /* KM_VMALLOC_H */
