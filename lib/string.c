/* SPDX-License-Identifier: MIT */

#include "string.h"

void *memset(void *dst, int value, size_t count)
{
    uint8_t *p = (uint8_t *)dst;

    while (count-- > 0)
        *p++ = (uint8_t)value;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t count)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    while (count-- > 0)
        *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t count)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    if (d == s || count == 0)
        return dst;

    if (d < s) {
        while (count-- > 0)
            *d++ = *s++;
    } else {
        d += count;
        s += count;
        while (count-- > 0)
            *--d = *--s;
    }
    return dst;
}

int memcmp(const void *lhs, const void *rhs, size_t count)
{
    const uint8_t *a = (const uint8_t *)lhs;
    const uint8_t *b = (const uint8_t *)rhs;

    while (count-- > 0) {
        if (*a != *b)
            return (int)*a - (int)*b;
        a++;
        b++;
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t len = 0;

    while (s[len] != '\0')
        len++;
    return len;
}

int strcmp(const char *lhs, const char *rhs)
{
    while (*lhs != '\0' && *lhs == *rhs) {
        lhs++;
        rhs++;
    }
    return (int)(uint8_t)*lhs - (int)(uint8_t)*rhs;
}

bool str_contains(const char *haystack, const char *needle)
{
    if (haystack == NULL || needle == NULL)
        return false;

    if (*needle == '\0')
        return true;

    while (*haystack != '\0') {
        size_t i = 0;

        while (needle[i] != '\0' && haystack[i] == needle[i])
            i++;
        if (needle[i] == '\0')
            return true;
        haystack++;
    }
    return false;
}
