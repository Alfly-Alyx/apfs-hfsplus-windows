// SPDX-License-Identifier: GPL-2.0-only
/* Abime un volume APFS chiffre, ou en cours de chiffrement : abimer_chiffre ENTREE SORTIE MOTDEPASSE GRAINE NOMBRE
 * Seuls les noeuds et en-tetes que le moteur lit sont touches. Un degat sur trois casse un bloc ; les autres changent un
 * enregistrement puis refont la somme de controle et le chiffrement, comme le ferait une erreur de programme. */
#include "../core/apfs_int.h"
#include "../core/crypt.h"
#include <stdio.h>
#include <stdlib.h>

static uint8_t *d, *seen;
static uint64_t sz;
static struct apfs_ct c;

static int rd(void *x, uint64_t o, void *b, uint32_t n)
{ (void)x; if (o > sz || n > sz - o) return HFSP_E_IO; memcpy(b, d + o, n); if (c.block_size && n == c.block_size) seen[o / n] = 1; return 0; }
static void *al(void *x, size_t n) { (void)x; return malloc(n); }
static void fr(void *x, void *p) { (void)x; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, 0, 0, 0 };

static void walk(struct ap_tree t)
{
    struct ap_key first = { 0, 0, 0, 0 }, k;
    struct ap_pos p;
    struct ap_rec r;
    int e = ap_seek(&c, &t, &first, &p);
    while (!e && !(e = ap_get(&c, &t, &p, &r, &k))) e = ap_next(&c, &t, &p);
    if (e != HFSP_E_END) printf("arbre %d : erreur %d\n", t.kind, e);
}

static uint64_t some(void) { uint64_t a = (uint64_t)rand(); return a << 33 ^ (uint64_t)rand() << 11 ^ (uint64_t)rand(); }

int main(int a, char **v)
{
    FILE *f;
    uint32_t j, n = 0, bs, locked = 0, open = 0;
    uint64_t b, *list;
    int left;
    if (a < 6 || !(f = fopen(v[1], "rb"))) return 9;
    fseek(f, 0, SEEK_END); sz = (uint64_t)ftell(f); rewind(f); d = malloc(sz); seen = calloc(sz / 4096 + 1, 1);
    if (fread(d, 1, sz, f) != sz) return 9;
    fclose(f); srand((unsigned)atoi(v[4]));
    if (apfs_mount(&c, &ops, 0, sz)) return 8;
    for (j = 0; j < c.nfs; j++) if (apfs_unlock(&c, &c.fs[j], (const uint8_t *)v[3], (uint32_t)strlen(v[3]))) return 7;
    bs = c.block_size; memset(seen, 0, sz / 4096 + 1);
    for (j = 0; j < APFS_CACHE_NODES; j++) c.cache[j].block = 0;
    walk(ap_omap(&c, NULL));
    for (j = 0; j < c.nfs; j++) { walk(ap_omap(&c, &c.fs[j])); walk(ap_ext(&c.fs[j])); walk(ap_cat(&c.fs[j])); }
    list = malloc((sz / bs + 1) * sizeof(*list));
    for (b = 1; b < sz / bs; b++) if (seen[b]) list[n++] = b;
    for (left = atoi(v[5]); left > 0 && n; ) {
        const struct xts_key *key = c.fs[0].key;
        uint8_t *p = d + (b = list[(uint32_t)rand() % n]) * bs, *toc;
        uint32_t t, flags, count, i, w, ko, kl, vo, vl, coded = le64(p) != ap_checksum(p, bs);
        if (coded) xts_decrypt(key, b * (bs / XTS_SECTOR), p, bs);
        if (le64(p) != ap_checksum(p, bs)) { if (coded) xts_encrypt(key, b * (bs / XTS_SECTOR), p, bs); continue; }   /* deja casse */
        t = le32(p + 24) & 0xffff; flags = le16(p + 32); count = le32(p + 36);
        if (coded) locked++; else open++;
        left--;
        if (rand() % 3 == 0 || (t != T_BTREE && t != T_BTNODE) || !count) {
            p[(uint32_t)rand() % bs] ^= (uint8_t)(1 << rand() % 8);
            printf("bloc %llu type %u/%u chiffre %u casse\n", (unsigned long long)b, t, le32(p + 28), coded);
        } else {
            uint32_t fixed = flags & N_FIXED, e = fixed ? 4 : 8, end = bs - (flags & N_ROOT ? NODE_FOOT : 0);
            toc = p + NODE_HEAD + le16(p + 40); i = (uint32_t)rand() % count; w = (uint32_t)rand() % 4;
            ko = NODE_HEAD + le16(p + 40) + le16(p + 42) + le16(toc + e * i);
            if (fixed) { kl = 16; vo = le16(toc + e * i + 2); vl = le16(p + 34) ? 8 : 16; }
            else { kl = le16(toc + e * i + 2); vo = le16(toc + e * i + 4); vl = le16(toc + e * i + 6); }
            if (vo == 0xffff || vo > end) vl = 0;
            printf("noeud %llu sous-type %u niveau %u chiffre %u cle %u mode %u\n", (unsigned long long)b, le32(p + 28), le16(p + 34), coded, p[ko + 7] >> 4, w);
            if (w == 0 && vl) p[end - vo + (uint32_t)rand() % vl] = (uint8_t)rand();
            else if (w == 1 && vl >= 8) put64(p + end - vo + 8 * ((uint32_t)rand() % (vl / 8)), rand() % 2 ? some() : some() % 4096);
            else if (w == 2) p[ko + (uint32_t)rand() % kl] ^= (uint8_t)(1 << rand() % 8);
            else { memmove(toc + e * i, toc + e * (i + 1), (size_t)e * (count - i - 1)); put32(p + 36, count - 1); }
            put64(p, ap_checksum(p, bs));
        }
        if (coded) xts_encrypt(key, b * (bs / XTS_SECTOR), p, bs);
    }
    printf("%u noeuds vivants ; %u degats dans des noeuds chiffres, %u en clair\n", n, locked, open);
    f = fopen(v[2], "wb"); if (!f || fwrite(d, 1, sz, f) != sz) return 9;
    fclose(f);
    return 0;
}
