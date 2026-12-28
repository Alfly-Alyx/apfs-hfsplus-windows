// SPDX-License-Identifier: GPL-2.0-only
/*
 * Moteur APFS : montage et lecture.
 * Format : Apple File System Reference, et linux-apfs-rw d'Ernesto A. Fernandez
 * (GPL-2.0) pour les details non documentes.
 *
 * Toute valeur lue sur le disque est controlee avant usage. Chaque bloc de
 * metadonnees porte une somme de controle, verifiee a sa lecture.
 */
#include "apfs_int.h"
#include "apfs_unicode.h"

#define NAME_BYTES  1024u           /* avec le zero final */
#define MAX_RUNS    1000000u

/* ---- noms ------------------------------------------------------------- */

/* Rend la longueur lue, 0 si la suite n'est pas de l'UTF-8. */
uint32_t ap_utf8_get(const uint8_t *p, uint32_t len, uint32_t *c)
{
    static const uint32_t least[] = { 0, 0, 0x80, 0x800, 0x10000 };
    uint32_t n, i, v;
    if (!len) return 0;
    if (p[0] < 0x80) { *c = p[0]; return 1; }
    if ((p[0] & 0xe0) == 0xc0) { n = 2; v = p[0] & 0x1f; }
    else if ((p[0] & 0xf0) == 0xe0) { n = 3; v = p[0] & 0x0f; }
    else if ((p[0] & 0xf8) == 0xf0) { n = 4; v = p[0] & 0x07; }
    else return 0;
    if (n > len) return 0;
    for (i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80) return 0;
        v = v << 6 | (p[i] & 0x3f);
    }
    if (v < least[n] || v > 0x10ffff || (v >= 0xd800 && v < 0xe000)) return 0;
    *c = v;
    return n;
}

/* Nom disque vers nom Windows. HFSP_E_NOTFOUND s'il ne peut pas etre represente. */
int ap_to_utf16(const uint8_t *p, uint32_t len, uint32_t max, uint16_t *out, uint16_t *outlen)
{
    uint32_t n = 0, c, k, i;
    while (len) {
        k = ap_utf8_get(p, len, &c);
        if (!k || n + 1 + (c > 0xffff) > max) return HFSP_E_NOTFOUND;
        if (c > 0xffff) { out[n++] = (uint16_t)(0xd7c0 + (c >> 10)); out[n++] = (uint16_t)(0xdc00 | (c & 0x3ff)); }
        else out[n++] = (uint16_t)c;
        p += k; len -= k;
    }
    for (i = 0; i < n; i++) out[i] = hfsp_to_win(out[i], i + 1 == n);
    *outlen = (uint16_t)n;
    return n ? HFSP_OK : HFSP_E_NOTFOUND;
}

static int trie(const uint16_t *t, uint32_t c, uint32_t *pos)
{
    uint32_t node = 0;
    int h;
    if (c > 0xfffff) return 0;
    for (h = 16; h >= 0; h -= 4)
        if (!(node = t[(node << 4) + (c >> h & 15)])) return 0;
    *pos = node >> 3;
    return node & 7;
}

static uint8_t ccc(uint32_t c)
{
    uint32_t node = 0;
    int h;
    if (c > 0xfffff) return 0;
    for (h = 16; h >= 0; h -= 4)
        if (!(node = apfs_ccc_trie[(node << 4) + (c >> h & 15)])) return 0;
    return (uint8_t)node;
}

static int norm_put(uint32_t *out, uint32_t *n, uint32_t c, int fold)
{
    uint32_t pos = 0, len = fold ? (uint32_t)trie(apfs_cf_trie, c, &pos) : 0, i;
    if (*n + (len ? len : 1) > APFS_NORM_MAX) return HFSP_E_NOTFOUND;
    if (!len) out[(*n)++] = c;
    for (i = 0; i < len; i++) out[(*n)++] = apfs_cf[pos + i];
    return HFSP_OK;
}

/* Un caractere decompose ajoute a la forme normale. */
static int norm_char(uint32_t *out, uint32_t *n, uint32_t c, int fold)
{
    uint32_t pos = 0, len, i;
    int e = HFSP_OK;
    if (c >= 0xac00 && c < 0xac00 + 11172) {
        c -= 0xac00;
        e = norm_put(out, n, 0x1100 + c / 588, 0);
        if (!e) e = norm_put(out, n, 0x1161 + c % 588 / 28, 0);
        if (!e && c % 28) e = norm_put(out, n, 0x11a7 + c % 28, 0);
        return e;
    }
    len = (uint32_t)trie(apfs_nfd_trie, c, &pos);
    if (!len) return norm_put(out, n, c, fold);
    for (i = 0; i < len && !e; i++) e = norm_put(out, n, apfs_nfd[pos + i], fold);
    return e;
}

/* Ordre canonique des accents. */
static void norm_order(uint32_t *s, uint32_t n)
{
    uint32_t i, j;
    for (i = 1; i < n; i++) {
        uint32_t c = s[i];
        uint8_t k = ccc(c);
        if (!k) continue;
        for (j = i; j && ccc(s[j - 1]) > k; j--) s[j] = s[j - 1];
        s[j] = c;
    }
}

static int norm_utf8(const uint8_t *p, uint32_t len, int fold, uint32_t *out, uint32_t *n)
{
    *n = 0;
    while (len) {
        uint32_t c, k = ap_utf8_get(p, len, &c);
        int e = k ? norm_char(out, n, c, fold) : HFSP_E_NOTFOUND;
        if (e) return e;
        p += k; len -= k;
    }
    norm_order(out, *n);
    return HFSP_OK;
}

static int norm_win(const uint16_t *p, uint32_t len, int fold, uint32_t *out, uint32_t *n)
{
    uint32_t i;
    *n = 0;
    for (i = 0; i < len; i++) {
        uint32_t c = hfsp_from_win(p[i]);
        int e;
        if (c >= 0xd800 && c < 0xe000) {
            if (c >= 0xdc00 || i + 1 >= len || (p[i + 1] & 0xfc00) != 0xdc00) return HFSP_E_NOTFOUND;
            c = 0x10000 + ((c & 0x3ff) << 10) + (p[++i] & 0x3ff);
        }
        e = norm_char(out, n, c, fold);
        if (e) return e;
    }
    norm_order(out, *n);
    return HFSP_OK;
}

int apfs_same_name(struct apfs_ct *c, const uint16_t *a, uint32_t la, const uint16_t *b, uint32_t lb)
{
    uint32_t *x = c->norm, *y = c->norm + APFS_NORM_MAX, n, m;
    return !norm_win(a, la, 1, x, &n) && !norm_win(b, lb, 1, y, &m) && n == m && !memcmp(x, y, n * sizeof(*x));
}

static uint32_t name_hash(const uint32_t *s, uint32_t n)
{
    uint32_t h = ~0u, i;
    int b;
    for (i = 0; i < n; i++) {               /* CRC-32C des caracteres en UTF-32 */
        h ^= s[i];
        for (b = 0; b < 32; b++) h = h >> 1 ^ (h & 1 ? 0x82f63b78u : 0);
    }
    return h << 10;
}

/* ---- blocs ------------------------------------------------------------ */

uint64_t ap_checksum(const uint8_t *b, uint32_t size)
{
    uint64_t s1 = 0, s2 = 0, c1, c2;
    uint32_t i;
    for (i = 8; i < size; i += 4) {
        s1 += le32(b + i);
        s2 += s1;
        if (!(i & 0xffff)) { s1 %= 0xffffffffu; s2 %= 0xffffffffu; }    /* s2 < 2^64 entre deux */
    }
    s1 %= 0xffffffffu; s2 %= 0xffffffffu;
    c1 = 0xffffffffu - (s1 + s2) % 0xffffffffu;
    c2 = 0xffffffffu - (s1 + c1) % 0xffffffffu;
    return c2 << 32 | c1;
}
static int checksum_ok(const uint8_t *b, uint32_t size) { return le64(b) == ap_checksum(b, size); }

void ap_cache_drop(struct apfs_ct *c, uint64_t block)
{
    uint32_t i;
    for (i = 0; i < APFS_CACHE_NODES; i++) if (c->cache[i].block == block) c->cache[i].block = 0;
}

/* Rend un bloc de metadonnees verifie ; valable jusqu'au prochain appel. */
int ap_block(struct apfs_ct *c, uint64_t block, uint32_t type, const uint8_t **out) { return ap_block_key(c, NULL, block, type, out); }

int ap_block_key(struct apfs_ct *c, const struct xts_key *key, uint64_t block, uint32_t type, const uint8_t **out)
{
    struct apfs_slot *s = NULL;
    uint32_t i, t;
    int e;
    if (!block || block >= c->blocks) return HFSP_E_CORRUPT;
    if (c->w) {                 /* pas encore sur le disque */
        struct ap_page *p = ap_page_find(c->w, block);
        if (p) {
            t = le32(p->data + 24) & 0xffff;
            if (p->raw || p->dead || (t != type && !(type == T_BTREE && t == T_BTNODE))) return HFSP_E_CORRUPT;
            *out = p->data;
            return HFSP_OK;
        }
    }
    c->stamp++;
    for (i = 0; i < APFS_CACHE_NODES; i++) {
        struct apfs_slot *k = &c->cache[i];
        if (k->block == block) { s = k; goto found; }
        if (!s || (s->block && (!k->block || k->stamp < s->stamp))) s = k;
    }
    s->block = 0;
    if (!s->data && !(s->data = c->ops->alloc(c->ctx, c->block_size))) return HFSP_E_NOMEM;
    e = c->ops->read(c->ctx, block * c->block_size, s->data, c->block_size);
    if (e) return e;
    /* Chiffrement en cours : un noeud encore en clair se reconnait a sa somme de controle. */
    if (key && !(c->mixed && checksum_ok(s->data, c->block_size))) xts_decrypt(key, block * (c->block_size / XTS_SECTOR), s->data, c->block_size);
    if (!checksum_ok(s->data, c->block_size)) return HFSP_E_CORRUPT;
    s->block = block;
found:
    s->stamp = c->stamp;
    t = le32(s->data + 24) & 0xffff;
    if (t != type && !(type == T_BTREE && t == T_BTNODE)) return HFSP_E_CORRUPT;
    if (le64(s->data + 16) > c->xid) return HFSP_E_CORRUPT;     /* ecrit apres ce point de controle */
    *out = s->data;
    return HFSP_OK;
}

/* ---- arbres B --------------------------------------------------------- */

int ap_node(struct apfs_ct *c, const struct ap_tree *t, uint64_t ref, uint32_t level, int root,
                    const uint8_t **out)
{
    const uint8_t *n;
    uint64_t block = ref;
    uint32_t flags, cnt, toc, tl;
    int e;
    if (t->kind == AP_CAT && (e = ap_omap_find(c, t->fs, ref, &block, NULL)) != 0) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    e = ap_block_key(c, t->kind == AP_CAT ? t->fs->key : NULL, block, T_BTREE, &n);
    if (e) return e;
    flags = le16(n + 32); cnt = le32(n + 36);
    toc = le16(n + 40); tl = le16(n + 42);
    if (le64(n + 8) != ref || !(flags & 1) != !root || !(flags & N_FIXED) != (t->kind != AP_OMAP) ||
        (level != ~0u && le16(n + 34) != level) || !(flags & 2) != !!le16(n + 34) || le16(n + 34) >= APFS_DEPTH_MAX ||
        NODE_HEAD + toc + tl > c->block_size - (root ? 40u : 0u) || cnt > tl / (t->kind == AP_OMAP ? 4u : 8u) || (!cnt && !root))
        return HFSP_E_CORRUPT;
    *out = n;
    return HFSP_OK;
}

int ap_node_rec(const struct apfs_ct *c, const struct ap_tree *t, const uint8_t *n, uint32_t i, struct ap_rec *r)
{
    uint32_t toc = NODE_HEAD + le16(n + 40), keys = toc + le16(n + 42);
    uint32_t end = c->block_size - (le16(n + 32) & 1 ? 40u : 0u), leaf = le16(n + 32) & 2, ko, vo;
    if (t->kind != AP_OMAP) {
        const uint8_t *p = n + toc + 8 * i;
        ko = le16(p); r->klen = le16(p + 2); vo = le16(p + 4); r->vlen = le16(p + 6);
        if (r->klen < 8 || (!leaf && r->vlen < 8)) return HFSP_E_CORRUPT;
    } else {
        const uint8_t *p = n + toc + 4 * i;
        ko = le16(p); vo = le16(p + 2);
        r->klen = 16; r->vlen = leaf ? 16 : 8;
        if (vo == 0xffff) return HFSP_E_CORRUPT;
    }
    if (keys + ko + r->klen > end || vo > end - keys || r->vlen > vo) return HFSP_E_CORRUPT;
    r->k = n + keys + ko;
    r->v = n + end - vo;
    return HFSP_OK;
}

/* Un nom doit finir par un zero, et n'en contenir aucun autre. */
static int key_name(const uint8_t *k, uint32_t klen, uint32_t at, struct ap_key *o)
{
    uint32_t i;
    if (klen <= at) return HFSP_E_CORRUPT;
    for (i = at; k[i]; i++) if (i + 1 >= klen) return HFSP_E_CORRUPT;
    o->name = k + at;
    return HFSP_OK;
}

int ap_read_key(const struct ap_tree *t, const uint8_t *k, uint32_t klen, struct ap_key *o)
{
    o->num = 0; o->type = 0; o->name = NULL;
    o->id = le64(k);
    if (t->kind == AP_OMAP) { o->num = le64(k + 8); return HFSP_OK; }
    o->type = (uint32_t)(o->id >> 60); o->id &= ID_MASK;
    if (t->kind == AP_EXT) return o->type == K_SNAPNAME ? key_name(k, klen, 10, o) : HFSP_OK;
    switch (o->type) {
    case K_EXTENT: case K_SIBLING: case 13:
        if (klen < 16) return HFSP_E_CORRUPT;
        o->num = le64(k + 8);
        return HFSP_OK;
    case K_XATTR:
        return key_name(k, klen, 10, o);
    case K_DREC:
        if (!t->fs->hashed) return key_name(k, klen, 10, o);
        if (klen < 12) return HFSP_E_CORRUPT;
        o->num = le32(k + 8) & HASH_MASK;
        return key_name(k, klen, 12, o);
    }
    return HFSP_OK;
}

int ap_key_cmp(const struct ap_key *a, const struct ap_key *b)
{
    if (a->id != b->id) return a->id < b->id ? -1 : 1;
    if (a->type != b->type) return a->type < b->type ? -1 : 1;
    if (a->num != b->num) return a->num < b->num ? -1 : 1;
    if (!a->name || !b->name) return !b->name - !a->name;       /* sans nom : avant tous les noms */
    return strcmp((const char *)a->name, (const char *)b->name);
}

int ap_node_search(const struct apfs_ct *c, const struct ap_tree *t, const uint8_t *n, const struct ap_key *want,
                       int equal, uint32_t *out)
{
    uint32_t lo = 0, hi = le32(n + 36);
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        struct ap_rec r;
        struct ap_key k;
        int e = ap_node_rec(c, t, n, mid, &r);
        if (!e) e = ap_read_key(t, r.k, r.klen, &k);
        if (e) return e;
        if (ap_key_cmp(&k, want) < equal) lo = mid + 1; else hi = mid;
    }
    *out = lo;
    return HFSP_OK;
}

int ap_omap_find(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid, uint64_t *block, uint64_t *xid)
{
    struct ap_tree t = ap_omap(c, f);
    struct ap_key want = { oid, c->xid, NULL, 0 };
    uint64_t ref = *t.root;
    uint32_t level = ~0u, i;
    const struct apfs_where *m = f ? f->map : c->map;
    if (m) {
        uint32_t lo = 0, hi = f ? f->nmap : c->nmap;
        while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (m[mid].oid < oid) lo = mid + 1; else hi = mid; }
        if (lo == (f ? f->nmap : c->nmap) || m[lo].oid != oid) return HFSP_E_NOTFOUND;
        *block = m[lo].block;
        if (xid) *xid = m[lo].xid;
        return HFSP_OK;
    }
    for (;;) {
        const uint8_t *n;
        struct ap_rec r;
        int e = ap_node(c, &t, ref, level, level == ~0u, &n);
        if (e) return e;
        level = le16(n + 34);
        e = ap_node_search(c, &t, n, &want, 1, &i);
        if (e) return e;
        if (!i) return HFSP_E_NOTFOUND;
        e = ap_node_rec(c, &t, n, i - 1, &r);
        if (e) return e;
        if (!level) {
            uint32_t flags = le32(r.v);
            if (le64(r.k) != oid || (flags & 1)) return HFSP_E_NOTFOUND;    /* 1 : supprime */
            if (flags & 8) return HFSP_E_UNSUPPORTED;                       /* sans en-tete, volume scelle */
            if (!(flags & 4) != !(f && f->key) && !(f && f->mixed)) return HFSP_E_UNSUPPORTED;  /* 4 : chiffre */
            if (le32(r.v + 4) != c->block_size) return HFSP_E_CORRUPT;
            *block = le64(r.v + 8);
            if (xid) *xid = le64(r.k + 8);
            return HFSP_OK;
        }
        ref = le64(r.v);
        level--;
    }
}

/* Descend jusqu'a la feuille designee par p. up : niveau le plus bas ou l'on peut encore avancer. */
static int pos_leaf(struct apfs_ct *c, const struct ap_tree *t, const struct ap_pos *p, const uint8_t **leaf, int *up)
{
    uint64_t ref = *t->root;
    uint32_t d;
    if (up) *up = -1;
    for (d = 0; ; d++) {
        const uint8_t *n;
        struct ap_rec r;
        int e = ap_node(c, t, ref, p->depth - 1u - d, !d, &n);
        if (e) return e;
        if (p->idx[d] >= le32(n + 36)) return HFSP_E_CORRUPT;
        if (up && p->idx[d] + 1u < le32(n + 36)) *up = (int)d;
        if (d + 1u == p->depth) { *leaf = n; return HFSP_OK; }
        e = ap_node_rec(c, t, n, p->idx[d], &r);
        if (e) return e;
        ref = le64(r.v);
    }
}

int ap_next(struct apfs_ct *c, const struct ap_tree *t, struct ap_pos *p)
{
    const uint8_t *n;
    int up, e = pos_leaf(c, t, p, &n, &up);
    if (e) return e;
    if (up < 0) { p->state = POS_END; return HFSP_OK; }
    p->idx[up]++;
    for (up++; up < p->depth; up++) p->idx[up] = 0;
    return HFSP_OK;
}

/* Premier enregistrement >= want. */
int ap_seek(struct apfs_ct *c, const struct ap_tree *t, const struct ap_key *want, struct ap_pos *p)
{
    uint64_t ref = *t->root;
    uint32_t level = ~0u, d, i;
    memset(p, 0, sizeof(*p));
    for (d = 0; ; d++) {
        const uint8_t *n;
        struct ap_rec r;
        int e = ap_node(c, t, ref, level, !d, &n);
        if (e) return e;
        if (!d) p->depth = (uint8_t)(le16(n + 34) + 1);
        level = le16(n + 34);
        e = ap_node_search(c, t, n, want, 0, &i);
        if (e) return e;
        p->state = POS_AT;
        if (!level) {
            if (i < le32(n + 36)) { p->idx[d] = (uint16_t)i; return HFSP_OK; }
            if (!i) { p->state = POS_END; return HFSP_OK; }     /* arbre vide */
            p->idx[d] = (uint16_t)(i - 1);
            return ap_next(c, t, p);
        }
        if (i) i--;
        p->idx[d] = (uint16_t)i;
        e = ap_node_rec(c, t, n, i, &r);
        if (e) return e;
        ref = le64(r.v);
        level--;
    }
}

int ap_get(struct apfs_ct *c, const struct ap_tree *t, const struct ap_pos *p, struct ap_rec *r, struct ap_key *k)
{
    const uint8_t *n;
    int e;
    if (p->state == POS_END) return HFSP_E_END;
    e = pos_leaf(c, t, p, &n, NULL);
    if (!e) e = ap_node_rec(c, t, n, p->idx[p->depth - 1], r);
    if (!e) e = ap_read_key(t, r->k, r->klen, k);
    return e;
}

/* ---- fichiers --------------------------------------------------------- */

int apfs_get(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct apfs_info *o)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { id, 0, NULL, K_INODE }, k;
    struct ap_pos p;
    struct ap_rec r;
    uint64_t iflags;
    uint32_t bsd, n, used, off, i;
    uint16_t mode;
    int e;
    memset(o, 0, sizeof(*o));
    if (f->err) return f->err;
    e = ap_seek(c, &t, &want, &p);
    if (!e) e = ap_get(c, &t, &p, &r, &k);
    if (e) return e == HFSP_E_END ? HFSP_E_NOTFOUND : e;
    if (ap_key_cmp(&k, &want)) return HFSP_E_NOTFOUND;
    if (r.vlen < 92) return HFSP_E_CORRUPT;
    o->id = id;
    o->parent = le64(r.v);
    o->stream = le64(r.v + 8);
    o->create = (int64_t)le64(r.v + 16);
    o->modify = (int64_t)le64(r.v + 24);
    o->access = (int64_t)le64(r.v + 40);
    iflags = le64(r.v + 48);
    bsd = le32(r.v + 68);
    mode = le16(r.v + 80);
    o->locked = (bsd & 2) != 0;
    o->compressed = (bsd & 0x20) != 0;
    o->invisible = (bsd & 0x8000) != 0;
    o->links = 1;
    o->split = (iflags & (I_CLONED | I_SPARSE | I_EVER_CLONED)) != 0 || f->snap;
    switch (mode & 0xf000) {
    case 0x4000: o->kind = HFSP_DIR; break;
    case 0x8000: o->kind = HFSP_FILE; break;
    case 0xa000: o->kind = HFSP_SYMLINK; break;
    default:     o->kind = HFSP_SPECIAL; break;
    }
    if (o->kind != HFSP_DIR && le32(r.v + 56)) o->links = le32(r.v + 56);
    if (r.vlen >= 96) {                     /* champs supplementaires */
        n = le16(r.v + 92); used = le16(r.v + 94);
        off = 96 + 4 * n;
        if (off > r.vlen || used > r.vlen - off) return HFSP_E_CORRUPT;
        for (i = 0; i < n; i++) {
            const uint8_t *h = r.v + 96 + 4 * i, *d = r.v + off;
            uint32_t sz = le16(h + 2);
            if (sz > r.vlen - off) return HFSP_E_CORRUPT;
            if (h[0] == 8 && sz >= 16) { o->size = le64(d); o->alloc = le64(d + 8); }
            else if (h[0] == 7 && sz >= 10 && o->kind != HFSP_SYMLINK) {
                o->invisible |= (d[8] & 0x40) != 0;
                o->alias = o->kind == HFSP_FILE && (d[8] & 0x80) != 0;
            }
            sz = (sz + 7) & ~7u;
            off = sz > r.vlen - off ? r.vlen : off + sz;
        }
    }
    if (o->kind == HFSP_FILE && o->compressed && (iflags & 0x40000)) o->size = le64(r.v + 84);
    if (o->kind == HFSP_DIR) o->size = o->alloc = 0;
    if (o->size >> 56) return HFSP_E_CORRUPT;
    return HFSP_OK;
}

/* Attribut etendu. *stream autre que 0 : il est range a part, dans ces plages ; sinon *data le montre, jusqu'au prochain
 * appel qui lit un bloc. */
int apfs_xattr(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, const uint8_t **data, uint64_t *size,
               uint64_t *stream)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { id, 0, (const uint8_t *)name, K_XATTR }, k;
    struct ap_pos p;
    struct ap_rec r;
    int e = f->err ? f->err : ap_seek(c, &t, &want, &p);
    *stream = 0;
    if (!e) e = ap_get(c, &t, &p, &r, &k);
    if (e) return e == HFSP_E_END ? HFSP_E_NOTFOUND : e;
    if (ap_key_cmp(&k, &want)) return HFSP_E_NOTFOUND;
    if (r.vlen < 4 || le16(r.v + 2) > r.vlen - 4) return HFSP_E_CORRUPT;
    *data = r.v + 4; *size = le16(r.v + 2);
    if (le16(r.v) & 2) return HFSP_OK;
    if (!(le16(r.v) & 1) || *size < 16) return HFSP_E_CORRUPT;
    *stream = le64(r.v + 4); *size = le64(r.v + 12);
    return *stream && !(*size >> 56) ? HFSP_OK : HFSP_E_CORRUPT;
}

/* Texte d'un lien symbolique, en UTF-8, sans le zero final. */
int apfs_read_link(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint8_t *out, uint32_t max, uint32_t *len)
{
    const uint8_t *d;
    uint64_t n, stream;
    int e = apfs_xattr(c, f, id, "com.apple.fs.symlink", &d, &n, &stream);
    if (e) return e;
    if (stream) return HFSP_E_CORRUPT;
    while (n && !d[n - 1]) n--;
    if (n > max) return HFSP_E_UNSUPPORTED;
    memcpy(out, d, (size_t)n);
    *len = (uint32_t)n;
    return HFSP_OK;
}

int apfs_name(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t *parent, uint16_t *name, uint16_t *len)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { id, 0, NULL, K_INODE }, k;
    struct ap_pos p;
    struct ap_rec r;
    uint32_t n, off, i;
    int e = f->err ? f->err : ap_seek(c, &t, &want, &p);
    if (!e) e = ap_get(c, &t, &p, &r, &k);
    if (e) return e == HFSP_E_END ? HFSP_E_NOTFOUND : e;
    if (ap_key_cmp(&k, &want)) return HFSP_E_NOTFOUND;
    if (r.vlen < 96) return HFSP_E_CORRUPT;
    *parent = le64(r.v);
    n = le16(r.v + 92);
    off = 96 + 4 * n;
    for (i = 0; i < n && off <= r.vlen; i++) {
        const uint8_t *h = r.v + 96 + 4 * i;
        uint32_t sz = le16(h + 2);
        if (sz > r.vlen - off) return HFSP_E_CORRUPT;
        if (h[0] == X_NAME && sz > 1) return ap_to_utf16(r.v + off, sz - 1, HFSP_NAME_MAX, name, len);
        off += (sz + 7) & ~7u;
    }
    return HFSP_E_NOTFOUND;
}

static int read_drec(const struct apfs_fs *f, const struct ap_rec *r, const uint8_t **name, uint32_t *len, uint64_t *id,
                     uint8_t *kind)
{
    uint32_t h = f->hashed ? 12 : 10, n = f->hashed ? le32(r->k + 8) & 0x3ff : 0;
    if (r->klen <= h || r->vlen < 18) return HFSP_E_CORRUPT;
    if (!f->hashed) n = le16(r->k + 8);
    if (n != r->klen - h || n < 2 || r->k[r->klen - 1]) return HFSP_E_CORRUPT;
    *name = r->k + h; *len = n - 1;
    *id = le64(r->v);
    switch (le16(r->v + 16) & 15) {
    case 4:  *kind = HFSP_DIR; break;
    case 8:  *kind = HFSP_FILE; break;
    case 10: *kind = HFSP_SYMLINK; break;
    default: *kind = HFSP_SPECIAL; break;
    }
    return HFSP_OK;
}

int apfs_readdir(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, struct apfs_dirpos *pos,
                 uint16_t *name, uint16_t *len, struct apfs_info *out)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { dir, 0, NULL, K_DREC }, k;
    struct ap_pos p;
    int e;
    if (f->err) return f->err;
    if (pos->name[0]) { want.num = pos->num; want.name = pos->name; }
    /* Repart du dernier nom rendu : le dossier peut avoir change depuis. */
    e = ap_seek(c, &t, &want, &p);
    for (;;) {
        const uint8_t *n;
        struct ap_rec r;
        uint64_t id;
        uint32_t nl;
        uint8_t kind;
        if (!e) e = ap_get(c, &t, &p, &r, &k);
        if (e) return e;
        if (k.id != dir || k.type != K_DREC) return HFSP_E_END;
        if (pos->name[0] && !ap_key_cmp(&k, &want)) { e = ap_next(c, &t, &p); continue; }
        e = read_drec(f, &r, &n, &nl, &id, &kind);
        if (e) return e;
        if (ap_to_utf16(n, nl, HFSP_NAME_MAX, name, len)) { e = ap_next(c, &t, &p); continue; }    /* impossible sous Windows */
        pos->num = (uint32_t)k.num;
        memcpy(pos->name, n, nl + 1);
        e = apfs_get(c, f, id, out);
        if (e == HFSP_E_NOTFOUND || e == HFSP_E_CORRUPT) {
            /* Entree sans objet : listee quand meme, l'erreur viendra a l'ouverture. */
            memset(out, 0, sizeof(*out));
            out->id = id; out->kind = kind; out->links = 1;
            e = HFSP_OK;
        }
        out->parent = dir;
        return e;
    }
}

uint32_t ap_utf8_put(uint8_t *o, uint32_t c)
{
    uint32_t k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4, n = 1;
    if (k == 1) { o[0] = (uint8_t)c; return 1; }
    o[0] = (uint8_t)((k == 2 ? 0xc0 : k == 3 ? 0xe0 : 0xf0) | c >> 6 * (k - 1));
    for (; n < k; n++) o[n] = (uint8_t)(0x80 | (c >> 6 * (k - 1 - n) & 0x3f));
    return k;
}

int ap_to_utf8(const uint16_t *name, uint32_t len, uint8_t *o, uint32_t max, uint32_t *outlen)
{
    uint32_t i, n = 0;
    for (i = 0; i < len; i++) {
        uint32_t c = hfsp_from_win(name[i]);
        if (!c || c == '/') return HFSP_E_INVAL;
        if (c >= 0xd800 && c < 0xe000) {
            if (c >= 0xdc00 || i + 1 >= len || (name[i + 1] & 0xfc00) != 0xdc00) return HFSP_E_INVAL;
            c = 0x10000 + ((c & 0x3ff) << 10) + (name[++i] & 0x3ff);
        }
        if (n + (c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4) + 1 > max) return HFSP_E_INVAL;
        n += ap_utf8_put(o + n, c);
    }
    o[n++] = 0;
    *outlen = n;
    return HFSP_OK;
}

int ap_utf8_hash(struct apfs_ct *c, const struct apfs_fs *f, const uint8_t *name, uint32_t len, uint32_t *hash)
{
    uint32_t n;
    if (norm_utf8(name, len, f->fold, c->norm, &n)) return HFSP_E_INVAL;
    *hash = name_hash(c->norm, n);
    return HFSP_OK;
}

int ap_name_key(struct apfs_ct *c, const struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
                uint8_t *key, uint32_t *klen, uint32_t *head)
{
    uint32_t n, an;
    int e;
    if (!len || len > HFSP_NAME_MAX) return HFSP_E_INVAL;
    *head = f->hashed ? 12 : 10;
    e = ap_to_utf8(name, len, key + *head, 256, &n);
    if (e) return e;
    put64(key, parent | (uint64_t)K_DREC << 60);
    if (f->hashed) {
        if (norm_win(name, len, f->fold, c->norm, &an)) return HFSP_E_INVAL;
        put32(key + 8, name_hash(c->norm, an) | n);
    } else put16(key + 8, n);
    *klen = *head + n;
    return HFSP_OK;
}

int ap_find_name(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len, struct ap_rec *r)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { parent, 0, NULL, K_DREC }, k;
    struct ap_pos p;
    uint32_t *a = c->norm, *b = c->norm + APFS_NORM_MAX, an, bn;
    int e;
    if (f->err) return f->err;
    if (!len || len > HFSP_NAME_MAX) return HFSP_E_NOTFOUND;
    e = norm_win(name, len, f->fold, a, &an);
    if (e) return e;
    if (f->hashed) want.num = name_hash(a, an);
    e = ap_seek(c, &t, &want, &p);
    for (; !e; e = ap_next(c, &t, &p)) {    /* deux noms peuvent avoir la meme empreinte */
        const uint8_t *n;
        uint64_t id;
        uint32_t nl;
        uint8_t kind;
        e = ap_get(c, &t, &p, r, &k);
        if (e) break;
        if (k.id != parent || k.type != K_DREC || k.num != want.num) return HFSP_E_NOTFOUND;
        e = read_drec(f, r, &n, &nl, &id, &kind);
        if (e) return e;
        if (!norm_utf8(n, nl, f->fold, b, &bn) && an == bn && !memcmp(a, b, an * sizeof(*a))) return HFSP_OK;
    }
    return e == HFSP_E_END ? HFSP_E_NOTFOUND : e;
}

int apfs_lookup(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
                struct apfs_info *out, uint16_t *real, uint16_t *real_len)
{
    struct ap_rec r;
    int e = ap_find_name(c, f, parent, name, len, &r);
    if (e) return e;
    if (real && ap_to_utf16(r.k + (f->hashed ? 12 : 10), r.klen - (f->hashed ? 13 : 11), HFSP_NAME_MAX, real, real_len))
        return HFSP_E_NOTFOUND;
    e = apfs_get(c, f, le64(r.v), out);
    out->parent = parent;
    return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
}

/* ---- plages ----------------------------------------------------------- */

static int map_add(struct apfs_ct *c, struct apfs_map *m, uint64_t off, uint64_t disk, uint64_t len, uint64_t tweak)
{
    struct apfs_run *r = m->nruns ? &m->runs[m->nruns - 1] : NULL;
    if (r && (disk == APFS_HOLE ? r->disk == APFS_HOLE : r->disk != APFS_HOLE && r->disk + r->len == disk &&
                                                         (tweak == CLEAR ? r->tweak == CLEAR : r->tweak != CLEAR && r->tweak + r->len / c->block_size == tweak))) {
        r->len += len;
        return HFSP_OK;
    }
    if (m->nruns == m->cap) {
        uint32_t cap = m->cap ? m->cap * 2 : 4;
        if (cap > MAX_RUNS) return HFSP_E_UNSUPPORTED;
        r = c->ops->alloc(c->ctx, cap * sizeof(*r));
        if (!r) return HFSP_E_NOMEM;
        if (m->runs) { memcpy(r, m->runs, m->nruns * sizeof(*r)); c->ops->free(c->ctx, m->runs); }
        m->runs = r; m->cap = cap;
    }
    r = &m->runs[m->nruns++];
    r->off = off; r->disk = disk; r->len = len; r->tweak = tweak;
    return HFSP_OK;
}

void apfs_map_free(struct apfs_ct *c, struct apfs_map *m)
{
    if (m->runs) c->ops->free(c->ctx, m->runs);
    memset(m, 0, sizeof(*m));
}

int apfs_map_file(struct apfs_ct *c, struct apfs_fs *f, const struct apfs_info *i, struct apfs_map *m)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { i->stream, 0, NULL, K_EXTENT }, k;
    struct ap_pos p;
    uint64_t at = 0, end = i->alloc > i->size ? i->alloc : i->size;     /* blocs reserves compris */
    int e;
    memset(m, 0, sizeof(*m));
    m->block_size = c->block_size; m->key = f->key;
    if (f->err) return f->err;
    e = ap_seek(c, &t, &want, &p);
    for (; !e && at < end; e = ap_next(c, &t, &p)) {
        struct ap_rec r;
        uint64_t len, block;
        e = ap_get(c, &t, &p, &r, &k);
        if (e) break;
        if (k.id != i->stream || k.type != K_EXTENT || k.num >= end) break;
        if (r.vlen < 24) { e = HFSP_E_CORRUPT; break; }
        len = le64(r.v) & 0x00ffffffffffffffull;
        block = le64(r.v + 8);
        if (!len || len % c->block_size || k.num % c->block_size || k.num < at || k.num >> 56 ||
            (block && (block >= c->blocks || len / c->block_size > c->blocks - block))) { e = HFSP_E_CORRUPT; break; }
        if (k.num > at) e = map_add(c, m, at, APFS_HOLE, k.num - at, 0);
        if (!e) e = map_add(c, m, k.num, block ? block * c->block_size : APFS_HOLE, len, !f->key || !block ? block : f->mixed && !(le64(r.v) & EXT_TWEAK) ? CLEAR : le64(r.v + 16));
        at = k.num + len;
        if (e) break;
    }
    if (e == HFSP_E_END) e = HFSP_OK;
    if (!e && at < end) e = map_add(c, m, at, APFS_HOLE, end - at, 0);
    if (e) apfs_map_free(c, m);
    return e;
}

int apfs_map_offset(const struct apfs_map *m, uint64_t off, uint64_t *disk, uint64_t *run, uint64_t *tweak)
{
    uint32_t lo = 0, hi = m->nruns;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const struct apfs_run *r = &m->runs[mid];
        if (off < r->off) hi = mid;
        else if (off - r->off >= r->len) lo = mid + 1;
        else {
            *disk = r->disk == APFS_HOLE ? APFS_HOLE : r->disk + (off - r->off);
            *run = r->len - (off - r->off);
            *tweak = r->tweak == CLEAR ? CLEAR : r->tweak + (off - r->off) / m->block_size;
            return HFSP_OK;
        }
    }
    return HFSP_E_CORRUPT;
}

/* ---- montage ---------------------------------------------------------- */

/* Racine de l'arbre d'un omap, a partir de son bloc. */
static int omap_open(struct apfs_ct *c, uint64_t block, uint64_t *root)
{
    const uint8_t *b;
    int e = ap_block(c, block, T_OMAP, &b);
    if (e) return e;
    if (le64(b + 8) != block) return HFSP_E_CORRUPT;
    *root = le64(b + 48);
    return HFSP_OK;
}

int ap_fs_open(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid)
{
    const uint8_t *b;
    uint64_t block, incompat, omap;
    struct apfs_info root;
    uint32_t n;
    int e = ap_omap_find(c, NULL, oid, &block, NULL);
    if (!e) e = ap_block(c, block, T_FS, &b);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    if (le32(b + 32) != 0x42535041 || le64(b + 8) != oid) return HFSP_E_CORRUPT;    /* "APSB" */
    incompat = le64(b + 56);
    omap = le64(b + 128);
    f->root = le64(b + 136);
    f->oid = oid; f->ro = f->err = 0;
    f->s.sblock = block; f->s.omap_obj = omap;
    f->s.ext = le64(b + 144); f->snaps = le64(b + 152); f->nsnap = le64(b + 216);
    f->s.used = le64(b + 88); f->s.next_id = le64(b + 176);
    f->s.files = le64(b + 184); f->s.dirs = le64(b + 192); f->s.links = le64(b + 200); f->s.others = le64(b + 208);
    f->s.alloced = le64(b + 224); f->s.freed = le64(b + 232);
    f->xid = le64(b + 16);
    memcpy(f->uuid, b + 240, 16);
    f->fold = (incompat & 1) != 0;
    f->hashed = (incompat & 9) != 0;
    /* Fonctions sans effet sur la lecture mais inconnues, chiffrement en cours, table des plages a part. */
    f->strange = le64(b + 48) || le64(b + 976) || le64(b + 1024);
    for (n = 0; n < 256 && b[704 + n]; n++) {}
    if (ap_to_utf16(b + 704, n, APFS_LABEL_MAX, f->label, &f->label_len)) f->label_len = 0;
    /* Scelle, chiffrement ou restauration en cours : contenu non lisible par ce moteur.
     * Connus et sans effet sur la lecture : casse, normalisation, instantanes sans donnees,
     * drapeau de preallocation, chiffrement commence puis fini apres coup (4). */
    f->mixed = (incompat & FS_MIXED) != 0;
    if (f->mixed) { incompat &= ~FS_MIXED; c->mixed = 1; }
    if ((incompat & ~0x8full) || le64(b + 160) || le64(b + 968)) return HFSP_E_UNSUPPORTED;
    if (le32(b + 116) & 0xc0000000u) return HFSP_E_UNSUPPORTED;     /* arbre non virtuel */
    if (!(le64(b + 264) & 1)) {
        /* Une seule cle pour tout le volume, donnee par un mot de passe. Sinon, une cle par fichier, gardee par une puce du Mac. */
        if (!(le64(b + 264) & 8)) return HFSP_E_UNSUPPORTED;
        if (!f->key) return HFSP_E_LOCKED;
    }
    e = omap_open(c, omap, &f->s.omap);
    if (c->rescue) return e == HFSP_E_CORRUPT ? c->rescue(c, f, omap) : e;
    if (!e) e = apfs_get(c, f, APFS_ROOT_ID, &root);
    if (!e && root.kind != HFSP_DIR) e = HFSP_E_CORRUPT;
    return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
}

/* Espace libre : dans le gestionnaire d'espace, designe par la carte du point de controle. */
static void read_free(struct apfs_ct *c, const uint8_t *sb)
{
    uint32_t cnt = le32(sb + 104) & 0x7fffffff, idx = le32(sb + 136), len = le32(sb + 140), i, j;
    uint64_t base = le64(sb + 112), oid = le64(sb + 152), at;
    const uint8_t *b;
    for (i = 0; i < len && i < cnt; i++) {
        if (ap_block(c, base + ((uint64_t)idx + i) % cnt, T_CPMAP, &b)) continue;
        for (j = 0; j < le32(b + 36) && j < (c->block_size - 40) / 40; j++) {
            const uint8_t *m = b + 40 + 40 * j;
            uint8_t h[96];
            if (le64(m + 24) != oid || (le32(m) & 0xffff) != T_SPACEMAN) continue;
            at = le64(m + 32);
            if (!at || at >= c->blocks || c->ops->read(c->ctx, at * c->block_size, h, sizeof(h))) return;
            if ((le32(h + 24) & 0xffff) == T_SPACEMAN && le64(h + 8) == oid && le64(h + 72) <= c->blocks)
                c->free_blocks = le64(h + 72);
            return;
        }
    }
}

int ap_is_nxsb(const uint8_t *b, uint32_t size)
{
    return le32(b + 32) == 0x4253584e && le32(b + 36) == size && (le32(b + 24) & 0xffff) == T_NXSB && checksum_ok(b, size);
}

static int open_checkpoint(struct apfs_ct *c, const uint8_t *sb)
{
    uint64_t inc = le64(sb + 64);
    uint32_t i, max = le32(sb + 180);
    int e, lost;
    c->xid = le64(sb + 16);
    if (inc & ~2ull) return HFSP_E_UNSUPPORTED;     /* Fusion, ou version inconnue */
    /* Fonctions facultatives, taille du conteneur en cours de changement. */
    c->strange = le64(sb + 48) || le64(sb + 56) || le64(sb + 1240) || le64(sb + 1256);
    if (max > 100) return HFSP_E_CORRUPT;
    memcpy(c->uuid, sb + 72, 16);
    e = omap_open(c, le64(sb + 160), &c->omap);
    if (e == HFSP_E_CORRUPT && c->rescue) e = c->rescue(c, NULL, 0);
    if (e) return e;
    c->nfs = 0;
    for (i = 0; i < max; i++) if (le64(sb + 184 + 8 * i)) c->nfs++;
    if (!c->nfs) return HFSP_E_UNSUPPORTED;         /* conteneur sans volume */
    c->fs = c->ops->alloc(c->ctx, c->nfs * sizeof(*c->fs));
    if (!c->fs) return HFSP_E_NOMEM;
again:
    memset(c->fs, 0, c->nfs * sizeof(*c->fs));
    c->nfs = 0; lost = 0;
    for (i = 0; i < max; i++) {
        struct apfs_fs *f = &c->fs[c->nfs];
        if (!le64(sb + 184 + 8 * i)) continue;
        f->err = ap_fs_open(c, f, le64(sb + 184 + 8 * i));
        if (f->err == HFSP_E_NOMEM || f->err == HFSP_E_IO) return f->err;
        lost |= f->err == HFSP_E_CORRUPT;
        c->nfs++;
    }
    /* Verification : l'en-tete d'un volume se retrouve sans la table ; un point de controle plus ancien ferait perdre des fichiers. */
    if (lost && c->rescue && !c->map) {
        for (i = 0; i < c->nfs; i++) if (c->fs[i].map) c->ops->free(c->ctx, c->fs[i].map);
        e = c->rescue(c, NULL, 0);
        if (e) return e;
        goto again;
    }
    for (i = 0; i < c->nfs; i++) if (c->fs[i].err != HFSP_E_CORRUPT) break;
    if (i == c->nfs) return HFSP_E_CORRUPT;
    read_free(c, sb);
    return HFSP_OK;
}

int apfs_mount(struct apfs_ct *c, const struct hfsp_ops *ops, void *ctx, uint64_t part_size)
{ return apfs_mount_below(c, ops, ctx, part_size, ~0ull, NULL); }

int apfs_mount_below(struct apfs_ct *c, const struct hfsp_ops *ops, void *ctx, uint64_t part_size, uint64_t below,
                     int (*rescue)(struct apfs_ct *, struct apfs_fs *, uint64_t))
{
    uint8_t h[512], *b, *sb;
    uint64_t base, limit = below, first = 0;
    uint32_t cnt, i, try;
    int e;

    memset(c, 0, sizeof(*c));
    c->ops = ops; c->ctx = ctx; c->rescue = rescue;
    if (part_size < 1048576) return HFSP_E_NOTHFS;
    e = ops->read(ctx, 0, h, sizeof(h));
    if (e) return e;
    if (le32(h + 32) != 0x4253584e) return HFSP_E_NOTHFS;           /* "NXSB" */
    c->block_size = le32(h + 36);
    if (c->block_size < 4096 || c->block_size > 65536 || (c->block_size & (c->block_size - 1))) return HFSP_E_CORRUPT;
    b = ops->alloc(ctx, 2 * (size_t)c->block_size);
    c->norm = ops->alloc(ctx, 2 * APFS_NORM_MAX * sizeof(*c->norm));
    if (!b || !c->norm) { e = HFSP_E_NOMEM; goto out; }
    sb = b + c->block_size;
    e = ops->read(ctx, 0, b, c->block_size);
    if (e) goto out;
    e = HFSP_E_CORRUPT;
    /* Bloc 0 abime : les en-tetes des points de controle decrivent la meme chose. */
    for (i = 1; rescue && !ap_is_nxsb(b, c->block_size) && i < 1024 && (i + 1) * (uint64_t)c->block_size <= part_size; i++)
        if (ops->read(ctx, i * (uint64_t)c->block_size, b, c->block_size)) break;
    if (!ap_is_nxsb(b, c->block_size)) goto out;
    /* Avant tout le reste : un Fusion compte aussi les blocs de l'autre disque. */
    if (le64(b + 64) & ~2ull) { e = HFSP_E_UNSUPPORTED; goto out; }
    c->blocks = le64(b + 40);
    if (c->blocks > part_size / c->block_size) goto out;
    cnt = le32(b + 104); base = le64(b + 112);
    if (cnt >> 31) { e = HFSP_E_UNSUPPORTED; goto out; }            /* zone en plusieurs morceaux */
    if (!cnt || cnt > 65536 || base >= c->blocks || cnt > c->blocks - base) goto out;

    /* Le point de controle valide le plus recent ; en cas d'echec, les precedents. */
    for (try = 0; try < 4; try++) {
        uint64_t best = 0;
        for (i = 0; i < cnt; i++) {
            uint64_t x;
            e = ops->read(ctx, (base + i) * c->block_size, h, sizeof(h));
            if (e) goto out;
            x = le64(h + 16);
            if (rescue && le32(h + 32) == 0x4253584e && x > c->top && x < 1ull << 60) c->top = x;
            if (le32(h + 32) != 0x4253584e || x <= best || x >= limit) continue;
            e = ops->read(ctx, (base + i) * c->block_size, b, c->block_size);
            if (e) goto out;
            if (!ap_is_nxsb(b, c->block_size) || le64(b + 40) != c->blocks || le32(b + 104) != cnt || le64(b + 112) != base)
                continue;
            best = x;
            memcpy(sb, b, c->block_size);
            c->sb_block = base + i;
        }
        e = HFSP_E_CORRUPT;
        if (!best) break;
        if (!first) first = best;
        limit = best;
        e = open_checkpoint(c, sb);
        c->older = best != first || below != ~0ull;
        if (e != HFSP_E_CORRUPT) break;
        for (i = 0; c->fs && i < c->nfs; i++) if (c->fs[i].map) ops->free(ctx, c->fs[i].map);
        if (c->fs) { ops->free(ctx, c->fs); c->fs = NULL; }
        if (c->map) { ops->free(ctx, c->map); c->map = NULL; }
        c->nfs = 0;
    }
out:
    if (!e) {                   /* gardee pour ecrire, ou reconnaitre le volume */
        c->sb = ops->alloc(ctx, c->block_size);
        if (c->sb) memcpy(c->sb, sb, c->block_size); else e = HFSP_E_NOMEM;
    }
    if (b) ops->free(ctx, b);
    if (e) apfs_unmount(c);
    return e;
}

int apfs_hands_off(const struct apfs_ct *c)
{
    uint32_t i;
    if (c->strange) return 1;
    for (i = 0; i < c->nfs; i++) if (c->fs[i].err != HFSP_E_UNSUPPORTED && c->fs[i].err != HFSP_E_LOCKED && !c->fs[i].strange) return 0;
    return 1;
}

int apfs_plausible(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, int ours, uint8_t *uuid)
{
    uint8_t h[128], *b;
    uint32_t bs, i;
    uint64_t n;
    int e = ops->read(ctx, 0, h, sizeof(h));
    if (e) return e;
    bs = le32(h + 36);
    if (part_size < 1048576 || le32(h + 32) != 0x4253584e || bs < 4096 || bs > 65536 || (bs & (bs - 1))) return HFSP_E_NOTHFS;
    b = ops->alloc(ctx, bs);
    if (!b) return HFSP_E_NOMEM;
    /* Bloc 0 abime : un point de controle du meme conteneur, comme pour la reparation. */
    for (i = 0; i < 1024 && (i + 1) * (uint64_t)bs <= part_size; i++) {
        e = ops->read(ctx, i * (uint64_t)bs, b, bs);
        if (e || (ap_is_nxsb(b, bs) && !memcmp(b + 72, h + 72, 16))) break;
    }
    if (!e) {
        n = le64(b + 40);
        if (i == 1024 || (i + 1) * (uint64_t)bs > part_size || (le64(b + 64) & ~2ull) || n > part_size / bs ||
            (!ours && part_size / bs - n > 1048576 / bs)) e = HFSP_E_NOTHFS;
        else memcpy(uuid, h + 72, 16);
    }
    ops->free(ctx, b);
    return e;
}

void apfs_unmount(struct apfs_ct *c)
{
    uint32_t i;
    ap_close(c);
    for (i = 0; i < APFS_CACHE_NODES; i++)
        if (c->cache[i].data) { c->ops->free(c->ctx, c->cache[i].data); c->cache[i].data = NULL; c->cache[i].block = 0; }
    for (i = 0; c->fs && i < c->nfs; i++) { ap_key_drop(c, &c->fs[i]); apfs_convert_drop(c, &c->fs[i]); if (c->fs[i].map) c->ops->free(c->ctx, c->fs[i].map); }
    if (c->map) { c->ops->free(c->ctx, c->map); c->map = NULL; }
    if (c->fs) { c->ops->free(c->ctx, c->fs); c->fs = NULL; }
    if (c->sb) { c->ops->free(c->ctx, c->sb); c->sb = NULL; }
    if (c->norm) { c->ops->free(c->ctx, c->norm); c->norm = NULL; }
    c->nfs = 0;
}
