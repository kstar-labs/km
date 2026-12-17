/* SPDX-License-Identifier: MIT */

#ifndef KM_PGTABLE_H
#define KM_PGTABLE_H

#include "km/status.h"
#include "km/types.h"

/*
 * 阶段 6a：架构无关的页表几何、PTE 分类和只读 page walk。
 *
 * 逻辑级数不固定：geometry->levels 是每个格式/翻译上下文的运行时参数；
 * KM_PGTABLE_MAX_LEVELS 只是核心临时数组的上限。level[0] 是最低层
 *（4K 叶页所在层），level[levels-1] 是根层。
 *
 * PTE 位布局、叶子/块判定、PTE -> PA 编码全部由后端负责。核心只理解
 * ABSENT/TABLE/LEAF 三种页类型和规范化的权限位。缓存类型、TLB、把根表
 * 写进 CR3/SAT P/VTTBR/hgatp 仍属于后续后端/port 工作。
 */

#define KM_PGTABLE_MAX_LEVELS 6U

enum km_pte_kind {
    KM_PTE_ABSENT = 0,
    KM_PTE_TABLE = 1,
    KM_PTE_LEAF = 2,
};

/*
 * 规范化的权限/状态位。read 是显式的，因为 RISC-V 支持 execute-only。
 * memory type/cache ownership 等字段留到映射 API 定型时再扩展。
 */
struct km_pte_attrs {
    bool read;
    bool write;
    bool execute;
    bool user;
    bool global;
    bool accessed;
    bool dirty;
};

struct km_pte_decoded {
    enum km_pte_kind kind;
    uint64_t pa; /* TABLE: 下一级表基址；LEAF: 叶块基址；ABSENT: 0 */
    struct km_pte_attrs attrs;
};

struct km_page_level {
    uint8_t index_shift; /* VA 中该级索引的起始 bit */
    uint8_t index_bits;  /* 每级表项数 = 2^index_bits */
    bool can_leaf;       /* 该级允许叶项（4K 页 / 2M / 1G 块等） */
};

struct km_page_geometry {
    uint8_t levels;
    uint8_t page_shift;
    uint8_t entry_bits; /* 当前格式均为 64 */
    uint8_t va_bits;
    uint64_t root_bytes;
    uint64_t root_align;
    struct km_page_level level[KM_PGTABLE_MAX_LEVELS];
};

struct km_page_backend_ops {
    km_status_t (*decode)(const struct km_page_geometry *geometry, uint64_t entry,
                          unsigned level, struct km_pte_decoded *out);
    km_status_t (*encode)(const struct km_page_geometry *geometry, unsigned level,
                          enum km_pte_kind kind, uint64_t pa,
                          const struct km_pte_attrs *attrs, uint64_t *out_entry);
    km_status_t (*validate_va)(const struct km_page_geometry *geometry, uint64_t va);
};

typedef struct km_page_format {
    const char *name;
    const struct km_page_geometry *geometry;
    const struct km_page_backend_ops *ops;
} km_page_format_t;

struct km_pgtable {
    const struct km_page_format *format;
    uint64_t root_pa;
    bool root_owned; /* true: 由 km_pgtable_alloc_root 分配，destroy 时释放 */
};

/*
 * 页表页分配接口。map/unmap 分配/释放中间表页；根表可以由调用者分配、
 * 清零、按 root_align 对齐后交给 km_pgtable_init()，也可以由
 * km_pgtable_alloc_root() 分配并标记所有权。destroy 会释放中间表；只有
 * root_owned 的根表会被 destroy 释放。
 *
 * alloc_table 返回一块至少 align 对齐的原始页（不必清零），bytes/align
 * 可能大于一个基础页（例如 Sv39x4 的 16 KiB 根表）。核心会清零相应字节。
 * free_table 释放同一块。flush_tlb 可为 NULL；若提供，在修改/失效路径中被
 * 调用，用于宿主/后端失效对应 VA 范围的 TLB。
 */
struct km_pgtable_page_ops {
    void *ctx;
    km_status_t (*alloc_table)(void *ctx, size_t bytes, size_t align, uint64_t *out_pa);
    void (*free_table)(void *ctx, uint64_t pa, size_t bytes);
    void (*flush_tlb)(void *ctx, uint64_t va, uint64_t size);
};

struct km_pgtable_walk_result {
    bool mapped;
    uint64_t pa;      /* va 对应的最终物理地址（仅 mapped 时有效） */
    uint64_t leaf_pa; /* 叶块基址（仅 mapped 时有效） */
    uint64_t va_base; /* 叶块覆盖的 VA 基址 */
    uint64_t leaf_size;
    unsigned level;   /* 实际叶项所在层（0=最低层） */
    struct km_pte_attrs attrs;
};

/*
 * 初始化一个页表描述。format 选择后端格式和几何；不激活页表、不写 CPU
 * 寄存器。geometry 非法返回 KM_ERR_INVALID；root_pa 未按 root_align 对齐
 * 返回 KM_ERR_ALIGN。
 */
km_status_t km_pgtable_init(struct km_pgtable *table, const struct km_page_format *format,
                            uint64_t root_pa);

/*
 * 向 pages 申请并清零一个根表，初始化 table 并标记 root_owned。
 * 根表申请失败或返回地址不满足 root_align 时返回错误，不保留分配。
 */
km_status_t km_pgtable_alloc_root(struct km_pgtable *table,
                                  const struct km_page_format *format,
                                  const struct km_pgtable_page_ops *pages);

/*
 * 销毁整棵页表树：
 *   - 清空/释放所有中间表页，叶页（数据页）不释放；
 *   - root_owned 时释放根表并把 table->root_pa 置零；
 *   - root_owned=false 时只清空根表内容，根表仍由调用者管理；
 *   - 不处理 TLB/硬件激活；调用者应保证该页表树当前未被 CPU 激活；
 *   - 遇到非法表项返回 KM_ERR_INVALID（此时可能已释放部分子树）。
 */
km_status_t km_pgtable_destroy(struct km_pgtable *table,
                               const struct km_pgtable_page_ops *pages);

/*
 * 只读遍历 page walk：
 *   - VA 非法（后端 canonical/宽度校验失败）返回 KM_ERR_INVALID；
 *   - 路径中途遇到无效/不存在的表项不是错误：返回 KM_OK 且 mapped=false；
 *   - 命中叶项：返回 KM_OK、mapped=true、最终 PA、叶大小、层号和 attrs；
 *   - 发现后端判定的非法组合（例如根层的 huge/block、RISC-V W&!R）或
 *     表项地址/叶地址不满足几何对齐，返回 KM_ERR_INVALID；
 *   - 不分配表页、不修改任何页表、不处理 TLB。
 */
km_status_t km_pgtable_walk(const struct km_pgtable *table, uint64_t va,
                            struct km_pgtable_walk_result *out);

/*
 * 映射/撤销一个基础页（1 << page_shift 字节）。
 *
 * map_page:
 *   - 目标基础页已经是叶项：KM_ERR_BUSY；
 *   - 目标被更大的叶项（2M/1G block）覆盖：按需拆分该大页，把目标基础页
 *     替换成新的叶项；失败时恢复原页表状态（包括释放新建表页）；
 *   - 中间表缺失：向 pages 申请表页、清零、安装；失败时回滚所有新建表页；
 *   - 不分配/不释放叶页，也不检查 PA 是否真实存在；
 *   - 成功后调用 flush_tlb(va, base_page_size)（若提供）。
 *
 * unmap_page:
 *   - 目标未映射：KM_ERR_NOT_ALLOCATED；
 *   - 目标被测序页（大页）覆盖：拆到基础页后清除目标项；
 *   - 成功后清除不再需要的空中间表页（根表除外），并在释放表页前调用
 *     flush_tlb；不释放叶页；
 *   - 拆分所用表页分配失败时回滚，目标映射保持不变。
 *
 * pages 必须提供 alloc_table/free_table；未提供的回滚能力无法完成。
 */
km_status_t km_pgtable_map_page(struct km_pgtable *table,
                                const struct km_pgtable_page_ops *pages,
                                uint64_t va, uint64_t pa,
                                const struct km_pte_attrs *attrs);
km_status_t km_pgtable_unmap_page(struct km_pgtable *table,
                                  const struct km_pgtable_page_ops *pages,
                                  uint64_t va);

/*
 * 更新一个已存在的**基础页**叶项的 PA 与 attrs，按 break-before-make 顺序：
 *   1. 先校验/编码新叶项（任何错误都在修改前返回）；
 *   2. 清除旧叶项；
 *   3. 调用 flush_tlb(va, base_page) 使旧翻译失效（这是 BBM 的 “break” 刷新）；
 *   4. 安装新叶项；
 *   5. 再次调用 flush_tlb(va, base_page)（这是 “make” 刷新）。
 *
 * 目标必须是 level 0 叶项：
 *   - 未映射：KM_ERR_NOT_ALLOCATED；
 *   - 被 2M/1G 等大页覆盖：KM_ERR_BUSY；本 API 不隐式拆分大页。
 *
 * 不分配/释放页表页或叶页。调用者负责串行化；宿主必须保证 flush_tlb
 * 回调包含该架构要求的失效与排序/屏障（例如 x86 的 INVLPG + MFENCE）。
 * 若 flush_tlb 为 NULL，本函数仍完成页表写入，但无法给出 BBM/TLB 保证。
 */
km_status_t km_pgtable_update_page(struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t va, uint64_t pa,
                                   const struct km_pte_attrs *attrs);

/*
 * 范围级 map/unmap。va/size 按基础页对齐，size 必须是基础页的整数倍。
 *
 * map_range:
 *   - 目标范围必须全部未映射；任何基础页已被映射（包括被大页覆盖）返回
 *     KM_ERR_BUSY，整个调用不修改页表；
 *   - 逐基础页映射，PA 连续递增；不分配叶页；
 *   - 中间表按需创建；任一步失败时回滚本次已建立的映射。映射状态恢复，
 *     空中间表可能被回收；
 *   - 成功后可能逐页调用 flush_tlb。
 *
 * unmap_range:
 *   - 跳过未映射的子范围；全部/部分未映射都不是错误；
 *   - 完整覆盖的大页直接清除；只覆盖一部分的大页先拆分，再清除范围内叶项；
 *   - 清除后回收不再需要的中间表；
 *   - 拆分所需表页分配失败或范围中出现非法/仍部分覆盖的大页时，回滚
 *     本次拆分，范围保持原内容；
 *   - 清除叶项后、释放中间表前调用 flush_tlb（包括被拆分的原始大页范围）；
 *   - 不释放叶页。
 */
km_status_t km_pgtable_map_range(struct km_pgtable *table,
                                 const struct km_pgtable_page_ops *pages,
                                 uint64_t va, uint64_t pa, uint64_t size,
                                 const struct km_pte_attrs *attrs);
km_status_t km_pgtable_unmap_range(struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t va, uint64_t size);

#endif /* KM_PGTABLE_H */
