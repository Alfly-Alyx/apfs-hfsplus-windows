// SPDX-License-Identifier: GPL-2.0-only
/*
 * Une reparation n'a-t-elle rien change a ce que gardent les instantanes ?
 *   instantanes SAINE ABIMEE REPAREE
 * La liste des blocs gardes vient de l'image saine. Ils doivent etre les memes dans les deux autres, et la table
 * des objets de l'image reparee doit toujours y mener. LISTE=1 dans l'environnement : affiche ces blocs.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/apfs.h"
#include "../core/apfs_int.h"
struct img { uint8_t *d; uint64_t size; struct apfs_ct c; int e; };
static int rd(void *c, uint64_t o, void *b, uint32_t n) { struct img *i = c; if (o > i->size || n > i->size - o) return HFSP_E_IO; memcpy(b, i->d + o, n); return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, NULL, NULL, NULL };
static struct img im[3];
static uint32_t bs;
static long seen, bad;

static void load(int i, const char *name)
{
    FILE *f = fopen(name, "rb");
    if (!f) { perror(name); exit(9); }
    fseek(f, 0, SEEK_END); im[i].size = (uint64_t)ftell(f); rewind(f);
    im[i].d = malloc(im[i].size);
    if (fread(im[i].d, 1, im[i].size, f) != im[i].size) exit(9);
    fclose(f);
    im[i].e = apfs_mount(&im[i].c, &ops, &im[i], im[i].size);
}
static void same(uint64_t b, uint64_t n, const char *what)
{
    for (; n; n--, b++) {
        seen++;
        if (getenv("LISTE")) printf("%llu\n", (unsigned long long)b);
        if (!memcmp(im[1].d + b * bs, im[2].d + b * bs, bs)) continue;
        if (++bad < 8) printf("  %s : bloc %llu change\n", what, (unsigned long long)b);
    }
}
static int at_xid(struct img *i, uint64_t oid, uint64_t xid, uint64_t *block)
{
    struct ap_tree t = ap_omap(&i->c, &i->c.fs[0]);
    struct ap_key want = { oid, xid, NULL, 0 }, k;
    struct ap_rec r;
    int e = ap_last_le(&i->c, &t, &want, &r, &k);
    if (e) return e;
    if (k.id != oid || (le32(r.v) & 1)) return HFSP_E_NOTFOUND;
    *block = le64(r.v + 8);
    return 0;
}
/* Noeuds d'un arbre physique, et ses plages. */
static void tree(uint64_t b)
{
    const uint8_t *n = im[0].d + b * bs;
    uint32_t cnt = le32(n + 36), i;
    struct apfs_fs *f = &im[0].c.fs[0];
    struct ap_tree t = { AP_EXT, f, &b };
    same(b, 1, "plages");
    for (i = 0; i < cnt; i++) {
        struct ap_rec r;
        if (ap_node_rec(&im[0].c, &t, n, i, &r)) exit(8);
        if (le16(n + 34)) tree(le64(r.v));
        else if (le64(r.v) >> 60 == 1) same(le64(r.k) & ID_MASK, le64(r.v) & ID_MASK, "donnees");
    }
}
static void cat(uint64_t oid, uint64_t xid)
{
    uint64_t b, b1, b2;
    const uint8_t *n;
    uint32_t i;
    struct ap_tree t = ap_cat(&im[0].c.fs[0]);
    int e;
    if (at_xid(&im[0], oid, xid, &b)) exit(7);
    same(b, 1, "catalogue");
    if (!im[2].e) {
        e = at_xid(&im[2], oid, xid, &b2);
        if ((e || b2 != b) && (im[1].e || (!at_xid(&im[1], oid, xid, &b1) && (e || b1 != b2)))) { if (++bad < 8) printf("  objet %llu : perdu pour l'instantane %llu\n", (unsigned long long)oid, (unsigned long long)xid); }
    }
    n = im[0].d + b * bs;
    for (i = 0; le16(n + 34) && i < le32(n + 36); i++) {
        struct ap_rec r;
        if (ap_node_rec(&im[0].c, &t, n, i, &r)) exit(8);
        cat(le64(r.v), xid);
    }
}
int main(int a, char **v)
{
    struct apfs_fs *f;
    struct ap_key zero = { 0, 0, NULL, 0 }, k;
    struct ap_tree t;
    struct ap_pos p, q;
    struct ap_rec r, r2;
    int i, e, e2;
    if (a != 4) return 9;
    for (i = 0; i < 3; i++) load(i, v[i + 1]);
    if (im[0].e) return 9;
    f = &im[0].c.fs[0]; bs = im[0].c.block_size;
    t.kind = AP_EXT; t.fs = f; t.root = &f->snaps;
    for (e = ap_seek(&im[0].c, &t, &zero, &p); !e; e = ap_next(&im[0].c, &t, &p)) {
        uint8_t val[128];
        if ((e = ap_get(&im[0].c, &t, &p, &r, &k)) == HFSP_E_END) break;
        if (e) return 8;
        if (le64(r.k) >> 60 != 1) continue;
        memcpy(val, r.v, 48);
        same(le64(val + 8), 1, "en-tete");
        tree(le64(val));
        cat(le64(im[0].d + le64(val + 8) * bs + 136), k.id);
    }
    if (!im[1].e && !im[2].e) {         /* meme liste */
        struct ap_tree t1 = { AP_EXT, &im[1].c.fs[0], &im[1].c.fs[0].snaps }, t2 = { AP_EXT, &im[2].c.fs[0], &im[2].c.fs[0].snaps };
        for (e = ap_seek(&im[1].c, &t1, &zero, &p), e2 = ap_seek(&im[2].c, &t2, &zero, &q); !e && !e2; e = ap_next(&im[1].c, &t1, &p), e2 = ap_next(&im[2].c, &t2, &q)) {
            e = ap_get(&im[1].c, &t1, &p, &r, &k); e2 = ap_get(&im[2].c, &t2, &q, &r2, &k);
            if (e || e2) break;
            if (r.vlen != r2.vlen || memcmp(r.v, r2.v, r.vlen)) { bad++; printf("  liste des instantanes changee\n"); break; }
        }
        if (e != e2) { bad++; printf("  liste des instantanes changee (%d %d)\n", e, e2); }
    }
    printf("%ld blocs gardes, %ld defauts\n", seen, bad);
    return bad != 0;
}
