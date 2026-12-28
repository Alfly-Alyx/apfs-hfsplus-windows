// SPDX-License-Identifier: GPL-2.0-only
/*
 * Moteur HFS+ : lecture.
 * Format : Apple Technical Note TN1150 ; HFS simple : Inside Macintosh, Files. Conversion des noms : d'apres
 * fs/hfsplus/unicode.c de Linux (Brad Boyer, Roman Zippel et autres).
 *
 * Toute valeur lue sur le disque est controlee avant usage : un volume abime
 * doit donner HFSP_E_CORRUPT, jamais un debordement ni une boucle sans fin.
 */
#include "hfsp.h"
#include "hfsp_int.h"
#include "hfsp_unicode.h"
#include "hfs_tables.h"

#define MAX_RUNS      1000000u
#define REC_FOLDER    1
#define REC_FILE      2
#define REC_DTHREAD   3
#define REC_FTHREAD   4
#define OSTYPE(a,b,c,d) (((uint32_t)(a)<<24)|((uint32_t)(b)<<16)|((uint32_t)(c)<<8)|(uint32_t)(d))


/* ---- noms ------------------------------------------------------------- */

static uint16_t fold(uint16_t c)
{
    uint16_t t = hfsplus_case_fold_table[c >> 8];
    return t ? hfsplus_case_fold_table[t + (c & 0xff)] : c;
}

/* b est en gros-boutiste (disque), a en ordre hote. */
static int cmp_fold(const uint16_t *a, uint32_t la, const uint8_t *b, uint32_t lb)
{
    for (;;) {
        uint16_t c1 = 0, c2 = 0;
        while (la && !c1) { c1 = fold(*a++); la--; }
        while (lb && !c2) { c2 = fold(be16(b)); b += 2; lb--; }
        if (c1 != c2) return c1 < c2 ? -1 : 1;
        if (!c1) return 0;
    }
}

static int cmp_binary(const uint16_t *a, uint32_t la, const uint8_t *b, uint32_t lb)
{
    uint32_t i, n = la < lb ? la : lb;
    for (i = 0; i < n; i++) {
        uint16_t c = be16(b + 2 * i);
        if (a[i] != c) return a[i] < c ? -1 : 1;
    }
    return la < lb ? -1 : la > lb ? 1 : 0;
}

#define H_S 0xac00
#define H_L 0x1100
#define H_V 0x1161
#define H_T 0x11a7

static int is_forbidden(uint16_t c)
{
    return c < 0x20 || c == '"' || c == '*' || c == '/' || c == ':' || c == '<' ||
           c == '>' || c == '?' || c == '\\' || c == '|';
}

/* Les caracteres interdits sous Windows passent en U+F000 + code. */
uint16_t hfsp_to_win(uint16_t c, int last)
{
    if (is_forbidden(c) || (last && (c == '.' || c == ' '))) return (uint16_t)(0xf000 + c);
    return c;
}
uint16_t hfsp_from_win(uint16_t c)
{
    if (c >= 0xf000 && c < 0xf080) {
        uint16_t d = (uint16_t)(c - 0xf000);
        if (is_forbidden(d) || d == '.' || d == ' ') return d;
    }
    return c;
}

static const uint16_t *decompose_one(uint16_t c, int *n)
{
    int off;
    const uint16_t *r;
    off = hfsplus_decompose_table[(c >> 12) & 15];
    if (off && off != 0xffff && (off = hfsplus_decompose_table[off + ((c >> 8) & 15)]) != 0 &&
        (off = hfsplus_decompose_table[off + ((c >> 4) & 15)]) != 0) {
        off = hfsplus_decompose_table[off + (c & 15)];
        if (off & 3) { *n = off & 3; return hfsplus_decompose_table + off / 4; }
    }
    r = hfsplus_legacy_decompose(c, n);
    return r;
}

/* Nom Windows vers nom disque (decompose). out : HFSP_NAME_MAX + 3 unites. */
int hfsp_name_to_disk(const uint16_t *in, uint32_t len, uint16_t *out, uint32_t *outlen)
{
    uint32_t i;
    int n = 0, k, j;
    for (i = 0; i < len; i++) {
        uint16_t c = hfsp_from_win(in[i]), h[3];
        const uint16_t *r = NULL;
        int rn = 0;
        if (c >= H_S && c < H_S + 11172) {
            int x = c - H_S;
            h[0] = (uint16_t)(H_L + x / 588);
            h[1] = (uint16_t)(H_V + (x % 588) / 28);
            h[2] = (uint16_t)(H_T + x % 28);
            r = h; rn = h[2] == H_T ? 2 : 3;
        } else {
            r = decompose_one(c, &rn);
            if (!r) { h[0] = c; r = h; rn = 1; }
        }
        if (n + rn > HFSP_NAME_MAX) return HFSP_E_NOTFOUND;
        for (k = 0; k < rn; k++) out[n++] = r[k];
    }
    /* ordre canonique des accents */
    for (k = 1; k < n; k++) {
        uint16_t c = out[k];
        uint8_t cc = hfsplus_combining_class(c);
        if (!cc) continue;
        for (j = k; j > 0 && hfsplus_combining_class(out[j - 1]) > cc; j--) out[j] = out[j - 1];
        out[j] = c;
    }
    hfsplus_fixup_legacy_sequences(out, &n);
    *outlen = (uint32_t)n;
    return HFSP_OK;
}

static const uint16_t *comp_lookup(const uint16_t *p, uint16_t cc)
{
    int s = 1, e = p[1];
    if (!e || cc < p[s * 2] || cc > p[e * 2]) return NULL;
    while (s <= e) {
        int i = (s + e) / 2;
        if (cc > p[i * 2]) s = i + 1;
        else if (cc < p[i * 2]) e = i - 1;
        else return hfsplus_compose_table + p[i * 2 + 1];
    }
    return NULL;
}

/* Nom disque vers nom Windows (compose). len <= HFSP_NAME_MAX. */
static void name_from_disk(const uint8_t *p, uint32_t len, uint16_t *out, uint16_t *outlen)
{
    uint32_t i = 0, n = 0;
    while (i < len) {
        uint16_t c0 = be16(p + 2 * i);
        i++;
        if (c0 >= H_L && c0 < H_L + 19 && i < len) {
            uint16_t v = (uint16_t)(be16(p + 2 * i) - H_V);
            if (v < 21) {
                uint16_t c = (uint16_t)(H_S + ((c0 - H_L) * 21 + v) * 28);
                i++;
                if (i < len) {
                    uint16_t t = (uint16_t)(be16(p + 2 * i) - H_T);
                    if (t > 0 && t < 28) { c = (uint16_t)(c + t); i++; }
                }
                out[n++] = c;
                continue;
            }
        }
        /* La table est indexee par l'accent, puis par la base, puis par les accents suivants. */
        if (i < len) {
            const uint16_t *t = comp_lookup(hfsplus_compose_table, be16(p + 2 * i));
            if (t && t[0] != 0xffff && (t = comp_lookup(t, c0)) != NULL) {
                const uint16_t *best = NULL;
                uint32_t used = 1, bestused = 0;
                for (;;) {
                    if (t[0]) { best = t; bestused = used; }
                    if (i + used >= len) break;
                    t = comp_lookup(t, be16(p + 2 * (i + used)));
                    if (!t) break;
                    used++;
                }
                if (best) { out[n++] = best[0]; i += bestused; continue; }
            }
        }
        out[n++] = c0;
    }
    for (i = 0; i < n; i++) out[i] = hfsp_to_win(out[i], i + 1 == n);
    *outlen = (uint16_t)n;
}

/* HFS simple : un octet MacRoman par caractere. Dans le moteur, ces noms sont
 * gardes un octet par unite de 16 bits. */
int hi_plain_to_disk(const uint16_t *in, uint32_t len, uint16_t *out)
{
    uint32_t i, j;
    if (len > 31) return HFSP_E_NOTFOUND;
    for (i = 0; i < len; i++) {
        uint16_t c = hfsp_from_win(in[i]);
        if (c >= 0x80) {
            for (j = 0; j < 128 && hfs_roman[j] != c; j++) {}
            if (j == 128) return HFSP_E_NOTFOUND;
            c = (uint16_t)(0x80 + j);
        }
        out[i] = c;
    }
    return HFSP_OK;
}

static void plain_from_disk(const uint8_t *p, uint32_t len, uint16_t *out, uint16_t *outlen)
{
    uint32_t i;
    for (i = 0; i < len; i++) out[i] = hfsp_to_win(p[i] < 0x80 ? p[i] : hfs_roman[p[i] - 0x80], i + 1 == len);
    *outlen = (uint16_t)len;
}

/* ---- plages ----------------------------------------------------------- */

int hi_map_add(struct hfsp_vol *v, struct hfsp_map *m, uint32_t fb, uint32_t db, uint32_t n)
{
    struct hfsp_run *r;
    if (!n || db >= v->total_blocks || n > v->total_blocks - db || fb > 0xffffffffu - n)
        return HFSP_E_CORRUPT;
    if (m->nruns) {
        r = &m->runs[m->nruns - 1];
        if (r->file_block + r->count != fb) return HFSP_E_CORRUPT;
        if (r->disk_block + r->count == db) { r->count += n; return HFSP_OK; }
    } else if (fb) return HFSP_E_CORRUPT;
    if (m->nruns == m->cap) {
        uint32_t cap = m->cap ? m->cap * 2 : 8;
        if (cap > MAX_RUNS) return HFSP_E_UNSUPPORTED;
        r = v->ops->alloc(v->ctx, cap * sizeof(*r));
        if (!r) return HFSP_E_NOMEM;
        if (m->runs) { memcpy(r, m->runs, m->nruns * sizeof(*r)); v->ops->free(v->ctx, m->runs); }
        m->runs = r; m->cap = cap;
    }
    r = &m->runs[m->nruns++];
    r->file_block = fb; r->disk_block = db; r->count = n;
    return HFSP_OK;
}

void hfsp_map_free(struct hfsp_vol *v, struct hfsp_map *m)
{
    if (m->runs) v->ops->free(v->ctx, m->runs);
    memset(m, 0, sizeof(*m));
}

int hfsp_map_offset(const struct hfsp_vol *v, const struct hfsp_map *m, uint64_t off,
                    uint64_t *disk, uint64_t *run)
{
    uint64_t block = off / v->block_size;
    uint32_t in = (uint32_t)(off % v->block_size), lo = 0, hi = m->nruns;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const struct hfsp_run *r = &m->runs[mid];
        if (block < r->file_block) hi = mid;
        else if (block >= (uint64_t)r->file_block + r->count) lo = mid + 1;
        else {
            uint32_t d = (uint32_t)(block - r->file_block);
            *disk = v->base + ((uint64_t)r->disk_block + d) * v->block_size + in;
            *run = (uint64_t)(r->count - d) * v->block_size - in;
            return HFSP_OK;
        }
    }
    return HFSP_E_CORRUPT;
}

int hi_read_mapped(struct hfsp_vol *v, const struct hfsp_map *m, uint64_t off, uint8_t *buf, uint32_t len)
{
    while (len) {
        uint64_t disk, run;
        int e = hfsp_map_offset(v, m, off, &disk, &run);
        uint32_t n;
        if (e) return e;
        n = run < len ? (uint32_t)run : len;
        e = hi_read(v, disk, buf, n);
        if (e) return e;
        off += n; buf += n; len -= n;
    }
    return HFSP_OK;
}

/* ---- arbres B --------------------------------------------------------- */

/* Rend un noeud verifie ; valable jusqu'au prochain appel qui lit un noeud. */
int hi_get_node(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node, const uint8_t **out)
{
    struct hfsp_cache_slot *s = NULL;
    uint32_t i, nrec, prev;
    int e;
    if (node >= bt->node_count) return HFSP_E_CORRUPT;
    v->stamp++;
    for (i = 0; i < HFSP_CACHE_NODES; i++) {
        struct hfsp_cache_slot *c = &v->cache[i];
        if (c->bt == bt && c->node == node) { c->stamp = v->stamp; *out = c->data; return HFSP_OK; }
        if (!s || (s->bt && (!c->bt || c->stamp < s->stamp))) s = c;
    }
    s->bt = NULL;
    if (!s->data && !(s->data = v->ops->alloc(v->ctx, 32768))) return HFSP_E_NOMEM;
    e = hi_read_mapped(v, &bt->map, (uint64_t)node * bt->node_size, s->data, bt->node_size);
    if (e) return e;
    /* Table des offsets : croissante, entre l'en-tete (14) et la table elle-meme. */
    nrec = be16(s->data + 10);
    if (nrec > (bt->node_size - 14) / 4) return HFSP_E_CORRUPT;
    prev = 14;
    for (i = 0; i <= nrec; i++) {
        uint32_t o = be16(s->data + bt->node_size - 2 * (i + 1));
        if (o < prev || (o & 1) || o > bt->node_size - 2 * (nrec + 1) || (i == 0 && o != 14) ||
            (i && o < prev + 2))
            return HFSP_E_CORRUPT;
        prev = o;
    }
    s->bt = bt; s->node = node; s->stamp = v->stamp;
    *out = s->data;
    return HFSP_OK;
}

static uint32_t node_nrec(const uint8_t *n) { return be16(n + 10); }

/* Enregistrement rec : cle (sans sa longueur) et donnees. */
int hi_node_rec(const struct hfsp_btree *bt, const uint8_t *n, uint32_t rec,
                    const uint8_t **key, uint32_t *klen, const uint8_t **data, uint32_t *dlen)
{
    uint32_t o = be16(n + bt->node_size - 2 * (rec + 1));
    uint32_t end = be16(n + bt->node_size - 2 * (rec + 2));
    uint32_t w = bt->plain ? 1 : 2, kl = bt->plain ? n[o] : be16(n + o), d;
    d = o + w + kl;
    d += d & 1;
    if (d > end) return HFSP_E_CORRUPT;
    *key = n + o + w; *klen = kl;
    *data = n + d; *dlen = end - d;
    return HFSP_OK;
}

int hi_bt_open(struct hfsp_vol *v, struct hfsp_btree *bt, const struct hfsp_fork *f, uint32_t cnid)
{
    uint8_t h[14 + 106];
    uint32_t ns;
    int e = hfsp_map_fork(v, cnid, 0, f, &bt->map);
    if (e) return e;
    bt->size = f->size;
    bt->plain = v->plain;
    e = hi_read_mapped(v, &bt->map, 0, h, sizeof(h));
    if (e) return e;
    if (h[8] != 1) return HFSP_E_CORRUPT;       /* noeud d'en-tete */
    ns = be16(h + 14 + 18);
    if (ns < 512 || ns > 32768 || (ns & (ns - 1))) return HFSP_E_CORRUPT;
    bt->node_size = ns;
    bt->depth = be16(h + 14);
    bt->root = be32(h + 14 + 2);
    bt->leaf_recs = be32(h + 14 + 6);
    bt->first_leaf = be32(h + 14 + 10);
    bt->last_leaf = be32(h + 14 + 14);
    bt->max_key = be16(h + 14 + 20);
    bt->node_count = be32(h + 14 + 22);
    if ((uint64_t)bt->node_count * ns > bt->size) bt->node_count = (uint32_t)(bt->size / ns);
    bt->binary_compare = h[14 + 37] == 0xbc;
    bt->free_nodes = be32(h + 14 + 26);
    bt->clump = be32(h + 14 + 32);
    bt->big_index = v->plain ? 0 : (be32(h + 14 + 38) & 4) != 0;
    bt->cnid = cnid;
    bt->hint = 0;
    if (bt->depth > 16) return HFSP_E_CORRUPT;
    return HFSP_OK;
}

/* Dernier enregistrement <= want. *exact dit s'il y a egalite.
 * HFSP_E_NOTFOUND si tout est plus grand ou si l'arbre est vide. */
int hi_bt_find(struct hfsp_vol *v, struct hfsp_btree *bt, const void *want, key_cmp cmp,
                   uint32_t *node, uint32_t *rec, int *exact)
{
    uint32_t cur = bt->root, level;
    if (!bt->depth || !cur) return HFSP_E_NOTFOUND;
    for (level = bt->depth; level; level--) {
        const uint8_t *n, *k, *d;
        uint32_t kl, dl, lo, hi;
        int e = hi_get_node(v, bt, cur, &n), c;
        if (e) return e;
        /* type : feuille = -1, index = 0 ; la hauteur doit concorder */
        if (n[9] != level || n[8] != (level == 1 ? 0xff : 0)) return HFSP_E_CORRUPT;
        lo = 0; hi = node_nrec(n);
        while (lo < hi) {           /* lo = nombre d'enregistrements <= want */
            uint32_t mid = (lo + hi) / 2;
            e = hi_node_rec(bt, n, mid, &k, &kl, &d, &dl);
            if (e) return e;
            c = cmp(bt, want, k, kl);
            if (c == -2) return HFSP_E_CORRUPT;
            if (c < 0) hi = mid; else lo = mid + 1;
        }
        if (!lo) return HFSP_E_NOTFOUND;
        lo--;
        e = hi_node_rec(bt, n, lo, &k, &kl, &d, &dl);
        if (e) return e;
        if (level == 1) {
            *node = cur; *rec = lo; *exact = cmp(bt, want, k, kl) == 0;
            return HFSP_OK;
        }
        if (dl < 4) return HFSP_E_CORRUPT;
        cur = be32(d);
        if (!cur) return HFSP_E_CORRUPT;
    }
    return HFSP_E_CORRUPT;
}

/* ---- extensions de fichiers ------------------------------------------- */

int hi_cmp_ext(const struct hfsp_btree *bt, const void *want, const uint8_t *k, uint32_t kl)
{
    const struct ext_key *w = want;
    uint32_t id, b;
    if (kl != (bt->plain ? 7u : 10u)) return -2;
    if (bt->plain) { id = be32(k + 1); b = be16(k + 5); }
    else { id = be32(k + 2); b = be32(k + 6); }
    if (w->cnid != id) return w->cnid < id ? -1 : 1;
    if (w->fork != k[0]) return w->fork < k[0] ? -1 : 1;
    return w->block < b ? -1 : w->block > b ? 1 : 0;
}

uint32_t hi_ext_count(const struct hfsp_vol *v, const uint8_t *d, uint32_t i)
{ return v->plain ? be16(d + 4 * i + 2) : be32(d + 8 * i + 4); }

int hfsp_map_fork(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, const struct hfsp_fork *f,
                  struct hfsp_map *m)
{
    uint32_t fb = 0, i, per = v->plain ? 3 : 8;
    int e = HFSP_OK;
    memset(m, 0, sizeof(*m));
    if (f->size > (uint64_t)f->blocks * v->block_size) return HFSP_E_CORRUPT;
    for (i = 0; i < 8 && f->ext[i].count && fb < f->blocks; i++) {
        e = hi_map_add(v, m, fb, f->ext[i].start, f->ext[i].count);
        if (e) goto fail;
        fb += f->ext[i].count;
    }
    while (fb < f->blocks) {
        struct ext_key w;
        const uint8_t *n, *k, *d;
        uint32_t node, rec, kl, dl;
        int exact;
        if (cnid == CNID_EXT) { e = HFSP_E_CORRUPT; goto fail; }
        w.cnid = cnid; w.block = fb; w.fork = fork;
        e = hi_bt_find(v, &v->ext, &w, hi_cmp_ext, &node, &rec, &exact);
        if (e == HFSP_E_NOTFOUND || (!e && !exact)) e = HFSP_E_CORRUPT;
        if (!e) e = hi_get_node(v, &v->ext, node, &n);
        if (!e) e = hi_node_rec(&v->ext, n, rec, &k, &kl, &d, &dl);
        if (!e && (dl < (v->plain ? 12u : 64u) || !hi_ext_count(v, d, 0))) e = HFSP_E_CORRUPT;
        if (e) goto fail;
        for (i = 0; i < per && fb < f->blocks; i++) {
            uint32_t s = v->plain ? be16(d + 4 * i) : be32(d + 8 * i), c = hi_ext_count(v, d, i);
            if (!c) break;
            e = hi_map_add(v, m, fb, s, c);
            if (e) goto fail;
            fb += c;
        }
    }
    return HFSP_OK;
fail:
    hfsp_map_free(v, m);
    return e;
}

/* ---- catalogue -------------------------------------------------------- */

int hi_cmp_cat(const struct hfsp_btree *bt, const void *want, const uint8_t *k, uint32_t kl)
{
    const struct cat_key *w = want;
    uint32_t p, n;
    if (kl < 6) return -2;
    if (bt->plain) {
        uint32_t i;
        p = be32(k + 1); n = k[5];
        if (n > 31 || 6 + n > kl) return -2;
        if (w->parent != p) return w->parent < p ? -1 : 1;
        for (i = 0; i < w->len && i < n; i++) {
            uint8_t a = hfs_order[w->name[i] & 0xff], b = hfs_order[k[6 + i]];
            if (a != b) return a < b ? -1 : 1;
        }
        return w->len < n ? -1 : w->len > n;
    }
    p = be32(k); n = be16(k + 4);
    if (n > HFSP_NAME_MAX || 6 + 2 * n > kl) return -2;
    if (w->parent != p) return w->parent < p ? -1 : 1;
    return bt->binary_compare ? cmp_binary(w->name, w->len, k + 6, n) : cmp_fold(w->name, w->len, k + 6, n);
}

void hi_parse_fork(const uint8_t *p, struct hfsp_fork *f)
{
    int i;
    f->size = be64(p);
    f->blocks = be32(p + 12);
    for (i = 0; i < 8; i++) { f->ext[i].start = be32(p + 16 + 8 * i); f->ext[i].count = be32(p + 20 + 8 * i); }
}

void hi_plain_fork(const struct hfsp_vol *v, uint32_t size, uint32_t phys, const uint8_t *ext, struct hfsp_fork *f)
{
    int i;
    memset(f, 0, sizeof(*f));
    f->size = size;
    f->blocks = phys / v->block_size;
    for (i = 0; i < 3; i++) { f->ext[i].start = be16(ext + 4 * i); f->ext[i].count = be16(ext + 4 * i + 2); }
}

/* Les heures du HFS simple sont locales, sans fuseau connu : rendues telles quelles. */
static int plain_rec(const struct hfsp_vol *v, const uint8_t *d, uint32_t dl, struct hfsp_info *o)
{
    memset(o, 0, sizeof(*o));
    if (dl < 2) return HFSP_E_CORRUPT;
    o->links = 1;
    if (d[0] == 1) {
        if (dl < 70) return HFSP_E_CORRUPT;
        o->kind = HFSP_DIR;
        o->cnid = be32(d + 6);
        o->create = be32(d + 10);
        o->modify = o->access = be32(d + 14);
        o->invisible = (d[30] & 0x40) != 0;
    } else if (d[0] == 2) {
        if (dl < 102) return HFSP_E_CORRUPT;
        o->kind = HFSP_FILE;
        o->cnid = be32(d + 20);
        o->create = be32(d + 44);
        o->modify = o->access = be32(d + 48);
        o->invisible = (d[12] & 0x40) != 0;
        o->locked = d[2] & 1;
        hi_plain_fork(v, be32(d + 26), be32(d + 30), d + 74, &o->data);
        o->rsrc_size = be32(d + 36);
        o->alias = (d[12] & 0x80) != 0;
        if (o->alias) hi_plain_fork(v, be32(d + 36), be32(d + 40), d + 86, &o->rsrc);
    } else return HFSP_E_NOTFOUND;
    return HFSP_OK;
}

int hi_parse_rec(const struct hfsp_vol *v, const uint8_t *d, uint32_t dl, struct hfsp_info *o, uint32_t *link)
{
    uint16_t type, mode, fflags;
    if (link) *link = 0;
    if (v->plain) return plain_rec(v, d, dl, o);
    memset(o, 0, sizeof(*o));
    if (dl < 2) return HFSP_E_CORRUPT;
    type = be16(d);
    if (type == REC_FOLDER) {
        if (dl < 88) return HFSP_E_CORRUPT;
        o->kind = HFSP_DIR; o->links = 1;
    } else if (type == REC_FILE) {
        if (dl < 248) return HFSP_E_CORRUPT;
        o->kind = HFSP_FILE; o->links = 1;
    } else return HFSP_E_NOTFOUND;
    o->cnid = be32(d + 8);
    o->create = be32(d + 12);
    o->modify = be32(d + 16);
    o->access = be32(d + 24);
    mode = be16(d + 42);
    fflags = be16(d + 48 + 8);
    o->invisible = (fflags & 0x4000) != 0;
    if (type == REC_FILE) {
        uint32_t ft = be32(d + 48), cr = be32(d + 52);
        o->locked = (be16(d + 2) & 1) != 0 || (d[41] & 2) != 0;
        o->compressed = (d[41] & 0x20) != 0;
        hi_parse_fork(d + 88, &o->data);
        o->rsrc_size = be64(d + 168);
        switch (mode & 0xf000) {
        case 0: case 0x8000: break;
        case 0xa000: o->kind = HFSP_SYMLINK; break;
        default: o->kind = HFSP_SPECIAL; break;
        }
        o->alias = (fflags & 0x8000) != 0 && o->kind == HFSP_FILE;
        if (o->alias || o->compressed) hi_parse_fork(d + 168, &o->rsrc);
        if (hi_is_journal(v, o->cnid)) o->locked = o->invisible = 1;
        if (link && ft == OSTYPE('h','l','n','k') && cr == OSTYPE('h','f','s','+'))
            *link = be32(d + 44);
    }
    return HFSP_OK;
}

int hi_cat_find(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                    const uint8_t **k, uint32_t *kl, const uint8_t **d, uint32_t *dl)
{
    struct cat_key w;
    const uint8_t *n;
    uint32_t node, rec;
    int exact, e;
    w.parent = parent; w.name = name; w.len = len;
    e = hi_bt_find(v, &v->cat, &w, hi_cmp_cat, &node, &rec, &exact);
    if (e) return e;
    if (!exact) return HFSP_E_NOTFOUND;
    e = hi_get_node(v, &v->cat, node, &n);
    if (e) return e;
    return hi_node_rec(&v->cat, n, rec, k, kl, d, dl);
}

/* Remplace un lien physique par le fichier qu'il designe. */
int hi_follow_link(struct hfsp_vol *v, struct hfsp_info *o, uint32_t link)
{
    uint16_t name[16];
    char dig[10];
    uint32_t n = 0, i = 0, parent = o->parent;
    const uint8_t *k, *d;
    uint32_t kl, dl;
    int e;
    if (!link || !v->private_dir) return HFSP_OK;
    name[n++] = 'i'; name[n++] = 'N'; name[n++] = 'o'; name[n++] = 'd'; name[n++] = 'e';
    do { dig[i++] = (char)('0' + link % 10); link /= 10; } while (link);
    while (i) name[n++] = (uint16_t)dig[--i];
    e = hi_cat_find(v, v->private_dir, name, n, &k, &kl, &d, &dl);
    if (e == HFSP_E_NOTFOUND) return HFSP_E_CORRUPT;
    if (e) return e;
    if (dl < 48) return HFSP_E_CORRUPT;
    i = be32(d + 44);                           /* nombre de liens */
    e = hi_parse_rec(v, d, dl, o, NULL);
    if (e || o->kind == HFSP_DIR) return e ? e : HFSP_E_CORRUPT;
    o->parent = parent;
    o->links = i ? i : 1;
    return HFSP_OK;
}

static int is_hidden_meta(const struct hfsp_vol *v, const struct hfsp_info *o)
{
    return v->private_dir && o->cnid == v->private_dir;
}

int hfsp_readdir(struct hfsp_vol *v, uint32_t dir, struct hfsp_dirpos *pos,
                 uint16_t *name, uint16_t *len, struct hfsp_info *out)
{
    uint32_t steps = 0;
    int e;
    if (!pos->started) {
        struct cat_key w;
        int exact;
        w.parent = dir; w.name = NULL; w.len = 0;
        e = hi_bt_find(v, &v->cat, &w, hi_cmp_cat, &pos->node, &pos->rec, &exact);
        if (e) return e;
        if (!exact) return HFSP_E_CORRUPT;      /* fil du dossier absent */
        pos->started = 1;
        pos->rec++;
        pos->gen = v->gen; pos->last_len = 0;
    } else if (pos->gen != v->gen) {            /* reprendre apres le dernier nom rendu */
        struct cat_key w;
        int exact;
        w.parent = dir; w.name = pos->last; w.len = pos->last_len;
        e = hi_bt_find(v, &v->cat, &w, hi_cmp_cat, &pos->node, &pos->rec, &exact);
        if (e) return e;
        pos->rec++;
        pos->gen = v->gen;
    }
    for (;;) {
        const uint8_t *n, *k, *d;
        uint32_t kl, dl, link, nl, next;
        e = hi_get_node(v, &v->cat, pos->node, &n);
        if (e) return e;
        if (n[8] != 0xff) return HFSP_E_CORRUPT;
        if (pos->rec >= node_nrec(n)) {
            next = be32(n);
            if (!next) return HFSP_E_END;
            if (++steps > v->cat.node_count) return HFSP_E_CORRUPT;
            pos->node = next; pos->rec = 0;
            continue;
        }
        e = hi_node_rec(&v->cat, n, pos->rec, &k, &kl, &d, &dl);
        if (e) return e;
        if (kl < 6) return HFSP_E_CORRUPT;
        nl = v->plain ? k[5] : be16(k + 4);
        if (v->plain ? nl > 31 || 6 + nl > kl : nl > HFSP_NAME_MAX || 6 + 2 * nl > kl) return HFSP_E_CORRUPT;
        link = be32(k + (v->plain ? 1 : 0));
        if (link != dir) return link > dir ? HFSP_E_END : HFSP_E_CORRUPT;
        pos->rec++;
        pos->last_len = (uint16_t)nl;
        for (e = 0; e < (int)nl; e++) pos->last[e] = v->plain ? k[6 + e] : be16(k + 6 + 2 * e);
        e = hi_parse_rec(v, d, dl, out, &link);
        if (e == HFSP_E_NOTFOUND || !nl) continue;
        if (e) return e;
        if (is_hidden_meta(v, out)) continue;
        out->parent = dir;
        if (v->plain) plain_from_disk(k + 6, nl, name, len);
        else name_from_disk(k + 6, nl, name, len);
        /* Un lien casse reste liste : l'erreur viendra a l'ouverture. */
        e = hi_follow_link(v, out, link);
        if (e == HFSP_E_CORRUPT) return HFSP_OK;
        return e;
    }
}

int hfsp_lookup(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                struct hfsp_info *out, uint16_t *real, uint16_t *real_len)
{
    uint16_t dn[HFSP_NAME_MAX + 3];
    const uint8_t *k, *d;
    uint32_t kl, dl, n, link;
    int e;
    if (!len || len > HFSP_NAME_MAX) return HFSP_E_NOTFOUND;
    if (v->plain) { e = hi_plain_to_disk(name, len, dn); n = len; }
    else e = hfsp_name_to_disk(name, len, dn, &n);
    if (e) return e;
    e = hi_cat_find(v, parent, dn, n, &k, &kl, &d, &dl);
    if (e) return e;
    e = hi_parse_rec(v, d, dl, out, &link);
    if (e) return e;
    if (is_hidden_meta(v, out)) return HFSP_E_NOTFOUND;
    out->parent = parent;
    if (real && v->plain) plain_from_disk(k + 6, k[5], real, real_len);
    else if (real) name_from_disk(k + 6, be16(k + 4), real, real_len);
    return hi_follow_link(v, out, link);
}

/* Fil d'un objet : parent et nom, copies dans des tampons de l'appelant. */
int hi_get_thread(struct hfsp_vol *v, uint32_t cnid, uint32_t *parent, uint16_t *name, uint32_t *len)
{
    const uint8_t *k, *d;
    uint32_t kl, dl, i;
    uint16_t t;
    int e = hi_cat_find(v, cnid, NULL, 0, &k, &kl, &d, &dl);
    if (e) return e;
    if (v->plain) {                             /* 1 octet de type, nom de 31 octets au plus */
        if (dl < 15 || (d[0] != 3 && d[0] != 4) || d[14] > 31 || 15u + d[14] > dl) return HFSP_E_CORRUPT;
        *parent = be32(d + 10);
        *len = d[14];
        for (i = 0; i < *len; i++) name[i] = d[15 + i];
        return HFSP_OK;
    }
    if (dl < 10) return HFSP_E_CORRUPT;
    t = be16(d);
    *len = be16(d + 8);
    if ((t != REC_DTHREAD && t != REC_FTHREAD) || *len > HFSP_NAME_MAX || 10 + 2 * *len > dl)
        return HFSP_E_CORRUPT;
    *parent = be32(d + 4);
    for (i = 0; i < *len; i++) name[i] = be16(d + 10 + 2 * i);
    return HFSP_OK;
}

int hfsp_name(struct hfsp_vol *v, uint32_t cnid, uint32_t *parent, uint16_t *name, uint16_t *len)
{
    uint32_t n, i;
    int e = hi_get_thread(v, cnid, parent, name, &n);
    if (e) return e;
    for (i = 0; i < n; i++)
        name[i] = hfsp_to_win(v->plain && name[i] >= 0x80 ? hfs_roman[name[i] - 0x80] : name[i], i + 1 == n);
    *len = (uint16_t)n;
    return HFSP_OK;
}

int hfsp_get(struct hfsp_vol *v, uint32_t cnid, struct hfsp_info *out)
{
    uint16_t name[HFSP_NAME_MAX];
    uint32_t parent, len, kl, dl;
    const uint8_t *k, *d;
    int e = hi_get_thread(v, cnid, &parent, name, &len);
    if (e) return e;
    e = hi_cat_find(v, parent, name, len, &k, &kl, &d, &dl);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    e = hi_parse_rec(v, d, dl, out, NULL);
    if (!e) out->parent = parent;
    return e;
}

/* ---- attributs etendus ------------------------------------------------ */

int hi_cmp_attr(const struct hfsp_btree *bt, const void *want, const uint8_t *k, uint32_t kl)
{
    const struct attr_key *w = want;
    uint32_t id, n, i, s;
    (void)bt;
    if (kl < 12) return -2;
    id = be32(k + 2); s = be32(k + 6); n = be16(k + 10);
    if (n > 127 || 12 + 2 * n > kl) return -2;
    if (w->id != id) return w->id < id ? -1 : 1;
    for (i = 0; i < w->len && i < n; i++) {
        uint32_t a = be16(w->name + 2 * i), b = be16(k + 12 + 2 * i);
        if (a != b) return a < b ? -1 : 1;
    }
    if (w->len != n) return w->len < n ? -1 : 1;
    return w->start < s ? -1 : w->start > s;
}

void hi_attr_close(struct hfsp_vol *v)
{
    uint32_t i;
    if (!v->attr_open) return;
    for (i = 0; i < HFSP_CACHE_NODES; i++) if (v->cache[i].bt == &v->attr) v->cache[i].bt = NULL;
    hfsp_map_free(v, &v->attr.map);
    v->attr_open = 0;
}

int hfsp_xattr(struct hfsp_vol *v, uint32_t cnid, const char *name, uint8_t *out, uint32_t max, uint32_t *len)
{
    struct hfsp_btree *bt = v->w && v->w->rw ? &v->w->attr : &v->attr;
    struct attr_key w;
    const uint8_t *n, *k, *d;
    uint32_t node, rec, kl, dl;
    int exact, e;
    if (v->plain) return HFSP_E_NOTFOUND;
    if (bt == &v->attr) {
        if (!v->attr_fork.blocks) return HFSP_E_NOTFOUND;
        if (!v->attr_open) {
            memset(bt, 0, sizeof(*bt));
            e = hi_bt_open(v, bt, &v->attr_fork, CNID_ATTR);
            v->attr_open = 1;
            if (e) { hi_attr_close(v); return e; }
        }
    }
    w.id = cnid; w.start = 0;
    for (w.len = 0; name[w.len]; w.len++) { w.name[2 * w.len] = 0; w.name[2 * w.len + 1] = (uint8_t)name[w.len]; }
    e = hi_bt_find(v, bt, &w, hi_cmp_attr, &node, &rec, &exact);
    if (!e && !exact) e = HFSP_E_NOTFOUND;
    if (!e) e = hi_get_node(v, bt, node, &n);
    if (!e) e = hi_node_rec(bt, n, rec, &k, &kl, &d, &dl);
    if (e) return e;
    if (dl < 16) return HFSP_E_CORRUPT;
    *len = be32(d + 12);
    if (be32(d) != 0x10 || *len > max) return HFSP_E_UNSUPPORTED;
    if (*len > dl - 16) return HFSP_E_CORRUPT;
    memcpy(out, d + 16, *len);
    return HFSP_OK;
}

/* ---- montage ---------------------------------------------------------- */

/* Hors ligne : la pile du noyau est petite. */
static __attribute__((noinline)) int plain_mount(struct hfsp_vol *v, uint8_t *h)
{
    struct hfsp_fork f;
    struct hfsp_info root;
    int e;
    v->plain = 1;
    e = hi_log_replay(v, h);
    if (!e) e = hi_read(v, 1024, h, 512);
    if (e) goto out;
    v->base = (uint64_t)be16(h + 0x1c) * 512;
    v->unclean = !(h[0x0a] & 1) && !(v->w && v->w->trusted);
    v->locked = (be16(h + 0x0a) & 0x8080) != 0;
    v->create_date = be32(h + 2);
    v->file_count = be32(h + 0x54);
    v->folder_count = be32(h + 0x58);
    v->total_blocks = be16(h + 0x12);
    v->free_blocks = be16(h + 0x22);
    v->block_size = be32(h + 0x14);
    if (!v->block_size || v->block_size % 512 || !v->total_blocks || h[0x24] > 27 || v->base > v->part_size ||
        (uint64_t)v->total_blocks * v->block_size > v->part_size - v->base)
        { e = HFSP_E_CORRUPT; goto out; }
    if (v->free_blocks > v->total_blocks) v->free_blocks = v->total_blocks;
    memcpy(v->uuid, h + 0x74, 8);               /* identifiant dans drFndrInfo, souvent nul */
    plain_from_disk(h + 0x25, h[0x24], v->label, &v->label_len);
    hi_plain_fork(v, be32(h + 0x82), be32(h + 0x82), h + 0x86, &f);
    e = hi_bt_open(v, &v->ext, &f, CNID_EXT);
    if (!e) {
        hi_plain_fork(v, be32(h + 0x92), be32(h + 0x92), h + 0x96, &f);
        e = hi_bt_open(v, &v->cat, &f, CNID_CAT);
    }
    if (!e) e = hfsp_get(v, HFSP_ROOT_CNID, &root);
    if (!e && root.kind != HFSP_DIR) e = HFSP_E_CORRUPT;
out:
    if (e) hfsp_unmount(v);
    return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
}

/* Racine, nom du volume et dossier cache des liens physiques. */
static __attribute__((noinline)) int read_root(struct hfsp_vol *v)
{
    static const char priv[] = "HFS+ Private Data";
    uint16_t name[HFSP_NAME_MAX];
    uint32_t parent, len, i;
    struct hfsp_info root;
    int e;
    e = hfsp_get(v, HFSP_ROOT_CNID, &root);
    if (!e && root.kind != HFSP_DIR) e = HFSP_E_CORRUPT;
    if (!e) e = hi_get_thread(v, HFSP_ROOT_CNID, &parent, name, &len);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    {
        uint8_t *raw = (uint8_t *)v->label;     /* converti sur place : la sortie ne depasse jamais l'entree */
        for (i = 0; i < len; i++) { uint16_t c = name[i]; raw[2 * i] = (uint8_t)(c >> 8); raw[2 * i + 1] = (uint8_t)c; }
        name_from_disk(raw, len, v->label, &v->label_len);
    }
    /* Quatre caracteres nuls precedent le nom du dossier cache. */
    for (i = 0; i < 4; i++) name[i] = 0;
    for (i = 0; priv[i]; i++) name[4 + i] = (uint16_t)(uint8_t)priv[i];
    {
        const uint8_t *k, *d;
        uint32_t kl, dl;
        e = hi_cat_find(v, HFSP_ROOT_CNID, name, 4 + i, &k, &kl, &d, &dl);
        if (!e) {
            if (!hi_parse_rec(v, d, dl, &root, NULL) && root.kind == HFSP_DIR) v->private_dir = root.cnid;
        } else if (e != HFSP_E_NOTFOUND) return e;
    }
    return HFSP_OK;
}

/* Fichiers du journal d'Apple, visibles dans la racine. */
static int find_journal(struct hfsp_vol *v)
{
    static const char *names[2] = { ".journal", ".journal_info_block" };
    int i, e;
    for (i = 0; i < 2; i++) {
        struct hfsp_info o;
        uint16_t n[24];
        uint32_t k = 0;
        while (names[i][k]) { n[k] = (uint8_t)names[i][k]; k++; }
        e = hfsp_lookup(v, HFSP_ROOT_CNID, n, k, &o, NULL, NULL);
        if (e && e != HFSP_E_NOTFOUND) return e;
        if (!e && o.kind == HFSP_FILE) v->journal_files[i] = o.cnid;
    }
    return HFSP_OK;
}

int hfsp_mount(struct hfsp_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size)
{
    uint8_t h[512];
    uint32_t attr;
    struct hfsp_fork f;
    uint16_t sig;
    int e;

    memset(v, 0, sizeof(*v));
    v->ops = ops; v->ctx = ctx; v->part_size = part_size;
    if (part_size < 4096) return HFSP_E_NOTHFS;
    e = ops->read(ctx, 1024, h, sizeof(h));
    if (e) return e;
    if (be16(h) == 0x4244) {                    /* enveloppe HFS */
        uint32_t absz = be32(h + 0x14);
        if (be16(h + 0x7c) == 0x4858) return HFSP_E_NOTHFS;     /* HFSX dans une enveloppe : a personne */
        if (be16(h + 0x7c) != 0x482b) return plain_mount(v, h);
        v->base = (uint64_t)be16(h + 0x1c) * 512 + (uint64_t)be16(h + 0x7e) * absz;
        if (v->base > part_size - 4096) return HFSP_E_CORRUPT;
        e = ops->read(ctx, v->base + 1024, h, sizeof(h));
        if (e) return e;
    }
    sig = be16(h);
    if (sig == 0x482b || sig == 0x4858) {       /* journal non vide : relu en memoire */
        e = hi_log_replay(v, h);
        if (!e) e = hi_read(v, v->base + 1024, h, sizeof(h));
        if (e) goto fail;
        sig = be16(h);
    }
    if (!((sig == 0x482b && be16(h + 2) == 4) || (sig == 0x4858 && be16(h + 2) == 5)))
        { e = HFSP_E_NOTHFS; goto fail; }
    v->hfsx = sig == 0x4858;
    attr = be32(h + 4);
    if (attr & HFSP_ATTR_UNKNOWN) v->strange = 1;
    v->journaled = (attr >> 13) & 1;
    v->unclean = (!((attr >> 8) & 1) && !(v->w && v->w->trusted)) || ((attr >> 11) & 1);
    if ((attr >> 11) & 1) v->damaged = 1;
    v->locked = (attr & 0x8080) != 0;
    v->create_date = be32(h + 16);
    v->file_count = be32(h + 32);
    v->folder_count = be32(h + 36);
    v->block_size = be32(h + 40);
    v->total_blocks = be32(h + 44);
    v->free_blocks = be32(h + 48);
    memcpy(v->uuid, h + 80 + 24, 8);
    if (v->block_size < 512 || (v->block_size & (v->block_size - 1)) || v->block_size > (1u << 30) ||
        !v->total_blocks || (uint64_t)v->total_blocks * v->block_size > part_size - v->base)
        { e = HFSP_E_CORRUPT; goto fail; }
    if (v->free_blocks > v->total_blocks) v->free_blocks = v->total_blocks;

    hi_parse_fork(h + 192, &f);
    e = hi_bt_open(v, &v->ext, &f, CNID_EXT);
    if (e) goto fail;
    hi_parse_fork(h + 272, &f);
    e = hi_bt_open(v, &v->cat, &f, CNID_CAT);
    if (e) goto fail;
    if (!v->hfsx) v->cat.binary_compare = 0;
    hi_parse_fork(h + 352, &v->attr_fork);

    e = read_root(v);
    if (!e && v->journaled) e = find_journal(v);
    if (e) goto fail;
    return HFSP_OK;
fail:
    hfsp_unmount(v);
    return e;
}

void hfsp_unmount(struct hfsp_vol *v)
{
    uint32_t i;
    for (i = 0; i < HFSP_CACHE_NODES; i++)
        if (v->cache[i].data) { v->ops->free(v->ctx, v->cache[i].data); v->cache[i].data = NULL; v->cache[i].bt = NULL; }
    hfsp_map_free(v, &v->cat.map);
    hfsp_map_free(v, &v->ext.map);
    hi_attr_close(v);
    hi_w_close(v);
}

uint64_t hfsp_time_to_nt(uint32_t t)
{
    return t ? ((uint64_t)t + 9561628800ull) * 10000000ull : 0;
}
