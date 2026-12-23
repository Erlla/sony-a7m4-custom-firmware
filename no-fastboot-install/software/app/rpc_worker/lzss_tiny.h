/* Tiny freestanding LZSS (13-bit dist 1..8192, 3-bit len 3..10) decompressor. */
#ifndef M4_RPC_LZSS_TINY_H
#define M4_RPC_LZSS_TINY_H

#include "a64_sys.h"

A64_NOINLINE i64 lzss_decompress(const u8 *src, u64 src_len, u8 *dst, u64 dst_cap) {
    const u8 *ip = src, *iend = src + src_len;
    u8 *op = dst, *oend = dst + dst_cap;
    while (ip < iend) {
        u8 flags = *ip++;
        for (u32 b = 0; b < 8 && ip < iend; b++) {
            if (flags & (1U << b)) {
                if ((u64)(iend - ip) < 2) return -84;
                u32 v = (u32)ip[0] | ((u32)ip[1] << 8);
                ip += 2;
                u64 off = (u64)(v >> 3) + 1;
                u64 mlen = (u64)(v & 7U) + 3;
                if (off > (u64)(op - dst) || mlen > (u64)(oend - op)) return -84;
                const u8 *m = op - off;
                for (u64 i = 0; i < mlen; i++) *op++ = *m++;
            } else {
                if (op >= oend) return -84;
                *op++ = *ip++;
            }
        }
    }
    return (i64)(op - dst);
}

#endif
