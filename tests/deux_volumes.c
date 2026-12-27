// SPDX-License-Identifier: GPL-2.0-only
/*
 * Ajoute un second volume, vide, a un conteneur APFS tout juste formate (apfshfs-format ou mkapfs n'en creent qu'un) :
 * deux_volumes IMAGE NOM. A verifier ensuite par apfsck.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "instantane.h"
static uint8_t *disk; static uint64_t size;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(b, disk + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(disk + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static const struct hfsp_ops ops = { rd, inst_al, inst_fr, wt, fl, NULL };

/* Copie un bloc physique ailleurs ; rend sa nouvelle page. */
static int copy(struct apfs_ct *c, uint64_t from, int physical, uint64_t *to, struct ap_page **p)
{
    uint64_t got;
    int e = ap_alloc(c, NULL, 1, 0, 0, to, &got);
    if (!e) e = ap_page_new(c, *to, 0, p);
    if (e) return e;
    memcpy((*p)->data, disk + from * c->block_size, c->block_size);
    if (physical) put64((*p)->data + 8, *to);
    put64((*p)->data + 16, c->xid);
    return 0;
}

static int second(struct apfs_ct *c, const char *name)
{
    struct ap_page *sb, *om, *root, *cat, *p;
    uint64_t bsb, bom, broot, bcat, b, oid = c->w->next_oid, old, at;
    uint8_t *k, *v;
    int e = copy(c, c->fs[0].s.sblock, 0, &bsb, &sb);
    if (e) return e;
    if (le64(c->sb + 184 + 8)) return HFSP_E_EXIST;
    e = copy(c, old = le64(sb->data + 128), 1, &bom, &om);
    if (!e) e = copy(c, le64(disk + old * c->block_size + 48), 1, &broot, &root);
    if (e) return e;
    k = root->data + NODE_HEAD + le16(root->data + 42);
    v = root->data + c->block_size - NODE_FOOT - 16;
    if (le32(root->data + 36) != 1) return HFSP_E_UNSUPPORTED;      /* volume deja rempli */
    e = copy(c, le64(v + 8), 0, &bcat, &cat);
    if (e) return e;
    put64(cat->data + 8, oid + 1); put64(k, oid + 1); put64(k + 8, c->xid); put64(v + 8, bcat);
    put64(om->data + 48, broot);
    for (at = 144; at <= 152; at += 8) {
        e = copy(c, le64(sb->data + at), 1, &b, &p);
        if (e) return e;
        put64(sb->data + at, b);
    }
    put64(sb->data + 8, oid); put32(sb->data + 36, 1); put64(sb->data + 128, bom); put64(sb->data + 136, oid + 1);
    sb->data[240] ^= 0x55; memset(sb->data + 704, 0, 256); snprintf((char *)sb->data + 704, 256, "%s", name);
    put32(c->sb + 180, 2);          /* Apple n'en permet qu'un par 512 Mo : seule entorse, pour garder une petite image */
    c->w->next_oid += 2; put64(c->sb + 184 + 8, oid);
    c->fs[0].dirty = 1;
    return ap_omap_set(c, NULL, oid, bsb);
}

int main(int n, char **a)
{
    static struct fs_vol v;
    FILE *f;
    int e;
    if (n != 3 || !(f = fopen(a[1], "rb"))) return 2;
    fseek(f, 0, SEEK_END); size = (uint64_t)ftell(f); rewind(f); disk = malloc(size);
    if (fread(disk, 1, size, f) != size) return 2;
    fclose(f);
    if ((e = fs_mount(&v, &ops, NULL, size)) || (e = fs_rw_begin(&v, 512, 134435288000000000ull, 0))) return printf("ouverture %d\n", e), 1;
    e = ap_begin(&v.u.a);
    if (!e) e = ap_end(&v.u.a, second(&v.u.a, a[2]));
    if (!e) e = ap_commit(&v.u.a);
    if (!e) e = fs_rw_end(&v);
    if (e) return printf("ajout %d\n", e), 1;
    fs_unmount(&v);
    if ((e = fs_mount(&v, &ops, NULL, size)) || v.u.a.nfs != 2) return printf("relecture %d, %u volumes\n", e, v.u.a.nfs), 1;
    f = fopen(a[1], "r+b"); fwrite(disk, 1, size, f); fclose(f);
    return 0;
}
