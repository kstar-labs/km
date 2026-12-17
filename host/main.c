/* SPDX-License-Identifier: MIT */

#include "boot.h"
#include "console.h"
#include "km/km.h"
#include "platform.h"
#include "string.h"
#include "test.h"
#include "trap.h"

static KM_NORETURN void trigger_ud(void)
{
    __asm__ volatile("ud2");
    __builtin_unreachable();
}

/*
 * 阶段 1 v0：启动到 C、建立异常入口、读取 boot 内存地图并运行底座自测。
 * 没有调度器、没有外部中断、没有 SMP、没有堆。
 */
KM_NORETURN void kernel_main(uint32_t magic, uint32_t info_phys)
{
    const char *cmdline;
    bool pmm_selftest;
    bool buddy_selftest;
    bool slab_selftest;
    bool pgtable_selftest;
    bool page_cache_selftest;
    bool activation_selftest;
    bool vmalloc_selftest;

    console_init();
    console_write("\n");
    console_printf("[mem-lab] x86_64 BSP reached C\n");

    idt_init();

    boot_parse(magic, (uint64_t)info_phys);
    boot_print();

    console_printf("module: km %s\n", km_version());
    cmdline = g_boot_info.cmdline;
    pmm_selftest = str_contains(cmdline, "selftest=pmm");
    buddy_selftest = str_contains(cmdline, "selftest=buddy");
    slab_selftest = str_contains(cmdline, "selftest=slab");
    pgtable_selftest = str_contains(cmdline, "selftest=pgtable");
    page_cache_selftest = str_contains(cmdline, "selftest=page-cache");
    activation_selftest = str_contains(cmdline, "selftest=activation");
    vmalloc_selftest = str_contains(cmdline, "selftest=vmalloc");

    if (str_contains(cmdline, "selftest=fatal-ud")) {
        console_write("selftest: triggering #UD\n");
        trigger_ud();
    }

    test_runner_reset();
    if (activation_selftest)
        activation_tests_run();
    else if (vmalloc_selftest)
        vmalloc_tests_run();
    else if (page_cache_selftest)
        page_cache_tests_run();
    else if (pgtable_selftest)
        pgtable_tests_run();
    else if (slab_selftest)
        slab_tests_run();
    else if (buddy_selftest)
        buddy_tests_run();
    else if (pmm_selftest)
        pmm_tests_run();
    else
        base_tests_run(str_contains(cmdline, "selftest=base-fail"));
    test_runner_summary();

    if (test_runner_failed() == 0) {
        console_write("mem-lab: PASS\n");
        platform_exit(PLATFORM_EXIT_PASS);
    }

    console_write("mem-lab: FAIL\n");
    platform_exit(PLATFORM_EXIT_FAIL);
}
