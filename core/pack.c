// SPDX-License-Identifier: GPL-2.0-only
/*
 * Decompression des fichiers compresses par macOS : zlib, LZVN, LZFSE, LZBITMAP, ou contenu tel quel.
 * LZVN, LZFSE et LZBITMAP viennent de linux-apfs-rw (dossier lzfse) ; "deflate" est ecrit ici d'apres la RFC 1951.
 */
#include <string.h>
#include "pack.h"
#include "lzfse/lzfse_internal.h"
#include "lzfse/lzvn_decode_base.h"
#include "lzfse/libzbitmap.h"

/* ---- deflate ---------------------------------------------------------------- */

#define FAST 9u
struct tree { uint16_t fast[1u << FAST], count[16], sym[288]; };    /* fast : longueur << 12 | symbole, 0 : code plus long */
struct inflate { struct tree lit, dist; uint8_t len[320]; };

struct bits { const uint8_t *p, *end; uint64_t hold; uint32_t n; };

static void fill(struct bits *b)
{ while (b->n <= 56 && b->p < b->end) { b->hold |= (uint64_t)*b->p++ << b->n; b->n += 8; } }

/* -1 : plus de donnees. n <= 16. */
static int32_t take(struct bits *b, uint32_t n)
{
    int32_t v;
    if (b->n < n) { fill(b); if (b->n < n) return -1; }
    v = (int32_t)(b->hold & ((1u << n) - 1));
    b->hold >>= n; b->n -= n;
    return v;
}

static int plant(struct tree *t, const uint8_t *len, uint32_t n, int single)
{
    uint16_t at[16], next[16];
    uint32_t i, code = 0;
    int32_t left = 1;
    memset(t, 0, sizeof(*t));
    for (i = 0; i < n; i++) t->count[len[i]]++;
    t->count[0] = 0;
    for (i = 1; i < 16; i++) { left = left * 2 - t->count[i]; if (left < 0) return -1; }
    if (left > 0 && !(single && t->count[1] <= 1 && left == 0x8000 - t->count[1] * 0x4000)) return -1;    /* code incomplet */
    at[1] = 0; next[0] = 0;
    for (i = 1; i < 16; i++) {
        code = (code + (i > 1 ? t->count[i - 1] : 0)) << 1;
        next[i] = (uint16_t)code;
        if (i < 15) at[i + 1] = (uint16_t)(at[i] + t->count[i]);
    }
    for (i = 0; i < n; i++) {
        uint32_t l = len[i], c, r = 0, k;
        if (!l) continue;
        t->sym[at[l]++] = (uint16_t)i;
        c = next[l]++;
        if (l > FAST) continue;
        for (k = 0; k < l; k++) r |= (c >> k & 1) << (l - 1 - k);
        for (; r < 1u << FAST; r += 1u << l) t->fast[r] = (uint16_t)(l << 12 | i);
    }
    return 0;
}

static int32_t symbol(struct bits *b, const struct tree *t)
{
    uint32_t f, l, i;
    int32_t code = 0, first = 0, index = 0;
    uint64_t h;
    if (b->n < 15) fill(b);
    f = t->fast[b->hold & ((1u << FAST) - 1)];
    if (f) {
        l = f >> 12;
        if (l > b->n) return -1;
        b->hold >>= l; b->n -= l;
        return f & 0xfff;
    }
    h = b->hold;
    for (l = 1; l <= 15 && l <= b->n; l++) {
        code |= (int32_t)(h & 1); h >>= 1;
        i = t->count[l];
        if (code - (int32_t)i < first) { b->hold = h; b->n -= l; return t->sym[index + (code - first)]; }
        index += (int32_t)i; first = (first + (int32_t)i) << 1; code <<= 1;
    }
    return -1;
}

static int lengths(struct bits *b, struct inflate *z)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int32_t nl = take(b, 5), nd = take(b, 5), nc = take(b, 4), v;
    uint32_t i, all;
    if (nl < 0 || nd < 0 || nc < 0 || nl > 29 || nd > 29) return -1;
    all = (uint32_t)(nl + nd) + 258;
    memset(z->len, 0, 19);
    for (i = 0; i < (uint32_t)nc + 4; i++) { v = take(b, 3); if (v < 0) return -1; z->len[order[i]] = (uint8_t)v; }
    if (plant(&z->lit, z->len, 19, 0)) return -1;
    for (i = 0; i < all; ) {
        int32_t s = symbol(b, &z->lit), n;
        uint8_t fillv = 0;
        if (s < 0) return -1;
        if (s < 16) { z->len[i++] = (uint8_t)s; continue; }
        if (s == 16) { if (!i) return -1; fillv = z->len[i - 1]; n = take(b, 2) + 3; if (n < 3) return -1; }
        else if (s == 17) { n = take(b, 3) + 3; if (n < 3) return -1; }
        else { n = take(b, 7) + 11; if (n < 11) return -1; }
        if ((uint32_t)n > all - i) return -1;
        while (n--) z->len[i++] = fillv;
    }
    if (!z->len[256]) return -1;
    return plant(&z->lit, z->len, (uint32_t)nl + 257, 0) || plant(&z->dist, z->len + nl + 257, (uint32_t)nd + 1, 1) ? -1 : 0;
}

/* Octets produits, ou -1. *used : octets lus. */
static int64_t inflate(const uint8_t *in, uint32_t len, uint8_t *out, uint32_t max, struct inflate *z, uint32_t *used)
{
    static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                        8193, 12289, 16385, 24577 };
    struct bits b = { in, in + len, 0, 0 };
    uint32_t n = 0, i;
    int32_t last, kind;
    do {
        last = take(&b, 1); kind = take(&b, 2);
        if (last < 0 || kind < 0 || kind == 3) return -1;
        if (!kind) {
            uint32_t k;
            b.hold >>= b.n & 7; b.n &= ~7u;
            while (b.n) { b.p--; b.n -= 8; }
            b.hold = 0;
            if (b.end - b.p < 4) return -1;
            k = b.p[0] | (uint32_t)b.p[1] << 8;
            if ((k ^ 0xffff) != (b.p[2] | (uint32_t)b.p[3] << 8)) return -1;
            b.p += 4;
            if (k > (size_t)(b.end - b.p) || k > max - n) return -1;
            memcpy(out + n, b.p, k);
            n += k; b.p += k;
            continue;
        }
        if (kind == 1) {
            for (i = 0; i < 288; i++) z->len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            if (plant(&z->lit, z->len, 288, 0)) return -1;
            memset(z->len, 5, 32);
            if (plant(&z->dist, z->len, 32, 0)) return -1;
        } else if (lengths(&b, z)) return -1;
        for (;;) {
            int32_t s = symbol(&b, &z->lit), d, x;
            uint32_t l, far;
            if (s < 0) return -1;
            if (s < 256) { if (n >= max) return -1; out[n++] = (uint8_t)s; continue; }
            if (s == 256) break;
            s -= 257;
            if (s >= 29 || (x = take(&b, lext[s])) < 0) return -1;
            l = lbase[s] + (uint32_t)x;
            d = symbol(&b, &z->dist);
            if (d < 0 || d >= 30 || (x = take(&b, d < 4 ? 0 : (uint32_t)d / 2 - 1)) < 0) return -1;
            far = dbase[d] + (uint32_t)x;
            if (far > n || l > max - n) return -1;
            for (; l; l--, n++) out[n] = out[n - far];
        }
    } while (!last);
    *used = (uint32_t)(b.p - in) - b.n / 8;
    return n;
}

static uint32_t adler(const uint8_t *p, uint32_t n)
{
    uint32_t a = 1, b = 0;
    while (n) {
        uint32_t k = n < 5552 ? n : 5552;
        for (n -= k; k; k--) { a += *p++; b += a; }
        a %= 65521; b %= 65521;
    }
    return b << 16 | a;
}

/* ---- methodes ---------------------------------------------------------------- */

int pack_known(uint32_t m, int *inside)
{
    *inside = (int)(m & 1);
    return m == 1 || m == 3 || m == 4 || (m >= 7 && m <= 14);
}

size_t pack_scratch(void)
{
    return sizeof(struct inflate) > sizeof(lzfse_decoder_state) ? sizeof(struct inflate) : sizeof(lzfse_decoder_state);
}

int64_t pack_unfold(uint32_t m, const uint8_t *in, uint32_t len, uint8_t *out, uint32_t max, void *scratch, uint32_t *used)
{
    int raw = 1;
    if (m == 1) {
        *used = len < max ? len : max;
        memcpy(out, in, *used);
        return *used;
    }
    if (len < 2) return -1;
    switch (m) {
    case 3: case 4:
        raw = in[0] != 0x78;
        if (raw && (in[0] & 15) != 15) return -1;
        if (!raw) {
            int64_t n = inflate(in + 2, len - 2, out, max, scratch, used);
            const uint8_t *t = in + 2 + (n < 0 ? 0 : *used);
            if (n < 0) return -1;
            *used += 2;
            if (len - *used < 4) return n;          /* somme absente : macOS n'ecrit jamais ainsi */
            *used += 4;
            return adler(out, (uint32_t)n) == ((uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3]) ? n : -1;
        }
        break;
    case 7: case 8:
        raw = in[0] == 6;
        if (!raw) {
            lzvn_decoder_state s;
            memset(&s, 0, sizeof(s));
            s.src = in; s.src_end = in + len;
            s.dst = s.dst_begin = out; s.dst_end = out + max;
            lzvn_decode(&s);
            *used = (uint32_t)(s.src - in);
            return s.dst == out + max || s.end_of_stream ? s.dst - out : -1;
        }
        break;
    case 11: case 12:
        raw = in[0] != 0x62;
        if (!raw) {
            lzfse_decoder_state *s = scratch;
            int e;
            memset(s, 0, sizeof(*s));
            s->src = s->src_begin = in; s->src_end = in + len;
            s->dst = s->dst_begin = out; s->dst_end = out + max;
            e = lzfse_decode(s);
            *used = (uint32_t)(s->src - in);
            return e == LZFSE_STATUS_OK || (e == LZFSE_STATUS_DST_FULL && s->dst == out + max) ? s->dst - out : -1;
        }
        break;
    case 13: case 14:
        raw = in[0] != 0x5a;
        if (raw && (in[0] & 15) != 15) return -1;
        if (!raw) {
            size_t got = 0;
            *used = len;
            return zbm_decompress(out, max, in, len, &got) ? -1 : (int64_t)got;
        }
        break;
    case 9: case 10: break;
    default: return -1;
    }
    raw = len - 1 < max ? (int)len - 1 : (int)max;      /* un octet, puis le contenu tel quel */
    *used = (uint32_t)raw + 1;
    memcpy(out, in + 1, (size_t)raw);
    return raw;
}

int pack_chunk(uint32_t m, const uint8_t *in, uint32_t len, uint8_t *out, uint32_t max, void *scratch)
{
    uint32_t used;
    return pack_unfold(m, in, len, out, max, scratch, &used) == max ? 0 : -1;
}
