/* SPDX-License-Identifier: MIT */

#ifndef KM_PMM_H
#define KM_PMM_H

#include "km/memmap.h"
#include "km/page.h"
#include "km/status.h"
#include "km/types.h"

/*
 * 阶段 2b：bitmap 物理页分配器。
 *
 * 该接口是协议提案（阶段 2），核心实现由学习者完成。所有 API 在阶段 2
 * 都是单核、非 IRQ 上下文契约；没有锁，也不假设 PA == VA。PMM 只管理页
 * 状态，不读写页内容，也不清零新分配的页。
 */

/* arena 起始地址所需的对齐。 */
#define KM_PMM_ARENA_ALIGN 16U

/*
 * 初始/运行时保留区。
 *
 * 区间语义：[start, end)，字节地址；超出页边界时由 PMM 向外对齐后再预留。
 * tag 为静态生命周期字符串，可为 NULL；PMM 只保存指针，不复制字符串。
 */
struct km_pmm_reserved {
    uint64_t start;
    uint64_t end;
    const char *tag;
};

/*
 * km_pmm_config - 初始化参数
 *
 * usable：
 *   - 主机提供的可用物理区间，不要求排序、不要求页对齐，可以重叠；
 *   - usable_count > 0 时 usable 必须非 NULL；
 *   - PMM 按 km_memmap_normalize() 的规则归一化；结果必须至少有一页，
 *     否则初始化返回 KM_ERR_INVALID；
 *   - PMM 不保存调用者的 usable 数组，只保存归一化结果。
 * reserved：
 *   - 初始化时就要预留的区间（例如内核映像、boot 信息、元数据 arena）；
 *   - reserved_count > 0 时 reserved 必须非 NULL；
 *   - 合并后的完整区间必须全部落在 managed 页内；否则 KM_ERR_RANGE；
 *   - 重叠的保留区允许，唯一页只计一次；每个条目必须 start < end，并占一个记录槽；
 *   - 调用者数组只需在 km_pmm_init() 调用期间有效；tag 指向的字符串必须是
 *     静态生命周期。
 * reserved_capacity：
 *   - 保留区记录总容量（初始条目 + 之后 km_pmm_reserve() 的槽位）；
 *   - 必须 >= reserved_count，否则返回 KM_ERR_CAPACITY；
 *   - 容量计入元数据大小。
 */
struct km_pmm_config {
    const struct km_mem_range *usable;
    size_t usable_count;
    const struct km_pmm_reserved *reserved;
    size_t reserved_count;
    size_t reserved_capacity;
};

/*
 * km_pmm_stats - 统计快照
 *
 * 恒有：
 *   managed_pages == free_pages + allocated_pages + reserved_pages
 *
 * managed_pages 是归一化可用区间的总页数（包含保留页）；reserved_pages 是
 * 唯一被任一保留记录覆盖的 managed 页数。range_count 是归一化后的可用
 * 区间数；reserved_entry_count 是当前保留记录数（初始 + 运行时 reserve）。
 */
struct km_pmm_stats {
    uint64_t managed_pages;
    uint64_t free_pages;
    uint64_t allocated_pages;
    uint64_t reserved_pages;
    uint64_t range_count;
    uint64_t reserved_entry_count;
};

/*
 * 调用者持有的句柄。state 指向 arena 内的内部状态；调用者不得访问它。
 * 句柄与 arena 必须在 PMM 使用期间保持有效。
 */
struct km_pmm {
    void *state;
};

/*
 * km_pmm_metadata_size - 计算该配置需要的 arena 字节数
 *
 * 返回的大小是 km_pmm_init() 接受该配置所需的最小 arena 大小（实现可以
 * 采用保守上界，但必须与 init 使用同一契约）。结果与同配置的 init 一致。
 * 配置非法时返回与 init 相同的参数校验错误（INVALID/ALIGN/RANGE/CAPACITY）。
 */
km_status_t km_pmm_metadata_size(const struct km_pmm_config *config, size_t *out_bytes);

/*
 * km_pmm_init - 初始化一个 PMM 实例
 *
 *  - pmm/config/arena 为 NULL：KM_ERR_INVALID；
 *  - arena 必须按 KM_PMM_ARENA_ALIGN 对齐，否则 KM_ERR_ALIGN；
 *  - arena_size 必须 >= 同配置的 km_pmm_metadata_size()，否则 KM_ERR_CAPACITY；
 *  - 成功：pmm->state 指向 arena 内的状态，所有页初始化为空闲，然后应用
 *    reserved 条目（重叠只计一次的页变为保留）；
 *  - 失败：pmm->state 置 NULL，不留下可使用的实例；arena 内容不保证。
 *  - 初始化后调用者可以释放 config 中的 usable/reserved 数组；tag 字符串
 *    仍须有效。
 */
km_status_t km_pmm_init(struct km_pmm *pmm, const struct km_pmm_config *config, void *arena,
                        size_t arena_size);

/*
 * km_pmm_reserve - 运行时新增一个保留区
 *
 *  - pmm 为 NULL 或未初始化：KM_ERR_INVALID；
 *  - start >= end：KM_ERR_INVALID；start/end 向页外对齐；
 *  - 对齐后的完整区间必须全部落在 managed 页内，否则 KM_ERR_RANGE；
 *  - 容量不足返回 KM_ERR_CAPACITY（即使区间已经全部保留）；
 *  - 覆盖已分配页返回 KM_ERR_BUSY；覆盖已保留页允许；
 *  - 成功时占一个记录槽，返回 KM_OK；新标保留的页从 free 移至 reserved；
 *    与已有保留区重叠的页不重复计数；失败时状态完全不变；
 *  - tag 静态生命周期或 NULL。
 */
km_status_t km_pmm_reserve(struct km_pmm *pmm, uint64_t start, uint64_t end, const char *tag);

/*
 * km_pmm_alloc_pages - 分配连续的物理页
 *
 *  - pmm/out_pa 为 NULL 或 pmm 未初始化：KM_ERR_INVALID；
 *  - pages == 0：KM_ERR_INVALID；
 *  - 成功：返回一个页对齐的物理地址，覆盖的 pages 页都在同一个归一化可用
 *    区间内、连续、当前空闲且不是保留页；这些页变为 allocated；写 *out_pa；
 *  - 找不到满足条件的连续块：KM_ERR_NOMEM；失败时 *out_pa 不变；
 *  - pages * KM_PAGE_SIZE 溢出（或页数本身超出可表达范围）：KM_ERR_INVALID；
 *  - 搜索策略（first-fit/next-fit/hint）由实现决定，但必须在实现注释/阶段
 *    日志中写清；契约不保证具体返回地址；
 *  - PMM 不清零或触碰页内容。
 */
km_status_t km_pmm_alloc_pages(struct km_pmm *pmm, size_t pages, uint64_t *out_pa);

/*
 * km_pmm_free_pages - 释放一组连续物理页
 *
 *  - pmm 为 NULL 或未初始化：KM_ERR_INVALID；
 *  - pages == 0：KM_ERR_INVALID；
 *  - pa 必须页对齐，否则 KM_ERR_ALIGN；
 *  - pages * KM_PAGE_SIZE 溢出或 pa + bytes 溢出：KM_ERR_INVALID；
 *  - 完整区间必须全部在 managed 页内（不能跨空洞），否则 KM_ERR_RANGE；
 *  - 区间内有任何保留页：KM_ERR_RESERVED；
 *  - 区间内有任何非已分配页：KM_ERR_NOT_ALLOCATED（重复释放也走这个）；
 *  - 错误优先级：INVALID/ALIGN -> RANGE -> RESERVED -> NOT_ALLOCATED；
 *  - 任何错误都不改变位图/统计；成功才把整段改为 free；
 *  - 接口不记录分配时的 pages，不校验调用者是否传入“原样”的块；调用者
 *    必须按 km_pmm_alloc_pages() 的返回值和页数成对释放。该限制应在阶段
 *    日志中记录。
 */
km_status_t km_pmm_free_pages(struct km_pmm *pmm, uint64_t pa, size_t pages);

/*
 * km_pmm_get_stats - 读取统计快照
 *
 * pmm/out 为 NULL 或 pmm 未初始化：KM_ERR_INVALID。阶段 2 无锁，因此调用者
 * 不能在并发/IRQ 上下文依赖该快照。
 */
km_status_t km_pmm_get_stats(const struct km_pmm *pmm, struct km_pmm_stats *out);

#endif /* KM_PMM_H */
