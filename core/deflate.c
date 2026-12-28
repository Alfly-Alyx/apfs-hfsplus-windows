// SPDX-License-Identifier: GPL-2.0-only
/* Compression "deflate" d'un morceau de 64 Kio au plus, dans une enveloppe zlib : RFC 1950 et 1951. Ecrite ici d'apres ces textes. */
#include <string.h>
#include "pack.h"

#define HASH_BITS 13u
#define WINDOW 32768u
#define TOKENS 16384u           /* par bloc */
#define CHAIN 48u               /* essais par position */
#define NICE 130u               /* assez long : ne plus chercher */
#define NLIT 286u
#define NDIST 30u

struct deflate {
    uint32_t head[1u << HASH_BITS], prev[WINDOW];       /* position + 1, 0 : aucune */
    uint32_t token[TOKENS];                             /* octet, ou longueur << 16 | distance */
    uint32_t flit[NLIT + 2], fdist[NDIST + 2], fcode[19], heap[NLIT + 2];
    uint16_t order[NLIT + 2], clit[NLIT + 2], cdist[NDIST + 2], ccode[19];
    uint8_t llit[NLIT + 2], ldist[NDIST + 2], lcode[19], runs[2 * (NLIT + NDIST)];
};
struct out { uint8_t *p, *end; uint64_t hold; uint32_t n; int full; };

static void put(struct out *o, uint32_t v, uint32_t n)
{
    o->hold |= (uint64_t)v << o->n; o->n += n;
    while (o->n >= 8) {
        if (o->p < o->end) *o->p++ = (uint8_t)o->hold; else o->full = 1;
        o->hold >>= 8; o->n -= 8;
    }
}

/* Longueurs d'un code de Huffman de max bits au plus. Deux symboles au moins : un code complet, que tous les lecteurs acceptent. */
static void lengths(struct deflate *z, uint32_t *freq, uint32_t n, uint32_t max, uint8_t *len)
{
    uint32_t *a = z->heap, count[33], i, k = 0, gap, root, leaf, next, avail, used, depth, total;
    uint16_t *s = z->order;
    for (i = 0; i < n; i++) k += freq[i] != 0;
    for (i = 0; k < 2; i++) if (!freq[i]) { freq[i] = 1; k++; }
    for (i = k = 0; i < n; i++) { len[i] = 0; if (freq[i]) s[k++] = (uint16_t)i; }
    for (gap = k / 2; gap; gap /= 2)
        for (i = gap; i < k; i++) {
            uint16_t t = s[i]; uint32_t j = i;
            for (; j >= gap && freq[s[j - gap]] > freq[t]; j -= gap) s[j] = s[j - gap];
            s[j] = t;
        }
    /* Moffat et Katajainen, sur place : a passe des poids aux parents, puis aux profondeurs. */
    for (i = 0; i < k; i++) a[i] = freq[s[i]];
    a[0] += a[1]; root = 0; leaf = 2;
    for (next = 1; next + 1 < k; next++) {
        if (leaf >= k || a[root] < a[leaf]) { a[next] = a[root]; a[root++] = next; } else a[next] = a[leaf++];
        if (leaf >= k || (root < next && a[root] < a[leaf])) { a[next] += a[root]; a[root++] = next; } else a[next] += a[leaf++];
    }
    a[k - 2] = 0;
    for (i = k - 2; i--; ) a[i] = a[a[i]] + 1;
    memset(count, 0, sizeof(count));
    avail = 1; used = depth = 0; root = k - 1; next = k;
    while (avail) {
        while (root && a[root - 1] == depth) { used++; root--; }
        while (avail > used) { count[depth < max ? depth : max]++; next--; avail--; }
        avail = 2 * used; depth++; used = 0;
    }
    /* Trop longs : raccourcis a max, puis la place reprise sur des codes plus courts. */
    for (total = 0, i = 1; i <= max; i++) total += count[i] << (max - i);
    while (total > 1u << max) {
        count[max]--;
        for (i = max - 1; !count[i]; i--) {}
        count[i]--; count[i + 1] += 2;
        total--;
    }
    for (i = max, k = 0; i; i--) while (count[i]--) len[s[k++]] = (uint8_t)i;
}

static void codes(const uint8_t *len, uint32_t n, uint16_t *code)
{
    uint32_t next[17], count[17], i, c = 0;
    memset(count, 0, sizeof(count));
    for (i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    for (i = 1; i < 17; i++) next[i] = c = (c + count[i - 1]) << 1;
    for (i = 0; i < n; i++) {
        uint32_t l = len[i], v, r = 0;
        if (!l) continue;
        for (v = next[l]++; l--; v >>= 1) r = r << 1 | (v & 1);
        code[i] = (uint16_t)r;
    }
}

static uint32_t log_2(uint32_t v) { uint32_t n = 0; while (v >>= 1) n++; return n; }
/* Symbole, puis bits supplementaires : longueur 3 a 258, distance 1 a 32768. */
static uint32_t len_sym(uint32_t l, uint32_t *bits)
{
    uint32_t v = l - 3, n;
    *bits = 0;
    if (l == 258) return 285;
    if (v < 8) return 257 + v;
    n = log_2(v) - 2; *bits = n;
    return 257 + 4 * n + (v >> n);
}
static uint32_t dist_sym(uint32_t d, uint32_t *bits)
{
    uint32_t v = d - 1, n;
    *bits = 0;
    if (v < 4) return v;
    n = log_2(v) - 1; *bits = n;
    return 2 * n + (v >> n);
}

static void flush(struct deflate *z, struct out *o, uint32_t n, int last)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint32_t i, x, nl = NLIT, nd = NDIST, nc = 19, all, r = 0;
    uint8_t *all_len = z->runs + NLIT + NDIST;          /* seconde moitie : les longueurs a la suite */
    memset(z->flit, 0, sizeof(z->flit)); memset(z->fdist, 0, sizeof(z->fdist)); memset(z->fcode, 0, sizeof(z->fcode));
    z->flit[256] = 1;
    for (i = 0; i < n; i++) {
        uint32_t t = z->token[i];
        if (t < 256) z->flit[t]++;
        else { z->flit[len_sym(t >> 16, &x)]++; z->fdist[dist_sym((t & 0xffff) + 1, &x)]++; }
    }
    lengths(z, z->flit, NLIT, 15, z->llit); lengths(z, z->fdist, NDIST, 15, z->ldist);
    codes(z->llit, NLIT, z->clit); codes(z->ldist, NDIST, z->cdist);
    while (nl > 257 && !z->llit[nl - 1]) nl--;
    while (nd > 1 && !z->ldist[nd - 1]) nd--;
    memcpy(all_len, z->llit, nl); memcpy(all_len + nl, z->ldist, nd); all = nl + nd;
    /* Repetitions : 16, 17 et 18 suivis de leur compte. r reste derriere la lecture : jamais plus d'octets que de longueurs. */
    for (i = 0; i < all; ) {
        uint8_t l = all_len[i]; uint32_t k = 1;
        while (i + k < all && all_len[i + k] == l && k < (l ? 7u : 138u)) k++;
        if (!l && k >= 3) { z->runs[r++] = k < 11 ? 17 : 18; z->runs[r++] = (uint8_t)(k - (k < 11 ? 3 : 11)); z->fcode[k < 11 ? 17 : 18]++; }
        else if (l && k >= 4) { z->runs[r++] = l; z->fcode[l]++; z->runs[r++] = 16; z->runs[r++] = (uint8_t)(k - 4); z->fcode[16]++; }
        else { k = 1; z->runs[r++] = l; z->fcode[l]++; }
        i += k;
    }
    lengths(z, z->fcode, 19, 7, z->lcode); codes(z->lcode, 19, z->ccode);
    while (nc > 4 && !z->lcode[order[nc - 1]]) nc--;
    put(o, last ? 1 : 0, 1); put(o, 2, 2); put(o, nl - 257, 5); put(o, nd - 1, 5); put(o, nc - 4, 4);
    for (i = 0; i < nc; i++) put(o, z->lcode[order[i]], 3);
    for (i = 0; i < r; i++) {
        uint32_t s = z->runs[i];
        put(o, z->ccode[s], z->lcode[s]);
        if (s >= 16) put(o, z->runs[++i], s == 16 ? 2 : s == 17 ? 3 : 7);
    }
    for (i = 0; i < n && !o->full; i++) {
        uint32_t t = z->token[i], s;
        if (t < 256) { put(o, z->clit[t], z->llit[t]); continue; }
        s = len_sym(t >> 16, &x); put(o, z->clit[s], z->llit[s]);
        if (x) put(o, ((t >> 16) - 3) & ((1u << x) - 1), x);
        s = dist_sym((t & 0xffff) + 1, &x); put(o, z->cdist[s], z->ldist[s]);
        if (x) put(o, (t & 0xffff) & ((1u << x) - 1), x);
    }
    put(o, z->clit[256], z->llit[256]);
}

static uint32_t hash(const uint8_t *p) { return ((p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16) * 0x9E3779B1u) >> (32 - HASH_BITS); }

/* Plus longue repetition a at, si elle depasse best. */
static uint32_t match(const struct deflate *z, const uint8_t *in, uint32_t n, uint32_t at, uint32_t best, uint32_t *dist)
{
    uint32_t max = n - at < 258 ? n - at : 258, tries = CHAIN, c;
    if (max < 3 || best >= max) return best;
    for (c = z->head[hash(in + at)]; c && tries--; c = z->prev[(c - 1) % WINDOW]) {
        uint32_t p = c - 1, l;
        if (p >= at || at - p > WINDOW) break;
        if (in[p + best] != in[at + best] || in[p] != in[at] || in[p + 1] != in[at + 1]) continue;
        for (l = 2; l < max && in[p + l] == in[at + l]; l++) {}
        if (l <= best) continue;
        best = l; *dist = at - p;
        if (l >= NICE || l == max) break;
    }
    return best;
}
static void enter(struct deflate *z, const uint8_t *in, uint32_t n, uint32_t at)
{ uint32_t h; if (n - at < 3) return; h = hash(in + at); z->prev[at % WINDOW] = z->head[h]; z->head[h] = at + 1; }

size_t deflate_scratch(void) { return sizeof(struct deflate); }

/* Octets produits, ou 0 s'il en faudrait plus de max. */
uint32_t deflate_chunk(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t max, void *scratch)
{
    struct deflate *z = scratch;
    struct out o = { out, out + max, 0, 0, 0 };
    uint32_t at = 0, k = 0, a = 1, b = 0, i;
    if (max < 8 || !n || n > 65536) return 0;
    memset(z->head, 0, sizeof(z->head));
    put(&o, 0x78, 8); put(&o, 0x9c, 8);
    while (at < n && !o.full) {
        uint32_t d = 0, l = match(z, in, n, at, 2, &d);
        enter(z, in, n, at);
        if (l > 2 && l < NICE && at + 1 < n) {          /* mieux a la position suivante ? */
            uint32_t d2 = 0, l2 = match(z, in, n, at + 1, l, &d2);
            if (l2 > l) l = 0;
        }
        if (l == 3 && d > 4096) l = 0;                  /* trois octets coutent moins cher */
        if (l > 2) {
            z->token[k++] = l << 16 | (d - 1);
            while (--l) enter(z, in, n, ++at);
        } else z->token[k++] = in[at];
        at++;
        if (k == TOKENS) { flush(z, &o, k, at == n); k = 0; }
    }
    if (o.full) return 0;
    if (k) flush(z, &o, k, 1);
    if (o.n) put(&o, 0, 8 - o.n);
    for (i = 0; i < n; ) {
        uint32_t end = n - i > 5552 ? i + 5552 : n;
        for (; i < end; i++) { a += in[i]; b += a; }
        a %= 65521; b %= 65521;
    }
    put(&o, b >> 8, 8); put(&o, b & 255, 8); put(&o, a >> 8, 8); put(&o, a & 255, 8);
    return o.full ? 0 : (uint32_t)(o.p - out);
}
