/* SPDX-License-Identifier: GPL-3.0-or-later
 * Freestanding byte primitives; no libc, VFS or filesystem-specific driver.
 */
#include <stddef.h>
#include <stdint.h>
void *memcpy(void *restrict destination, const void *restrict source, size_t n)
{
    unsigned char *d = destination;
    const unsigned char *s = source;
    for (size_t i = 0; i < n; ++i)
        d[i] = s[i];
    return destination;
}
void *memset(void *destination, int value, size_t n)
{
    unsigned char *d = destination;
    for (size_t i = 0; i < n; ++i)
        d[i] = (unsigned char)value;
    return destination;
}
void *memchr(const void *source, int value, size_t n)
{
    const unsigned char *p = source;
    for (size_t i = 0; i < n; ++i)
        if (p[i] == (unsigned char)value)
            return (void *)(p + i);
    return NULL;
}
int memcmp(const void *left, const void *right, size_t n)
{
    const unsigned char *a = left, *b = right;
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i])
            return (int)a[i] - (int)b[i];
    return 0;
}

size_t strlen(const char *text)
{
    const char *end = text;
    while (*end)
        ++end;
    return (size_t)(end - text);
}

void *memmove(void *destination, const void *source, size_t bytes)
{
    unsigned char *out = destination;
    const unsigned char *in = source;
    if ((uintptr_t)out <= (uintptr_t)in) {
        for (size_t i = 0; i < bytes; ++i)
            out[i] = in[i];
    } else {
        while (bytes) {
            --bytes;
            out[bytes] = in[bytes];
        }
    }
    return destination;
}

char *strchr(const char *s, int value)
{
    do {
        if ((unsigned char)*s == (unsigned char)value) return (char *)s;
    } while (*s++);
    return NULL;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

size_t strnlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n]) ++n;
    return n;
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) { ++a; ++b; --n; }
    return n ? (int)(unsigned char)*a - (int)(unsigned char)*b : 0;
}

char *strrchr(const char *s, int value)
{
    const char *last = NULL;
    do {
        if ((unsigned char)*s == (unsigned char)value) last = s;
    } while (*s++);
    return (char *)last;
}

char *strstr(const char *text, const char *part)
{
    if (!*part) return (char *)text;
    size_t n = strlen(part);
    for (; *text; ++text)
        if (*text == *part && !strncmp(text, part, n)) return (char *)text;
    return NULL;
}
