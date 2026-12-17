/* SPDX-License-Identifier: MIT */

#ifndef KM_KM_H
#define KM_KM_H

/*
 * km 的公共入口头。
 *
 * 宿主服务在 km/host.h 中声明，由宿主实现；核心 API 会随阶段增加。
 * 当前 v0 只提供基础类型、页大小和版本。
 */

#include "km/types.h"
#include "km/config.h"
#include "km/page.h"
#include "km/status.h"
#include "km/memmap.h"
#include "km/pmm.h"
#include "km/buddy.h"
#include "km/page_provider.h"
#include "km/page_cache.h"
#include "km/mmu.h"
#include "km/slab.h"
#include "km/vmalloc.h"
#include "km/pgtable.h"
#include "km/version.h"

#endif /* KM_KM_H */
