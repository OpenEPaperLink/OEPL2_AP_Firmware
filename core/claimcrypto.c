// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// SHA-256 (FIPS 180-4) and X25519 (RFC 7748), for claiming an AP. Small rather than fast: used once per claim. The
// field arithmetic follows TweetNaCl (public domain): 16 limbs of 16 bits, no secret-dependent branches or indexes.
#include <string.h>

#include "crypto.h"

// ---- SHA-256 -------------------------------------------------------------------------------------------------------
static inline uint32_t ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

static void shaBlock(uint32_t h[8], const uint8_t *p) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[16], v[8];
    memcpy(v, h, sizeof(v));
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4 * i] << 24) | (p[4 * i + 1] << 16) | (p[4 * i + 2] << 8) | p[4 * i + 3];
    for (int i = 0; i < 64; i++) {
        if (i >= 16) {
            uint32_t a = w[(i + 1) & 15], b = w[(i + 14) & 15];
            w[i & 15] += (ror(a, 7) ^ ror(a, 18) ^ (a >> 3)) + w[(i + 9) & 15] + (ror(b, 17) ^ ror(b, 19) ^ (b >> 10));
        }
        uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i & 15];
        uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 28);
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
}

void sha256(const uint8_t *d, size_t n, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t b[128] = {0};
    size_t o = 0, r;
    for (; n - o >= 64; o += 64) shaBlock(h, d + o);
    r = n - o;
    memcpy(b, d + o, r);
    b[r] = 0x80;
    size_t bl = r < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int i = 0; i < 8; i++) b[bl - 1 - i] = bits >> (8 * i);
    shaBlock(h, b);
    if (bl == 128) shaBlock(h, b + 64);
    for (int i = 0; i < 32; i++) out[i] = h[i / 4] >> (24 - 8 * (i % 4));
}

// ---- X25519 --------------------------------------------------------------------------------------------------------
typedef int64_t Gf[16];

static void carry(Gf o) {
    for (int i = 0; i < 16; i++) {
        o[i] += 1LL << 16;
        int64_t c = o[i] >> 16;
        if (i < 15) o[i + 1] += c - 1;
        else o[0] += 38 * (c - 1);
        o[i] -= c * 65536;
    }
}

static void cswap(Gf p, Gf q, int b) {  // swap if b, without a branch
    int64_t c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack(uint8_t *o, const Gf n) {
    Gf m, t;
    memcpy(t, n, sizeof(Gf));
    carry(t);
    carry(t);
    carry(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        cswap(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = t[i] & 0xff;
        o[2 * i + 1] = t[i] >> 8;
    }
}

static void add(Gf o, const Gf a, const Gf b) {
    for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}
static void sub(Gf o, const Gf a, const Gf b) {
    for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}
static void mul(Gf o, const Gf a, const Gf b) {
    static int64_t t[31];  // static: one claim at a time (the link task), and stacks are small
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    memcpy(o, t, sizeof(Gf));
    carry(o);
    carry(o);
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *point) {
    static const Gf k121665 = {0xDB41, 1};
    static Gf x, a, b, c, d, e, f;
    uint8_t z[32];
    memcpy(z, scalar, 32);
    z[31] = (z[31] & 127) | 64;
    z[0] &= 248;
    memset(x, 0, sizeof(Gf));
    if (point) {
        for (int i = 0; i < 16; i++) x[i] = point[2 * i] + ((int64_t)point[2 * i + 1] << 8);
        x[15] &= 0x7fff;
    } else {
        x[0] = 9;
    }
    memcpy(b, x, sizeof(Gf));
    memset(a, 0, sizeof(Gf));
    memset(c, 0, sizeof(Gf));
    memset(d, 0, sizeof(Gf));
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; i--) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        cswap(a, b, r);
        cswap(c, d, r);
        add(e, a, c);
        sub(a, a, c);
        add(c, b, d);
        sub(b, b, d);
        mul(d, e, e);
        mul(f, a, a);
        mul(a, c, a);
        mul(c, b, e);
        add(e, a, c);
        sub(a, a, c);
        mul(b, a, a);
        sub(c, d, f);
        mul(a, c, k121665);
        add(a, a, d);
        mul(c, c, a);
        mul(a, d, f);
        mul(d, b, x);
        mul(b, e, e);
        cswap(a, b, r);
        cswap(c, d, r);
    }
    memcpy(e, c, sizeof(Gf));  // 1/c = c^(p-2)
    for (int i = 253; i >= 0; i--) {
        mul(e, e, e);
        if (i != 2 && i != 4) mul(e, e, c);
    }
    mul(a, a, e);
    pack(out, a);
    memset(z, 0, sizeof(z));
}
