/* SPDX-License-Identifier: MIT */

#ifndef STRING_H
#define STRING_H

#include "km/types.h"

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);
void *memmove(void *dst, const void *src, size_t count);
int memcmp(const void *lhs, const void *rhs, size_t count);

size_t strlen(const char *s);
int strcmp(const char *lhs, const char *rhs);

/* 当 needle 出现在 haystack 中时返回 true；空 needle 返回 true。 */
bool str_contains(const char *haystack, const char *needle);

#endif /* STRING_H */
