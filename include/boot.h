/* SPDX-License-Identifier: MIT */

#ifndef BOOT_H
#define BOOT_H

#include "km/types.h"

/*
 * 底座从 bootloader 拿到的原始内存信息。
 *
 * 这里只做“收集 + 分类 + 记录保留候选”，不做阶段 2 的 memmap 归一化：
 * 不合并区间、不裁剪到 managed 范围、不做分配器初始化。这些属于 km 核心
 * 在阶段 2 的契约。
 */

#define BOOT_MAX_RANGES   64U
#define BOOT_MAX_RESERVED 16U
/* 256 KiB：阶段 3 buddy 为 256 MiB boot map 提供每页 1 字节 order 标记。 */
#define BOOT_ARENA_SIZE   (256U * 1024U)

struct boot_range {
    uint64_t start;
    uint64_t end; /* 半开区间 [start, end) */
    uint32_t type; /* Multiboot mmap type */
};

struct boot_reserved {
    uint64_t start;
    uint64_t end;
    const char *tag;
};

struct boot_info {
    uint32_t magic;
    uint32_t flags;
    uint64_t info_phys;
    uint64_t mem_lower_kib;
    uint64_t mem_upper_kib;
    const char *cmdline;
    const char *map_source; /* "multiboot-mmap" 或 "fallback" */

    bool map_truncated;
    bool reserved_truncated;

    size_t range_count;
    struct boot_range ranges[BOOT_MAX_RANGES];

    size_t reserved_count;
    struct boot_reserved reserved[BOOT_MAX_RESERVED];

    uint64_t kernel_start_phys;
    uint64_t kernel_end_phys;

    uint64_t arena_phys;
    size_t arena_size;
};

extern struct boot_info g_boot_info;

/* 元数据 arena 的静态缓冲；v0 位于内核映像的 BSS 内。 */
extern uint8_t g_boot_arena[BOOT_ARENA_SIZE];

/*
 * boot_parse - 校验并读取 Multiboot 信息，填充 g_boot_info。
 *
 * 不满足基本启动契约（magic 错、缺内存信息、地图条目畸形）时 panic，
 * 因为继续启动会让后面的内存账建立在未知地图上。
 */
void boot_parse(uint32_t magic, uint64_t info_phys);

/* boot_print - 打印原始内存地图、内核映像、arena 和保留候选。 */
void boot_print(void);

#endif /* BOOT_H */
