/* SPDX-License-Identifier: MIT */

#ifndef KM_TYPES_H
#define KM_TYPES_H

/*
 * km 的公共基础类型现在由 ktypes 提供。保留 KM_* 名称是为了兼容现有
 * km 使用者；新增代码应优先直接使用 ktypes 的类型和宏。
 */
#include "ktypes.h"

#define KM_ARRAY_SIZE(a) ARRAY_SIZE(a)
#define KM_NORETURN NORETURN
#define KM_USED UNUSED
#define KM_PACKED PACKED
#define KM_ALIGNED(n) ALIGNED(n)
#define KM_STATIC_ASSERT(cond, msg) STATIC_ASSERT(cond, msg)
#define KM_OFFSETOF(type, member) offsetof(type, member)

#endif /* KM_TYPES_H */
