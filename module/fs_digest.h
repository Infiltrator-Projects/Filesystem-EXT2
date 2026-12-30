/* SPDX-License-Identifier: GPL-3.0-or-later
 * Common V2 storage integrity. Use the same SHA-256 primitive as Btrfs.
 */
#ifndef IFS_NATIVE_SHA256_H
#define IFS_NATIVE_SHA256_H
#include <stdint.h>
#if __STDC_HOSTED__
#include <string.h>
#endif
static inline uint32_t digest_read32(const uint8_t *p)
{
    return ((uint32_t)p[0]<<24) | ((uint32_t)p[1]<<16) | ((uint32_t)p[2]<<8) | p[3];
}
static inline void digest_write32(uint8_t *p, uint32_t v)
{
    for (unsigned i=0; i<4; ++i) p[i]=(uint8_t)(v >> (24-8*i));
}
static inline void digest_write64(uint8_t *p, uint64_t v)
{
    digest_write32(p, (uint32_t)(v>>32));
    digest_write32(p+4, (uint32_t)v);
}
static uint32_t sha_ror(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32 - n));
}
static void sha256_block(uint32_t state[8], const uint8_t data[64])
{
    static const uint32_t constants[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t w[64], a=state[0], b=state[1], c=state[2], d=state[3],
             e=state[4], f=state[5], g=state[6], h=state[7];
    for (unsigned i=0; i<16; ++i)
        w[i] = digest_read32(data + 4*i);
    for (unsigned i=16; i<64; ++i) {
        uint32_t x=w[i-15], y=w[i-2];
        w[i] = w[i-16] + (sha_ror(x,7)^sha_ror(x,18)^(x>>3)) + w[i-7] +
               (sha_ror(y,17)^sha_ror(y,19)^(y>>10));
    }
    for (unsigned i=0; i<64; ++i) {
        uint32_t t1 = h + (sha_ror(e,6)^sha_ror(e,11)^sha_ror(e,25)) +
                      ((e&f)^(~e&g)) + constants[i] + w[i];
        uint32_t t2 = (sha_ror(a,2)^sha_ror(a,13)^sha_ror(a,22)) +
                      ((a&b)^(a&c)^(b&c));
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    state[0]+=a; state[1]+=b; state[2]+=c; state[3]+=d;
    state[4]+=e; state[5]+=f; state[6]+=g; state[7]+=h;
}

typedef struct {
    uint32_t state[8];
    uint64_t bytes;
    uint8_t partial[64];
} FsDigest;

static void fs_digest_start(FsDigest *md)
{
    const FsDigest initial = {{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19},0,{0}};
    *md = initial;
}

static void fs_digest_update(FsDigest *md, const uint8_t *data, size_t size)
{
    size_t tail = (size_t)(md->bytes % 64);
    md->bytes += size;
    if (tail) {
        size_t take = size < 64 - tail ? size : 64 - tail;
        if (take) memcpy(md->partial + tail, data, take);
        if (take < 64 - tail) return;
        sha256_block(md->state, md->partial);
        data += take;
        size -= take;
    }
    while (size >= 64) {
        sha256_block(md->state, data);
        data += 64;
        size -= 64;
    }
    if (size) memcpy(md->partial, data, size);
}

static void fs_digest_finish(FsDigest *md, uint8_t out[32])
{
    size_t tail = (size_t)(md->bytes % 64);
    md->partial[tail++] = 0x80;
    if (tail > 56) {
        memset(md->partial + tail, 0, 64 - tail);
        sha256_block(md->state, md->partial);
        tail = 0;
    }
    memset(md->partial + tail, 0, 56 - tail);
    digest_write64(md->partial + 56, md->bytes * 8);
    sha256_block(md->state, md->partial);
    for (unsigned i = 0; i < 8; ++i)
        digest_write32(out + 4*i, md->state[i]);
}

static inline int fs_digest(const void *data, size_t size, uint8_t out[32])
{
    if ((!data && size) || !out) return 0;
    FsDigest md;
    fs_digest_start(&md);
    fs_digest_update(&md, (const uint8_t *)data, size);
    fs_digest_finish(&md, out);
    return 1;
}
#endif
