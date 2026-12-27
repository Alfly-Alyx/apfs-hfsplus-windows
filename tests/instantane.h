/* SPDX-License-Identifier: GPL-2.0-only */
/* Pour les essais : prend un instantane d'un volume APFS ouvert en ecriture, et controle que rien de ce
 * qu'il garde n'a change ensuite. */
#include "../core/apfs.h"
#include "../core/apfs_int.h"
#define O_TREE (O_PHYSICAL | T_BTREE)

static int inst_do(struct apfs_ct *c, struct apfs_fs *f, const char *name)
{
    struct ap_tree sn = { AP_EXT, f, &f->snaps }, ext = ap_ext(f);
    struct ap_page *p;
    const uint8_t *b;
    uint64_t block, got, super, xid = c->xid, tree;
    uint8_t k[80], v[128];
    uint32_t bs = c->block_size, n = (uint32_t)strlen(name) + 1, cnt, toc;
    int e;
    /* L'en-tete du volume, tel que la derniere validation l'a ecrit. */
    e = ap_alloc(c, NULL, 1, 0, 0, &super, &got);
    if (!e) e = ap_page_new(c, super, 0, &p);
    if (!e) e = ap_block(c, f->s.sblock, T_FS, &b);
    if (e) return e;
    memcpy(p->data, b, bs);
    put64(p->data + 8, super); put64(p->data + 16, xid); put32(p->data + 24, O_PHYSICAL | T_FS);
    put64(p->data + 128, 0); put64(p->data + 144, 0); put64(p->data + 152, 0);
    memset(v, 0, sizeof(v));
    put64(k, xid | 1ull << 60);
    put64(v, f->s.ext); put64(v + 8, super); put64(v + 16, 1800000000000000000ull); put64(v + 24, 1800000000000000000ull);
    put64(v + 32, f->s.next_id++); put32(v + 40, O_TREE); put16(v + 48, n); memcpy(v + 50, name, n);
    e = ap_put(c, &sn, k, 8, v, 50 + n);
    put64(k, ~0ull >> 4 | (uint64_t)K_SNAPNAME << 60); put16(k + 8, n); memcpy(k + 10, name, n);
    put64(v, xid);
    if (!e) e = ap_put(c, &sn, k, 10 + n, v, 8);
    if (!e) e = ap_root_new(c, &ext, 15, &f->s.ext);
    /* Liste des instantanes dans l'omap : une seule feuille, refaite. */
    if (!e) e = ap_alloc(c, f, 1, 0, 0, &tree, &got);
    if (!e) e = ap_page_new(c, tree, 0, &p);
    if (!e) e = ap_block(c, f->s.omap_obj, T_OMAP, &b);
    if (e) return e;
    cnt = le32(b + 36);
    toc = 4 * ((bs - NODE_HEAD) / 28);
    {
        uint64_t old = le64(b + 56), xids[64];
        uint32_t i;
        uint8_t *d = p->data, *o;
        if (cnt >= 60) return HFSP_E_UNSUPPORTED;
        if (cnt) {
            struct ap_page *q = ap_page_find(c->w, old);
            uint8_t *t = malloc(bs);
            e = q ? 0 : c->ops->read(c->ctx, old * bs, t, bs);
            for (i = 0; i < cnt; i++) xids[i] = le64((q ? q->data : t) + NODE_HEAD + toc + 8 * i);
            free(t);
            if (!e) e = ap_free(c, f, old, 1);
            if (e) return e;
        }
        xids[cnt++] = xid;
        put64(d + 8, tree); put64(d + 16, xid); put32(d + 24, O_TREE); put32(d + 28, 19);
        put16(d + 32, N_ROOT | N_LEAF | N_FIXED); put32(d + 36, cnt); put16(d + 42, toc);
        for (i = 0; i < cnt; i++) {
            put16(d + NODE_HEAD + 4 * i, 8 * i); put16(d + NODE_HEAD + 4 * i + 2, 16 * (i + 1));
            put64(d + NODE_HEAD + toc + 8 * i, xids[i]);
        }
        put16(d + 44, 8 * cnt); put16(d + 46, bs - NODE_FOOT - 16 * cnt - NODE_HEAD - toc - 8 * cnt);
        put16(d + 48, 0xffff); put16(d + 52, 0xffff);
        o = d + bs - NODE_FOOT;
        put32(o, 0x10); put32(o + 4, bs); put32(o + 8, 8); put32(o + 12, 16); put32(o + 16, 8); put32(o + 20, 16); put64(o + 24, cnt); put64(o + 32, 1);
    }
    /* Objet omap et en-tete du volume : copies modifiees, que la validation deplacera encore. */
    e = ap_alloc(c, f, 1, 0, 0, &block, &got);
    if (!e) e = ap_page_new(c, block, 0, &p);
    if (!e) e = ap_block(c, f->s.omap_obj, T_OMAP, &b);
    if (e) return e;
    memcpy(p->data, b, bs);
    put64(p->data + 8, block); put64(p->data + 16, xid);
    put32(p->data + 36, cnt); put64(p->data + 56, tree); put64(p->data + 64, xid);
    e = ap_free(c, f, f->s.omap_obj, 1);
    f->s.omap_obj = block;
    if (!e) e = ap_alloc(c, NULL, 1, 0, 0, &block, &got);
    if (!e) e = ap_page_new(c, block, 0, &p);
    if (!e) e = ap_block(c, f->s.sblock, T_FS, &b);
    if (e) return e;
    memcpy(p->data, b, bs);
    put64(p->data + 16, xid); put64(p->data + 216, cnt);
    e = ap_omap_set(c, NULL, f->oid, block);
    if (!e) e = ap_free(c, NULL, f->s.sblock, 1);
    f->s.sblock = block;
    f->dirty = 1;
    return e;
}

static int instantane(struct apfs_ct *c, struct apfs_fs *f, const char *name)
{
    uint64_t snaps = f->snaps;
    int e = ap_commit(c);
    if (e) return e;
    e = ap_begin(c);
    if (!e) e = inst_do(c, f, name);
    e = ap_end(c, e);
    if (e) { f->snaps = snaps; return e; }
    f->snap = c->xid;
    return ap_commit(c);
}

static int inst_rd(void *c, uint64_t o, void *b, uint32_t n) { memcpy(b, (uint8_t *)c + o, n); return 0; }
static void *inst_al(void *c, size_t n) { (void)c; return malloc(n); }
static void inst_fr(void *c, void *p) { (void)c; free(p); }

/* avant : le disque quand l'instantane venait d'etre pris. Rend le nombre de blocs changes. */
static long instantane_intact(uint8_t *avant, const uint8_t *apres, uint64_t size, long *seen)
{
    static const struct hfsp_ops o = { inst_rd, inst_al, inst_fr, NULL, NULL, NULL };
    struct apfs_ct c;
    struct ap_key zero = { 0, 0, NULL, 0 }, k;
    struct ap_pos p;
    struct ap_rec r;
    long bad = 0;
    int e = apfs_mount(&c, &o, avant, size), turn;
    if (e) return -1;
    for (turn = 0; turn < 2; turn++) {
        struct ap_tree t = turn ? ap_cat(&c.fs[0]) : ap_omap(&c, &c.fs[0]);
        for (e = ap_seek(&c, &t, &zero, &p); !e; e = ap_next(&c, &t, &p)) {
            uint64_t b = 0, n = 1;
            if ((e = ap_get(&c, &t, &p, &r, &k)) != 0) break;
            if (!turn && !(le32(r.v) & 1)) b = le64(r.v + 8);
            if (turn && k.type == K_EXTENT) { b = le64(r.v + 8); n = (le64(r.v) & LEN_MASK) / c.block_size; }
            for (; b && n; n--, b++) {
                ++*seen;
                if (!memcmp(avant + b * c.block_size, apres + b * c.block_size, c.block_size)) continue;
                if (++bad < 4) printf("  %s %llu change : bloc %llu\n", turn ? "fichier" : "noeud", (unsigned long long)k.id, (unsigned long long)b);
            }
        }
        if (e != HFSP_E_END) bad = -2;
    }
    apfs_unmount(&c);
    return bad;
}
