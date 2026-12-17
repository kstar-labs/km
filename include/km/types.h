/* SPDX-License-Identifier: MIT */

#ifndef KM_TYPES_H
#define KM_TYPES_H

/*
 * km 公共基础类型。
 *
 * 模块核心与实验底座共用这一套类型：不要同时引入两套整数 typedef，
 * 也不要在模块头里依赖 C 标准库。宽度由编译器提供，跟随目标平台。
 */

typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;

typedef __INT8_TYPE__ int8_t;
typedef __INT16_TYPE__ int16_t;
typedef __INT32_TYPE__ int32_t;
typedef __INT64_TYPE__ int64_t;

typedef __SIZE_TYPE__ size_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INTPTR_TYPE__ intptr_t;
typedef _Bool bool;

#ifndef __cplusplus
#define true 1
#define false 0
#endif

#define NULL ((void *)0)

#define KM_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define KM_NORETURN __attribute__((noreturn))
#define KM_USED __attribute__((used))
#define KM_PACKED __attribute__((packed))
#define KM_ALIGNED(n) __attribute__((aligned(n)))
#define KM_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#define KM_OFFSETOF(type, member) __builtin_offsetof(type, member)

#endif /* KM_TYPES_H */
