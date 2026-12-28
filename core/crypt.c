// SPDX-License-Identifier: GPL-2.0-only
/* Voir crypt.h. Ecrit d'apres FIPS 180-4, FIPS 197, FIPS 198-1, RFC 8018, RFC 3394 et IEEE 1619. */
#include "crypt.h"
#include <string.h>

void crypt_wipe(void *p, size_t len)
{
    volatile uint8_t *b = p;
    while (len--) *b++ = 0;
}

int crypt_same(const void *a, const void *b, size_t len)
{
    const uint8_t *x = a, *y = b;
    uint8_t d = 0;
    while (len--) d |= *x++ ^ *y++;
    return !d;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void pbe32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* ---- SHA-256 ------------------------------------------------------------ */

static uint32_t ror(uint32_t x, int n) { return x >> n | x << (32 - n); }

static void sha_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };
    uint32_t w[64], s[8], i, a, b;
    for (i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) +
               (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, h, sizeof(s));
    for (i = 0; i < 64; i++) {
        a = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
        b = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        s[7] = s[6]; s[6] = s[5]; s[5] = s[4]; s[4] = s[3] + a;
        s[3] = s[2]; s[2] = s[1]; s[1] = s[0]; s[0] = a + b;
    }
    for (i = 0; i < 8; i++) h[i] += s[i];
}

void sha256_begin(struct sha256 *s)
{
    static const uint32_t start[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, start, sizeof(start));
    s->total = 0;
}

void sha256_add(struct sha256 *s, const void *data, size_t len)
{
    const uint8_t *p = data;
    size_t at = (size_t)(s->total & 63);
    s->total += len;
    while (len) {
        size_t n = 64 - at < len ? 64 - at : len;
        if (n == 64) sha_block(s->h, p);
        else {
            memcpy(s->buf + at, p, n);
            if (at + n == 64) sha_block(s->h, s->buf);
        }
        p += n; len -= n; at = 0;
    }
}

void sha256_end(struct sha256 *s, uint8_t out[32])
{
    static const uint8_t pad[64] = { 0x80 };
    uint64_t bits = s->total * 8;
    uint8_t n[8];
    int i;
    pbe32(n, (uint32_t)(bits >> 32)); pbe32(n + 4, (uint32_t)bits);
    sha256_add(s, pad, (size_t)(((55 - s->total) & 63) + 1));
    sha256_add(s, n, 8);
    for (i = 0; i < 8; i++) pbe32(out + 4 * i, s->h[i]);
    crypt_wipe(s, sizeof(*s));
}

/* Les deux etats d'un HMAC, une fois sa cle absorbee. */
static void hmac_key(const uint8_t *key, size_t klen, struct sha256 *in, struct sha256 *out)
{
    uint8_t k[64];
    int i;
    memset(k, 0, sizeof(k));
    if (klen > 64) { sha256_begin(in); sha256_add(in, key, klen); sha256_end(in, k); }
    else memcpy(k, key, klen);
    for (i = 0; i < 64; i++) k[i] ^= 0x36;
    sha256_begin(in); sha256_add(in, k, 64);
    for (i = 0; i < 64; i++) k[i] ^= 0x36 ^ 0x5c;
    sha256_begin(out); sha256_add(out, k, 64);
    crypt_wipe(k, sizeof(k));
}

void hmac_sha256(const uint8_t *key, size_t klen, const void *p, size_t len, uint8_t out[32])
{
    struct sha256 a, b;
    hmac_key(key, klen, &a, &b);
    sha256_add(&a, p, len);
    sha256_end(&a, out);
    sha256_add(&b, out, 32);
    sha256_end(&b, out);
}

void pbkdf2_sha256(const uint8_t *pass, size_t plen, const uint8_t *salt, size_t slen, uint32_t rounds, uint8_t out[32])
{
    static const uint8_t one[4] = { 0, 0, 0, 1 };
    struct sha256 a, b, s;
    uint8_t u[64];
    uint32_t h[8], i, j;
    hmac_key(pass, plen, &a, &b);
    s = a;
    sha256_add(&s, salt, slen); sha256_add(&s, one, 4);
    sha256_end(&s, u);
    s = b;
    sha256_add(&s, u, 32); sha256_end(&s, u);
    memcpy(out, u, 32);
    /* Tours suivants : chaque message fait 32 octets, donc un bloc complete d'avance. */
    memset(u + 32, 0, 32);
    u[32] = 0x80; u[62] = 3;            /* 64 + 32 octets : 768 bits */
    for (i = 1; i < rounds; i++) {
        memcpy(h, a.h, 32);
        sha_block(h, u);
        for (j = 0; j < 8; j++) pbe32(u + 4 * j, h[j]);
        memcpy(h, b.h, 32);
        sha_block(h, u);
        for (j = 0; j < 8; j++) pbe32(u + 4 * j, h[j]);
        for (j = 0; j < 32; j++) out[j] ^= u[j];
    }
    crypt_wipe(&a, sizeof(a)); crypt_wipe(&b, sizeof(b)); crypt_wipe(u, sizeof(u)); crypt_wipe(h, sizeof(h));
}

/* ---- AES ---------------------------------------------------------------- */

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};
static const uint8_t inv[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d
};

static uint32_t sub(uint32_t v)
{ return (uint32_t)sbox[v >> 24] << 24 | (uint32_t)sbox[v >> 16 & 255] << 16 | (uint32_t)sbox[v >> 8 & 255] << 8 | sbox[v & 255]; }
static uint32_t twice(uint32_t v) { return (v & 0x7f7f7f7f) << 1 ^ (v >> 7 & 0x01010101) * 0x1b; }
static uint32_t mix(uint32_t v) { uint32_t t = twice(v); return t ^ ror(v ^ t, 24) ^ ror(v, 16) ^ ror(v, 8); }
static uint32_t unmix(uint32_t v) { uint32_t t = twice(twice(v ^ ror(v, 16))); return mix(v ^ t); }

void aes_init(struct aes_key *k, const uint8_t *key, uint32_t bits)
{
    uint32_t n = bits / 32, i, t, rc = 1, last;
    k->rounds = n + 6;
    last = 4 * k->rounds;
    for (i = 0; i < n; i++) k->enc[i] = be32(key + 4 * i);
    for (; i < last + 4; i++) {
        t = k->enc[i - 1];
        if (!(i % n)) { t = sub(ror(t, 24)) ^ rc << 24; rc = rc << 1 ^ (rc >> 7) * 0x11b; }
        else if (n > 6 && i % n == 4) t = sub(t);
        k->enc[i] = k->enc[i - n] ^ t;
    }
    for (i = 0; i < last + 4; i++) {
        t = k->enc[last - (i & ~3u) + (i & 3)];
        k->dec[i] = i < 4 || i >= last ? t : unmix(t);
    }
}

void aes_encrypt(const struct aes_key *k, uint8_t b[16])
{
    uint32_t s[4], t[4], r, i;
    for (i = 0; i < 4; i++) s[i] = be32(b + 4 * i) ^ k->enc[i];
    for (r = 1; ; r++) {
        for (i = 0; i < 4; i++) {
            uint32_t v = (uint32_t)sbox[s[i] >> 24] << 24 | (uint32_t)sbox[s[(i + 1) & 3] >> 16 & 255] << 16 |
                         (uint32_t)sbox[s[(i + 2) & 3] >> 8 & 255] << 8 | sbox[s[(i + 3) & 3] & 255];
            t[i] = (r < k->rounds ? mix(v) : v) ^ k->enc[4 * r + i];
        }
        memcpy(s, t, sizeof(s));
        if (r == k->rounds) break;
    }
    for (i = 0; i < 4; i++) pbe32(b + 4 * i, s[i]);
}

void aes_decrypt(const struct aes_key *k, uint8_t b[16])
{
    uint32_t s[4], t[4], r, i;
    for (i = 0; i < 4; i++) s[i] = be32(b + 4 * i) ^ k->dec[i];
    for (r = 1; ; r++) {
        for (i = 0; i < 4; i++) {
            uint32_t v = (uint32_t)inv[s[i] >> 24] << 24 | (uint32_t)inv[s[(i + 3) & 3] >> 16 & 255] << 16 |
                         (uint32_t)inv[s[(i + 2) & 3] >> 8 & 255] << 8 | inv[s[(i + 1) & 3] & 255];
            t[i] = (r < k->rounds ? unmix(v) : v) ^ k->dec[4 * r + i];
        }
        memcpy(s, t, sizeof(s));
        if (r == k->rounds) break;
    }
    for (i = 0; i < 4; i++) pbe32(b + 4 * i, s[i]);
}

int key_unwrap(const struct aes_key *k, const uint8_t *in, uint8_t *out, uint32_t len)
{
    static const uint8_t good[8] = { 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6 };
    uint8_t b[16];
    uint32_t n = len / 8, i, t;
    int j, ok;
    memcpy(b, in, 8);
    memcpy(out, in + 8, len);
    for (j = 5; j >= 0; j--)
        for (i = n; i; i--) {
            t = n * (uint32_t)j + i;
            b[7] ^= (uint8_t)t; b[6] ^= (uint8_t)(t >> 8);
            memcpy(b + 8, out + 8 * (i - 1), 8);
            aes_decrypt(k, b);
            memcpy(out + 8 * (i - 1), b + 8, 8);
        }
    ok = crypt_same(b, good, 8);
    crypt_wipe(b, sizeof(b));
    if (!ok) crypt_wipe(out, len);
    return !ok;
}

/* ---- XTS ---------------------------------------------------------------- */

static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void set64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void next_tweak(uint64_t t[2])
{
    uint64_t c = t[1] >> 63;
    t[1] = t[1] << 1 | t[0] >> 63;
    t[0] = t[0] << 1 ^ c * 0x87;
}

static void xts_slow(const struct xts_key *x, int enc, uint64_t t[2], uint8_t *p)
{
    uint32_t i;
    for (i = 0; i < XTS_SECTOR; i += 16, p += 16) {
        set64(p, get64(p) ^ t[0]); set64(p + 8, get64(p + 8) ^ t[1]);
        if (enc) aes_encrypt(&x->data, p); else aes_decrypt(&x->data, p);
        set64(p, get64(p) ^ t[0]); set64(p + 8, get64(p + 8) ^ t[1]);
        next_tweak(t);
    }
}

#if defined(__x86_64__)
#include <cpuid.h>
#include <emmintrin.h>
#include <wmmintrin.h>
#define FAST __attribute__((target("sse2,aes")))

static int fast_cpu(void)
{
    unsigned a, b, c = 0, d;
    return __get_cpuid(1, &a, &b, &c, &d) && (c & 1u << 25);
}

/* Les cles sont gardees en mots de poids fort en tete ; les instructions les veulent en octets. */
FAST static void load_keys(const uint32_t *w, uint32_t rounds, __m128i *k)
{
    uint32_t i;
    for (i = 0; i <= rounds; i++)
        k[i] = _mm_set_epi32((int)__builtin_bswap32(w[4 * i + 3]), (int)__builtin_bswap32(w[4 * i + 2]),
                             (int)__builtin_bswap32(w[4 * i + 1]), (int)__builtin_bswap32(w[4 * i]));
}

FAST static void xts_fast(const struct xts_key *x, int enc, uint64_t unit, uint8_t *p, size_t len)
{
    __m128i k[11], w[11], t, b[8], m[8];
    const __m128i poly = _mm_set_epi32(0, 1, 0, 0x87);
    uint32_t i, j, r;
    load_keys(enc ? x->data.enc : x->data.dec, 10, k);
    load_keys(x->tweak.enc, 10, w);
    for (; len; len -= XTS_SECTOR, unit++) {
        t = _mm_xor_si128(_mm_set_epi64x(0, (long long)unit), w[0]);
        for (r = 1; r < 10; r++) t = _mm_aesenc_si128(t, w[r]);
        t = _mm_aesenclast_si128(t, w[10]);
        for (i = 0; i < XTS_SECTOR / 128; i++, p += 128) {
            for (j = 0; j < 8; j++) {
                __m128i c = _mm_srai_epi32(_mm_shuffle_epi32(t, 0x13), 31);
                m[j] = t;
                t = _mm_xor_si128(_mm_add_epi64(t, t), _mm_and_si128(c, poly));
                b[j] = _mm_xor_si128(_mm_xor_si128(_mm_loadu_si128((const __m128i *)(const void *)p + j), m[j]), k[0]);
            }
            if (enc) {
                for (r = 1; r < 10; r++) for (j = 0; j < 8; j++) b[j] = _mm_aesenc_si128(b[j], k[r]);
                for (j = 0; j < 8; j++) b[j] = _mm_aesenclast_si128(b[j], k[10]);
            } else {
                for (r = 1; r < 10; r++) for (j = 0; j < 8; j++) b[j] = _mm_aesdec_si128(b[j], k[r]);
                for (j = 0; j < 8; j++) b[j] = _mm_aesdeclast_si128(b[j], k[10]);
            }
            for (j = 0; j < 8; j++) _mm_storeu_si128((__m128i *)(void *)p + j, _mm_xor_si128(b[j], m[j]));
        }
    }
    crypt_wipe(k, sizeof(k)); crypt_wipe(w, sizeof(w));
}
#else
static int fast_cpu(void) { return 0; }
static void xts_fast(const struct xts_key *x, int enc, uint64_t unit, uint8_t *p, size_t len)
{ (void)x; (void)enc; (void)unit; (void)p; (void)len; }
#endif

void xts_init(struct xts_key *x, const uint8_t key[32])
{
    aes_init(&x->data, key, 128);
    aes_init(&x->tweak, key + 16, 128);
    x->fast = fast_cpu();
}

void xts_raw(const struct xts_key *x, uint8_t key[32])
{
    int i;
    for (i = 0; i < 4; i++) { pbe32(key + 4 * i, x->data.enc[i]); pbe32(key + 16 + 4 * i, x->tweak.enc[i]); }
}

static void xts(const struct xts_key *x, int enc, uint64_t unit, uint8_t *p, size_t len)
{
    if (x->fast) { xts_fast(x, enc, unit, p, len); return; }
    for (; len; len -= XTS_SECTOR, p += XTS_SECTOR, unit++) {
        uint64_t t[2] = { unit, 0 };
        aes_encrypt(&x->tweak, (uint8_t *)t);
        xts_slow(x, enc, t, p);
    }
}
void xts_encrypt(const struct xts_key *x, uint64_t unit, uint8_t *p, size_t len) { xts(x, 1, unit, p, len); }
void xts_decrypt(const struct xts_key *x, uint64_t unit, uint8_t *p, size_t len) { xts(x, 0, unit, p, len); }

void xts_decrypt_unit(const struct xts_key *x, uint64_t unit, uint8_t *p, size_t len)
{
    uint64_t t[2] = { unit, 0 };
    aes_encrypt(&x->tweak, (uint8_t *)t);
    for (; len; len -= XTS_SECTOR, p += XTS_SECTOR) xts_slow(x, 0, t, p);
}
