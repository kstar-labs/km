/* SPDX-License-Identifier: MIT */

#ifndef KM_CONFIG_H
#define KM_CONFIG_H

/*
 * 构建期配置。
 *
 * 模块核心必须架构无关：页大小、物理地址宽度等宿主属性不能写死在
 * 架构相关头或汇编里。这里提供页大小和 buddy max order 配置；当前
 * x86_64 实验底座使用默认 4 KiB，其它宿主（例如 16 KiB 页的 AArch64）
 * 可以在编译时覆盖。
 */

#ifndef KM_CONFIG_PAGE_SHIFT
#define KM_CONFIG_PAGE_SHIFT 12U
#endif

/* buddy 的最大 order；默认 10（4 KiB 页时最大块为 4 MiB）。 */
#ifndef KM_CONFIG_BUDDY_MAX_ORDER
#define KM_CONFIG_BUDDY_MAX_ORDER 10U
#endif

/* 模块预计支持的最大逻辑 CPU 数；页表/分配器阶段 5 开始使用。 */
#ifndef KM_CONFIG_MAX_CPUS
#define KM_CONFIG_MAX_CPUS 16U
#endif

#endif /* KM_CONFIG_H */
