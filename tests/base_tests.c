/* SPDX-License-Identifier: MIT */

#include "test.h"

#include "boot.h"
#include "km/host.h"
#include "km/page.h"
#include "km/version.h"
#include "multiboot.h"
#include "string.h"
#include "trap.h"

extern char __kernel_image_start[];
extern char __kernel_image_end[];

static bool test_km_version(void)
{
    const char *version = km_version();

    TEST_CHECK(version != NULL, "km_version returned NULL");
    TEST_CHECK(strcmp(version, KM_VERSION_STRING) == 0, "km version string mismatch");
    return true;
}

static bool test_multiboot_basic(void)
{
    TEST_CHECK(g_boot_info.magic == MULTIBOOT_BOOTLOADER_MAGIC, "bad multiboot magic");
    TEST_CHECK((g_boot_info.flags & MULTIBOOT_INFO_MEMORY) != 0, "multiboot memory info flag missing");
    TEST_CHECK(g_boot_info.info_phys != 0, "multiboot info pointer is null");
    TEST_CHECK(g_boot_info.cmdline != NULL, "cmdline is null");
    return true;
}

static bool test_memory_map(void)
{
    bool has_available = false;
    bool kernel_covered = false;

    TEST_CHECK(g_boot_info.map_source != NULL, "map source is null");
    TEST_CHECK(g_boot_info.range_count > 0, "memory map is empty");
    TEST_CHECK(!g_boot_info.map_truncated, "memory map was truncated");

    for (size_t i = 0; i < g_boot_info.range_count; i++) {
        const struct boot_range *range = &g_boot_info.ranges[i];

        TEST_CHECK(range->start < range->end, "memory map range is not increasing");
        if (range->type == MULTIBOOT_MEMORY_AVAILABLE) {
            has_available = true;
            if (range->start <= g_boot_info.kernel_start_phys &&
                g_boot_info.kernel_end_phys <= range->end)
                kernel_covered = true;
        }
    }

    TEST_CHECK(has_available, "memory map has no available range");
    TEST_CHECK(kernel_covered, "kernel image is not inside an available range");
    return true;
}

static bool test_kernel_image(void)
{
    TEST_CHECK(g_boot_info.kernel_start_phys < g_boot_info.kernel_end_phys,
               "kernel image range is empty");
    TEST_CHECK((g_boot_info.kernel_start_phys & (KM_PAGE_SIZE - 1U)) == 0,
               "kernel image start is not page aligned");
    TEST_CHECK(g_boot_info.kernel_start_phys == km_host_virt_to_phys(__kernel_image_start),
               "kernel start physical address does not match link symbol");
    TEST_CHECK(g_boot_info.kernel_end_phys == km_host_virt_to_phys(__kernel_image_end),
               "kernel end physical address does not match link symbol");
    return true;
}

static bool test_metadata_arena(void)
{
    TEST_CHECK(g_boot_info.arena_size >= KM_PAGE_SIZE, "metadata arena is too small");
    TEST_CHECK((g_boot_info.arena_phys & (KM_PAGE_SIZE - 1U)) == 0,
               "metadata arena is not page aligned");
    TEST_CHECK(g_boot_info.arena_phys >= g_boot_info.kernel_start_phys,
               "metadata arena is before the kernel image");
    TEST_CHECK(g_boot_info.arena_phys + g_boot_info.arena_size <= g_boot_info.kernel_end_phys,
               "metadata arena is outside the kernel image");
    TEST_CHECK(g_boot_info.arena_phys == km_host_virt_to_phys(g_boot_arena),
               "arena physical address does not match host port");
    return true;
}

static bool test_host_port(void)
{
    TEST_CHECK(km_host_phys_to_virt(g_boot_info.arena_phys) == (void *)g_boot_arena,
               "phys_to_virt does not recover arena virtual address");
    TEST_CHECK(km_host_virt_to_phys(g_boot_arena) == g_boot_info.arena_phys,
               "virt_to_phys does not recover arena physical address");
    TEST_CHECK(km_host_phys_to_virt(g_boot_info.kernel_start_phys) == (void *)__kernel_image_start,
               "phys_to_virt does not recover kernel image virtual address");
    return true;
}

static bool boot_reserved_has(const char *tag)
{
    for (size_t i = 0; i < g_boot_info.reserved_count; i++) {
        if (strcmp(g_boot_info.reserved[i].tag, tag) == 0)
            return true;
    }
    return false;
}

static bool test_reserved_ranges(void)
{
    bool kernel_reserved = false;

    TEST_CHECK(!g_boot_info.reserved_truncated, "reserved candidate list was truncated");
    TEST_CHECK(g_boot_info.reserved_count > 0, "no reserved candidates");

    for (size_t i = 0; i < g_boot_info.reserved_count; i++) {
        const struct boot_reserved *reserved = &g_boot_info.reserved[i];

        TEST_CHECK(reserved->start < reserved->end, "reserved range is not increasing");
        if (strcmp(reserved->tag, "kernel-image") == 0) {
            kernel_reserved = reserved->start <= g_boot_info.kernel_start_phys &&
                              g_boot_info.kernel_end_phys <= reserved->end;
        }
    }

    TEST_CHECK(kernel_reserved, "kernel image is not recorded as reserved");
    TEST_CHECK(boot_reserved_has("null-page"), "null page is not recorded as reserved");
    TEST_CHECK(boot_reserved_has("boot-info"), "boot info page is not recorded as reserved");
    if (g_boot_info.map_source != NULL && strcmp(g_boot_info.map_source, "multiboot-mmap") == 0)
        TEST_CHECK(boot_reserved_has("boot-mmap"), "mmap array is not recorded as reserved");
    if (g_boot_info.cmdline != NULL && g_boot_info.cmdline[0] != '\0')
        TEST_CHECK(boot_reserved_has("boot-cmdline"), "cmdline is not recorded as reserved");
    return true;
}

static bool test_breakpoint_trap(void)
{
    uint64_t before = trap_breakpoint_hits();

    __asm__ volatile("int3");
    TEST_CHECK(trap_breakpoint_hits() == before + 1U,
               "breakpoint handler did not run exactly once");
    return true;
}

static bool test_deliberate_failure(void)
{
    test_runner_set_failure("deliberate failure (selftest=base-fail)");
    return false;
}

void base_tests_run(bool include_deliberate_failure)
{
    test_run("base.km-version", test_km_version);
    test_run("base.multiboot", test_multiboot_basic);
    test_run("base.memory-map", test_memory_map);
    test_run("base.kernel-image", test_kernel_image);
    test_run("base.metadata-arena", test_metadata_arena);
    test_run("base.host-port", test_host_port);
    test_run("base.reserved-ranges", test_reserved_ranges);
    test_run("base.breakpoint-trap", test_breakpoint_trap);

    if (include_deliberate_failure)
        test_run("base.deliberate-failure", test_deliberate_failure);
}
