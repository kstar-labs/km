/* SPDX-License-Identifier: MIT */

#ifndef MULTIBOOT_H
#define MULTIBOOT_H

#include "km/types.h"

/*
 * Multiboot1 信息结构（bootloader 在 EBX 中传入物理地址）。
 * 兼容 QEMU -kernel 提供的 Multiboot1 路径。
 *
 * 所有指针字段都是物理地址。v0 使用恒等映射，因此可以直接解引用；
 * 将来底座切到高半区后，这里需要换成 boot 层的物理转虚拟映射。
 */

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002U

#define MULTIBOOT_INFO_MEMORY            (1U << 0)
#define MULTIBOOT_INFO_BOOTDEV           (1U << 1)
#define MULTIBOOT_INFO_CMDLINE           (1U << 2)
#define MULTIBOOT_INFO_MODS              (1U << 3)
#define MULTIBOOT_INFO_AOUT_SYMS         (1U << 4)
#define MULTIBOOT_INFO_ELF_SHDR          (1U << 5)
#define MULTIBOOT_INFO_MEM_MAP           (1U << 6)
#define MULTIBOOT_INFO_DRIVES            (1U << 7)
#define MULTIBOOT_INFO_CONFIG_TABLE      (1U << 8)
#define MULTIBOOT_INFO_BOOT_LOADER_NAME  (1U << 9)
#define MULTIBOOT_INFO_APM_TABLE         (1U << 10)
#define MULTIBOOT_INFO_VBE_INFO          (1U << 11)

/* mmap entry type */
#define MULTIBOOT_MEMORY_AVAILABLE 1U
#define MULTIBOOT_MEMORY_RESERVED  2U
#define MULTIBOOT_MEMORY_ACPI_RECLAIMABLE 3U
#define MULTIBOOT_MEMORY_NVS       4U
#define MULTIBOOT_MEMORY_BADRAM    5U

struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower; /* 1 MiB 以下可用 KiB */
    uint32_t mem_upper; /* 1 MiB 以上可用 KiB */
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
} KM_PACKED;

/*
 * 内存地图条目。注意 size 不包含 size 字段自身：
 * 下一个条目在 (char *)entry + entry->size + 4。
 */
struct multiboot_mmap_entry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} KM_PACKED;

#endif /* MULTIBOOT_H */
