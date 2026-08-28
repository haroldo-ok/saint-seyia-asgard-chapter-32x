/*
 * Minimal freestanding libc helpers (build uses -nostdlib; libgcc does not
 * provide memcpy/memset for SH2 here).  Word copies when alignment allows.
 */
#include "rt.h"

void *memcpy(void *dst, const void *src, unsigned long n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    if (n >= 8 && ((((u32)d ^ (u32)s) & 3) == 0) && (((u32)d & 3) == 0)) {
        const u32 *s4 = (const u32 *)s;
        u32 *d4 = (u32 *)d;
        while (n >= 8) { *d4++ = *s4++; *d4++ = *s4++; n -= 8; }
        d = (u8 *)d4; s = (const u8 *)s4;
    }
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, unsigned long n)
{
    u8 *d = (u8 *)dst;
    u32 c4 = (u8)c;
    c4 |= c4 << 8; c4 |= c4 << 16;
    if (n >= 8 && (((u32)d & 3) == 0)) {
        u32 *d4 = (u32 *)d;
        while (n >= 8) { *d4++ = c4; *d4++ = c4; n -= 8; }
        d = (u8 *)d4;
    }
    while (n--) *d++ = (u8)c;
    return dst;
}
