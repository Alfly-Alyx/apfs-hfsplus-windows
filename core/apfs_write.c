// SPDX-License-Identifier: GPL-2.0-only
/*
 * Fichiers et dossiers APFS : creation, suppression, noms, taille, blocs.
 *
 * Chaque fonction do_* est une partie d'operation : apfs_tx.c annule tout si
 * elle echoue. Un fichier tres morcele est raccourci en plusieurs operations.
 */
#include "apfs_int.h"

#define RUNS_PER_OP 16
#define ZERO_BLOCKS 1024u        /* mis a zero par plage, pendant le chiffrement d'un volume existant */
#define OWN_BLOCKS  256u
#define COPY_BLOCKS 16u
#ifndef GATHER_BLOCKS
#define GATHER_BLOCKS 2048u        /* par morceau */
#endif
#define GATHER_COPY   256u

static uint32_t key8(uint8_t *k, uint64_t id, uint32_t type) { put64(k, id | (uint64_t)type << 60); return 8; }
static uint32_t key16(uint8_t *k, uint64_t id, uint32_t type, uint64_t num) { key8(k, id, type); put64(k + 8, num); return 16; }

/* Dernier enregistrement <= want. */
int ap_last_le(struct apfs_ct *c, const struct ap_tree *t, const struct ap_key *want, struct ap_rec *r, struct ap_key *k)
{
    uint64_t ref = *t->root;
    uint32_t level = ~0u, i;
    for (;;) {
        const uint8_t *n;
        int e = ap_node(c, t, ref, level, level == ~0u, &n);
        if (e) return e;
        level = le16(n + 34);
        e = ap_node_search(c, t, n, want, 1, &i);
        if (!e && !i) e = HFSP_E_NOTFOUND;
        if (!e) e = ap_node_rec(c, t, n, i - 1, r);
        if (e) return e;
        if (!level) return ap_read_key(t, r->k, r->klen, k);
        ref = le64(r->v);
        level--;
    }
}

/* Premier enregistrement >= want ayant le meme id et le meme type. */
static int first_ge(struct apfs_ct *c, struct apfs_fs *f, const struct ap_key *want, struct ap_rec *r, struct ap_key *k)
{
    struct ap_tree t = ap_cat(f);
    struct ap_pos p;
    int e = ap_seek(c, &t, want, &p);
    if (!e) e = ap_get(c, &t, &p, r, k);
    if (!e && (k->id != want->id || k->type != want->type)) e = HFSP_E_END;
    return e == HFSP_E_END ? HFSP_E_NOTFOUND : e;
}

/* ---- inodes : une copie de travail a la fois, dans w->ino ------------------ */


static int ino_load(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct ap_ino *n)
{
    struct ap_key want = { id, 0, NULL, K_INODE }, k;
    struct ap_rec r;
    int e = first_ge(c, f, &want, &r, &k);
    if (e) return e;
    if (r.vlen < IN_FIELDS) return HFSP_E_CORRUPT;
    if (r.vlen > AP_INO_MAX / 2) return HFSP_E_UNSUPPORTED;
    n->id = id; n->len = r.vlen; n->v = c->w->ino;
    memcpy(n->v, r.v, r.vlen);
    return HFSP_OK;
}

static int ino_store(struct apfs_ct *c, struct apfs_fs *f, struct ap_ino *n)
{
    struct ap_tree t = ap_cat(f);
    uint8_t k[8];
    put32(n->v + IN_GEN, le32(n->v + IN_GEN) + 1);
    return ap_put(c, &t, k, key8(k, n->id, K_INODE), n->v, n->len);
}

uint32_t ap_field(const struct ap_ino *n, uint32_t type, uint32_t *size)
{
    uint32_t cnt, i, off;
    if (n->len < IN_FIELDS + 4) return 0;
    cnt = le16(n->v + IN_FIELDS);
    off = IN_FIELDS + 4 + 4 * cnt;
    for (i = 0; i < cnt && off <= n->len; i++) {
        const uint8_t *h = n->v + IN_FIELDS + 4 + 4 * i;
        uint32_t sz = le16(h + 2);
        if (sz > n->len - off) return 0;
        if (h[0] == type) { *size = sz; return off; }
        off += (sz + 7) & ~7u;
    }
    return 0;
}

int ap_field_set(uint8_t *o, struct ap_ino *n, uint32_t type, uint32_t flags, const void *data, uint32_t size)
{
    uint8_t *h = o + 4;
    uint32_t cnt = n->len < IN_FIELDS + 4 ? 0 : le16(n->v + IN_FIELDS), i, off = IN_FIELDS + 4 + 4 * cnt, m = 0, at, pass, seen = 0;
    if (off > n->len && cnt) return HFSP_E_CORRUPT;
    if (n->len + size + 24 > AP_INO_MAX / 2) return HFSP_E_UNSUPPORTED;
    memset(o, 0, AP_INO_MAX);
    for (pass = 0; pass < 2; pass++) {      /* les en-tetes, puis les donnees */
        off = IN_FIELDS + 4 + 4 * cnt;
        at = 4 + 4 * m;
        for (i = 0; i <= cnt; i++) {
            const uint8_t *x = n->v + IN_FIELDS + 4 + 4 * i, *d = n->v + off;
            uint32_t t = type, fl = flags, sz = size;
            if (i < cnt) {
                t = x[0]; fl = x[1]; sz = le16(x + 2);
                if (off > n->len || sz > n->len - off) return HFSP_E_CORRUPT;
                off += (sz + 7) & ~7u;
                if (t == type) {
                    if (!pass) seen = 1;
                    if (!data) continue;
                    d = data; fl = flags; sz = size;
                }
            } else { if (seen || !data) break; d = data; }
            if (!pass) { h[0] = (uint8_t)t; h[1] = (uint8_t)fl; put16(h + 2, sz); h += 4; m++; }
            else { memcpy(o + at, d, sz); at += (sz + 7) & ~7u; }
        }
    }
    if (!m) { n->len = IN_FIELDS; return HFSP_OK; }
    put16(o, m); put16(o + 2, at - 4 - 4 * m);
    memcpy(n->v + IN_FIELDS, o, at);
    n->len = IN_FIELDS + at;
    return HFSP_OK;
}

static int field_set(struct apfs_ct *c, struct ap_ino *n, uint32_t type, uint32_t flags, const void *data, uint32_t size)
{ return ap_field_set(c->w->val, n, type, flags, data, size); }

static void touch_time(struct apfs_ct *c, struct ap_ino *n, int data)
{
    if (data) put64(n->v + IN_MODIFY, (uint64_t)c->w->now);
    put64(n->v + IN_CHANGE, (uint64_t)c->w->now);
}

/* Statistiques d'un arbre de dossiers, si dir en a : dir_id de l'enregistrement, 0 sinon. */
static uint64_t stats_of(const struct ap_ino *n)
{
    uint32_t sz, at = le64(n->v + IN_FLAGS) & I_DIRSTATS ? ap_field(n, X_DIRSTATS, &sz) : 0;
    return at && sz == 8 ? le64(n->v + at) : 0;
}

static int stats_add(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, int64_t children, int64_t size)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { id, 0, NULL, K_DIRSTATS }, k;
    struct ap_rec r;
    uint8_t v[32], kb[8];
    int e;
    if (!id || (!children && !size)) return HFSP_OK;
    e = first_ge(c, f, &want, &r, &k);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    if (r.vlen != 32) return HFSP_E_CORRUPT;
    memcpy(v, r.v, 32);
    put64(v, le64(v) + (uint64_t)children);
    put64(v + 8, le64(v + 8) + (uint64_t)size);
    put64(v + 24, le64(v + 24) + 1);
    return ap_put(c, &t, kb, key8(kb, id, K_DIRSTATS), v, 32);
}

/* Un dossier gagne ou perd un element. size : octets du fichier concerne. */
static int dir_adjust(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, int32_t children, int64_t size)
{
    struct ap_ino n;
    uint64_t st;
    int e = ino_load(c, f, dir, &n);
    if (e) return e;
    if (children < 0 && !le32(n.v + IN_LINKS)) return HFSP_E_CORRUPT;
    put32(n.v + IN_LINKS, le32(n.v + IN_LINKS) + (uint32_t)children);
    touch_time(c, &n, 1);
    st = stats_of(&n);
    e = ino_store(c, f, &n);
    return e ? e : stats_add(c, f, st, children, size);
}

/* Le fichier change de taille : seul le dossier de son premier nom le compte. */
static int size_stats(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, int64_t delta)
{
    struct ap_ino n;
    int e;
    if (!delta) return HFSP_OK;
    e = ino_load(c, f, dir, &n);
    return e ? e : stats_add(c, f, stats_of(&n), 0, delta);
}

static uint64_t ino_size(const struct ap_ino *n)
{
    uint32_t sz, at = ap_field(n, X_DSTREAM, &sz);
    return at && sz >= 40 ? le64(n->v + at) : 0;
}

/* ---- blocs : plages physiques et leur nombre d'utilisateurs --------------- */

/* Plage notee dans l'arbre courant. owner vaut NOBODY pour une correction : refs s'ajoute alors, avec son
 * signe, au compte qu'un instantane a garde. Ces blocs-la ne sont jamais rendus ni modifies ici. */
#define NOBODY (~0ull)
struct phys { uint64_t start, len, owner; uint32_t refs; };

static int phys_put(struct apfs_ct *c, struct apfs_fs *f, uint64_t start, uint64_t len, uint64_t owner, uint32_t refs)
{
    struct ap_tree t = ap_ext(f);
    uint8_t k[8], v[20];
    put64(v, len | (owner == NOBODY ? 2ull : 1ull) << 60); put64(v + 8, owner); put32(v + 16, refs);
    return ap_put(c, &t, k, key8(k, start, K_PHYS), v, 20);
}

/* Plage physique qui contient ce bloc. HFSP_E_NOTFOUND : aucune ; x->len est alors l'ecart jusqu'a la suivante. */
static int phys_find(struct apfs_ct *c, struct apfs_fs *f, uint64_t block, struct phys *x)
{
    struct ap_tree t = ap_ext(f);
    struct ap_key want = { block, 0, NULL, K_PHYS }, k;
    struct ap_pos p;
    struct ap_rec r;
    int e = ap_last_le(c, &t, &want, &r, &k);
    if (!e) {
        uint64_t kind;
        if (r.vlen != 20) return HFSP_E_CORRUPT;
        kind = le64(r.v) >> 60;
        x->start = k.id; x->len = le64(r.v) & ID_MASK; x->owner = le64(r.v + 8); x->refs = le32(r.v + 16);
        if (kind != (x->owner == NOBODY ? 2u : 1u) || (kind == 2 && !f->snap)) return HFSP_E_UNSUPPORTED;
        if (block - k.id < x->len) return HFSP_OK;
    } else if (e != HFSP_E_NOTFOUND) return e;
    x->start = block; x->len = c->blocks - block; x->owner = NOBODY; x->refs = 0;
    e = ap_seek(c, &t, &want, &p);
    if (!e) e = ap_get(c, &t, &p, &r, &k);
    if (!e && k.id > block && k.id - block < x->len) x->len = k.id - block;
    return e && e != HFSP_E_END ? e : HFSP_E_NOTFOUND;
}

/* Ajoute une plage, en prolongeant celle qui la precede si elle est semblable. */
static int phys_add(struct apfs_ct *c, struct apfs_fs *f, uint64_t start, uint64_t len, uint64_t owner, uint32_t refs)
{
    struct phys x;
    int e = phys_find(c, f, start - 1, &x);
    if (!e && x.start + x.len == start && x.owner == owner && x.refs == refs) return phys_put(c, f, x.start, x.len + len, owner, refs);
    if (e && e != HFSP_E_NOTFOUND) return e;
    return phys_put(c, f, start, len, owner, refs);
}
static int phys_new(struct apfs_ct *c, struct apfs_fs *f, uint64_t start, uint64_t len, uint64_t owner)
{ return phys_add(c, f, start, len, owner, 1); }

/* Un utilisateur de plus ou de moins ; les blocs sans utilisateur sont rendus, sauf ceux d'un instantane. */
static int phys_refs(struct apfs_ct *c, struct apfs_fs *f, uint64_t start, uint64_t len, int delta)
{
    struct ap_tree t = ap_ext(f);
    while (len) {
        struct phys x;
        uint64_t n, end;
        uint32_t refs;
        uint8_t k[8];
        int e = phys_find(c, f, start, &x);
        end = x.start + x.len;
        n = end - start < len ? end - start : len;
        if (e == HFSP_E_NOTFOUND && f->snap) e = phys_add(c, f, start, n, NOBODY, (uint32_t)delta);
        else {
            if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
            if (!x.refs) return HFSP_E_CORRUPT;
            refs = x.refs + (uint32_t)delta;
            if (x.start < start) e = phys_put(c, f, x.start, start - x.start, x.owner, x.refs);
            else if (!refs) e = ap_del(c, &t, k, key8(k, start, K_PHYS));
            if (!e && refs) e = phys_put(c, f, start, n, x.owner, refs);
            if (!e && start + n < end) e = phys_put(c, f, start + n, end - start - n, x.owner, x.refs);
            if (!e && !refs && x.owner != NOBODY) e = ap_free(c, f, start, n);
        }
        if (e) return e;
        start += n; len -= n;
    }
    return HFSP_OK;
}

/* ---- plages d'un flux ----------------------------------------------------- */

/* octets, octets, bloc (0 : trou). volume chiffre : crypto vaut CLEAR, ou la position avec laquelle le premier bloc est chiffre ; les suivants se suivent. */
struct ext { uint64_t off, len, phys, crypto; };
static uint64_t crypto_at(const struct apfs_fs *f, const struct ext *x, uint64_t blocks) { return f->key && x->phys && x->crypto != CLEAR ? x->crypto + blocks : x->crypto; }

static int ext_read(struct apfs_ct *c, const struct apfs_fs *f, const struct ap_rec *r, const struct ap_key *k, struct ext *x)
{
    if (r->vlen < 24) return HFSP_E_CORRUPT;
    x->off = k->num; x->len = le64(r->v) & LEN_MASK; x->phys = le64(r->v + 8); x->crypto = le64(r->v + 16);
    if (f->mixed && x->phys && !(le64(r->v) & EXT_TWEAK)) x->crypto = CLEAR;
    if (!x->len || x->len % c->block_size || x->off % c->block_size || x->off >> 56 ||
        (x->phys && (x->phys >= c->blocks || x->len / c->block_size > c->blocks - x->phys))) return HFSP_E_CORRUPT;
    return HFSP_OK;
}

/* Derniere plage qui commence a off ou avant. */
static int ext_le(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t off, struct ext *x)
{
    struct ap_tree t = ap_cat(f);
    struct ap_key want = { stream, off, NULL, K_EXTENT }, k;
    struct ap_rec r;
    int e = ap_last_le(c, &t, &want, &r, &k);
    if (!e && (k.id != stream || k.type != K_EXTENT)) e = HFSP_E_NOTFOUND;
    return e ? e : ext_read(c, f, &r, &k, x);
}

static int ext_ge(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t off, struct ext *x)
{
    struct ap_key want = { stream, off, NULL, K_EXTENT }, k;
    struct ap_rec r;
    int e = first_ge(c, f, &want, &r, &k);
    return e ? e : ext_read(c, f, &r, &k, x);
}

/* size : taille du flux, dont depend le drapeau des plages reservees d'avance. */
static int ext_put(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t size, const struct ext *x)
{
    struct ap_tree t = ap_cat(f);
    uint8_t k[16], v[24];
    put64(v, x->len | (f->prealloc && x->off >= size ? EXT_AHEAD : 0) | (f->key && x->phys && x->crypto != CLEAR ? EXT_TWEAK : 0));
    put64(v + 8, x->phys); put64(v + 16, x->crypto == CLEAR ? 0 : x->crypto);
    return ap_put(c, &t, k, key16(k, stream, K_EXTENT, x->off), v, 24);
}

static int ext_del(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t off)
{
    struct ap_tree t = ap_cat(f);
    uint8_t k[16];
    return ap_del(c, &t, k, key16(k, stream, K_EXTENT, off));
}

/* Comme ext_put, en prolongeant la plage precedente si les blocs se suivent. */
static int ext_join(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t size, const struct ext *x)
{
    struct ext p;
    int e = x->off ? ext_le(c, f, stream, x->off - 1, &p) : HFSP_E_NOTFOUND;
    if (e && e != HFSP_E_NOTFOUND) return e;
    if (e || !p.phys || !x->phys || p.off + p.len != x->off || p.phys + p.len / c->block_size != x->phys ||
        crypto_at(f, &p, p.len / c->block_size) != x->crypto)
        return ext_put(c, f, stream, size, x);
    p.len += x->len;
    return ext_put(c, f, stream, size, &p);
}

/* Le debut de [phys, phys + n[ sert-il a une autre plage du meme flux ? *run : longueur de meme reponse. */
static int ext_twice(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t skip, uint64_t phys, uint64_t n, uint64_t *run, int *twice)
{
    uint64_t off = 0;
    struct ext x;
    int e;
    *run = n; *twice = 0;
    while (!(e = ext_ge(c, f, stream, off, &x))) {
        uint64_t l = x.len / c->block_size;
        off = x.off + 1;
        if (!x.phys || x.off == skip) continue;
        if (phys >= x.phys && phys < x.phys + l) { *twice = 1; if (x.phys + l - phys < *run) *run = x.phys + l - phys; }
        else if (x.phys > phys && x.phys - phys < *run) *run = x.phys - phys;
    }
    return e == HFSP_E_NOTFOUND ? HFSP_OK : e;
}

/* Le flux n'utilise plus ces blocs, par sa plage at. Les blocs ne comptent qu'une fois par flux. */
static int ext_release(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t at, uint64_t phys, uint64_t n, int cloned)
{
    while (phys && n) {
        uint64_t run = n;
        int twice = 0, e = cloned ? ext_twice(c, f, stream, at, phys, n, &run, &twice) : HFSP_OK;
        if (!e && !twice) e = phys_refs(c, f, phys, run, -1);
        if (e) return e;
        phys += run; n -= run;
    }
    return HFSP_OK;
}

/* Retire au plus max plages au-dela de keep octets, par la fin. */
static int ext_cut(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t size, uint64_t keep, uint32_t max, int cloned,
                   uint64_t *alloc, uint64_t *holes)
{
    uint32_t bs = c->block_size;
    while (max--) {
        struct ext x;
        uint64_t cut;
        int e = ext_le(c, f, stream, LEN_MASK, &x);
        if (e == HFSP_E_NOTFOUND) { *alloc = 0; return HFSP_OK; }
        if (e) return e;
        *alloc = x.off + x.len;
        if (*alloc <= keep) return HFSP_OK;
        cut = x.off >= keep ? 0 : keep - x.off;
        e = ext_release(c, f, stream, x.off, x.phys ? x.phys + cut / bs : 0, (x.len - cut) / bs, cloned);
        if (e) return e;
        if (!x.phys) *holes -= *holes < x.len - cut ? *holes : x.len - cut;
        if (!cut) e = ext_del(c, f, stream, x.off);
        else { x.len = cut; e = ext_put(c, f, stream, size, &x); }
        if (e) return e;
        *alloc = x.off + cut;
    }
    return HFSP_OK;
}

/* Les plages entre l'ancienne et la nouvelle taille changent de drapeau. */
static int ext_flags(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint64_t old, uint64_t size)
{
    uint64_t at = old < size ? old : size, end = old < size ? size : old;
    struct ext x;
    int e = HFSP_OK;
    if (!f->prealloc) return HFSP_OK;
    while (!e && at < end) {
        e = ext_ge(c, f, stream, at, &x);
        if (e == HFSP_E_NOTFOUND || (!e && x.off >= end)) return HFSP_OK;
        if (!e) e = ext_put(c, f, stream, size, &x);
        at = x.off + x.len;
    }
    return e;
}

static int refs_get(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint32_t *refs)
{
    struct ap_key want = { stream, 0, NULL, K_DSTREAM }, k;
    struct ap_rec r;
    int e = first_ge(c, f, &want, &r, &k);
    *refs = 0;
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_OK : e;
    if (r.vlen != 4) return HFSP_E_CORRUPT;
    *refs = le32(r.v);
    return HFSP_OK;
}

static int refs_set(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint32_t refs)
{
    struct ap_tree t = ap_cat(f);
    uint8_t k[8], v[4];
    put32(v, refs);
    return ap_put(c, &t, k, key8(k, stream, K_DSTREAM), v, 4);
}

/* Fichier en cours de modification. */
struct file { struct ap_ino n; uint64_t stream, size, alloc, holes, flags; };

static int file_store(struct apfs_ct *c, struct apfs_fs *f, struct file *x)
{
    uint8_t d[40], h[8];
    uint32_t sz, at = ap_field(&x->n, X_DSTREAM, &sz);
    int e;
    memset(d, 0, sizeof(d));
    if (at && sz == 40) memcpy(d, x->n.v + at, 40);
    else if (f->key) put64(d + 16, CRYPTO_SOFT);
    put64(d, x->size); put64(d + 8, x->alloc);
    e = field_set(c, &x->n, X_DSTREAM, 0x20, d, 40);
    put64(h, x->holes);
    if (!e) e = field_set(c, &x->n, X_SPARSE, 0x28, x->holes ? h : NULL, 8);
    x->flags = x->holes ? x->flags | I_SPARSE : x->flags & ~I_SPARSE;
    put64(x->n.v + IN_FLAGS, x->flags);
    put64(x->n.v + IN_STREAM, x->stream);
    touch_time(c, &x->n, 0);
    return e ? e : ino_store(c, f, &x->n);
}

static int file_read(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct file *x)
{
    uint32_t sz, at;
    int e = ino_load(c, f, id, &x->n);
    if (e) return e;
    x->stream = le64(x->n.v + IN_STREAM); x->flags = le64(x->n.v + IN_FLAGS);
    x->size = x->alloc = x->holes = 0;
    at = ap_field(&x->n, X_DSTREAM, &sz);
    if (at) {
        if (sz != 40) return HFSP_E_CORRUPT;
        x->size = le64(x->n.v + at); x->alloc = le64(x->n.v + at + 8);
        if (x->alloc >> 56 || x->alloc % c->block_size) return HFSP_E_CORRUPT;
    }
    at = ap_field(&x->n, X_SPARSE, &sz);
    if (at && sz == 8) x->holes = le64(x->n.v + at);
    return HFSP_OK;
}

/* Un flux partage entre fichiers clones doit d'abord etre dedouble ; ses blocs restent partages. */
static int file_open(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct file *x)
{
    struct ext p;
    uint64_t old, off = 0;
    uint32_t refs, sz, cnt = 0;
    int e = file_read(c, f, id, x);
    if (e) return e;
    if ((le16(x->n.v + IN_MODE) & 0xf000) != 0x8000) return HFSP_E_INVAL;
    if ((le32(x->n.v + IN_BSD) & 0x20 && !c->w->unpack) || (x->flags & I_PURGEABLE)) return HFSP_E_UNSUPPORTED;  /* compresse */
    if (!ap_field(&x->n, X_DSTREAM, &sz)) return refs_set(c, f, x->stream, 1);
    e = refs_get(c, f, x->stream, &refs);
    if (e || refs == 1) return e;
    if (!refs) return HFSP_E_CORRUPT;
    old = x->stream;
    x->stream = f->s.next_id++;
    while (!(e = ext_ge(c, f, old, off, &p))) {
        uint64_t phys = p.phys, n = p.len / c->block_size, run;
        int twice;
        if (++cnt > 4000) return HFSP_E_UNSUPPORTED;
        off = p.off + 1;
        while (phys && n) {
            e = ext_twice(c, f, x->stream, ~0ull, phys, n, &run, &twice);
            if (!e && !twice) e = phys_refs(c, f, phys, run, 1);
            if (e) return e;
            phys += run; n -= run;
        }
        e = ext_put(c, f, x->stream, x->size, &p);
        if (e) return e;
    }
    if (e != HFSP_E_NOTFOUND) return e;
    x->flags |= I_CLONED | I_EVER_CLONED;
    e = refs_set(c, f, old, refs - 1);
    if (!e) e = refs_set(c, f, x->stream, 1);
    return e ? e : file_store(c, f, x);
}

static int cloned(const struct file *x) { return (x->flags & (I_CLONED | I_EVER_CLONED)) != 0; }
static uint64_t up(const struct apfs_ct *c, uint64_t n) { return (n + c->block_size - 1) & ~((uint64_t)c->block_size - 1); }
static uint32_t batch(const struct apfs_ct *c)
{ uint32_t n = c->w->capfree / 16; return n < 4 ? 4 : n > 1000 ? 1000 : n; }

/* Les blocs s'ajoutent par petits groupes. *more : il en manque encore. */
static int do_reserve(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t want, int *more)
{
    struct file x;
    uint32_t i;
    int e = file_open(c, f, id, &x);
    if (e) return e;
    for (i = 0; i < RUNS_PER_OP && x.alloc < want; i++) {
        struct ext p, a = { x.alloc, 0, 0, 0 };
        uint64_t goal = 0, got;
        e = ext_le(c, f, x.stream, LEN_MASK, &p);
        if (e && e != HFSP_E_NOTFOUND) return e;
        if (!e && p.off + p.len != x.alloc) return HFSP_E_CORRUPT;
        if (!e && p.phys) goal = p.phys + p.len / c->block_size;
        got = (want - x.alloc) / c->block_size;
        if (f->mixed && got > ZERO_BLOCKS) got = ZERO_BLOCKS;
        e = ap_alloc(c, f, got, 1, goal, &a.phys, &got);
        if (e == HFSP_E_NOSPACE && i) break;
        if (!e && f->mixed) e = ap_zero(c, a.phys, got);    /* sinon, d'anciennes donnees en clair resteraient apres la fin du fichier */
        a.len = got * c->block_size;
        a.crypto = f->key ? a.phys : 0;
        if (!e) e = phys_new(c, f, a.phys, got, x.stream);
        if (!e) e = ext_join(c, f, x.stream, x.size, &a);
        if (e) return e;
        x.alloc += a.len;
    }
    *more = x.alloc < want;
    return file_store(c, f, &x);
}

static int do_place(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t start, uint64_t count)
{
    struct file x;
    struct phys p;
    struct ext a;
    uint64_t at;
    int e = file_open(c, f, id, &x), used;
    if (e) return e;
    used = ap_all_used(c, start, count);
    if (used <= 0) return used ? used : HFSP_E_INVAL;
    if (f->quota && (f->s.used >= f->quota || count > f->quota - f->s.used)) return HFSP_E_NOSPACE;
    for (at = start; at < start + count; at++) {        /* peu de blocs, et un volume presque vide */
        e = phys_find(c, f, at, &p);
        if (!e) return HFSP_E_EXIST;
        if (e != HFSP_E_NOTFOUND) return e;
    }
    a.off = x.alloc; a.len = count * c->block_size; a.phys = start; a.crypto = f->key ? start : 0;
    e = phys_new(c, f, start, count, x.stream);
    if (!e) e = ext_join(c, f, x.stream, x.size, &a);
    if (e) return e;
    x.alloc += a.len;
    f->s.used += count; f->s.alloced += count; f->dirty = 1;
    return file_store(c, f, &x);
}

/* release : rendre aussi les blocs au-dela. */
static int do_resize(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, int release, int *more)
{
    struct file x;
    uint64_t old, keep = up(c, size), parent;
    int e;
    *more = 0;
    e = file_open(c, f, id, &x);
    if (e) return e;
    if (size > x.alloc) return HFSP_E_INVAL;
    old = x.size;
    x.size = size;
    parent = le64(x.n.v + IN_PARENT);
    e = ext_flags(c, f, x.stream, old, size);
    if (!e && release && x.alloc > keep) {
        e = ext_cut(c, f, x.stream, size, keep, batch(c), cloned(&x), &x.alloc, &x.holes);
        *more = x.alloc > keep;
    }
    if (!e) e = file_store(c, f, &x);
    return e ? e : size_stats(c, f, parent, (int64_t)(size - old));
}

/* Remplace par des blocs neufs le debut de [*at, end[ s'il est partage ou absent. */
/* target : deplace tout le fichier vers les blocs qui commencent la, meme ceux qui lui sont propres. */
static int do_own(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t *at, uint64_t end, uint64_t target)
{
    uint32_t bs = c->block_size, copy = target ? GATHER_COPY : COPY_BLOCKS, left = target ? GATHER_BLOCKS : OWN_BLOCKS, parts = OWN_BLOCKS;
    struct file x;
    uint8_t *buf;
    int e = file_open(c, f, id, &x);
    if (e) return e;
    if (target && (cloned(&x) || x.holes)) return HFSP_E_UNSUPPORTED;
    if (end > x.alloc) end = x.alloc;
    buf = c->ops->alloc(c->ctx, copy * bs);
    if (!buf) return HFSP_E_NOMEM;
    while (*at < end && left && parts--) {
        struct ext p, a;
        uint64_t skip, n, got, i, goal = target ? target + *at / bs : 0;
        e = ext_le(c, f, x.stream, *at, &p);
        if (!e && *at - p.off >= p.len) e = HFSP_E_CORRUPT;
        if (e) break;
        skip = *at - p.off;
        n = ((p.off + p.len < end ? p.off + p.len : end) - *at) / bs;
        if (p.phys) {
            struct phys u;
            uint64_t run = n;
            int twice = 0;
            int own;
            e = phys_find(c, f, p.phys + skip / bs, &u);
            if (e == HFSP_E_NOTFOUND && f->snap) e = HFSP_OK;       /* bloc d'un instantane */
            own = u.owner != NOBODY && u.refs == 1;
            if (!e && cloned(&x)) e = ext_twice(c, f, x.stream, p.off, p.phys + skip / bs, n, &run, &twice);
            if (e) break;
            if (u.start + u.len - p.phys - skip / bs < run) run = u.start + u.len - p.phys - skip / bs;
            n = run;
            if (target ? p.phys + skip / bs == goal : own && !twice) { *at += n * bs; continue; }
            if (target && !own) { e = HFSP_E_UNSUPPORTED; break; }
        } else if (target) { e = HFSP_E_UNSUPPORTED; break; }
        if (n > left) n = left;
        e = ap_alloc(c, f, n, 1, goal, &a.phys, &got);
        if (!e && target && a.phys != goal) e = HFSP_E_NOSPACE;      /* la place vient d'etre prise */
        if (e) break;
        a.off = *at; a.len = got * bs; a.crypto = f->key ? a.phys : p.crypto;
        for (i = 0; i < got && !e; i += copy) {
            uint32_t k = got - i < copy ? (uint32_t)(got - i) : copy;
            if (p.phys) e = c->ops->read(c->ctx, (p.phys + skip / bs + i) * bs, buf, k * bs);
            else memset(buf, 0, k * bs);
            if (!e && f->key) {         /* chaque bloc est chiffre pour sa place */
                uint32_t per = bs / XTS_SECTOR;
                if (p.phys && p.crypto != CLEAR) xts_decrypt(f->key, (p.crypto + skip / bs + i) * per, buf, k * bs);
                xts_encrypt(f->key, (a.crypto + i) * per, buf, k * bs);
            }
            if (!e) e = c->ops->write(c->ctx, (a.phys + i) * bs, buf, k * bs);
        }
        /* La plage p devient : son debut, la plage neuve, sa fin. */
        if (!e) e = ext_release(c, f, x.stream, p.off, p.phys ? p.phys + skip / bs : 0, got, cloned(&x));
        if (!e && skip + a.len < p.len) {
            struct ext t = { a.off + a.len, p.len - skip - a.len, p.phys ? p.phys + skip / bs + got : 0,
                             crypto_at(f, &p, skip / bs + got) };
            e = ext_put(c, f, x.stream, x.size, &t);
        }
        if (!e && skip) { struct ext h = p; h.len = skip; e = ext_put(c, f, x.stream, x.size, &h); }
        else if (!e) e = ext_del(c, f, x.stream, p.off);
        if (!e) e = phys_new(c, f, a.phys, got, x.stream);
        if (!e) e = ext_join(c, f, x.stream, x.size, &a);
        if (e) break;
        if (!p.phys) x.holes -= x.holes < a.len ? x.holes : a.len;
        *at += a.len;
        left -= (uint32_t)got;
    }
    c->ops->free(c->ctx, buf);
    if (*at >= end) *at = ~0ull;
    return e ? e : file_store(c, f, &x);
}

/* ---- noms ------------------------------------------------------------------ */

/* Entree de dossier : cle dans w->key, valeur copiee ici. */
struct entry { uint32_t klen, vlen; uint64_t id, sibling; uint16_t type; uint8_t v[64]; };

static int entry_find(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, const uint16_t *name, uint32_t len, struct entry *o)
{
    struct ap_rec r;
    int e = ap_find_name(c, f, dir, name, len, &r);
    if (e) return e;
    if (r.vlen > sizeof(o->v) || r.klen > AP_INO_MAX) return HFSP_E_UNSUPPORTED;
    memcpy(c->w->key, r.k, r.klen); memcpy(o->v, r.v, r.vlen);
    o->klen = r.klen; o->vlen = r.vlen;
    o->id = le64(r.v); o->type = le16(r.v + 16) & 15; o->sibling = 0;
    if (r.vlen >= 34 && le16(r.v + 18) == 1 && r.v[22] == 1) o->sibling = le64(r.v + 26);
    else if (r.vlen > 18 && le16(r.v + 18)) return HFSP_E_UNSUPPORTED;
    return HFSP_OK;
}

/* Le premier nom d'un fichier a plusieurs noms est celui de plus petit numero : l'inode le repete. */
static int first_name(struct apfs_ct *c, struct apfs_fs *f, struct ap_ino *n)
{
    struct ap_key want = { n->id, 0, NULL, K_SIBLING }, k;
    struct ap_rec r;
    uint32_t len;
    int e = first_ge(c, f, &want, &r, &k);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_OK : e;
    if (r.vlen < 11 || (len = le16(r.v + 8)) != r.vlen - 10 || r.v[r.vlen - 1]) return HFSP_E_CORRUPT;
    put64(n->v + IN_PARENT, le64(r.v));
    memcpy(c->w->key + AP_INO_MAX / 2, r.v + 10, len < AP_INO_MAX / 2 ? len : 0);
    return field_set(c, n, X_NAME, 2, c->w->key + AP_INO_MAX / 2, len);
}

/* Efface un flux d'attribut etendu. */
static int xattr_stream(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, uint64_t stream, uint64_t size, uint64_t alloc);

/* Un flux trop morcele pour etre rendu en une operation est mis de cote : un attribut de la racine le tient, et il est rendu ensuite
 * par etapes (tidy). Apres une coupure, la premiere ecriture reprend. Les cinq derniers noms : flux dont un bloc peut servir deux fois. */
#define ASIDE 10
static const char *aside_name(char *b, uint32_t k)
{
    memcpy(b, "apfshfs.freeing.0", 18);
    b[16] = (char)('0' + k);
    return b;
}

static int stream_drop(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, int cl)
{
    uint64_t alloc = 0, holes = 0, off = 0, size, s;
    uint32_t n = 0, k;
    const uint8_t *d;
    struct ext x;
    char name[18];
    int e = HFSP_OK;
    while (n <= batch(c) && !(e = ext_ge(c, f, stream, off, &x))) { off = x.off + 1; n++; }
    if (e && e != HFSP_E_NOTFOUND) return e;
    if (e) return ext_cut(c, f, stream, 0, 0, n + 1, cl, &alloc, &holes);
    e = ext_le(c, f, stream, LEN_MASK, &x);
    for (k = cl ? ASIDE / 2 : 0; !e && k < (cl ? ASIDE : ASIDE / 2); k++) {
        e = apfs_xattr(c, f, APFS_ROOT_ID, aside_name(name, k), &d, &size, &s);
        if (e != HFSP_E_NOTFOUND) continue;
        f->tidy = 0;
        return xattr_stream(c, f, APFS_ROOT_ID, name, stream, x.off + x.len, x.off + x.len);
    }
    return e ? e : HFSP_E_NOSPACE;
}

/* Efface un objet qui n'a plus de nom. */
static int object_drop(struct apfs_ct *c, struct apfs_fs *f, uint64_t id)
{
    struct ap_tree t = ap_cat(f);
    struct file x;
    struct ap_rec r;
    struct ap_key k;
    uint64_t st;
    uint32_t sz, refs, type, mode;
    uint8_t kb[16];
    int e = file_read(c, f, id, &x);
    if (e) return e;
    mode = le16(x.n.v + IN_MODE) & 0xf000;
    st = x.flags & I_DS_ORIGIN ? stats_of(&x.n) : 0;
    if (mode == 0x8000 && ap_field(&x.n, X_DSTREAM, &sz)) {
        e = refs_get(c, f, x.stream, &refs);
        if (!e && refs > 1) e = refs_set(c, f, x.stream, refs - 1);
        else if (!e) {
            e = stream_drop(c, f, x.stream, cloned(&x));
            if (!e && refs) e = ap_del(c, &t, kb, key8(kb, x.stream, K_DSTREAM));
        }
        if (e) return e;
    }
    for (type = K_XATTR; type <= K_SIBLING; type++) {
        struct ap_key want = { id, 0, NULL, 0 };
        want.type = type;
        while (!(e = first_ge(c, f, &want, &r, &k))) {
            uint8_t *key = c->w->key;
            uint32_t klen = r.klen;
            if (klen > AP_INO_MAX) return HFSP_E_CORRUPT;
            memcpy(key, r.k, klen);
            if (type == K_XATTR) {
                if (r.vlen < 4) return HFSP_E_CORRUPT;
                if (le16(r.v) & 1) {
                    if (r.vlen < 12) return HFSP_E_CORRUPT;
                    e = stream_drop(c, f, le64(r.v + 4), 0);
                }
            } else {
                e = ap_del(c, &t, kb, key8(kb, k.num, K_SIBMAP));
                if (e == HFSP_E_NOTFOUND) e = HFSP_OK;
            }
            if (!e) e = ap_del(c, &t, key, klen);
            if (e) return e;
        }
        if (e != HFSP_E_NOTFOUND) return e;
    }
    if (st) {
        e = ap_del(c, &t, kb, key8(kb, st, K_DIRSTATS));
        if (e && e != HFSP_E_NOTFOUND) return e;
    }
    e = ap_del(c, &t, kb, key8(kb, id, K_INODE));
    if (mode == 0x8000) f->s.files--; else if (mode == 0x4000) f->s.dirs--;
    else if (mode == 0xa000) f->s.links--; else f->s.others--;
    return e;
}

#define XKEY_MAX 64u
static uint32_t xattr_key(uint8_t *key, uint64_t id, const char *name)
{
    uint32_t n = (uint32_t)strlen(name) + 1;
    if (10 + n > XKEY_MAX) return 0;
    key8(key, id, K_XATTR);
    put16(key + 8, n);
    memcpy(key + 10, name, n);
    return 10 + n;
}

/* L'enregistrement seul. */
static int xattr_del(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name)
{
    struct ap_tree t = ap_cat(f);
    uint8_t key[XKEY_MAX];
    uint32_t n = xattr_key(key, id, name);
    return n ? ap_del(c, &t, key, n) : HFSP_E_INVAL;
}

/* Ote un attribut et ce qu'il occupe. */
static int xattr_drop(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name)
{
    const uint8_t *d;
    uint64_t size, stream;
    int e = apfs_xattr(c, f, id, name, &d, &size, &stream);
    if (!e && stream) e = stream_drop(c, f, stream, 0);
    return e ? e : xattr_del(c, f, id, name);
}

/* Le contenu decompresse est dans les blocs du fichier : il devient un fichier ordinaire. */
static int do_unpacked(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, int rsrc)
{
    struct file x;
    uint64_t old;
    int e = file_open(c, f, id, &x);
    if (e) return e;
    if (size == ~0ull) size = x.size;           /* que la marque */
    if (size > x.alloc) return HFSP_E_INVAL;
    old = x.size;
    x.size = size;
    put32(x.n.v + IN_BSD, le32(x.n.v + IN_BSD) & ~0x20u);
    if (x.flags & I_PLAIN_SIZE) { x.flags &= ~I_PLAIN_SIZE; put64(x.n.v + IN_PLAIN, 0); }
    if (rsrc) x.flags = (x.flags & ~I_RSRC) | I_NO_RSRC;
    e = ext_flags(c, f, x.stream, old, size);
    if (!e) e = file_store(c, f, &x);
    if (!e) e = size_stats(c, f, le64(x.n.v + IN_PARENT), (int64_t)(size - old));
    if (!e) e = xattr_drop(c, f, id, "com.apple.decmpfs");
    if (e == HFSP_E_NOTFOUND) e = HFSP_OK;
    if (!e && rsrc) e = xattr_drop(c, f, id, "com.apple.ResourceFork");
    return e;
}

/* rec : quatre octets a remplir, puis la valeur. */
static int xattr_put(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, uint32_t flags, uint8_t *rec, uint32_t len)
{
    struct ap_tree t = ap_cat(f);
    uint8_t key[XKEY_MAX];
    uint32_t n = xattr_key(key, id, name);
    put16(rec, flags); put16(rec + 2, len);
    return n ? ap_put(c, &t, key, n, rec, 4 + len) : HFSP_E_INVAL;
}

/* Attribut dont la valeur est un flux : 1. */
static int xattr_stream(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, uint64_t stream, uint64_t size, uint64_t alloc)
{
    uint8_t v[52];
    memset(v, 0, sizeof(v));
    put64(v + 4, stream); put64(v + 12, size); put64(v + 20, alloc);
    put64(v + 28, f->key ? CRYPTO_SOFT : 0); put64(v + 36, size);
    return xattr_put(c, f, id, name, 1, v, 48);
}

/* Le contenu compresse se prepare dans un attribut a part. Une coupure le laisse la, sans effet, jusqu'a l'essai suivant. */
static const char part[] = "apfshfs.partial";

static int do_part(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t want, uint64_t *stream, int *more)
{
    const uint8_t *d;
    uint64_t size, alloc = 0;
    struct ext p;
    uint32_t i;
    int e = apfs_xattr(c, f, id, part, &d, &size, stream);
    if (e && e != HFSP_E_NOTFOUND) return e;
    if (e) *stream = f->s.next_id++;
    else if (!*stream) return HFSP_E_CORRUPT;
    for (i = 0; ; i++) {
        struct ext a = { 0, 0, 0, 0 };
        uint64_t goal = 0, got;
        e = ext_le(c, f, *stream, LEN_MASK, &p);
        if (e && e != HFSP_E_NOTFOUND) return e;
        if (!e) { alloc = p.off + p.len; goal = p.phys + p.len / c->block_size; }
        if (i == RUNS_PER_OP || alloc >= want) break;
        got = (want - alloc) / c->block_size;
        if (f->mixed && got > ZERO_BLOCKS) got = ZERO_BLOCKS;
        e = ap_alloc(c, f, got, 1, goal, &a.phys, &got);
        if (e == HFSP_E_NOSPACE && i) break;
        if (!e && f->mixed) e = ap_zero(c, a.phys, got);    /* voir do_reserve */
        a.off = alloc; a.len = got * c->block_size;
        a.crypto = f->key ? a.phys : 0;
        if (!e) e = phys_new(c, f, a.phys, got, *stream);
        if (!e) e = ext_join(c, f, *stream, LEN_MASK, &a);
        if (e) return e;
    }
    *more = alloc < want;
    return xattr_stream(c, f, id, part, *stream, alloc, alloc);
}

/* Rend, par la fin, une partie de ce qui depasse keep dans un attribut ; l'attribut aussi s'il n'en reste rien. */
static int do_shrink(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, uint64_t keep, int cl, int *more)
{
    const uint8_t *d;
    uint64_t size, stream, alloc = 0, holes = 0;
    int e = apfs_xattr(c, f, id, name, &d, &size, &stream);
    *more = 0;
    if (e == HFSP_E_NOTFOUND) return HFSP_OK;
    if (e) return e;
    if (!stream) return xattr_del(c, f, id, name);
    e = ext_cut(c, f, stream, LEN_MASK, keep, batch(c), cl, &alloc, &holes);
    if (e) return e;
    *more = alloc > keep;
    return alloc ? xattr_stream(c, f, id, name, stream, alloc, alloc) : xattr_del(c, f, id, name);
}

/* Finit de rendre ce que stream_drop a mis de cote. Un echec laisse le reste a l'ecriture suivante. */
static void tidy(struct apfs_ct *c, struct apfs_fs *f)
{
    char name[18];
    uint32_t k;
    int e = HFSP_OK;
    if (f->tidy) return;
    f->tidy = 1;
    for (k = 0; !e && k < ASIDE; k++) {
        int more = 1;
        aside_name(name, k);
        while (!e && more) AP_RUN(c, e, do_shrink(c, f, APFS_ROOT_ID, name, 0, k >= ASIDE / 2, &more));
    }
    if (e) f->tidy = 0;
}

/* L'inverse de do_unpacked. attr : quatre octets, puis l'en-tete et au besoin le contenu. packed : octets dans la branche de ressources. */
static int do_packed(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, uint8_t *attr, uint32_t len, uint64_t packed, int *renamed)
{
    struct ap_tree t = ap_cat(f);
    struct file x;
    struct ext p;
    const uint8_t *d;
    uint64_t stream = 0, part_size, old, alloc = 0, none = 0, keep = up(c, packed), parent;
    uint32_t refs;
    uint8_t k[8];
    int e = file_read(c, f, id, &x);
    if (e) return e;
    if (x.size != size || (le16(x.n.v + IN_MODE) & 0xf000) != 0x8000 || (le32(x.n.v + IN_BSD) & 0x20)) return HFSP_E_INVAL;
    old = x.stream; parent = le64(x.n.v + IN_PARENT);
    e = refs_get(c, f, old, &refs);
    if (!e && refs > 1) e = refs_set(c, f, old, refs - 1);      /* l'ancien sert encore a un clone */
    else if (!e) {
        e = stream_drop(c, f, old, cloned(&x));
        if (!e && refs) e = ap_del(c, &t, k, key8(k, old, K_DSTREAM));
        if (!e) e = ext_ge(c, f, old, 0, &p);
        if (e == HFSP_E_NOTFOUND) e = HFSP_OK;
        else if (!e) {                                          /* mis de cote : ce numero est encore pris */
            refs = 2;
            *renamed = !cloned(&x);
            x.flags |= I_EVER_CLONED;                           /* seule raison admise d'avoir un autre numero */
        }
    }
    if (!e) e = field_set(c, &x.n, X_DSTREAM, 0x20, NULL, 0);
    if (!e) e = field_set(c, &x.n, X_SPARSE, 0x28, NULL, 0);
    if (e) return e;
    x.flags = (x.flags & ~(I_SPARSE | (packed ? I_NO_RSRC : 0))) | I_PLAIN_SIZE | (packed ? I_RSRC : 0);
    put64(x.n.v + IN_FLAGS, x.flags); put64(x.n.v + IN_PLAIN, size);
    put32(x.n.v + IN_BSD, le32(x.n.v + IN_BSD) | 0x20);
    if (refs > 1) put64(x.n.v + IN_STREAM, f->s.next_id++);
    touch_time(c, &x.n, 0);
    e = ino_store(c, f, &x.n);
    if (!e) e = size_stats(c, f, parent, -(int64_t)size);
    if (!e && packed) {
        e = apfs_xattr(c, f, id, part, &d, &part_size, &stream);
        if (!e && (!stream || part_size < packed)) e = HFSP_E_INVAL;
        if (!e) e = ext_cut(c, f, stream, packed, keep, 1, 0, &alloc, &none);   /* deja coupe par apfs_packed */
        if (!e && alloc != keep) e = HFSP_E_INVAL;
        if (!e) e = xattr_del(c, f, id, part);
        if (!e) e = xattr_stream(c, f, id, "com.apple.ResourceFork", stream, packed, keep);
    }
    return e ? e : xattr_put(c, f, id, "com.apple.decmpfs", 2, attr, len);
}

/* Un fichier compresse dont l'ancien contenu a fini d'etre rendu reprend son numero. */
static int do_renumber(struct apfs_ct *c, struct apfs_fs *f, uint64_t id)
{
    struct file x;
    struct ext p;
    int e = file_read(c, f, id, &x);
    if (e || x.size || x.alloc) return e ? e : HFSP_E_INVAL;
    e = ext_ge(c, f, id, 0, &p);
    if (e != HFSP_E_NOTFOUND) return e ? e : HFSP_E_INVAL;
    put64(x.n.v + IN_STREAM, id);
    put64(x.n.v + IN_FLAGS, x.flags & ~I_EVER_CLONED);
    return ino_store(c, f, &x.n);
}

static int do_mark(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, int on)
{
    uint8_t v[5];
    v[4] = (uint8_t)('0' + on);
    if (on) return xattr_put(c, f, id, name, 2, v, 1);
    on = xattr_drop(c, f, id, name);
    return on == HFSP_E_NOTFOUND ? HFSP_OK : on;
}

static int do_remove(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, const uint16_t *name, uint32_t len)
{
    struct ap_tree t = ap_cat(f);
    struct entry d;
    struct ap_ino n;
    uint64_t size, was, now;
    uint32_t links;
    uint8_t kb[16];
    int e = entry_find(c, f, dir, name, len, &d);
    if (!e) e = ap_del(c, &t, c->w->key, d.klen);
    if (!e) e = ino_load(c, f, d.id, &n);
    if (e) return e;
    if (le64(n.v + IN_FLAGS) & I_PURGEABLE) return HFSP_E_UNSUPPORTED;
    links = le32(n.v + IN_LINKS);
    size = ino_size(&n);
    was = now = le64(n.v + IN_PARENT);
    if (d.type == 4) {
        if (links) return HFSP_E_NOTEMPTY;
        size = 0;
    } else if (links > 1) {
        if (d.sibling) {
            e = ap_del(c, &t, kb, key16(kb, d.id, K_SIBLING, d.sibling));
            if (!e) e = ap_del(c, &t, kb, key8(kb, d.sibling, K_SIBMAP));
        }
        put32(n.v + IN_LINKS, links - 1);
        touch_time(c, &n, 0);
        if (!e) e = first_name(c, f, &n);
        now = le64(n.v + IN_PARENT);
        if (!e) e = ino_store(c, f, &n);
        if (!e) e = dir_adjust(c, f, dir, -1, 0);
        if (!e && now != was) e = size_stats(c, f, was, -(int64_t)size);
        if (!e && now != was) e = size_stats(c, f, now, (int64_t)size);
        return e;
    }
    e = object_drop(c, f, d.id);
    return e ? e : dir_adjust(c, f, dir, -1, -(int64_t)size);
}

/* text : cible d'un lien symbolique, NULL pour un fichier ou un dossier. */
static int do_create(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, const uint16_t *name, uint32_t len, int isdir,
                     const uint8_t *text, uint32_t size, uint64_t *id)
{
    struct ap_tree t = ap_cat(f);
    struct apfs_w *w = c->w;
    struct ap_ino n;
    struct ap_rec r;
    uint64_t st;
    uint32_t klen, head, owner, group;
    uint8_t v[18], kb[8], sid[8];
    int e;
    if (w->free < w->reserve / 2) return HFSP_E_NOSPACE;
    e = ap_name_key(c, f, dir, name, len, w->key, &klen, &head);
    if (e) return e;
    e = ap_find_name(c, f, dir, name, len, &r);
    if (e != HFSP_E_NOTFOUND) return e ? e : HFSP_E_EXIST;
    e = ino_load(c, f, dir, &n);
    if (e) return e;
    if ((le16(n.v + IN_MODE) & 0xf000) != 0x4000) return HFSP_E_INVAL;
    owner = le32(n.v + IN_OWNER); group = le32(n.v + IN_GROUP); st = isdir ? stats_of(&n) : 0;
    *id = f->s.next_id++;
    if (*id > ID_MASK) return HFSP_E_NOSPACE;

    put64(v, *id); put64(v + 8, (uint64_t)w->now); put16(v + 16, isdir ? 4 : text ? 10 : 8);
    e = ap_put(c, &t, w->key, klen, v, 18);
    if (e) return e;
    memset(n.v, 0, IN_FIELDS);
    n.id = *id; n.len = IN_FIELDS;
    put64(n.v + IN_PARENT, dir); put64(n.v + IN_STREAM, *id);
    put64(n.v + IN_CREATE, (uint64_t)w->now); put64(n.v + IN_MODIFY, (uint64_t)w->now);
    put64(n.v + IN_CHANGE, (uint64_t)w->now); put64(n.v + IN_ACCESS, (uint64_t)w->now);
    put64(n.v + IN_FLAGS, I_NO_RSRC | (st ? I_DIRSTATS : 0));
    put32(n.v + IN_LINKS, isdir ? 0 : 1);
    put32(n.v + IN_OWNER, owner); put32(n.v + IN_GROUP, group);
    put16(n.v + IN_MODE, isdir ? 0x41ed : text ? 0xa1ed : 0x81a4);          /* 755 et 644 */
    e = field_set(c, &n, X_NAME, 2, w->key + head, klen - head);
    put64(sid, st);
    if (!e && st) e = field_set(c, &n, X_DIRSTATS, 0x22, sid, 8);
    if (!e) e = ap_put(c, &t, kb, key8(kb, *id, K_INODE), n.v, n.len);
    if (!e && text) {
        static const char attr[] = "com.apple.fs.symlink";
        uint8_t *x = c->w->val;
        key8(w->key, *id, K_XATTR);
        put16(w->key + 8, sizeof(attr)); memcpy(w->key + 10, attr, sizeof(attr));
        put16(x, 2 | 4);                                    /* dans l'enregistrement ; propre au systeme de fichiers */
        put16(x + 2, (uint16_t)(size + 1));
        memcpy(x + 4, text, size); x[4 + size] = 0;
        e = ap_put(c, &t, w->key, 10 + sizeof(attr), x, 4 + size + 1);
    }
    if (isdir) f->s.dirs++; else if (text) f->s.links++; else f->s.files++;
    return e ? e : dir_adjust(c, f, dir, 1, 0);
}

static int do_rename(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, const uint16_t *name, uint32_t len,
                     uint64_t to, const uint16_t *nname, uint32_t nlen, int replace)
{
    struct ap_tree t = ap_cat(f);
    uint8_t *key = c->w->key, sv[10 + 256], sk[16];
    struct ap_key sw = { 0, 0, NULL, K_SIBLING }, k;
    struct entry s, d;
    struct ap_rec r;
    struct ap_ino n;
    uint64_t id, size = 0;
    uint32_t klen, head, up_ = 0, same = 0;
    int e = ap_name_key(c, f, to, nname, nlen, key, &klen, &head), first;
    if (e) return e;
    e = entry_find(c, f, dir, name, len, &s);
    if (e) return e;
    if (s.type == 4)                        /* pas dans lui-meme */
        for (id = to; id > 2; ) {
            struct apfs_info i;
            if (id == s.id) return HFSP_E_INVAL;
            e = apfs_get(c, f, id, &i);
            if (e) return e;
            if (++up_ > 100000) return HFSP_E_CORRUPT;
            id = i.parent;
        }
    e = ap_find_name(c, f, to, nname, nlen, &r);
    if (!e) {
        same = r.klen == s.klen && !memcmp(r.k, key, r.klen);   /* seule la casse change */
        if (!same) {
            e = entry_find(c, f, to, nname, nlen, &d);
            if (e) return e;
            if (!replace || (d.type == 4) != (s.type == 4)) return HFSP_E_EXIST;
            e = do_remove(c, f, to, nname, nlen);
            if (e) return e;
        }
    } else if (e != HFSP_E_NOTFOUND) return e;
    e = ino_load(c, f, to, &n);
    if (e) return e;
    if ((le16(n.v + IN_MODE) & 0xf000) != 0x4000) return HFSP_E_INVAL;
    if (to != dir && s.type == 4) {         /* statistiques de tout le sous-arbre : non gere */
        if (stats_of(&n)) return HFSP_E_UNSUPPORTED;
        e = ino_load(c, f, s.id, &n);
        if (e) return e;
        if (stats_of(&n)) return HFSP_E_UNSUPPORTED;
    }

    e = entry_find(c, f, dir, name, len, &s);
    if (!e) e = ap_del(c, &t, key, s.klen);
    if (!e) e = ap_name_key(c, f, to, nname, nlen, key, &klen, &head);
    if (to != dir) put64(s.v + 8, (uint64_t)c->w->now);
    if (!e) e = ap_put(c, &t, key, klen, s.v, s.vlen);
    if (e) return e;
    if (s.sibling) {
        put64(sv, to); put16(sv + 8, klen - head); memcpy(sv + 10, key + head, klen - head);
        e = ap_put(c, &t, sk, key16(sk, s.id, K_SIBLING, s.sibling), sv, 10 + klen - head);
        if (e) return e;
    }
    e = ino_load(c, f, s.id, &n);
    if (e) return e;
    if (le64(n.v + IN_FLAGS) & I_PURGEABLE) return HFSP_E_UNSUPPORTED;
    sw.id = s.id;
    first = !s.sibling;
    if (s.sibling) { e = first_ge(c, f, &sw, &r, &k); if (e) return e; first = k.num == s.sibling; }
    if (first) {
        put64(n.v + IN_PARENT, to);
        e = field_set(c, &n, X_NAME, 2, key + head, klen - head);
        if (s.type != 4) size = ino_size(&n);
    }
    touch_time(c, &n, 0);
    if (!e) e = ino_store(c, f, &n);
    if (to == dir) return e ? e : dir_adjust(c, f, dir, 0, 0);
    if (!e) e = dir_adjust(c, f, dir, -1, -(int64_t)size);
    return e ? e : dir_adjust(c, f, to, 1, (int64_t)size);
}

/* Note le nom key (sans son entete) comme lien physique de id. */
static int sibling_put(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t dir, const uint8_t *name, uint32_t len, uint64_t *sibling)
{
    struct ap_tree t = ap_cat(f);
    uint8_t sv[10 + 256], k[16], v[8];
    int e;
    if (len > 256) return HFSP_E_CORRUPT;
    *sibling = f->s.next_id++;
    if (*sibling > ID_MASK) return HFSP_E_NOSPACE;
    put64(sv, dir); put16(sv + 8, len); memcpy(sv + 10, name, len);
    e = ap_put(c, &t, k, key16(k, id, K_SIBLING, *sibling), sv, 10 + len);
    put64(v, id);
    return e ? e : ap_put(c, &t, k, key8(k, *sibling, K_SIBMAP), v, 8);
}

/* Entree de dossier : objet, date, type, numero de lien. */
static uint32_t entry_make(uint8_t *v, uint64_t id, uint64_t date, uint16_t type, uint64_t sibling)
{
    put64(v, id); put64(v + 8, date); put16(v + 16, type);
    put16(v + 18, 1); put16(v + 20, 8);
    v[22] = 1; v[23] = 0; put16(v + 24, 8);
    put64(v + 26, sibling);
    return 34;
}

static int do_link(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, const uint16_t *name, uint32_t len,
                   uint64_t to, const uint16_t *nname, uint32_t nlen)
{
    struct ap_tree t = ap_cat(f);
    struct entry d;
    struct ap_rec r;
    struct ap_ino n;
    uint8_t v[34], *key = c->w->key;
    uint32_t head = f->hashed ? 12 : 10, klen;
    uint64_t sib;
    int e;
    if (c->w->free < c->w->reserve / 2) return HFSP_E_NOSPACE;
    e = ap_find_name(c, f, to, nname, nlen, &r);
    if (e != HFSP_E_NOTFOUND) return e ? e : HFSP_E_EXIST;
    e = ino_load(c, f, to, &n);
    if (e) return e;
    if ((le16(n.v + IN_MODE) & 0xf000) != 0x4000) return HFSP_E_INVAL;
    e = entry_find(c, f, dir, name, len, &d);
    if (e) return e;
    if (d.type == 4) return HFSP_E_UNSUPPORTED;
    if (!d.sibling) {                               /* le nom d'origine recoit aussi son numero, le plus petit */
        e = sibling_put(c, f, d.id, dir, key + head, d.klen - head, &sib);
        if (!e) e = ap_put(c, &t, key, d.klen, v, entry_make(v, d.id, le64(d.v + 8), le16(d.v + 16), sib));
        if (e) return e;
    }
    e = ap_name_key(c, f, to, nname, nlen, key, &klen, &head);
    if (!e) e = sibling_put(c, f, d.id, to, key + head, klen - head, &sib);
    if (!e) e = ap_put(c, &t, key, klen, v, entry_make(v, d.id, (uint64_t)c->w->now, d.type, sib));
    if (!e) e = ino_load(c, f, d.id, &n);
    if (e) return e;
    if (le64(n.v + IN_FLAGS) & I_PURGEABLE) return HFSP_E_UNSUPPORTED;
    put32(n.v + IN_LINKS, le32(n.v + IN_LINKS) + 1);
    touch_time(c, &n, 0);
    e = ino_store(c, f, &n);
    return e ? e : dir_adjust(c, f, to, 1, 0);      /* la taille reste comptee sous le premier nom */
}

static int do_set_info(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint32_t mask, const struct apfs_info *i)
{
    struct ap_ino n;
    uint32_t bsd;
    int e = ino_load(c, f, id, &n);
    if (e) return e;
    bsd = le32(n.v + IN_BSD);
    if (mask & HFSP_SET_CREATE) put64(n.v + IN_CREATE, (uint64_t)i->create);
    if (mask & HFSP_SET_MODIFY) put64(n.v + IN_MODIFY, (uint64_t)i->modify);
    if (mask & HFSP_SET_ACCESS) put64(n.v + IN_ACCESS, (uint64_t)i->access);
    if (mask & HFSP_SET_LOCKED) bsd = i->locked ? bsd | 2 : bsd & ~2u;
    if (mask & HFSP_SET_HIDDEN) bsd = i->invisible ? bsd | 0x8000 : bsd & ~0x8000u;
    put32(n.v + IN_BSD, bsd);
    touch_time(c, &n, 0);
#ifdef ESSAI_ALIAS
    if (mask & 0x100) {
        static const uint8_t info[32] = { [8] = 0x80 };
        e = field_set(c, &n, 7, 0, info, 32);
        if (e) return e;
        put64(n.v + IN_FLAGS, le64(n.v + IN_FLAGS) | 0x100);
    }
#endif
    return ino_store(c, f, &n);
}

#ifdef ESSAI_ALIAS                      /* tests/compresse.c : attribut etendu, au besoin avec les plages du fichier donor, qui disparait */
static int do_attr(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, const uint8_t *data, uint32_t len,
                   uint64_t dir, const uint16_t *donor, uint32_t dlen, uint64_t real)
{
    struct ap_tree t = ap_cat(f);
    struct entry d;
    struct ap_ino n;
    uint8_t v[4 + 4096], kb[16];
    uint32_t sz, klen = 0;
    int e = HFSP_OK;
    memset(v, 0, 60);
    if (donor) {
        uint64_t stream;
        e = entry_find(c, f, dir, donor, dlen, &d);
        if (!e) e = ap_del(c, &t, c->w->key, d.klen);
        if (!e) e = ino_load(c, f, d.id, &n);
        if (e) return e;
        stream = le64(n.v + IN_STREAM);
        put16(v, 1); put16(v + 2, 48); put64(v + 4, stream);
        memcpy(v + 12, n.v + ap_field(&n, X_DSTREAM, &sz), 40);
        e = ap_del(c, &t, kb, key8(kb, stream, K_DSTREAM));
        if (!e || e == HFSP_E_NOTFOUND) e = ap_del(c, &t, kb, key8(kb, d.id, K_INODE));
        f->s.files--;
        if (!e) e = dir_adjust(c, f, dir, -1, -(int64_t)le64(v + 12));
        len = 48;
    } else { put16(v, 2); put16(v + 2, len); memcpy(v + 4, data, len); }
    if (e) return e;
    klen = (uint32_t)strlen(name) + 1;
    key8(c->w->key, id, K_XATTR); put16(c->w->key + 8, klen); memcpy(c->w->key + 10, name, klen);
    e = ap_put(c, &t, c->w->key, 10 + klen, v, 4 + len);
    if (!e) e = ino_load(c, f, id, &n);
    if (e) return e;
    if (real) {
        put32(n.v + IN_BSD, le32(n.v + IN_BSD) | 0x20);
        put64(n.v + IN_FLAGS, le64(n.v + IN_FLAGS) | 0x40000); put64(n.v + 84, real);
    }
    if (!strcmp(name, "com.apple.ResourceFork")) put64(n.v + IN_FLAGS, (le64(n.v + IN_FLAGS) & ~I_NO_RSRC) | 0x4000);
    return ino_store(c, f, &n);
}

int apfs_essai_attr(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, const uint8_t *data, uint32_t len,
                    uint64_t dir, const uint16_t *donor, uint32_t dlen, uint64_t real)
{
    int e;
    AP_RUN(c, e, do_attr(c, f, id, name, data, len, dir, donor, dlen, real));
    return e;
}
#endif

/* ---- fonctions publiques ----------------------------------------------------- */

static int allowed(struct apfs_ct *c, struct apfs_fs *f)
{
    if (f->err) return f->err;
    if (!c->w || f->ro) return HFSP_E_READONLY;
    tidy(c, f);
    return HFSP_OK;
}

int apfs_create(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len, int dir,
                struct apfs_info *out)
{
    uint64_t id = 0;
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_create(c, f, parent, name, len, dir, NULL, 0, &id));
    return e ? e : apfs_get(c, f, id, out);
}

/* Ote l'element vide ou le lien de ce nom, puis en cree un autre a sa place. */
static int do_swap(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, const uint16_t *name, uint32_t len, int isdir,
                   const uint8_t *text, uint32_t size, uint64_t *id)
{
    struct entry d;
    struct ap_ino n;
    uint16_t mode;
    int e = entry_find(c, f, dir, name, len, &d);
    if (!e) e = ino_load(c, f, d.id, &n);
    if (e) return e;
    mode = le16(n.v + IN_MODE) & 0xf000;
    if (mode != 0x4000) {
        if (le32(n.v + IN_LINKS) > 1) return HFSP_E_UNSUPPORTED;
        if (mode != 0xa000 && ino_size(&n)) return HFSP_E_NOTEMPTY;
    }
    e = do_remove(c, f, dir, name, len);
    return e ? e : do_create(c, f, dir, name, len, isdir, text, size, id);
}

int apfs_swap(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len, int dir,
              const uint8_t *text, uint32_t size, struct apfs_info *out)
{
    uint64_t id = 0;
    int e = allowed(c, f);
    if (!e && size > 1023) e = HFSP_E_UNSUPPORTED;
    if (!e) AP_RUN(c, e, do_swap(c, f, parent, name, len, dir, text, size, &id));
    return e ? e : apfs_get(c, f, id, out);
}

int apfs_remove(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len)
{
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_remove(c, f, parent, name, len));
    if (!e) tidy(c, f);
    return e;
}

int apfs_rename(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
                uint64_t to, const uint16_t *nname, uint32_t nlen, int replace)
{
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_rename(c, f, parent, name, len, to, nname, nlen, replace));
    if (!e) tidy(c, f);
    return e;
}

int apfs_link(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
              uint64_t to, const uint16_t *nname, uint32_t nlen)
{
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_link(c, f, parent, name, len, to, nname, nlen));
    return e;
}

int apfs_reserve(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t bytes, struct apfs_info *out)
{
    struct apfs_info was;
    int e = allowed(c, f), more = 1, e2;
    if (!e) e = apfs_get(c, f, id, &was);
    if (e) return e;
    if (bytes >> 55) return HFSP_E_NOSPACE;
    while (!e && more) AP_RUN(c, e, do_reserve(c, f, id, up(c, bytes), &more));
    if (e) {                    /* rendre ce que les premiers groupes ont pris */
        for (more = 1, e2 = 0; more && !e2; ) AP_RUN(c, e2, do_resize(c, f, id, was.size, was.alloc <= up(c, was.size), &more));
        return e;
    }
    return apfs_get(c, f, id, out);
}

int apfs_place(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t start, uint64_t count, struct apfs_info *out)
{
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_place(c, f, id, start, count));
    return e ? e : apfs_get(c, f, id, out);
}

int apfs_set_size(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, struct apfs_info *out)
{
    int e = allowed(c, f), more = 1;
    while (!e && more) AP_RUN(c, e, do_resize(c, f, id, size, 1, &more));
    return e ? e : apfs_get(c, f, id, out);
}

int apfs_set_used(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, struct apfs_info *out)
{
    int e = allowed(c, f), more;
    if (!e) AP_RUN(c, e, do_resize(c, f, id, size, 0, &more));
    return e ? e : apfs_get(c, f, id, out);
}

void apfs_unpack(struct apfs_ct *c, int on) { if (c->w) c->w->unpack = (uint8_t)on; }

int apfs_unpacked(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, int rsrc, struct apfs_info *out)
{
    int e = allowed(c, f);
    if (e) return e;
    AP_RUN(c, e, do_unpacked(c, f, id, size, rsrc));
    if (e && size != ~0ull) (void)apfs_set_size(c, f, id, 0, out);       /* toujours compresse : rendre ses blocs */
    if (!e) tidy(c, f);
    return e ? e : apfs_get(c, f, id, out);
}

int apfs_part(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t bytes, uint64_t *stream)
{
    int e = allowed(c, f), more = 1;
    while (!e && more) AP_RUN(c, e, do_part(c, f, id, up(c, bytes), stream, &more));
    return e;
}

int apfs_part_drop(struct apfs_ct *c, struct apfs_fs *f, uint64_t id) { return apfs_mark(c, f, id, part, 0); }

int apfs_packed(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, uint8_t *attr, uint32_t len, uint64_t packed,
                struct apfs_info *out)
{
    int e = allowed(c, f), more = 1, renamed = 0;
    while (!e && more && packed) AP_RUN(c, e, do_shrink(c, f, id, part, up(c, packed), 0, &more));
    if (!e) AP_RUN(c, e, (renamed = 0, do_packed(c, f, id, size, attr, len, packed, &renamed)));
    if (!e) tidy(c, f);
    if (!e && renamed && f->tidy) { int e2; AP_RUN(c, e2, do_renumber(c, f, id)); (void)e2; }
    return e ? e : apfs_get(c, f, id, out);
}

int apfs_mark(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, int on)
{
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_mark(c, f, id, name, on));
    if (!e) tidy(c, f);
    return e;
}

int apfs_own(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t from, uint64_t to, struct apfs_info *out)
{
    uint64_t at = from & ~((uint64_t)c->block_size - 1), next;
    int e = allowed(c, f);
    while (!e && at < to) {
        next = at;
        AP_RUN(c, e, (next = at, do_own(c, f, id, &next, up(c, to), 0)));
        if (!e) at = next;
    }
    return e ? e : apfs_get(c, f, id, out);
}

static int fragments(struct apfs_ct *c, struct apfs_fs *f, uint64_t stream, uint32_t *n)
{
    struct ext x;
    uint64_t off = 0, next = 0;
    int e;
    *n = 0;
    while (!(e = ext_ge(c, f, stream, off, &x))) {
        uint64_t b = x.phys, end = x.phys + x.len / c->block_size;
        if (!x.phys) return HFSP_E_UNSUPPORTED;
        while (f->snap && b < end) {        /* deplacer un bloc garde par un instantane en ferait un second */
            struct phys u;
            e = phys_find(c, f, b, &u);
            if (e || u.owner == NOBODY || u.refs != 1) return e && e != HFSP_E_NOTFOUND ? e : HFSP_E_UNSUPPORTED;
            b = u.start + u.len;
        }
        if (x.phys != next || !*n) ++*n;
        next = x.phys + x.len / c->block_size;
        off = x.off + 1;
    }
    return e == HFSP_E_NOTFOUND ? HFSP_OK : e;
}

int apfs_gather(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct hfsp_gather *g)
{
    struct file x;
    uint64_t next, target = g->target;
    uint32_t n = g->extents;
    int e = allowed(c, f);
    if (!e) e = file_read(c, f, id, &x);
    if (e) return e;
    if ((le16(x.n.v + IN_MODE) & 0xf000) != 0x8000 || cloned(&x) || x.holes) return HFSP_E_UNSUPPORTED;
    if (!g->at) {
        e = fragments(c, f, x.stream, &n);
        if (e) return e;
        if (n < 2) { g->extents = n; g->done = 1; return HFSP_OK; }
        e = ap_find_run(c, x.alloc / c->block_size, &target);
        if (e) return e;
    }
    if (!target || g->at >= x.alloc) return HFSP_E_INVAL;
    next = g->at;
    AP_RUN(c, e, (next = g->at, do_own(c, f, id, &next, x.alloc, target)));
    if (e) return e;
    g->target = target; g->extents = n; g->at = next; g->done = next == ~0ull;
    return HFSP_OK;
}

int apfs_set_info(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint32_t mask, const struct apfs_info *i)
{
    int e = allowed(c, f);
    if (!e) AP_RUN(c, e, do_set_info(c, f, id, mask, i));
    return e;
}

int apfs_set_label(struct apfs_ct *c, struct apfs_fs *f, const uint16_t *name, uint32_t len)
{
    uint32_t n;
    int e = allowed(c, f);
    if (e) return e;
    if (!len || len > APFS_LABEL_MAX || ap_to_utf8(name, len, c->w->val, 256, &n)) return HFSP_E_INVAL;
    e = ap_begin(c);
    if (!e) {
        memcpy(f->label, name, len * sizeof(*name)); f->label_len = (uint16_t)len;
        f->relabel = f->dirty = 1;
        c->w->dirty = 1;
    }
    return ap_end(c, e);
}

/* ---- chiffrement d'un volume qui a deja un contenu --------------------------- */

#define CONV_BLOCKS 256u        /* copies par operation */
#define CONV_COPY   64u
#define CONV_SCAN   2000u       /* enregistrements lus par operation */
#define CONV_WORK   32u         /* modifications par operation */
#define CONV_KEY    1040u        /* le format permet 1023 octets de nom */
#define CONV_MOVED  (1u << 20)  /* au plus : au-dela, des blocs partages sont copies plusieurs fois */

enum { CONV_FILES, CONV_NODES, CONV_CHECK, CONV_SETTLE, CONV_WIPE, CONV_END };

/* Blocs partages par des clones, deja recopies chiffres : les autres clones y sont ramenes. */
struct moved { uint64_t start, len, to; };
struct apfs_conv {
    uint8_t phase, self, commits;       /* self : dans le flux en cours, un bloc peut servir deux fois */
    uint8_t gate;                       /* seul le flux only peut changer de place ; want : le premier autre rencontre */
    uint32_t klen, n, cap, npend;
    uint64_t stream, oid, hint, wipe, only, want;
    uint64_t done, total;
    struct moved *m, pend[CONV_WORK];
    uint8_t key[CONV_KEY];              /* reprendre a cet enregistrement */
};

void apfs_convert_drop(struct apfs_ct *c, struct apfs_fs *f)
{
    if (!f->conv) return;
    if (f->conv->m) c->ops->free(c->ctx, f->conv->m);
    c->ops->free(c->ctx, f->conv);
    f->conv = NULL;
}

/* Rend 1 et la copie de start si elle existe. *len : longueur de meme reponse. */
static int moved_find(const struct apfs_conv *v, uint64_t start, uint64_t *len, uint64_t *to)
{
    uint32_t lo = 0, hi = v->n, i;
    int hit = 0;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (v->m[mid].start + v->m[mid].len <= start) lo = mid + 1; else hi = mid; }
    for (i = 0; i <= v->npend; i++) {
        const struct moved *m = i < v->npend ? &v->pend[i] : lo < v->n ? &v->m[lo] : NULL;
        if (!m || m->start + m->len <= start) continue;
        if (m->start > start) { if (m->start - start < *len) *len = m->start - start; continue; }
        if (m->start + m->len - start < *len) *len = m->start + m->len - start;
        *to = m->to + (start - m->start);
        hit = 1;
        break;
    }
    return hit;
}

static void moved_keep(struct apfs_ct *c, struct apfs_conv *v)
{
    uint32_t i, at;
    for (i = 0; i < v->npend; i++) {
        const struct moved p = v->pend[i];
        for (at = v->n; at && v->m[at - 1].start > p.start; at--) {}
        if (at && v->m[at - 1].start + v->m[at - 1].len == p.start && v->m[at - 1].to + v->m[at - 1].len == p.to) { v->m[at - 1].len += p.len; continue; }
        if (v->n == v->cap) {
            uint32_t cap = v->cap ? v->cap * 2 : 256;
            struct moved *m = cap > CONV_MOVED ? NULL : c->ops->alloc(c->ctx, cap * sizeof(*m));
            if (!m) continue;
            if (v->m) { memcpy(m, v->m, v->n * sizeof(*m)); c->ops->free(c->ctx, v->m); }
            v->m = m; v->cap = cap;
        }
        memmove(&v->m[at + 1], &v->m[at], (v->n - at) * sizeof(*v->m));
        v->m[at] = p; v->n++;
    }
    v->npend = 0;
}

/* Un clone a pu changer depuis la copie : la copie ne sert que si son contenu est le meme. */
static int same(struct apfs_ct *c, struct apfs_fs *f, uint64_t clear, uint64_t to, uint64_t n, uint8_t *buf, int *yes)
{
    uint32_t bs = c->block_size, k;
    struct phys u;
    uint64_t at, i;
    *yes = 0;
    for (at = to; at < to + n; at = u.start + u.len) {
        int e = phys_find(c, f, at, &u);
        if (e == HFSP_E_NOTFOUND || (!e && u.owner == NOBODY)) return HFSP_OK;
        if (e) return e;
    }
    for (i = 0; i < n; i += k) {
        int e;
        k = n - i < CONV_COPY / 2 ? (uint32_t)(n - i) : CONV_COPY / 2;
        e = c->ops->read(c->ctx, (clear + i) * bs, buf, k * bs);
        if (!e) e = c->ops->read(c->ctx, (to + i) * bs, buf + k * bs, k * bs);
        if (e) return e;
        xts_decrypt(f->key, (to + i) * (bs / XTS_SECTOR), buf + k * bs, k * bs);
        if (memcmp(buf, buf + k * bs, k * bs)) return HFSP_OK;
    }
    *yes = 1;
    return HFSP_OK;
}

static int conv_extent(struct apfs_ct *c, struct apfs_fs *f, struct apfs_conv *v, uint64_t stream, struct ext x, int ahead, uint32_t *left)
{
    uint32_t bs = c->block_size, k;
    uint64_t run = x.len / bs, to = 0, i, size = ahead ? 0 : ~0ull;
    struct phys u;
    struct ext a, rest;
    uint8_t *buf;
    int e, twice = 0, shared, have = 0;
    if (v->stream != stream) {          /* un fichier ordinaire, jamais clone, n'a pas deux fois le meme bloc */
        struct ap_ino n = { 0, 0, c->w->ino };
        e = ino_load(c, f, stream, &n);
        if (e && e != HFSP_E_NOTFOUND) return e;
        v->self = e || le64(n.v + IN_STREAM) != stream || (le64(n.v + IN_FLAGS) & (I_CLONED | I_EVER_CLONED));
        v->stream = stream;
    }
    e = phys_find(c, f, x.phys, &u);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    if (u.owner == NOBODY) return HFSP_E_UNSUPPORTED;
    if (u.start + u.len - x.phys < run) run = u.start + u.len - x.phys;
    if (run > *left) run = *left;
    if (v->self) e = ext_twice(c, f, stream, x.off, x.phys, run, &run, &twice);
    if (e) return e;
    shared = u.refs > 1 || twice;
    buf = c->ops->alloc(c->ctx, CONV_COPY * bs);
    if (!buf) return HFSP_E_NOMEM;
    if (moved_find(v, x.phys, &run, &to)) e = same(c, f, x.phys, to, run, buf, &have);
    if (!e && have) {
        e = ext_twice(c, f, stream, ~0ull, to, run, &run, &twice);
        if (!e && !twice) e = phys_refs(c, f, to, run, 1);
    } else if (!e) {
        e = ap_alloc(c, f, run, 1, v->hint, &to, &run);
        for (i = 0; i < run && !e; i += k) {
            k = run - i < CONV_COPY ? (uint32_t)(run - i) : CONV_COPY;
            e = c->ops->read(c->ctx, (x.phys + i) * bs, buf, k * bs);
            if (e) break;
            xts_encrypt(f->key, (to + i) * (bs / XTS_SECTOR), buf, k * bs);
            e = c->ops->write(c->ctx, (to + i) * bs, buf, k * bs);
        }
        if (!e) e = phys_new(c, f, to, run, stream);
        if (!e && shared && v->npend < CONV_WORK) { struct moved m = { x.phys, run, to }; v->pend[v->npend++] = m; }
        v->hint = to + run;
    }
    c->ops->free(c->ctx, buf);
    if (!e) e = ext_release(c, f, stream, x.off, x.phys, run, v->self);
    if (!e) e = ext_del(c, f, stream, x.off);
    a.off = x.off; a.len = run * bs; a.phys = a.crypto = to;
    rest.off = a.off + a.len; rest.len = x.len - a.len; rest.phys = x.phys + run; rest.crypto = CLEAR;
    if (!e && rest.len) e = ext_put(c, f, stream, size, &rest);
    if (!e) e = ahead ? ext_put(c, f, stream, size, &a) : ext_join(c, f, stream, size, &a);
    *left -= run < *left ? (uint32_t)run : *left;
    v->done += run;
    return e;
}

/* Un enregistrement du catalogue : 0 rien a faire, 1 fait, 2 pas permis cette fois (gate), negatif : erreur. look : ne rien faire, dire seulement s'il y a a faire. */
static int conv_record(struct apfs_ct *c, struct apfs_fs *f, struct apfs_conv *v, const struct ap_rec *r, const struct ap_key *k, int look, uint32_t *left)
{
    struct ap_tree t = ap_cat(f);
    uint32_t at, sz;
    int e;
    if (k->type == K_EXTENT) {
        struct ext x;
        int ahead = (le64(r->v) & EXT_AHEAD) != 0;
        e = ext_read(c, f, r, k, &x);
        if (e || !x.phys || x.crypto != CLEAR) return e;
        if (look) return 1;
        if (v->gate && k->id != v->only) { v->want = k->id; return 2; }
        e = conv_extent(c, f, v, k->id, x, ahead, left);
        return e ? e : 1;
    }
    if (k->type != K_INODE && k->type != K_XATTR) return 0;
    if (k->type == K_INODE) {
        struct ap_ino n = { k->id, r->vlen, c->w->val };
        if (r->vlen > AP_INO_MAX) return HFSP_E_UNSUPPORTED;
        if (r->vlen < IN_FIELDS) return HFSP_E_CORRUPT;
        memcpy(n.v, r->v, r->vlen);
        at = ap_field(&n, X_DSTREAM, &sz);
        if (!at || sz != 40) return 0;
        at += 16;
    } else {
        if (r->vlen != 52 || !(le16(r->v) & 1)) return 0;
        memcpy(c->w->val, r->v, r->vlen);
        at = 28;
    }
    if (le64(c->w->val + at) == CRYPTO_SOFT) return 0;
    if (look) return 1;
    put64(c->w->val + at, CRYPTO_SOFT);
    memcpy(c->w->key, r->k, r->klen);
    e = ap_put(c, &t, c->w->key, r->klen, c->w->val, r->vlen);
    return e ? e : 1;
}

/* Avance dans le catalogue. *end : arrive au bout. *found : quelque chose restait en clair (look). */
static int conv_files(struct apfs_ct *c, struct apfs_fs *f, struct apfs_conv *v, int look, int *end, int *found)
{
    struct ap_tree t = ap_cat(f);
    uint32_t left = CONV_BLOCKS, work = 0, seen = 0;
    int e = HFSP_OK;
    v->want = 0;
    while (!e && left && !v->want && work < CONV_WORK && seen < CONV_SCAN) {
        struct ap_key want = { 0, 0, NULL, 0 }, k;
        struct ap_pos p;
        struct ap_rec r;
        int did = 0;
        if (v->klen) e = ap_read_key(&t, v->key, v->klen, &want);
        if (!e) e = ap_seek(c, &t, &want, &p);
        while (!e && !did && seen++ < CONV_SCAN) {
            e = ap_get(c, &t, &p, &r, &k);
            if (e) break;
            if (r.klen > CONV_KEY) return HFSP_E_UNSUPPORTED;
            if (seen == CONV_SCAN || k.type == K_INODE || k.type == K_XATTR || k.type == K_EXTENT) {
                memcpy(v->key, r.k, r.klen); v->klen = r.klen;
            }
            did = conv_record(c, f, v, &r, &k, look, &left);
            if (did < 0) return did;
            if (did && look) { *found = 1; return HFSP_OK; }
            if (!did) e = ap_next(c, &t, &p);
        }
        work += did > 0;
    }
    if (e == HFSP_E_END) { *end = 1; e = HFSP_OK; }
    return e;
}

/* De meme dans la table des objets : les noeuds que rien n'a encore reecrits. Une reparation a pu les noter chiffres alors qu'ils ne le
 * sont pas : c'est leur contenu qui compte. */
static int node_clear(struct apfs_ct *c, const struct ap_rec *r, uint8_t *buf, int *clear)
{
    uint32_t bs = c->block_size;
    uint64_t block = le64(r->v + 8);
    int e;
    *clear = 0;
    if ((le32(r->v) & 1) || ap_page_find(c->w, block)) return HFSP_OK;      /* supprime, ou pas encore ecrit : il le sera chiffre */
    if (block >= c->blocks) return HFSP_E_CORRUPT;
    e = c->ops->read(c->ctx, block * bs, buf, bs);
    *clear = !e && le64(buf) == ap_checksum(buf, bs);
    return e;
}
static int conv_nodes(struct apfs_ct *c, struct apfs_fs *f, struct apfs_conv *v, int look, int *end, int *found)
{
    struct ap_tree t = ap_omap(c, f), cat = ap_cat(f);
    uint32_t work = 0, seen = 0;
    int e = HFSP_OK;
    uint8_t *buf = c->ops->alloc(c->ctx, c->block_size);
    if (!buf) return HFSP_E_NOMEM;
    while (!e && work < CONV_WORK && seen < CONV_SCAN) {
        struct ap_key want = { v->oid, 0, NULL, 0 }, k;
        struct ap_pos p;
        struct ap_rec r;
        uint64_t oid = 0;
        e = ap_seek(c, &t, &want, &p);
        while (!e && !oid && seen++ < CONV_SCAN) {
            int clear;
            e = ap_get(c, &t, &p, &r, &k);
            if (e) break;
            v->oid = k.id;
            e = node_clear(c, &r, buf, &clear);
            if (e) break;
            if (clear || !(le32(r.v) & 5)) oid = k.id;          /* 1 : supprime, 4 : chiffre */
            else e = ap_next(c, &t, &p);
        }
        if (oid && look) { *found = 1; break; }
        if (oid) { e = ap_node_seal(c, &cat, oid); work++; v->done++; }
    }
    c->ops->free(c->ctx, buf);
    if (e == HFSP_E_END) { *end = 1; e = HFSP_OK; }
    return e;
}

static int conv_op(struct apfs_ct *c, struct apfs_fs *f, struct apfs_conv *v, int *end, int *found)
{
    *v = v[1];                          /* AP_RUN peut recommencer */
    *end = 0;
    return v->phase == CONV_FILES ? conv_files(c, f, v, 0, end, found) : conv_nodes(c, f, v, 0, end, found);
}

void apfs_convert_progress(const struct apfs_ct *c, const struct apfs_fs *f, int *phase, uint64_t *done, uint64_t *total)
{
    const struct apfs_conv *v = f->conv;
    *phase = v && v->phase >= CONV_WIPE;
    *total = !v ? 0 : *phase ? c->blocks : v->total;
    *done = !v ? 0 : *phase ? v->wipe : v->done;
    if (*done > *total) *done = *total;
    *done *= c->block_size; *total *= c->block_size;
}

int apfs_convert_step(struct apfs_ct *c, struct apfs_fs *f, uint64_t *stream, int *done)
{
    struct apfs_conv *v = f->conv;
    int e = allowed(c, f), end = 0, found = 0;
    *done = 0;
    if (e) return e;
    if (!f->mixed) { *done = 1; return HFSP_OK; }
    if (!f->key) return HFSP_E_LOCKED;
    if (!v) {
        v = f->conv = c->ops->alloc(c->ctx, 2 * sizeof(*v));        /* le second : etat d'avant l'operation en cours */
        if (!v) return HFSP_E_NOMEM;
        memset(v, 0, sizeof(*v));
        v->total = f->s.used;
    }
    switch (v->phase) {
    case CONV_FILES: case CONV_NODES:
        v->gate = stream != NULL; v->only = stream ? *stream : 0;
        v[1] = *v;
        AP_RUN(c, e, conv_op(c, f, v, &end, &found));
        if (e) { *v = v[1]; return e; }
        moved_keep(c, v);
        if (stream && v->want) *stream = v->want;
        break;
    case CONV_CHECK:                    /* tout est relu avant d'annoncer que c'est fini */
        if (v->commits) e = conv_nodes(c, f, v, 1, &end, &found);
        else e = conv_files(c, f, v, 1, &end, &found);
        if (e) return e;
        if (found) { v->phase = CONV_FILES; v->klen = 0; v->oid = 0; v->commits = 0; v->stream = 0; return HFSP_OK; }
        if (end && !v->commits) { v->commits = 1; v->oid = 0; end = 0; }
        break;
    case CONV_SETTLE:                   /* les derniers blocs rendus deviennent libres, donc effaces, apres quelques validations */
        e = ap_begin(c);
        if (!e) c->w->dirty = 1;
        e = ap_end(c, e);
        if (!e) e = ap_commit(c);
        if (e) return e;
        end = !c->w->fq[1].n || v->commits++ > 16;
        break;
    case CONV_WIPE:                     /* l'espace libre garde les anciens blocs, et des fichiers supprimes bien avant */
        e = ap_wipe_free(c, &v->wipe);
        if (e) return e;
        end = v->wipe == ~0ull;
        break;
    default: {
        uint32_t i;
        e = ap_begin(c);
        if (!e) { f->mixed = 0; f->dirty = 1; c->w->dirty = 1; }
        e = ap_end(c, e);
        if (!e) e = ap_commit(c);
        if (e) { f->mixed = 1; return e; }
        for (c->mixed = 0, i = 0; i < c->nfs; i++) c->mixed |= c->fs[i].mixed;
        apfs_convert_drop(c, f);
        *done = 1;
        return HFSP_OK;
    }
    }
    if (end) { v->phase++; v->commits = 0; v->klen = 0; v->oid = 0; }
    return HFSP_OK;
}
