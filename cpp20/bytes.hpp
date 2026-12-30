// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stddef.h>
#if __STDC_HOSTED__
#include <new>
#include <string.h>
#else
// The only allocation operator used constructs an object in host-owned memory.
inline void *operator new(size_t, void *where) noexcept { return where; }
extern "C" {
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
void *memchr(const void *, int, size_t);
int memcmp(const void *, const void *, size_t);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strrchr(const char *, int);
size_t strlen(const char *);
size_t strnlen(const char *, size_t);
}
#endif
