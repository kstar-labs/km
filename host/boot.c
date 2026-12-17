/* SPDX-License-Identifier: MIT */

#include "boot.h"

#include "console.h"
#include "km/host.h"
#include "km/page.h"
#include "multiboot.h"
#include "panic.h"
#include "string.h"

struct boot_info g_boot_info;
uint8_t g_boot_arena[BOOT_ARENA_SIZE] KM_ALIGNED(4096);

extern char __kernel_image_start[];
extern char __kernel_image_end[];

/* v0 底部是恒等映射；这个假设只属于底座，不进入 km 公共契约。 */
static const uint64_t BOOT_IDENTITY_LIMIT = 1ULL << 30;

static uint64_t boot_align_down(uint64_t value, uint64_t alignment)
{
    return value & ~(alignment - 1U);
}

static uint64_t boot_align_up(uint64_t value, uint64_t alignment)
{
    uint64_t mask = alignment - 1U;

    if (value > ~(uint64_t)0 - mask)
        panic("address alignment overflow");
    return (value + mask) & ~mask;
}

static void boot_add_range(uint64_t start, uint64_t end, uint32_t type)
{
    struct boot_range *range;

    if (end <= start)
        return;

    if (g_boot_info.range_count >= BOOT_MAX_RANGES) {
        g_boot_info.map_truncated = true;
        return;
    }

    range = &g_boot_info.ranges[g_boot_info.range_count++];
    range->start = start;
    range->end = end;
    range->type = type;
}

static void boot_add_reserved(uint64_t start, uint64_t end, const char *tag)
{
    struct boot_reserved *reserved;

    if (end <= start)
        return;

    if (g_boot_info.reserved_count >= BOOT_MAX_RESERVED) {
        g_boot_info.reserved_truncated = true;
        return;
    }

    reserved = &g_boot_info.reserved[g_boot_info.reserved_count++];
    reserved->start = start;
    reserved->end = end;
    reserved->tag = tag;
}

static void boot_reserve_pages(uint64_t addr, uint64_t length, const char *tag)
{
    uint64_t end;

    if (length == 0)
        return;
    if (addr > ~(uint64_t)0 - length)
        panic("reserved range wraps (%s)", tag);

    end = addr + length;
    boot_add_reserved(boot_align_down(addr, KM_PAGE_SIZE),
                      boot_align_up(end, KM_PAGE_SIZE), tag);
}

static void boot_add_fallback_map(void)
{
    uint64_t low_bytes;
    uint64_t high_end;

    if (g_boot_info.mem_lower_kib > 0) {
        low_bytes = g_boot_info.mem_lower_kib * 1024U;
        boot_add_range(0, low_bytes, MULTIBOOT_MEMORY_AVAILABLE);
    }

    if (g_boot_info.mem_upper_kib > 0) {
        high_end = (1ULL << 20) + g_boot_info.mem_upper_kib * 1024U;
        if (high_end < (1ULL << 20))
            panic("fallback memory range wraps");
        boot_add_range(1ULL << 20, high_end, MULTIBOOT_MEMORY_AVAILABLE);
    }
}

static void boot_parse_mmap(const struct multiboot_info *mbi)
{
    uint64_t mmap_start = mbi->mmap_addr;
    uint64_t mmap_end = mmap_start + mbi->mmap_length;
    uint32_t remaining = mbi->mmap_length;
    const uint8_t *cursor;
    size_t before = g_boot_info.range_count;

    if (mmap_start == 0 || mmap_start >= BOOT_IDENTITY_LIMIT)
        panic("multiboot mmap outside identity map");
    if (mmap_end < mmap_start || mmap_end > BOOT_IDENTITY_LIMIT)
        panic("multiboot mmap extends outside identity map");

    cursor = (const uint8_t *)(uintptr_t)mmap_start;

    while (remaining > 0) {
        const struct multiboot_mmap_entry *entry;
        uint32_t step;

        if (remaining < sizeof(uint32_t))
            panic("truncated multiboot mmap");
        entry = (const struct multiboot_mmap_entry *)(const void *)cursor;
        if (entry->size < 20U)
            panic("malformed multiboot mmap entry size=%u", entry->size);
        if (entry->size > remaining - sizeof(uint32_t))
            panic("multiboot mmap entry exceeds mmap_length");

        if (entry->len != 0) {
            uint64_t end = entry->addr + entry->len;

            if (end < entry->addr)
                panic("multiboot mmap range wraps");
            boot_add_range(entry->addr, end, entry->type);
        }

        step = entry->size + sizeof(uint32_t);
        cursor += step;
        remaining -= step;
    }

    if (g_boot_info.range_count == before)
        panic("multiboot mmap has no usable entries");
}

static const char *boot_range_type_name(uint32_t type)
{
    switch (type) {
    case MULTIBOOT_MEMORY_AVAILABLE:
        return "available";
    case MULTIBOOT_MEMORY_RESERVED:
        return "reserved";
    case MULTIBOOT_MEMORY_ACPI_RECLAIMABLE:
        return "acpi-reclaimable";
    case MULTIBOOT_MEMORY_NVS:
        return "acpi-nvs";
    case MULTIBOOT_MEMORY_BADRAM:
        return "badram";
    default:
        return "unknown";
    }
}

void boot_parse(uint32_t magic, uint64_t info_phys)
{
    const struct multiboot_info *mbi;
    const char *cmdline = "";
    bool force_fallback;

    memset(&g_boot_info, 0, sizeof(g_boot_info));
    g_boot_info.magic = magic;
    g_boot_info.info_phys = info_phys;

    if (magic != MULTIBOOT_BOOTLOADER_MAGIC)
        panic("bad multiboot magic 0x%x", magic);
    if (info_phys == 0)
        panic("multiboot info pointer is null");
    if (info_phys >= BOOT_IDENTITY_LIMIT)
        panic("multiboot info outside identity map: 0x%lx", info_phys);

    mbi = (const struct multiboot_info *)(uintptr_t)info_phys;
    g_boot_info.flags = mbi->flags;
    g_boot_info.mem_lower_kib = mbi->mem_lower;
    g_boot_info.mem_upper_kib = mbi->mem_upper;

    if ((mbi->flags & MULTIBOOT_INFO_MEMORY) == 0)
        panic("multiboot memory info missing (flags=0x%x)", mbi->flags);
    if (mbi->mem_lower == 0 && mbi->mem_upper == 0)
        panic("multiboot memory info is empty");

    /* v0 不解析/保留 initrd 模块；遇到模块就显式失败，不能静默忽略。 */
    if ((mbi->flags & MULTIBOOT_INFO_MODS) != 0 && mbi->mods_count != 0)
        panic("multiboot modules are not supported by base v0");

    if ((mbi->flags & MULTIBOOT_INFO_CMDLINE) != 0 && mbi->cmdline != 0) {
        if (mbi->cmdline >= BOOT_IDENTITY_LIMIT)
            panic("multiboot cmdline outside identity map");
        cmdline = (const char *)(uintptr_t)mbi->cmdline;
    }
    g_boot_info.cmdline = cmdline;

    force_fallback = str_contains(cmdline, "memmap=fallback");
    if (!force_fallback && (mbi->flags & MULTIBOOT_INFO_MEM_MAP) != 0 && mbi->mmap_length > 0) {
        boot_parse_mmap(mbi);
        g_boot_info.map_source = "multiboot-mmap";
    } else {
        boot_add_fallback_map();
        g_boot_info.map_source = "fallback";
    }

    g_boot_info.kernel_start_phys = km_host_virt_to_phys(__kernel_image_start);
    g_boot_info.kernel_end_phys = km_host_virt_to_phys(__kernel_image_end);
    if (g_boot_info.kernel_end_phys <= g_boot_info.kernel_start_phys)
        panic("kernel image range is empty");

    g_boot_info.arena_size = BOOT_ARENA_SIZE;
    g_boot_info.arena_phys = km_host_virt_to_phys(g_boot_arena);

    boot_reserve_pages(0, KM_PAGE_SIZE, "null-page");
    boot_reserve_pages(g_boot_info.kernel_start_phys,
                       g_boot_info.kernel_end_phys - g_boot_info.kernel_start_phys,
                       "kernel-image");
    boot_reserve_pages(info_phys, sizeof(*mbi), "boot-info");

    if (strcmp(g_boot_info.map_source, "multiboot-mmap") == 0)
        boot_reserve_pages(mbi->mmap_addr, mbi->mmap_length, "boot-mmap");
    if (cmdline[0] != '\0')
        boot_reserve_pages(mbi->cmdline, strlen(cmdline) + 1U, "boot-cmdline");

    if ((mbi->flags & MULTIBOOT_INFO_BOOT_LOADER_NAME) != 0 && mbi->boot_loader_name != 0) {
        if (mbi->boot_loader_name >= BOOT_IDENTITY_LIMIT)
            panic("multiboot boot loader name outside identity map");
        boot_reserve_pages(mbi->boot_loader_name,
                           strlen((const char *)(uintptr_t)mbi->boot_loader_name) + 1U,
                           "boot-loader-name");
    }
}

void boot_print(void)
{
    for (size_t i = 0; i < g_boot_info.range_count; i++) {
        const struct boot_range *range = &g_boot_info.ranges[i];

        console_printf("memmap[%lu]: [0x%lx, 0x%lx) %s\n", (unsigned long)i,
                       range->start, range->end, boot_range_type_name(range->type));
    }

    console_printf("boot: magic=0x%x flags=0x%x info=0x%lx\n",
                   g_boot_info.magic, g_boot_info.flags, g_boot_info.info_phys);
    console_printf("boot: mem_lower=%luKiB mem_upper=%luKiB\n",
                   (unsigned long)g_boot_info.mem_lower_kib,
                   (unsigned long)g_boot_info.mem_upper_kib);
    console_printf("boot: cmdline=\"%s\"\n", g_boot_info.cmdline);
    console_printf("boot: map source=%s entries=%lu\n", g_boot_info.map_source,
                   (unsigned long)g_boot_info.range_count);
    if (g_boot_info.map_truncated)
        console_write("boot: map truncated\n");

    console_printf("kernel: image=[0x%lx, 0x%lx) arena=[0x%lx, 0x%lx)\n",
                   g_boot_info.kernel_start_phys, g_boot_info.kernel_end_phys,
                   g_boot_info.arena_phys,
                   g_boot_info.arena_phys + g_boot_info.arena_size);

    for (size_t i = 0; i < g_boot_info.reserved_count; i++) {
        const struct boot_reserved *reserved = &g_boot_info.reserved[i];

        console_printf("reserved[%lu]: %s [0x%lx, 0x%lx)\n", (unsigned long)i,
                       reserved->tag, reserved->start, reserved->end);
    }
    if (g_boot_info.reserved_truncated)
        console_write("boot: reserved candidates truncated\n");
}
