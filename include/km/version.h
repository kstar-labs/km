/* SPDX-License-Identifier: MIT */

#ifndef KM_VERSION_H
#define KM_VERSION_H

#define KM_VERSION_MAJOR 0
#define KM_VERSION_MINOR 3
#define KM_VERSION_PATCH 0
#define KM_VERSION_STRING "0.3.0"

/* 返回模块版本字符串（静态生命周期，调用者不释放）。 */
const char *km_version(void);

#endif /* KM_VERSION_H */
