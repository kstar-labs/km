/* SPDX-License-Identifier: MIT */

#ifndef TEST_H
#define TEST_H

#include "km/types.h"

/*
 * 最小测试协议：
 *  - 每个测试打印 [PASS] name 或 [FAIL] name: reason；
 *  - 测试返回 false 表示失败，并用 test_runner_set_failure 记录原因；
 *  - 最终由 main 打印总结并决定测试进程退出码。
 *
 * 这个协议是后续阶段测试的基础；不要用“日志里没有错误”代替显式结果。
 */

typedef bool (*test_fn_t)(void);

void test_runner_reset(void);
void test_run(const char *name, test_fn_t fn);
void test_runner_set_failure(const char *message);
void test_runner_summary(void);

unsigned test_runner_passed(void);
unsigned test_runner_failed(void);

/* v0 底座自测；include_deliberate_failure 用于验证失败路径本身。 */
void base_tests_run(bool include_deliberate_failure);

/* 阶段 2：内存地图归一化 + bitmap PMM 自测。 */
void pmm_tests_run(void);

/* 阶段 3：order 化 buddy 物理页分配器自测。 */
void buddy_tests_run(void);

/* 阶段 4：slab/kmalloc 自测。 */
void slab_tests_run(void);

/* 阶段 6a：页表几何与 page walk 自测。 */
void pgtable_tests_run(void);

/* 可选 km_page_cache 层自测。 */
void page_cache_tests_run(void);

/* 阶段 6d：x86_64 真实页表激活/本地 TLB 自测。 */
void activation_tests_run(void);

/* 阶段 6：vmalloc/VA 区间管理自测。 */
void vmalloc_tests_run(void);

#define TEST_CHECK(cond, message)             \
    do {                                      \
        if (!(cond)) {                        \
            test_runner_set_failure(message); \
            return false;                     \
        }                                     \
    } while (0)

#endif /* TEST_H */
