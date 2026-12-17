/* SPDX-License-Identifier: MIT */

#include "km/version.h"

/*
 * 当前只是模块核心的编译/链接占位，真正的内存 API 从阶段 2 开始由
 * 学习者实现。它证明 include/km/ + kernel/ 可以独立参与构建。
 */

const char *km_version(void)
{
    return KM_VERSION_STRING;
}
