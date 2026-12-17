/* SPDX-License-Identifier: MIT */

#ifndef KM_CPU_H
#define KM_CPU_H

#include "km/config.h"
#include "km/types.h"

/*
 * 当前 CPU 身份与 per-CPU 基础设施。
 *
 * 核心不直接认识 LAPIC/GS；编号由宿主在同一接口后提供。阶段 5a-1
 * 只有 BSP（编号 0，online=1）；5a-2 的 SMP 底座会让每个 AP 拥有
 * 独立编号。
 *
 * per-CPU 数据约定：核心子系统用长度 KM_MAX_CPUS 的数组保存每 CPU
 * 状态，通过 km_cpu_id() 取本 CPU 槽位；下面两个宏只是这一约定的
 * 轻量封装，不分配内存，也不替调用者做锁保护。
 */
#define KM_MAX_CPUS KM_CONFIG_MAX_CPUS

#define KM_DEFINE_PERCPU(type, name) type name[KM_MAX_CPUS]
#define KM_THIS_CPU(name) (name[km_cpu_id()])

uint32_t km_cpu_id(void);
uint32_t km_cpu_count(void);

#endif /* KM_CPU_H */
