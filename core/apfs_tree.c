// SPDX-License-Identifier: GPL-2.0-only
/*
 * Modification des arbres B d'APFS.
 *
 * Un noeud n'est jamais modifie sur place : il est d'abord copie dans un bloc
 * neuf (cow), puis reconstruit en entier, sans trou. Le premier enregistrement
 * d'un noeud a toujours la meme cle que son entree dans le parent.
 */
#include "apfs_int.h"

struct path {
    uint8_t depth, found;
    uint32_t idx[APFS_DEPTH_MAX];
    uint64_t ref[APFS_DEPTH_MAX];
    struct ap_page *page[APFS_DEPTH_MAX];
};

static int fixed(const struct ap_tree *t) { return t->kind == AP_OMAP; }
static int virt(const struct ap_tree *t) { return t->kind == AP_CAT; }
/* D'un volume chiffre, seul l'arbre des fichiers l'est. */
static const struct xts_key *key_of(const struct ap_tree *t) { return virt(t) ? t->fs->key : NULL; }
static struct ap_scratch *scratch(struct apfs_ct *c, const struct ap_tree *t) { return &c->w->s[!fixed(t)]; }

/* Table des cles d'un noeud a taille fixe : toujours reservee en entier. */
static uint32_t fixed_max(const struct apfs_ct *c, int leaf)
{ return (c->block_size - NODE_HEAD) / (16 + (leaf ? 16 : 8) + 4); }

static uint32_t rec_bytes(const struct ap_tree *t, const struct ap_rec *r) { return r->klen + r->vlen + (fixed(t) ? 0 : 8); }

static int fits(const struct apfs_ct *c, const struct ap_tree *t, uint32_t n, uint32_t bytes, int root, int leaf)
{
    uint32_t max = c->block_size - NODE_HEAD - (root ? NODE_FOOT : 0);
    if (fixed(t)) { if (n > fixed_max(c, leaf)) return 0; bytes += 4 * fixed_max(c, leaf); }
    return bytes <= max;
}

/* Ecrit les enregistrements dans un noeud ; r ne doit pas pointer dans d. L'en-tete de l'objet et le pied restent. */
static void pack(const struct apfs_ct *c, const struct ap_tree *t, uint8_t *d, const struct ap_rec *r, uint32_t n, uint32_t level)
{
    int root = le16(d + 32) & N_ROOT;
    uint32_t end = c->block_size - (root ? NODE_FOOT : 0), i, ko = 0, vo = 0, bytes = 0, toc, keys;
    if (fixed(t)) toc = 4 * fixed_max(c, !level);
    else {                      /* par 8 entrees comme le fait Apple, si la place le permet */
        for (i = 0; i < n; i++) bytes += r[i].klen + r[i].vlen;
        toc = 8 * (n ? (n + 7) & ~7u : 8);
        if (NODE_HEAD + toc + bytes > end) toc = 8 * n;
    }
    keys = NODE_HEAD + toc;
    memset(d + 32, 0, end - 32);
    put16(d + 32, (root ? N_ROOT : 0) | (level ? 0 : N_LEAF) | (fixed(t) ? N_FIXED : 0));
    put16(d + 34, level);
    put32(d + 36, n);
    put16(d + 42, toc);
    for (i = 0; i < n; i++) {
        uint8_t *e = d + NODE_HEAD + i * (fixed(t) ? 4 : 8);
        vo += r[i].vlen;
        memcpy(d + keys + ko, r[i].k, r[i].klen);
        memcpy(d + end - vo, r[i].v, r[i].vlen);
        if (fixed(t)) { put16(e, ko); put16(e + 2, vo); }
        else { put16(e, ko); put16(e + 2, r[i].klen); put16(e + 4, vo); put16(e + 6, r[i].vlen); }
        ko += r[i].klen;
    }
    put16(d + 44, ko);
    put16(d + 46, end - vo - keys - ko);
    put16(d + 48, 0xffff);
    put16(d + 52, 0xffff);
}

static int load(const struct apfs_ct *c, const struct ap_tree *t, const uint8_t *n, struct ap_rec *r, uint32_t *cnt)
{
    uint32_t i, k = le32(n + 36);
    for (i = 0; i < k; i++) {
        int e = ap_node_rec(c, t, n, i, &r[i]);
        if (e) return e;
    }
    *cnt = k;
    return HFSP_OK;
}

static int find(struct apfs_ct *c, const struct ap_tree *t, const struct ap_key *want, struct path *p)
{
    uint64_t ref = *t->root;
    uint32_t level = ~0u, d, i;
    memset(p, 0, sizeof(*p));
    for (d = 0; ; d++) {
        const uint8_t *n;
        struct ap_rec r;
        struct ap_key k;
        int e = ap_node(c, t, ref, level, !d, &n);
        if (e) return e;
        if (!d) p->depth = (uint8_t)(le16(n + 34) + 1);
        level = le16(n + 34);
        p->ref[d] = ref;
        e = ap_node_search(c, t, n, want, level != 0, &i);
        if (e) return e;
        if (!level) {
            p->idx[d] = i;
            if (i >= le32(n + 36)) return HFSP_OK;
            e = ap_node_rec(c, t, n, i, &r);
            if (!e) e = ap_read_key(t, r.k, r.klen, &k);
            p->found = !e && !ap_key_cmp(&k, want);
            return e;
        }
        if (i) i--;
        p->idx[d] = i;
        e = ap_node_rec(c, t, n, i, &r);
        if (e) return e;
        ref = le64(r.v);
        level--;
    }
}

/* Rend modifiables tous les noeuds du chemin. */
static int cow(struct apfs_ct *c, const struct ap_tree *t, struct path *p)
{
    uint32_t d;
    for (d = 0; d < p->depth; d++) {
        uint64_t old = p->ref[d], block, got, xid = ~0ull;
        struct ap_page *q;
        const uint8_t *n;
        int e;
        if (virt(t) && (e = ap_omap_find(c, t->fs, p->ref[d], &old, &xid)) != 0) return e;
        q = ap_page_find(c->w, old);
        if (!q) {
            e = ap_alloc(c, t->fs, 1, 0, 0, &block, &got);
            if (!e) e = ap_page_new(c, block, 0, &q);
            if (!e) e = ap_block_key(c, key_of(t), old, T_BTREE, &n);
            if (e) return e;
            memcpy(q->data, n, c->block_size);
            q->key = key_of(t);
            if (q->key) put32(q->data + 24, le32(q->data + 24) | O_CRYPT);      /* le volume peut etre en cours de chiffrement */
            put64(q->data + 16, c->xid);
            if (virt(t)) e = ap_omap_set(c, t->fs, p->ref[d], block);
            else {
                put64(q->data + 8, block);
                p->ref[d] = block;
                if (!d) *t->root = block;
                else {
                    struct ap_rec r;
                    e = ap_node_rec(c, t, p->page[d - 1]->data, p->idx[d - 1], &r);
                    if (!e) put64((uint8_t *)r.v, block);       /* page du parent, deja modifiable */
                }
            }
            if (!e && (!virt(t) || xid > t->fs->snap)) e = ap_free(c, t->fs, old, 1);     /* sinon un instantane le garde */
        } else e = ap_touch(c, q);
        if (e) return e;
        p->page[d] = q;
    }
    return HFSP_OK;
}

static void foot_add(const struct apfs_ct *c, struct path *p, int32_t keys, int32_t nodes)
{
    uint8_t *f = p->page[0]->data + c->block_size - NODE_FOOT;
    put64(f + 24, le64(f + 24) + (uint64_t)(int64_t)keys);
    put64(f + 32, le64(f + 32) + (uint64_t)(int64_t)nodes);
}

/* Noeud vide du meme arbre que like ; son niveau est donne par pack. */
static int node_new(struct apfs_ct *c, const struct ap_tree *t, const uint8_t *like, struct ap_page **out, uint64_t *ref)
{
    uint64_t block, got;
    struct ap_page *q;
    int e = ap_alloc(c, t->fs, 1, 0, 0, &block, &got);
    if (!e) e = ap_page_new(c, block, 0, &q);
    if (e) return e;
    *ref = virt(t) ? c->w->next_oid++ : block;
    q->key = key_of(t);
    put64(q->data + 8, *ref);
    put64(q->data + 16, c->xid);
    put32(q->data + 24, (le32(like + 24) & 0xffff0000u) | T_BTNODE);
    put32(q->data + 28, le32(like + 28));
    *out = q;
    return virt(t) ? ap_omap_set(c, t->fs, *ref, block) : HFSP_OK;
}

static int omap_del(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid);

int ap_node_seal(struct apfs_ct *c, const struct ap_tree *t, uint64_t oid)
{
    uint64_t old, block, got, xid;
    const uint8_t *n;
    struct ap_page *q;
    int e = ap_omap_find(c, t->fs, oid, &old, &xid);
    if (e || ap_page_find(c->w, old)) return e;
    e = ap_alloc(c, t->fs, 1, 0, 0, &block, &got);
    if (!e) e = ap_page_new(c, block, 0, &q);
    if (!e) e = ap_block_key(c, key_of(t), old, T_BTREE, &n);
    if (e) return e;
    memcpy(q->data, n, c->block_size);
    q->key = key_of(t);
    put32(q->data + 24, le32(q->data + 24) | O_CRYPT);
    put64(q->data + 16, c->xid);
    e = ap_omap_set(c, t->fs, oid, block);
    return e ? e : ap_free(c, t->fs, old, 1);
}

/* Retire un noeud ; ce qu'un instantane en garde reste. */
int ap_node_free(struct apfs_ct *c, const struct ap_tree *t, uint64_t ref)
{
    uint64_t block = ref, xid;
    struct ap_page *q;
    int e;
    if (virt(t)) {
        e = ap_omap_find(c, t->fs, ref, &block, &xid);
        if (!e) e = omap_del(c, t->fs, ref);
        if (e || xid <= t->fs->snap) return e;
    }
    q = ap_page_find(c->w, block);
    if (q) {
        e = ap_touch(c, q);
        if (e) return e;
        q->dead = 1;
    }
    return ap_free(c, t->fs, block, 1);
}

static int same_key(const struct ap_rec *a, const struct ap_rec *b)
{ return a->klen == b->klen && !memcmp(a->k, b->k, a->klen); }

/*
 * Dans le noeud de niveau d du chemin, remplace ndel enregistrements a partir de
 * at par les m de add, puis remet l'arbre en ordre. Le chemin n'est plus valable ensuite.
 */
static int change(struct apfs_ct *c, const struct ap_tree *t, struct path *p, uint32_t d, uint32_t at, uint32_t ndel,
                  const struct ap_rec *add, uint32_t m)
{
    struct ap_scratch *s = scratch(c, t);
    struct ap_rec *r = s->rec, up[3];
    uint8_t *x = p->page[d]->data, ref[3][8];
    uint32_t n, i, bytes = 0, level = le16(x + 34);
    int e, first;

    memcpy(s->copy, x, c->block_size);
    e = load(c, t, s->copy, r, &n);
    if (e) return e;
    if (at + ndel > n) return HFSP_E_CORRUPT;
    memmove(r + at + m, r + at + ndel, (n - at - ndel) * sizeof(*r));
    first = d && n;             /* la cle du parent est-elle encore juste ? */
    if (first) { struct ap_rec o; e = ap_node_rec(c, t, s->copy, 0, &o); if (e) return e; up[0] = o; }
    for (i = 0; i < m; i++) r[at + i] = add[i];
    n = n - ndel + m;
    if (first) first = n && !same_key(&up[0], &r[0]);
    for (i = 0; i < n; i++) bytes += rec_bytes(t, &r[i]);

    if (!n) {
        if (!d) { pack(c, t, x, r, 0, 0); return HFSP_OK; }
        e = ap_node_free(c, t, p->ref[d]);
        if (e) return e;
        foot_add(c, p, 0, -1);
        return change(c, t, p, d - 1, p->idx[d - 1], 1, NULL, 0);
    }

    if (fits(c, t, n, bytes, !d, !level)) {
        if (d && ndel > m && bytes < c->block_size / 4) {       /* presque vide : reunir avec un voisin */
            uint32_t pn = le32(p->page[d - 1]->data + 36), at2 = p->idx[d - 1], k, b2 = bytes;
            int left = at2 + 1 >= pn;
            if (pn > 1) {
                struct ap_rec o;
                const uint8_t *q;
                uint64_t other;
                e = ap_node_rec(c, t, p->page[d - 1]->data, left ? at2 - 1 : at2 + 1, &o);
                if (e) return e;
                other = le64(o.v);
                e = ap_node(c, t, other, level, 0, &q);
                if (e) return e;
                memcpy(s->copy2, q, c->block_size);
                k = le32(q + 36);
                if (left) {
                    memmove(r + k, r, n * sizeof(*r));
                    e = load(c, t, s->copy2, r, &k);
                } else e = load(c, t, s->copy2, r + n, &k);
                if (e) return e;
                for (i = 0; i < k; i++) b2 += rec_bytes(t, &r[left ? i : n + i]);
                if (fits(c, t, n + k, b2 + c->block_size / 8, 0, !level)) {
                    pack(c, t, x, r, n + k, level);
                    e = ap_node_free(c, t, other);
                    if (e) return e;
                    foot_add(c, p, 0, -1);
                    e = ap_node_rec(c, t, x, 0, &up[0]);
                    if (e) return e;
                    put64(ref[0], p->ref[d]);
                    up[0].v = ref[0]; up[0].vlen = 8;
                    return change(c, t, p, d - 1, left ? at2 - 1 : at2, 2, up, 1);
                }
                if (left) memmove(r, r + k, n * sizeof(*r));
            }
        }
        pack(c, t, x, r, n, level);
        if (!d) {
            while (level && n == 1) {       /* un seul enfant : la racine prend son contenu */
                const uint8_t *q;
                uint64_t child;
                struct ap_rec o;
                e = ap_node_rec(c, t, x, 0, &o);
                if (e) return e;
                child = le64(o.v);
                e = ap_node(c, t, child, level - 1, 0, &q);
                if (e) return e;
                memcpy(s->copy2, q, c->block_size);
                e = load(c, t, s->copy2, r, &n);
                if (e) return e;
                for (i = 0, bytes = 0; i < n; i++) bytes += rec_bytes(t, &r[i]);
                if (!fits(c, t, n, bytes, 1, level == 1)) break;
                level--;
                pack(c, t, x, r, n, level);
                e = ap_node_free(c, t, child);
                if (e) return e;
                foot_add(c, p, 0, -1);
            }
            return HFSP_OK;
        }
        if (!first) return HFSP_OK;
        e = ap_node_rec(c, t, x, 0, &up[0]);
        if (e) return e;
        put64(ref[0], p->ref[d]);
        up[0].v = ref[0]; up[0].vlen = 8;
        return change(c, t, p, d - 1, p->idx[d - 1], 1, up, 1);
    }

    /* Partager en deux, ou en trois autour d'un enregistrement qui remplit presque un noeud. Un ajout en fin de noeud laisse le premier plein : arbres remplis dans l'ordre. */
    {
        struct ap_page *q = p->page[d];
        uint64_t id = p->ref[d];
        uint32_t cut[4] = { 0, 0, n, n }, best = ~0u, lb = 0, k, parts = 2, old = d ? 0 : 1;
        for (i = 1; i < n; i++) {
            uint32_t diff;
            lb += rec_bytes(t, &r[i - 1]);
            if (!fits(c, t, i, lb, 0, !level) || !fits(c, t, n - i, bytes - lb, 0, !level)) continue;
            diff = lb * 2 > bytes ? lb * 2 - bytes : bytes - lb * 2;
            if (at + m == n && m == 1 && i == n - 1) diff = 0;
            if (diff < best) { best = diff; cut[1] = i; }
        }
        if (!cut[1]) {
            parts = 3;
            for (i = 0, k = 1, lb = 0; i < n; i++) {
                uint32_t len = rec_bytes(t, &r[i]);
                if (!fits(c, t, i + 1 - cut[k - 1], lb + len, 0, !level)) {
                    if (k == 3 || !lb) return HFSP_E_UNSUPPORTED;
                    cut[k++] = i;
                    lb = 0;
                }
                lb += len;
            }
            if (k != 3) return HFSP_E_CORRUPT;
        }
        /* Les pages neuves ne touchent pas a s : l'omap a son propre espace de travail. */
        for (i = 0; i < parts; i++) {
            if (i || old) { e = node_new(c, t, x, &q, &id); if (e) return e; }
            pack(c, t, q->data, r + cut[i], cut[i + 1] - cut[i], level);
            e = ap_node_rec(c, t, q->data, 0, &up[i]);
            if (e) return e;
            put64(ref[i], id);
            up[i].v = ref[i]; up[i].vlen = 8;
        }
        foot_add(c, p, 0, (int32_t)(parts - 1 + old));
        if (!d) { pack(c, t, x, up, parts, level + 1); return level + 2 > APFS_DEPTH_MAX - 1 ? HFSP_E_UNSUPPORTED : HFSP_OK; }
        return change(c, t, p, d - 1, p->idx[d - 1], 1, up, parts);
    }
}

int ap_put(struct apfs_ct *c, const struct ap_tree *t, const uint8_t *k, uint32_t klen, const uint8_t *v, uint32_t vlen)
{
    struct path p;
    struct ap_key key;
    struct ap_rec r;
    uint8_t *f;
    uint32_t d;
    int e = ap_read_key(t, k, klen, &key);
    if (!e) e = find(c, t, &key, &p);
    if (!e) e = cow(c, t, &p);
    if (e) return e;
    d = p.depth - 1u;
    if (p.found) {
        e = ap_node_rec(c, t, p.page[d]->data, p.idx[d], &r);
        if (e) return e;
        if (r.vlen == vlen) { memcpy((uint8_t *)r.v, v, vlen); return HFSP_OK; }
    }
    f = p.page[0]->data + c->block_size - NODE_FOOT;
    if (le32(f + 16) < klen) put32(f + 16, klen);
    if (le32(f + 20) < vlen) put32(f + 20, vlen);
    if (!p.found) foot_add(c, &p, 1, 0);
    r.k = k; r.klen = klen; r.v = v; r.vlen = vlen;
    return change(c, t, &p, d, p.idx[d], p.found, &r, 1);
}

int ap_del(struct apfs_ct *c, const struct ap_tree *t, const uint8_t *k, uint32_t klen)
{
    struct path p;
    struct ap_key key;
    int e = ap_read_key(t, k, klen, &key);
    if (!e) e = find(c, t, &key, &p);
    if (!e && !p.found) e = HFSP_E_NOTFOUND;
    if (!e) e = cow(c, t, &p);
    if (e) return e;
    foot_add(c, &p, -1, 0);
    return change(c, t, &p, p.depth - 1u, p.idx[p.depth - 1], 1, NULL, 0);
}

int ap_root_new(struct apfs_ct *c, const struct ap_tree *t, uint32_t subtype, uint64_t *root)
{
    uint64_t block, got;
    struct ap_page *q;
    uint8_t *f;
    int e = ap_alloc(c, t->fs, 1, 0, 0, &block, &got);
    if (!e) e = ap_page_new(c, block, 0, &q);
    if (e) return e;
    *root = virt(t) ? c->w->next_oid++ : block;
    q->key = key_of(t);
    put64(q->data + 8, *root); put64(q->data + 16, c->xid);
    put32(q->data + 24, T_BTREE | (key_of(t) ? O_CRYPT : 0) | (virt(t) ? 0 : O_PHYSICAL)); put32(q->data + 28, subtype);
    put16(q->data + 32, N_ROOT);
    pack(c, t, q->data, NULL, 0, 0);
    f = q->data + c->block_size - NODE_FOOT;
    put32(f, fixed(t) ? 0x10 : virt(t) ? 0x40 : 0x50);      /* 0x10 : enfants par bloc ; 0x40 : non aligne */
    put32(f + 4, c->block_size);
    if (fixed(t)) { put32(f + 8, 16); put32(f + 12, 16); put32(f + 16, 16); put32(f + 20, 16); }
    put64(f + 32, 1);
    return virt(t) ? ap_omap_set(c, t->fs, *root, block) : HFSP_OK;
}

static int omap_del(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid)
{
    struct ap_tree t = ap_omap(c, f);
    uint64_t block, xid;
    uint8_t k[16];
    int e = ap_omap_find(c, f, oid, &block, &xid);
    if (e) return e;
    put64(k, oid); put64(k + 8, xid);
    if (f && f->snap) {         /* une version plus ancienne sert-elle a un instantane ? Alors : note comme supprime depuis */
        struct ap_key want = { oid, f->snap, NULL, 0 }, got;
        struct ap_rec r;
        uint8_t v[16];
        e = ap_last_le(c, &t, &want, &r, &got);
        if (e && e != HFSP_E_NOTFOUND) return e;
        if (!e && got.id == oid && !(le32(r.v) & 1)) {
            if (xid > f->snap && xid != c->xid) e = ap_del(c, &t, k, 16);
            put64(k + 8, c->xid);
            put32(v, 1); put32(v + 4, c->block_size); put64(v + 8, 0);
            return e ? e : ap_put(c, &t, k, 16, v, 16);
        }
    }
    return ap_del(c, &t, k, 16);
}

/* L'ancienne entree est remplacee sur place, sauf si un instantane s'en sert. */
int ap_omap_set(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid, uint64_t block)
{
    struct ap_tree t = ap_omap(c, f);
    struct ap_key key = { oid, 0, NULL, 0 };
    struct path p;
    struct ap_rec r;
    uint64_t old;
    uint8_t k[16], v[16];
    uint32_t d;
    int e = ap_omap_find(c, f, oid, &old, &key.num);
    if (e && e != HFSP_E_NOTFOUND) return e;
    put64(k, oid); put64(k + 8, c->xid);
    put32(v, f && f->key ? 4 : 0); put32(v + 4, c->block_size); put64(v + 8, block);     /* 4 : chiffre */
    if (e || (f && key.num <= f->snap)) return ap_put(c, &t, k, 16, v, 16);
    e = find(c, &t, &key, &p);
    if (!e && !p.found) e = HFSP_E_CORRUPT;
    if (!e) e = cow(c, &t, &p);
    d = p.depth - 1u;
    if (!e) e = ap_node_rec(c, &t, p.page[d]->data, p.idx[d], &r);
    if (e) return e;
    memcpy((uint8_t *)r.v, v, 16);
    for (;; d--) {              /* premiere cle d'un noeud : aussi dans son parent */
        memcpy((uint8_t *)r.k, k, 16);
        if (!d || p.idx[d]) return HFSP_OK;
        e = ap_node_rec(c, &t, p.page[d - 1]->data, p.idx[d - 1], &r);
        if (e) return e;
    }
}
