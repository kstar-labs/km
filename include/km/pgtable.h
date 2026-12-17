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

#endif /* KM_PGTABLE_H */
