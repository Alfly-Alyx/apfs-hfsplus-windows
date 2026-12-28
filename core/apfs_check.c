// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verification et reparation APFS, hors du noyau.
 *
 * Un passage lit tous les arbres en memoire et controle ce qu'ils disent ; les corrections y sont
 * faites d'abord. La reparation les ecrit ensuite avec le moteur d'ecriture (apfs_tx.c) : blocs neufs,
 * puis un nouveau point de controle. Un arbre illisible est refait a cote de l'ancien, que sa racine
 * remplace d'un coup. L'espace perdu n'est rendu qu'au passage suivant, une fois les arbres sains.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "apfs_check.h"
#include "apfs_int.h"
#include "recognize.h"

#define LINES    40u
#define PASSES   7
#define LOST     "lost+found"
#define T_FSTREE 14u
#define T_EXTREF 15u
#define T_SNAPS  16u
#define ID_MIN   16u                /* premier numero libre pour les fichiers */
#define F_ORIGIN    0x4ull          /* drapeaux d'inode, en plus d'apfs_int.h */
#define F_SECURITY  0x40ull
#define F_FINDER    0x100ull
#define F_RSRC      0x4000ull
#define F_LONGSIZE  0x40000ull
#define I_CUTTING   0x80ull
#define OBJ_CRYPT   4u                  /* noeud chiffre, dans la table des objets d'un volume */

enum { SAME, MOD, FRESH, DEAD };
struct rec { uint8_t *k, *v; uint32_t klen, vlen; struct ap_key key; uint64_t xid; uint8_t st, old; };      /* old : version perimee, faute de mieux */
struct obj { uint64_t oid, block, xid; uint8_t seen, kept, dead; };       /* kept : sert a un instantane ; dead : note comme supprime */
#define NOBODY   (~0ull)             /* correction du compte garde par les instantanes : refs s'y ajoute, avec son signe */
struct phys { uint64_t start, len, owner; uint32_t refs; };
struct snap { uint64_t xid, ext, super, root; uint8_t name[64]; };
struct inf {
    uint64_t id, parent, stream, flags;
    uint32_t rec, names, kids, first;       /* first : premiere entree qui le nomme */
    uint16_t mode;
    uint8_t ds, xattrs, state;
};
enum { XA_LINK = 1, XA_RSRC = 2, XA_SEC = 4, XA_FINDER = 8, XA_CMP = 16 };
struct vol {
    struct apfs_fs *f;
    struct rec *r;
    struct obj *o;
    struct phys *x, *p;         /* plages : selon les fichiers, selon l'arbre des plages */
    struct inf *i;
    struct phys *b;             /* plages que gardent les instantanes, avec le compte de leurs arbres */
    struct obj *live;           /* table des objets, pendant qu'un catalogue abime est relu autrement */
    struct snap *s;
    uint8_t *keep;              /* un bit par bloc : donnees d'un instantane, donc jamais ecrasees */
    uint32_t nb, capb, nlive, ns, caps;
    uint32_t nr, capr, no, capo, nx, capx, np, capp, ni, capi, sorted;
    uint64_t used, files, dirs, links, others, next_id, limit;     /* limit : au-dela, un numero est forcement abime */
    uint8_t badcat, badext, badsnaps, badomap, count, fix, stale, oddmap, base, whole;     /* count : compteurs de l'en-tete */
};
struct chunk_mem { struct chunk_mem *next; size_t used, size; };
struct ck {
    struct apfs_ct c;           /* en premier : apfs_ct.rescue recoit cette adresse */
    struct apfs_check *r;
    struct vol *v;
    uint32_t nv, found, fixable, shown;
    uint8_t *use, *disk, *queue;            /* un bit par bloc : calcule, selon la carte, en attente */
    uint8_t *data, old;                     /* plages de fichiers d'un volume ; feuille perimee en cours de lecture */
    uint8_t partial, space, trees, ro, container, strange;     /* strange : enregistrements de type inconnu */
    struct obj *fso;            /* en-tetes des volumes */
    uint32_t nfso, capfso;
    struct obj *scan; uint32_t nscan, capscan; uint64_t scan_xid;
    struct xts_key *keys;       /* cles de r->keys, pretes a servir ; rendues par apfs_check */
    uint8_t *found_key;         /* cles qui ont dechiffre un noeud pendant la recherche */
    struct chunk_mem *mem;
    uint8_t ino[AP_INO_MAX], tmp[AP_INO_MAX];
};

/* ---- messages et memoire ---------------------------------------------------- */

static const char *text(const struct ck *k, const char *s) { return k->r->text ? k->r->text(s) : s; }
static void line(struct ck *k, const char *f, va_list a)
{
    char t[600];
    vsnprintf(t, sizeof(t), text(k, f), a);
    if (k->r->say) k->r->say(k->r->say_ctx, t);
}
__attribute__((format(printf, 2, 3))) static void say(struct ck *k, const char *f, ...)
{ va_list a; va_start(a, f); line(k, f, a); va_end(a); }

/* Une anomalie. Seul le premier passage les affiche. */
__attribute__((format(printf, 2, 3))) static void bad(struct ck *k, const char *f, ...)
{
    va_list a;
    k->found++;
    if (!k->ro) k->fixable++;
    if (++k->shown == LINES + 1) say(k, "D'autres anomalies ne sont pas affichees.");
    if (k->shown > LINES) return;
    va_start(a, f); line(k, f, a); va_end(a);
}

static void *mem(struct ck *k, size_t n)
{
    struct chunk_mem *m = k->mem;
    void *p;
    n = (n + 15) & ~(size_t)15;
    if (!m || m->size - m->used < n) {
        size_t s = n > 1u << 20 ? n : 1u << 20;
        m = malloc(sizeof(*m) + 16 + s);
        if (!m) return NULL;
        m->next = k->mem; m->used = 0; m->size = s; k->mem = m;
    }
    p = (uint8_t *)m + ((sizeof(*m) + 15) & ~(size_t)15) + m->used;
    m->used += n;
    return p;
}

static int room(void **p, uint32_t n, uint32_t *cap, size_t one)
{
    void *q;
    uint32_t to = *cap ? *cap * 2 : 64;
    if (n < *cap) return HFSP_OK;
    q = to > *cap ? realloc(*p, to * one) : NULL;
    if (!q) return HFSP_E_NOMEM;
    *p = q; *cap = to;
    return HFSP_OK;
}
#define ROOM(a, n, cap) room((void **)&(a), n, &(cap), sizeof(*(a)))

static int getbit(const uint8_t *m, uint64_t b) { return m[b >> 3] >> (b & 7) & 1; }

/* Rend faux si un des blocs servait deja. */
static int use(struct ck *k, uint64_t start, uint64_t len)
{
    int ok = 1;
    if (start >= k->c.blocks || len > k->c.blocks - start) return 0;
    for (; len; start++, len--) {
        if (getbit(k->use, start)) ok = 0;
        k->use[start >> 3] |= (uint8_t)(1 << (start & 7));
    }
    return ok;
}

/* Donnees d'un instantane. Un bloc deja note comme noeud ou en-tete ne le devient pas. */
static int keep(struct ck *k, struct vol *v, uint64_t start, uint64_t len)
{
    int ok = 1;
    if (start >= k->c.blocks || len > k->c.blocks - start) return 0;
    for (; len; start++, len--) {
        if (getbit(k->use, start)) { ok = 0; continue; }
        k->use[start >> 3] |= (uint8_t)(1 << (start & 7));
        v->keep[start >> 3] |= (uint8_t)(1 << (start & 7));
    }
    return ok;
}

/* ---- objets retrouves sans omap ----------------------------------------------- */

static int obj_cmp(const void *a, const void *b)
{
    const struct obj *x = a, *y = b;
    if (x->oid != y->oid) return x->oid < y->oid ? -1 : 1;
    return x->xid < y->xid ? -1 : x->xid > y->xid;
}

static int looks(const struct apfs_ct *c, const uint8_t *d)
{
    uint32_t type = le32(d + 24) & ~O_CRYPT, sub = le32(d + 28);
    if (le64(d + 16) > c->xid || le64(d + 16) == 0 || le64(d + 8) < 1024) return 0;
    return ((type == T_BTREE || type == T_BTNODE) && sub == T_FSTREE) || (type == T_FS && !sub);
}

/* Un noeud de catalogue chiffre : son en-tete ne se voit qu'une fois dechiffre. Le premier secteur suffit pour ecarter les autres blocs. */
static int decrypt(struct ck *k, uint64_t block, uint8_t *d, uint8_t *tmp)
{
    uint32_t bs = k->c.block_size, i;
    uint64_t unit = block * (bs / XTS_SECTOR);
    for (i = 0; i < k->r->nkeys; i++) {
        memcpy(tmp, d, XTS_SECTOR);
        xts_decrypt(&k->keys[i], unit, tmp, XTS_SECTOR);
        if (!looks(&k->c, tmp) || le32(tmp + 24) == T_FS) continue;
        memcpy(tmp, d, bs);
        xts_decrypt(&k->keys[i], unit, tmp, bs);
        if (ap_checksum(tmp, bs) != le64(tmp)) continue;
        memcpy(d, tmp, bs);
        k->found_key[i] = 1;
        return 1;
    }
    return 0;
}

/* Tous les noeuds de catalogue et en-tetes de volume du disque. seen : 1 pour un en-tete de volume. */
static int scan_disk(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    uint32_t n = 1048576 / c->block_size, i, j;
    uint64_t b;
    uint8_t *buf;
    int e = HFSP_OK;
    if (k->scan_xid == c->xid) return HFSP_OK;
    say(k, "Table des objets illisible : recherche dans tout le volume...");
    buf = malloc((size_t)(n + 1) * c->block_size);
    if (!buf) return HFSP_E_NOMEM;
    k->nscan = 0;
    for (b = 0; b < c->blocks && !e; b += n) {
        uint32_t m = c->blocks - b < n ? (uint32_t)(c->blocks - b) : n;
        e = c->ops->read(c->ctx, b * c->block_size, buf, m * c->block_size);
        for (i = 0; i < m && !e; i++) {
            uint8_t *d = buf + (size_t)i * c->block_size;
            struct obj *o;
            if ((!looks(c, d) || ap_checksum(d, c->block_size) != le64(d)) && !decrypt(k, b + i, d, buf + (size_t)n * c->block_size)) continue;
            e = ROOM(k->scan, k->nscan, k->capscan);
            if (e) break;
            o = &k->scan[k->nscan++];
            o->oid = le64(d + 8); o->block = b + i; o->xid = le64(d + 16); o->seen = le32(d + 24) == T_FS;
        }
    }
    free(buf);
    if (e) return e;
    if (k->nscan) qsort(k->scan, k->nscan, sizeof(*k->scan), obj_cmp);
    for (i = j = 0; i < k->nscan; i++) if (i + 1 == k->nscan || k->scan[i + 1].oid != k->scan[i].oid) k->scan[j++] = k->scan[i];
    k->nscan = j;
    k->scan_xid = c->xid;
    return HFSP_OK;
}

static int rescue(struct apfs_ct *c, struct apfs_fs *f, uint64_t omap)
{
    struct ck *k = (struct ck *)(void *)c;
    struct apfs_where *m;
    uint32_t i, n = 0;
    int e = scan_disk(k);
    (void)omap;
    if (e) return e;
    m = c->ops->alloc(c->ctx, (k->nscan + 1) * sizeof(*m));
    if (!m) return HFSP_E_NOMEM;
    for (i = 0; i < k->nscan; i++) if (k->scan[i].seen == !f) {
        m[n].oid = k->scan[i].oid; m[n].block = k->scan[i].block; m[n++].xid = k->scan[i].xid;
    }
    if (f) { if (f->map) c->ops->free(c->ctx, f->map); f->map = m; f->nmap = n; }
    else { if (c->map) c->ops->free(c->ctx, c->map); c->map = m; c->nmap = n; }
    return n ? HFSP_OK : HFSP_E_CORRUPT;
}

/* ---- lecture des arbres --------------------------------------------------------- */

struct walk {
    int (*leaf)(struct ck *k, struct vol *v, const struct ap_rec *r, const struct ap_key *key, uint64_t xid);
    struct ap_key last;
    uint8_t name[1100];
    uint64_t keys, nodes;
    uint32_t maxk, maxv;
    uint8_t has, equal, free_order, bad;
};

static struct obj *obj_find(struct vol *v, uint64_t oid)
{
    uint32_t lo = 0, hi = v->no;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (v->o[mid].oid <= oid) lo = mid + 1; else hi = mid; }
    return lo && v->o[lo - 1].oid == oid ? &v->o[lo - 1] : NULL;
}

/* Version d'un objet que voit la transaction xid. */
static struct obj *obj_at(struct vol *v, uint64_t oid, uint64_t xid)
{
    uint32_t lo = 0, hi = v->no;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (v->o[mid].oid < oid || (v->o[mid].oid == oid && v->o[mid].xid <= xid)) lo = mid + 1; else hi = mid;
    }
    return lo && v->o[lo - 1].oid == oid && !v->o[lo - 1].dead ? &v->o[lo - 1] : NULL;
}

/* Vrai si ce bloc est la version actuelle de l'objet, selon la table des objets mise de cote. */
static int is_live(const struct vol *v, uint64_t oid, uint64_t block)
{
    uint32_t lo = 0, hi = v->nlive;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (v->live[mid].oid <= oid) lo = mid + 1; else hi = mid; }
    return lo && v->live[lo - 1].oid == oid && !v->live[lo - 1].dead && (!block || v->live[lo - 1].block == block);
}

static int in_order(struct walk *w, const struct ap_key *key, int separator)
{
    int d = w->has ? ap_key_cmp(&w->last, key) : -1;
    if (d > 0 || (!d && !w->equal)) return 0;
    w->last = *key; w->has = 1; w->equal = (uint8_t)separator;
    if (key->name) {
        size_t n = strlen((const char *)key->name);
        if (n >= sizeof(w->name)) return 0;
        memcpy(w->name, key->name, n + 1);
        w->last.name = w->name;
    }
    return 1;
}

static int walk(struct ck *k, struct vol *v, const struct ap_tree *t, uint64_t ref, uint32_t level, int root, struct walk *w)
{
    struct apfs_ct *c = &k->c;
    const uint8_t *n;
    uint8_t *d;
    uint32_t i, cnt;
    int e = ap_node(c, t, ref, level, root, &n);
    if (e == HFSP_E_CORRUPT || e == HFSP_E_UNSUPPORTED) { w->bad = 1; return HFSP_OK; }
    if (e) return e;
    if (t->kind != AP_CAT) { if (!use(k, ref, 1)) w->bad = 1; }
    else if (v->f->map) {
        uint64_t block, xid;
        struct obj *o;
        e = ap_omap_find(c, v->f, ref, &block, &xid);
        if (!e) e = ROOM(v->o, v->no, v->capo);
        if (e) return e;
        if (!use(k, block, 1)) { w->bad = 1; return HFSP_OK; }
        o = &v->o[v->no++]; memset(o, 0, sizeof(*o)); o->oid = ref; o->block = block; o->xid = xid; o->seen = 1;
    } else {
        struct obj *o = obj_find(v, ref);
        if (!o || o->seen || o->dead) { w->bad = 1; return HFSP_OK; }
        o->seen = 1;
    }
    e = ap_node(c, t, ref, level, root, &n);
    if (e) return e;
    d = malloc(c->block_size);
    if (!d) return HFSP_E_NOMEM;
    memcpy(d, n, c->block_size);
    if (t->kind == AP_CAT && v->f->map && c->w) { uint64_t b = v->o[v->no - 1].block; k->old = v->live ? !is_live(v, ref, b) : !getbit(k->disk, b) || getbit(k->queue, b); }
    else k->old = 0;
    w->nodes++;
    level = le16(d + 34); cnt = le32(d + 36);
    for (i = 0; i < cnt && !e; i++) {
        struct ap_rec r;
        struct ap_key key;
        if (ap_node_rec(c, t, d, i, &r) || ap_read_key(t, r.k, r.klen, &key)) { w->bad = 1; continue; }
        if (w->free_order) memset(&key, 0, sizeof(key));
        else if (!in_order(w, &key, level != 0)) w->bad = 1;
        if (level) { e = walk(k, v, t, le64(r.v), level - 1, 0, w); continue; }
        w->keys++;
        if (r.klen > w->maxk) w->maxk = r.klen;
        if (r.vlen > w->maxv) w->maxv = r.vlen;
        if (w->leaf) e = w->leaf(k, v, &r, &key, le64(d + 16));
    }
    if (root && !e) {
        const uint8_t *f = d + c->block_size - NODE_FOOT;
        if (le64(f + 24) != w->keys || le64(f + 32) != w->nodes || (t->kind != AP_OMAP && (le32(f + 16) < w->maxk || le32(f + 20) < w->maxv))) w->bad = 1;
    }
    free(d);
    return e;
}

static int omap_leaf(struct ck *k, struct vol *v, const struct ap_rec *r, const struct ap_key *key, uint64_t xid)
{
    struct obj o = { 0 }, **a = v ? &v->o : &k->fso;
    uint32_t *n = v ? &v->no : &k->nfso, *cap = v ? &v->capo : &k->capfso;
    int e;
    (void)xid;
    if (v && !v->f->ro && ((le32(r->v) & (v->f->snap ? ~1u : v->f->mixed ? ~OBJ_CRYPT : ~0u)) != (v->f->key && !v->f->mixed ? OBJ_CRYPT : 0u) || le32(r->v + 4) != k->c.block_size)) { v->oddmap = 1; return HFSP_OK; }
    if (le32(r->v) & 1) {
        if (!v || !v->f->snap) return HFSP_OK;
        o.dead = o.seen = 1;
    }
    o.oid = key->id; o.xid = key->num; o.block = le64(r->v + 8);
    e = room((void **)a, *n, cap, sizeof(**a));
    if (e) return e;
    (*a)[(*n)++] = o;
    return HFSP_OK;
}

static int ext_leaf(struct ck *k, struct vol *v, const struct ap_rec *r, const struct ap_key *key, uint64_t xid)
{
    struct phys p, *last;
    uint64_t kind;
    int e;
    (void)xid;
    if (key->type != K_PHYS || r->vlen != 20 || !(le64(r->v) & ID_MASK) || key->id >= k->c.blocks ||
        (le64(r->v) & ID_MASK) > k->c.blocks - key->id) { v->badext = 1; return HFSP_OK; }
    kind = le64(r->v) >> 60;
    p.start = key->id; p.len = le64(r->v) & ID_MASK; p.owner = le64(r->v + 8); p.refs = le32(r->v + 16);
    if (kind == 2 ? !v->f->nsnap || p.owner != NOBODY : kind != 1 || p.owner == NOBODY || !p.refs) { v->badext = 1; return HFSP_OK; }
    if (v->base) {
        if (kind == 1) { if (!keep(k, v, p.start, p.len)) v->badext = 1; v->used += p.len; }
        e = ROOM(v->b, v->nb, v->capb);
        if (!e) v->b[v->nb++] = p;
        return e;
    }
    e = ROOM(v->p, v->np, v->capp);
    if (e) return e;
    last = v->np ? &v->p[v->np - 1] : NULL;
    if (last && last->start + last->len > p.start) v->badext = 1;
    if (p.refs) v->p[v->np++] = p;
    return HFSP_OK;
}

static int cat_add(struct ck *k, struct vol *v, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen, uint64_t xid, uint8_t st)
{
    struct ap_tree t = ap_cat(v->f);
    struct rec *r;
    int e = ROOM(v->r, v->nr, v->capr);
    if (e) return e;
    r = &v->r[v->nr];
    r->k = mem(k, klen); r->v = mem(k, vlen ? vlen : 1);
    if (!r->k || !r->v) return HFSP_E_NOMEM;
    memcpy(r->k, key, klen); memcpy(r->v, val, vlen);
    r->klen = klen; r->vlen = vlen; r->xid = xid; r->st = st; r->old = k->old;
    if (k->old) v->stale = 1;
    if (!ap_read_key(&t, r->k, klen, &r->key)) v->nr++;
    return HFSP_OK;
}
static int cat_leaf(struct ck *k, struct vol *v, const struct ap_rec *r, const struct ap_key *key, uint64_t xid)
{ (void)key; return cat_add(k, v, r->k, r->klen, r->v, r->vlen, xid, SAME); }

/* Feuilles que l'arbre n'atteint plus. */
static int salvage(struct ck *k, struct vol *v)
{
    struct apfs_ct *c = &k->c;
    struct ap_tree t = ap_cat(v->f);
    uint32_t i, j, n = v->f->map ? v->f->nmap : v->no;
    for (i = 0; i < n; i++) {
        uint64_t oid = v->f->map ? v->f->map[i].oid : v->o[i].oid, block = v->f->map ? v->f->map[i].block : v->o[i].block;
        const uint8_t *b;
        uint8_t *d;
        int e = HFSP_OK;
        if (v->f->map ? getbit(k->use, block) || !getbit(k->disk, block) || getbit(k->queue, block) : v->o[i].seen) continue;
        if (!v->f->map && i + 1 < n && v->o[i + 1].oid == oid) continue;
        if (ap_block_key(c, v->f->key, block, T_BTREE, &b) || le32(b + 28) != T_FSTREE || (le16(b + 32) & N_ROOT)) continue;
        if (ap_node(c, &t, oid, ~0u, 0, &b) || le16(b + 34)) continue;
        if (v->f->map) {
            e = ROOM(v->o, v->no, v->capo);
            if (e) return e;
            memset(&v->o[v->no], 0, sizeof(*v->o)); v->o[v->no].oid = oid; v->o[v->no].block = block; v->o[v->no].xid = v->f->map[i].xid; v->o[v->no++].seen = 0;
            use(k, block, 1);
        }
        d = malloc(c->block_size);
        if (!d) return HFSP_E_NOMEM;
        memcpy(d, b, c->block_size);
        k->old = v->live && !is_live(v, oid, block);
        for (j = 0; j < le32(d + 36) && !e; j++) {
            struct ap_rec r;
            struct ap_key key;
            if (!ap_node_rec(c, &t, d, j, &r) && !ap_read_key(&t, r.k, r.klen, &key)) e = cat_leaf(k, v, &r, &key, le64(d + 16));
        }
        free(d);
        if (e) return e;
    }
    return HFSP_OK;
}

/* ---- enregistrements du catalogue ------------------------------------------------- */

static int rec_cmp(const void *a, const void *b)
{
    const struct rec *x = a, *y = b;
    int d = ap_key_cmp(&x->key, &y->key);
    if (d) return d;
    if ((x->st == DEAD) != (y->st == DEAD)) return x->st == DEAD ? 1 : -1;
    return x->xid > y->xid ? -1 : x->xid < y->xid;
}

static uint32_t rec_at(const struct vol *v, uint64_t id, uint32_t type, uint64_t num, const uint8_t *name)
{
    struct ap_key want = { id, num, name, type };
    uint32_t lo = 0, hi = v->sorted;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (ap_key_cmp(&v->r[mid].key, &want) < 0) lo = mid + 1; else hi = mid; }
    return lo;
}
static struct rec *rec_find(const struct vol *v, uint64_t id, uint32_t type, uint64_t num, const uint8_t *name)
{
    struct ap_key want = { id, num, name, type };
    uint32_t i = rec_at(v, id, type, num, name);
    return i < v->sorted && v->r[i].st != DEAD && !ap_key_cmp(&v->r[i].key, &want) ? &v->r[i] : NULL;
}

static struct inf *inf_find(const struct vol *v, uint64_t id)
{
    uint32_t lo = 0, hi = v->ni;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (v->i[mid].id < id) lo = mid + 1; else hi = mid; }
    return lo < v->ni && v->i[lo].id == id ? &v->i[lo] : NULL;
}
static int is_dir(const struct inf *i) { return i && (i->mode & 0xf000) == 0x4000; }
static struct ap_ino as_ino(const struct rec *r) { struct ap_ino n = { r->key.id, r->vlen, r->v }; return n; }

/* Trie, puis refait la liste des inodes. */
static int refresh(struct vol *v)
{
    uint32_t i;
    if (v->nr) qsort(v->r, v->nr, sizeof(*v->r), rec_cmp);
    v->sorted = v->nr; v->ni = 0;
    for (i = 1; i < v->nr; i++)             /* la meme cle dans deux feuilles : la plus recente */
        if (v->r[i].st == SAME && v->r[i - 1].st != DEAD && !ap_key_cmp(&v->r[i].key, &v->r[i - 1].key)) { v->r[i].st = DEAD; v->badcat = 1; }
    for (i = 0; i < v->nr; i++) {
        const struct rec *r = &v->r[i];
        struct inf *o;
        struct ap_ino n;
        uint32_t sz;
        int e;
        if (r->key.type != K_INODE || r->st == DEAD || r->vlen < IN_FIELDS) continue;
        e = ROOM(v->i, v->ni, v->capi);
        if (e) return e;
        o = &v->i[v->ni++];
        memset(o, 0, sizeof(*o));
        n = as_ino(r);
        o->id = r->key.id; o->rec = i; o->first = ~0u;
        o->parent = le64(r->v + IN_PARENT); o->stream = le64(r->v + IN_STREAM); o->flags = le64(r->v + IN_FLAGS);
        o->mode = le16(r->v + IN_MODE);
        o->ds = ap_field(&n, X_DSTREAM, &sz) && sz == 40;
    }
    for (i = 0; i < v->nr; i++) {
        const struct rec *r = &v->r[i];
        struct inf *o;
        if (r->st == DEAD) continue;
        if (r->key.type == K_DREC && r->key.id != 6) {
            if ((o = inf_find(v, le64(r->v))) != NULL) { if (o->first == ~0u) o->first = i; o->names++; }
            if ((o = inf_find(v, r->key.id)) != NULL) o->kids++;
        } else if (r->key.type == K_XATTR && (o = inf_find(v, r->key.id)) != NULL) {
            const char *s = (const char *)r->key.name;
            o->xattrs |= !strcmp(s, "com.apple.fs.symlink") ? XA_LINK : !strcmp(s, "com.apple.ResourceFork") ? XA_RSRC :
                         !strcmp(s, "com.apple.system.Security") ? XA_SEC : !strcmp(s, "com.apple.FinderInfo") ? XA_FINDER :
                         !strcmp(s, "com.apple.decmpfs") ? XA_CMP : 0;
        }
    }
    return HFSP_OK;
}

static void drop(struct rec *r) { r->st = DEAD; }
static int replace(struct ck *k, struct rec *r, const uint8_t *v, uint32_t vlen)
{
    uint8_t *p = mem(k, vlen ? vlen : 1);
    if (!p) return HFSP_E_NOMEM;
    memcpy(p, v, vlen);
    r->v = p; r->vlen = vlen;
    if (r->st == SAME) r->st = MOD;
    return HFSP_OK;
}

static struct ap_ino edit(struct ck *k, const struct rec *r)
{
    struct ap_ino n = { r->key.id, r->vlen, k->ino };
    memset(k->ino, 0, sizeof(k->ino));
    if (n.len > AP_INO_MAX / 2) n.len = IN_FIELDS;
    memcpy(k->ino, r->v, n.len);
    return n;
}
static int set_field(struct ck *k, struct ap_ino *n, uint32_t type, uint32_t flags, const void *d, uint32_t size)
{
    int e = ap_field_set(k->tmp, n, type, flags, d, size);
    return e == HFSP_E_UNSUPPORTED ? HFSP_OK : e;
}

static uint32_t key8(uint8_t *k, uint64_t id, uint32_t type) { put64(k, id | (uint64_t)type << 60); return 8; }
static uint32_t key16(uint8_t *k, uint64_t id, uint32_t type, uint64_t num) { key8(k, id, type); put64(k + 8, num); return 16; }

/* Cle d'une entree de dossier ; name finit par un zero. */
static int name_key(struct ck *k, struct vol *v, uint64_t dir, const uint8_t *name, uint8_t *key, uint32_t *klen)
{
    uint32_t len = (uint32_t)strlen((const char *)name), h = 0, head = v->f->hashed ? 12 : 10;
    if (!len || len > 1000 || ap_utf8_hash(&k->c, v->f, name, len, &h)) return HFSP_E_INVAL;
    key8(key, dir, K_DREC);
    if (v->f->hashed) put32(key + 8, h | (len + 1)); else put16(key + 8, len + 1);
    memcpy(key + head, name, len + 1);
    *klen = head + len + 1;
    return HFSP_OK;
}

/* Ce nom existe-t-il deja dans ce dossier ? Entrees pas encore triees comprises. */
static int name_taken(struct ck *k, struct vol *v, uint64_t dir, const uint8_t *name)
{
    uint8_t key[1100];
    uint32_t klen, i;
    if (name_key(k, v, dir, name, key, &klen)) return 1;
    if (v->f->hashed) {             /* meme empreinte : deja trop proche, casse comprise */
        for (i = rec_at(v, dir, K_DREC, le32(key + 8) & HASH_MASK, NULL); i < v->sorted && v->r[i].key.id == dir && v->r[i].key.type == K_DREC &&
             v->r[i].key.num == (le32(key + 8) & HASH_MASK); i++) if (v->r[i].st != DEAD) return 1;
    } else if (rec_find(v, dir, K_DREC, 0, name)) return 1;
    for (i = v->sorted; i < v->nr; i++) {
        const struct rec *r = &v->r[i];
        if (r->key.type == K_DREC && r->key.id == dir && r->key.num == (v->f->hashed ? le32(key + 8) & HASH_MASK : 0) &&
            (v->f->hashed || !strcmp((const char *)r->key.name, (const char *)name))) return 1;
    }
    return 0;
}

static int entry_add(struct ck *k, struct vol *v, uint64_t dir, const uint8_t *name, uint64_t id, uint32_t type)
{
    uint8_t key[1100], val[18];
    uint32_t klen;
    int e = name_key(k, v, dir, name, key, &klen);
    if (e) return e;
    put64(val, id); put64(val + 8, (uint64_t)k->r->now); put16(val + 16, type);
    return cat_add(k, v, key, klen, val, 18, 0, FRESH);
}

static int inode_add(struct ck *k, struct vol *v, uint64_t id, uint64_t parent, uint32_t mode, const uint8_t *name)
{
    struct ap_ino n = { id, IN_FIELDS, k->ino };
    const struct inf *up = inf_find(v, parent), *own = up ? up : inf_find(v, 2);
    uint8_t key[8];
    uint32_t i;
    int e;
    memset(k->ino, 0, sizeof(k->ino));
    put64(n.v + IN_PARENT, parent); put64(n.v + IN_STREAM, id);
    for (i = IN_CREATE; i <= IN_ACCESS; i += 8) put64(n.v + i, (uint64_t)k->r->now);
    put64(n.v + IN_FLAGS, I_NO_RSRC);
    put32(n.v + IN_LINKS, (mode & 0xf000) == 0x4000 ? 0 : 1);
    put32(n.v + IN_OWNER, own ? le32(v->r[own->rec].v + IN_OWNER) : 99);        /* 99 : inconnu */
    put32(n.v + IN_GROUP, own ? le32(v->r[own->rec].v + IN_GROUP) : 99);
    put16(n.v + IN_MODE, mode);
    e = set_field(k, &n, X_NAME, 2, name, (uint32_t)strlen((const char *)name) + 1);
    return e ? e : cat_add(k, v, key, key8(key, id, K_INODE), n.v, n.len, 0, FRESH);
}

/* ---- controle du catalogue --------------------------------------------------------- */

static int fields_ok(const uint8_t *v, uint32_t len)        /* v : le nombre de champs */
{
    uint32_t n, i, off, seen = 0, used = 0;
    if (!len) return 1;
    if (len < 4) return 0;
    n = le16(v); off = 4 + 4 * n;
    if (!n || off > len) return 0;
    for (i = 0; i < n; i++) {
        uint32_t sz = (le16(v + 6 + 4 * i) + 7u) & ~7u;
        if (v[4 + 4 * i] > 31 || (seen >> v[4 + 4 * i] & 1) || sz > len - off) return 0;
        seen |= 1u << v[4 + 4 * i];
        off += sz; used += sz;
    }
    return used == le16(v + 2) && off == len;
}

/* Champs d'inode : indicateurs et remplissage a zero, sur des champs lisibles. Renvoie s'il y a quelque chose a corriger ; fix : corrige. */
static int fields_clean(uint8_t *fix, const uint8_t *v, uint32_t len)
{
    uint32_t i, x, off;
    int wrong = 0;
    if (!len || !fields_ok(v, len)) return 0;
    for (i = 0, off = 4 + 4u * le16(v); i < le16(v); i++) {
        uint32_t sz = le16(v + 6 + 4 * i);
        uint8_t type = v[4 + 4 * i], has = v[5 + 4 * i], more = has & 0xc4, want = has;     /* more : sans sens connu, laisses */
        if (type == X_NAME) want = 0x02 | more;
        if (type == X_DSTREAM) want = 0x20 | more;
        if (type == X_DIRSTATS) want = 0x22 | more;
        if (type == X_SPARSE) want = 0x28 | more;
        if (has != want) { wrong = 1; if (fix) fix[4 * i + 5] = want; }
        for (x = sz; x < ((sz + 7) & ~7u); x++) if (v[off + x]) { wrong = 1; if (fix) fix[off + x] = 0; }
        off += (sz + 7) & ~7u;
    }
    return wrong;
}

/* Numero du lien physique d'une entree, 0 s'il n'y en a pas. */
static uint64_t entry_sibling(const struct rec *r)
{
    uint32_t n, i, off;
    if (r->vlen < 22) return 0;
    n = le16(r->v + 18); off = 22 + 4 * n;
    for (i = 0; i < n; i++) {
        uint32_t sz = le16(r->v + 24 + 4 * i);
        if (r->v[22 + 4 * i] == 1 && sz == 8) return le64(r->v + off);
        off += (sz + 7) & ~7u;
    }
    return 0;
}

static int check_drec(struct ck *k, struct vol *v, uint32_t at)
{
    struct rec *r = &v->r[at];
    uint32_t head = v->f->hashed ? 12 : 10, len = (uint32_t)strlen((const char *)r->key.name), h = 0;
    uint32_t n = v->f->hashed ? le32(r->k + 8) & 0x3ff : le16(r->k + 8);
    if (r->vlen < 18) { bad(k, "Dossier %llu : entree \"%s\" illisible, retiree.", (unsigned long long)r->key.id, r->key.name); drop(r); return HFSP_OK; }
    if (!len || ap_utf8_hash(&k->c, v->f, r->key.name, len, &h)) {
        char name[40];
        uint64_t dir = r->key.id, id = le64(r->v);
        bad(k, "Dossier %llu : nom d'entree invalide.", (unsigned long long)dir);
        snprintf(name, sizeof(name), "sans nom %llu", (unsigned long long)id);
        h = le16(r->v + 16) & 15;
        drop(r);
        return name_taken(k, v, dir, (const uint8_t *)name) ? HFSP_OK : entry_add(k, v, dir, (const uint8_t *)name, id, h);
    }
    if (n != len + 1 || r->klen != head + len + 1 || (v->f->hashed && (le32(r->k + 8) & HASH_MASK) != h)) {
        uint8_t key[1100];
        uint32_t klen;
        struct rec old = *r;
        bad(k, "\"%s\" : entree de dossier mal rangee.", r->key.name);
        drop(r);
        if (name_taken(k, v, old.key.id, old.key.name) || name_key(k, v, old.key.id, old.key.name, key, &klen)) return HFSP_OK;
        return cat_add(k, v, key, klen, old.v, fields_ok(old.v + 18, old.vlen - 18) ? old.vlen : 18, old.xid, FRESH);
    }
    if (!fields_ok(r->v + 18, r->vlen - 18)) { bad(k, "\"%s\" : complements de l'entree illisibles.", r->key.name); return replace(k, r, r->v, 18); }
    return HFSP_OK;
}

/* Chaque enregistrement pris seul. */
static int check_records(struct ck *k, struct vol *v)
{
    uint32_t i, n = v->nr, lost = 0;
    uint64_t bs = k->c.block_size;
    int e = HFSP_OK;
    for (i = 0; i < n && !e; i++) {
        struct rec *r = &v->r[i];
        int ok = 1;
        if (r->st == DEAD) continue;
        switch (r->key.type) {
        case K_INODE:
            ok = r->klen == 8 && r->vlen >= IN_FIELDS;
            if (ok && fields_clean(NULL, r->v + IN_FIELDS, r->vlen - IN_FIELDS)) {
                bad(k, "Fichier %llu : complements mal remplis.", (unsigned long long)r->key.id);
                e = replace(k, r, r->v, r->vlen);
                if (!e) fields_clean(r->v + IN_FIELDS, r->v + IN_FIELDS, r->vlen - IN_FIELDS);
            }
            if (ok && !fields_ok(r->v + IN_FIELDS, r->vlen - IN_FIELDS)) {
                bad(k, "Fichier %llu : complements illisibles.", (unsigned long long)r->key.id);
                e = replace(k, r, r->v, IN_FIELDS);
            }
            break;
        case K_XATTR:
            ok = r->vlen >= 4 && !(le16(r->v) & 1) != !(le16(r->v) & 2) && le16(r->k + 8) == r->klen - 10;
            if (ok) ok = le16(r->v) & 1 ? r->vlen == 52 && le64(r->v + 4) < v->limit : r->vlen - 4 == le16(r->v + 2);
            break;
        case K_SIBLING: ok = r->klen == 16 && r->key.num < v->limit && r->vlen > 10 && r->vlen == 10u + le16(r->v + 8) && !r->v[r->vlen - 1]; break;
        case K_DSTREAM: ok = r->klen == 8 && r->vlen == 4; break;
        case K_SIBMAP:  ok = r->klen == 8 && r->vlen == 8 && le64(r->v) < v->limit; break;
        case K_DIRSTATS: ok = r->klen == 8 && r->vlen == 32; break;
        case K_EXTENT:
            ok = r->klen == 16 && r->vlen == 24;
            if (ok) {
                uint64_t len = le64(r->v) & LEN_MASK, b = le64(r->v + 8);
                ok = len && !(len % bs) && !(r->key.num % bs) && !(r->key.num >> 56) && !(b && (b >= k->c.blocks || len / bs > k->c.blocks - b));
            }
            break;
        case K_DREC:
            ok = r->key.id < v->limit && (r->vlen < 8 || le64(r->v) < v->limit);
            if (ok) e = check_drec(k, v, i);
            break;
        case K_CRYPTO: if (!v->f->key) k->strange = 1; break;
        case 13: break;             /* empreintes : laissees telles quelles */
        default: k->strange = 1;    /* les noeuds ont une somme de controle : ce n'est pas une erreur, mais une fonction inconnue */
        }
        r = &v->r[i];
        if (!ok || r->key.id >= v->limit) { lost++; drop(r); }
    }
    if (lost) bad(k, "%u enregistrements illisibles dans le catalogue, retires.", lost);
    return e ? e : refresh(v);
}

static int stream_has_extents(const struct vol *v, uint64_t id)
{
    uint32_t i = rec_at(v, id, K_EXTENT, 0, NULL);
    for (; i < v->sorted && v->r[i].key.id == id && v->r[i].key.type == K_EXTENT; i++) if (v->r[i].st != DEAD) return 1;
    return 0;
}

static int u64_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }

/* Flux de donnees nommes par un inode ou un attribut etendu, tries. */
static int owners(const struct vol *v, uint64_t **out, uint32_t *n)
{
    uint32_t i, m = v->ni;
    uint64_t *a;
    for (i = 0; i < v->nr; i++) if (v->r[i].key.type == K_XATTR) m++;
    a = malloc((m + 1) * sizeof(*a));
    if (!a) return HFSP_E_NOMEM;
    for (i = 0, m = 0; i < v->ni; i++) a[m++] = v->i[i].stream;
    for (i = 0; i < v->nr; i++) if (v->r[i].key.type == K_XATTR && v->r[i].st != DEAD && (le16(v->r[i].v) & 1)) a[m++] = le64(v->r[i].v + 4);
    qsort(a, m, sizeof(*a), u64_cmp);
    *out = a; *n = m;
    return HFSP_OK;
}

/* Inodes qui manquent, quand le reste permet de les refaire. */
static int check_missing(struct ck *k, struct vol *v)
{
    static const struct { uint64_t id; const char *name; } top[] = { { 2, "root" }, { 3, "private-dir" } };
    uint32_t i, n, no;
    uint64_t *own, last = 0;
    int e = HFSP_OK;
    for (i = 0; i < 2 && !e; i++) {
        const struct inf *o = inf_find(v, top[i].id);
        const struct rec *d;
        uint32_t j;
        if (!o || !is_dir(o)) {
            bad(k, "Dossier \"%s\" illisible, refait.", top[i].name);
            if (o) drop(&v->r[o->rec]);
            e = inode_add(k, v, top[i].id, 1, i ? 0x41c0 : 0x41ed, (const uint8_t *)top[i].name);
        }
        for (j = rec_at(v, 1, K_DREC, 0, NULL), d = NULL; j < v->sorted && v->r[j].key.id == 1 && v->r[j].key.type == K_DREC; j++)
            if (v->r[j].st != DEAD && !strcmp((const char *)v->r[j].key.name, top[i].name) && le64(v->r[j].v) == top[i].id) d = &v->r[j];
        if (!e && !d) {
            bad(k, "Entree du dossier \"%s\" refaite.", top[i].name);
            e = entry_add(k, v, 1, (const uint8_t *)top[i].name, top[i].id, 4);
        }
    }
    if (!e) e = refresh(v);
    if (e) return e;
    n = v->sorted;
    for (i = 0; i < n && !e; i++) {
        struct rec *r = &v->r[i];
        uint64_t dir = r->key.id, id;
        uint32_t type;
        char name[40];
        if (r->key.type != K_DREC || r->st == DEAD || dir == 6) continue;
        id = le64(r->v); type = le16(r->v + 16) & 15;
        if (dir == 1 && id != 2 && id != 3 && id != 4) { bad(k, "\"%s\" : entree en dehors de la racine, retiree.", r->key.name); drop(r); continue; }
        if (dir != 1 && dir != last) {
            const struct inf *up = inf_find(v, dir);
            last = dir;
            if (!up && dir >= ID_MIN) {
                bad(k, "Dossier %llu disparu, refait autour de son contenu.", (unsigned long long)dir);
                snprintf(name, sizeof(name), "dossier %llu", (unsigned long long)dir);
                e = inode_add(k, v, dir, 2, 0x41ed, (const uint8_t *)name);
                if (e) break;
                r = &v->r[i];
            }
        }
        if (inf_find(v, id)) continue;
        if (id >= ID_MIN && rec_at(v, id, K_DREC, 0, NULL) < v->sorted && v->r[rec_at(v, id, K_DREC, 0, NULL)].key.id == id &&
            v->r[rec_at(v, id, K_DREC, 0, NULL)].key.type == K_DREC) continue;      /* sera refait comme dossier */
        if (id >= ID_MIN && (type == 4 || (type == 8 && stream_has_extents(v, id)) || (type == 10 && rec_find(v, id, K_XATTR, 0, (const uint8_t *)"com.apple.fs.symlink")))) {
            uint32_t j;
            for (j = v->sorted; j < v->nr; j++) if (v->r[j].key.type == K_INODE && v->r[j].key.id == id) break;
            if (j < v->nr) continue;
            bad(k, "\"%s\" : description disparue, refaite.", r->key.name);
            e = inode_add(k, v, id, dir, type == 4 ? 0x41ed : type == 8 ? 0x81a4 : 0xa1ed, r->key.name);
        } else { bad(k, "\"%s\" : l'objet n'existe plus, entree retiree.", r->key.name); drop(r); }
    }
    if (!e) e = refresh(v);
    if (!e) e = owners(v, &own, &no);
    if (e) return e;
    n = v->sorted; last = 0;
    for (i = 0; i < n && !e; i++) {          /* donnees sans fichier */
        struct rec *r = &v->r[i];
        uint64_t id = r->key.id;
        char name[40];
        if (r->st == DEAD) continue;
        if (r->key.type == K_XATTR && !inf_find(v, id)) { bad(k, "Attribut \"%s\" sans fichier, retire.", r->key.name); drop(r); continue; }
        if (r->key.type != K_EXTENT || bsearch(&id, own, no, sizeof(*own), u64_cmp)) continue;
        if (id >= ID_MIN && !inf_find(v, id)) {
            if (id == last) continue;
            last = id;
            bad(k, "Donnees sans fichier, reprises dans " LOST " (%llu).", (unsigned long long)id);
            snprintf(name, sizeof(name), "donnees %llu", (unsigned long long)id);
            e = inode_add(k, v, id, 0, 0x81a4, (const uint8_t *)name);
        } else if (id != last) { last = id; bad(k, "Fichier %llu : donnees en double, retirees.", (unsigned long long)id); drop(&v->r[i]); }
        else drop(r);
    }
    free(own);
    return e ? e : refresh(v);
}

/* Remonte de dir jusqu'a la racine. Rend 0 si stop est sur le chemin, ou si le chemin n'aboutit pas. */
static int reaches(const struct vol *v, uint64_t dir, uint64_t stop)
{
    uint32_t n;
    for (n = 0; n < v->ni + 2; n++) {
        const struct inf *i;
        if (dir == 2 || dir == 3) return 1;
        i = dir == stop ? NULL : inf_find(v, dir);
        if (!i || i->first == ~0u) return 0;
        dir = v->r[i->first].key.id;
    }
    return 0;
}

/* Arborescence : chaque objet a un nom, chaque dossier un seul, aucune boucle. */
static int check_tree(struct ck *k, struct vol *v)
{
    uint32_t i, j, n = v->nr, lost_found = 0;
    uint64_t lost = 0;
    int e = HFSP_OK;
    for (i = 0; i < n; i++) {
        struct rec *r = &v->r[i];
        const struct inf *up, *to;
        if (r->key.type != K_DREC || r->st == DEAD || r->key.id == 1 || r->key.id == 6) continue;
        up = inf_find(v, r->key.id); to = inf_find(v, le64(r->v));
        if (!is_dir(up)) { bad(k, "\"%s\" : range dans un fichier, entree retiree.", r->key.name); drop(r); continue; }
        if (le64(r->v) < ID_MIN) { bad(k, "\"%s\" : entree invalide, retiree.", r->key.name); drop(r); continue; }
        if (is_dir(to) && to->names > 1 && i != to->first) { bad(k, "\"%s\" : dossier present a deux endroits.", r->key.name); drop(r); }
    }
    /* Noms encore connus par la liste des liens physiques. */
    for (i = 0; i < n && !e; i++) {
        struct rec *r = &v->r[i];
        const struct inf *o = inf_find(v, r->key.id);
        uint64_t dir;
        if (r->key.type != K_SIBLING || r->st == DEAD || !o || is_dir(o) || memchr(r->v + 10, 0, r->vlen - 10) != r->v + r->vlen - 1) continue;
        dir = le64(r->v);
        if (dir == 3 || !is_dir(inf_find(v, dir)) || name_taken(k, v, dir, r->v + 10)) continue;
        bad(k, "\"%s\" : lien physique disparu de son dossier, remis.", (const char *)r->v + 10);
        e = entry_add(k, v, dir, r->v + 10, r->key.id, o->mode >> 12);
    }
    if (!e) e = refresh(v);
    if (e) return e;
    /* Boucles : 1 en cours, 2 mene a la racine. */
    for (i = 0; i < v->ni; i++) {
        struct inf *a = &v->i[i], *b = a;
        if (!is_dir(a) || a->state) continue;
        while (b && !b->state && b->id > 3) { b->state = 1; b = b->first == ~0u ? NULL : inf_find(v, v->r[b->first].key.id); }
        if (b && b->state == 1) { bad(k, "\"%s\" : dossier contenu dans lui-meme.", v->r[b->first].key.name); drop(&v->r[b->first]); b->first = ~0u; }
        for (b = a; b && b->state == 1; b = b->first == ~0u ? NULL : inf_find(v, v->r[b->first].key.id)) b->state = 2;
    }
    e = refresh(v);
    for (i = 0; i < v->ni && !e; i++) {      /* sans nom */
        const struct inf *o = &v->i[i];
        const struct rec *r = &v->r[o->rec];
        struct ap_ino in = as_ino(r);
        uint32_t sz, at = ap_field(&in, X_NAME, &sz);
        const uint8_t *name = at && sz && memchr(r->v + at, 0, sz) ? r->v + at : NULL;
        char t[1100];
        if (o->first != ~0u || o->id < ID_MIN) continue;
        if (name && *name && is_dir(inf_find(v, o->parent)) && o->parent != 3 && reaches(v, o->parent, o->id) && !name_taken(k, v, o->parent, name)) {
            bad(k, "\"%s\" : disparu de son dossier, remis a sa place.", name);
            e = entry_add(k, v, o->parent, name, o->id, o->mode >> 12);
            continue;
        }
        if (!lost) {
            for (j = 0; j < v->nr && !lost; j++)
                if (v->r[j].key.type == K_DREC && v->r[j].st != DEAD && v->r[j].key.id == 2 && !strcmp((const char *)v->r[j].key.name, LOST) &&
                    is_dir(inf_find(v, le64(v->r[j].v)))) lost = le64(v->r[j].v);
            if (lost == o->id) lost = 0;
            if (!lost) {
                lost = v->next_id++;
                for (j = 0; name_taken(k, v, 2, (const uint8_t *)strcpy(t, LOST)) && j < 100; j++) {
                    snprintf(t, sizeof(t), LOST " %u", j + 1);
                    if (!name_taken(k, v, 2, (const uint8_t *)t)) break;
                }
                lost_found = 1;
                e = inode_add(k, v, lost, 2, 0x41ed, (const uint8_t *)t);
                if (!e) e = entry_add(k, v, 2, (const uint8_t *)t, lost, 4);
                if (e) break;
                r = &v->r[o->rec];
                if (name) name = r->v + at;
            }
        }
        if (name && *name && strlen((const char *)name) < 220) snprintf(t, sizeof(t), "%llu %s", (unsigned long long)o->id, (const char *)name);
        else snprintf(t, sizeof(t), "%llu", (unsigned long long)o->id);
        if (ap_utf8_hash(&k->c, v->f, (const uint8_t *)t, (uint32_t)strlen(t), &sz)) snprintf(t, sizeof(t), "%llu", (unsigned long long)o->id);
        if (name_taken(k, v, lost, (const uint8_t *)t)) snprintf(t, sizeof(t), "%llu bis", (unsigned long long)o->id);
        bad(k, "\"%s\" : objet sans nom, repris dans " LOST ".", t);
        e = entry_add(k, v, lost, (const uint8_t *)t, o->id, o->mode >> 12);
    }
    (void)lost_found;
    return e ? e : refresh(v);
}

struct name { uint64_t id, sib; uint32_t rec; };
static int name_cmp(const void *a, const void *b)
{
    const struct name *x = a, *y = b;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    if (!x->sib != !y->sib) return x->sib ? -1 : 1;
    if (x->sib != y->sib) return x->sib < y->sib ? -1 : 1;
    return x->rec < y->rec ? -1 : x->rec > y->rec;
}

/* Type des objets et des entrees, liens physiques, nom principal, nombre d'elements. */
static int check_links(struct ck *k, struct vol *v)
{
    struct name *a;
    uint32_t i, j, n = 0, cap = v->nr, end = v->nr;
    uint8_t key[16], val[1100];
    int e = HFSP_OK;
    a = malloc((cap + 1u) * sizeof(*a));
    if (!a) return HFSP_E_NOMEM;
    for (i = 0; i < v->ni && !e; i++) {      /* type */
        struct inf *o = &v->i[i];
        uint32_t t = o->mode & 0xf000, want = t;
        if (o->xattrs & XA_LINK) { if (t != 0xa000 && !o->ds && t != 0x4000) want = 0xa000; }
        else if (t == 0xa000) want = 0x8000;
        if (t != 0x8000 && t != 0x4000 && t != 0xa000 && t != 0x1000 && t != 0x2000 && t != 0x6000 && t != 0xc000)
            want = o->kids ? 0x4000 : o->xattrs & XA_LINK ? 0xa000 : 0x8000;
        if (o->kids && want != 0x4000) want = 0x4000;
        if (want == t) continue;
        bad(k, "Fichier %llu : type incoherent.", (unsigned long long)o->id);
        o->mode = (uint16_t)(want | (o->mode & 07777 ? o->mode & 07777 : want == 0x4000 ? 0755 : 0644));
        memcpy(k->ino, v->r[o->rec].v, IN_FIELDS);
        put16(k->ino + IN_MODE, o->mode);
        e = replace(k, &v->r[o->rec], edit(k, &v->r[o->rec]).v, v->r[o->rec].vlen);
        if (!e) put16(v->r[o->rec].v + IN_MODE, o->mode);
    }
    for (i = 0; i < end && !e; i++) {
        struct rec *r = &v->r[i];
        const struct inf *o;
        if (r->key.type != K_DREC || r->st == DEAD) continue;
        o = inf_find(v, le64(r->v));
        if (!o || r->key.id == 6) continue;
        if ((le16(r->v + 16) & 15) != o->mode >> 12) {
            bad(k, "\"%s\" : type de l'entree incoherent.", r->key.name);
            e = replace(k, r, r->v, r->vlen);
            if (e) break;
            put16(r->v + 16, (le16(r->v + 16) & ~15u) | o->mode >> 12);
        }
        a[n].id = o->id; a[n].sib = entry_sibling(r); a[n++].rec = i;
    }
    if (!e && n) qsort(a, n, sizeof(*a), name_cmp);
    for (i = 0; i < n && !e; i = j) {
        const struct inf *o = inf_find(v, a[i].id);
        uint32_t m, sz, at, want;
        int hidden = v->r[a[i].rec].key.id == 3, wrong = 0;
        struct rec *r, *d;
        struct ap_ino in;
        for (j = i + 1; j < n && a[j].id == a[i].id; j++) {}
        for (m = i; m < j && !e; m++) {
            uint32_t len;
            struct rec *s;
            d = &v->r[a[m].rec];
            len = (uint32_t)strlen((const char *)d->key.name) + 1;
            if (a[m].sib && (hidden || a[m].sib < ID_MIN || a[m].sib > ID_MASK || (m > i && a[m].sib == a[m - 1].sib) || inf_find(v, a[m].sib) || is_dir(o))) a[m].sib = 0;
            if (!a[m].sib && j - i > 1) a[m].sib = v->next_id++;
            if (a[m].sib != entry_sibling(d)) {
                uint8_t x[34];
                wrong = 1;
                memcpy(x, d->v, 18);
                put16(x + 18, 1); put16(x + 20, 8); x[22] = 1; x[23] = 0; put16(x + 24, 8); put64(x + 26, a[m].sib);
                e = replace(k, d, x, a[m].sib ? 34 : 18);
                if (e) break;
                d = &v->r[a[m].rec];
            }
            if (!a[m].sib) continue;
            put64(val, d->key.id); put16(val + 8, len); memcpy(val + 10, d->key.name, len);
            s = rec_find(v, a[m].id, K_SIBLING, a[m].sib, NULL);
            if (!s) { wrong = 1; e = cat_add(k, v, key, key16(key, a[m].id, K_SIBLING, a[m].sib), val, 10 + len, 0, FRESH); }
            else if (s->vlen != 10 + len || memcmp(s->v, val, 10 + len)) { wrong = 1; e = replace(k, s, val, 10 + len); }
            put64(val, a[m].id);
            s = rec_find(v, a[m].sib, K_SIBMAP, 0, NULL);
            if (!e && !s) { wrong = 1; e = cat_add(k, v, key, key8(key, a[m].sib, K_SIBMAP), val, 8, 0, FRESH); }
            else if (!e && memcmp(s->v, val, 8)) { wrong = 1; e = replace(k, s, val, 8); }
        }
        if (e) break;
        if (wrong) bad(k, "Fichier %llu : liens physiques incoherents.", (unsigned long long)o->id);
        /* Le nom principal : celui du plus petit numero de lien. */
        for (m = i + 1, want = i; m < j; m++) if (a[m].sib < a[want].sib) want = m;
        d = &v->r[a[want].rec]; r = &v->r[o->rec];
        in = edit(k, r);
        wrong = 0;
        want = is_dir(o) ? o->kids : hidden ? 0 : j - i;
        if (le32(in.v + IN_LINKS) != want && o->id >= ID_MIN) { wrong = 1; put32(in.v + IN_LINKS, want); }
        else if (is_dir(o) && le32(in.v + IN_LINKS) != want) { wrong = 1; put32(in.v + IN_LINKS, want); }
        if (wrong) bad(k, "\"%s\" : %s incoherent.", d->key.name, text(k, is_dir(o) ? "nombre d'elements" : "nombre de liens"));
        at = ap_field(&in, X_NAME, &sz);
        if (!hidden && (le64(in.v + IN_PARENT) != d->key.id || !at || strnlen((const char *)in.v + at, sz) == sz || strcmp((const char *)in.v + at, (const char *)d->key.name))) {
            bad(k, "\"%s\" : nom ou dossier d'origine incoherent.", d->key.name);
            wrong = 1;
            put64(in.v + IN_PARENT, d->key.id);
            e = set_field(k, &in, X_NAME, 2, d->key.name, (uint32_t)strlen((const char *)d->key.name) + 1);
        }
        if (wrong && !e) e = replace(k, r, in.v, in.len);
    }
    /* Listes de liens qui ne correspondent plus a rien. */
    for (i = 0; i < end && !e; i++) {
        struct rec *r = &v->r[i];
        uint64_t id, sib;
        struct name want, *f;
        uint32_t lo = 0, hi = n;
        if (r->st == DEAD || (r->key.type != K_SIBLING && r->key.type != K_SIBMAP)) continue;
        id = r->key.type == K_SIBLING ? r->key.id : le64(r->v); sib = r->key.type == K_SIBLING ? r->key.num : r->key.id;
        (void)want;
        while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (a[mid].id < id) lo = mid + 1; else hi = mid; }
        for (f = NULL; lo < n && a[lo].id == id; lo++) if (a[lo].sib == sib) f = &a[lo];
        if (!f) { bad(k, "Fichier %llu : lien physique sans entree de dossier.", (unsigned long long)id); drop(r); }
    }
    free(a);
    return e ? e : refresh(v);
}

/* ---- donnees ------------------------------------------------------------------------ */

static int ext_note(struct vol *v, uint64_t start, uint64_t len, uint64_t stream)
{
    int e = ROOM(v->x, v->nx, v->capx);
    if (e) return e;
    v->x[v->nx].start = start; v->x[v->nx].len = len; v->x[v->nx].owner = stream; v->x[v->nx++].refs = 1;
    return HFSP_OK;
}

/* Remet bout a bout les plages d'un flux. Rend la longueur, et celle des trous. */
static int check_extents(struct ck *k, struct vol *v, uint64_t stream, uint64_t size, uint64_t *total, uint64_t *holes)
{
    uint32_t i;
    uint64_t at = 0, bs = k->c.block_size, start = 0, n = 0;
    uint8_t key[16], val[24] = { 0 };
    int e = HFSP_OK, gap = 0;
    *holes = 0;
    for (i = rec_at(v, stream, K_EXTENT, 0, NULL); i < v->sorted && !e; i++) {
        struct rec *r = &v->r[i];
        uint64_t len, b, j, flags;
        if (r->key.id != stream || r->key.type != K_EXTENT) break;
        if (r->st == DEAD) continue;
        if (r->key.num < at) { bad(k, "Fichier %llu : plages de donnees superposees.", (unsigned long long)stream); drop(r); continue; }
        if (r->key.num > at) {
            gap = 1;
            put64(val, r->key.num - at);
            *holes += r->key.num - at;
            e = cat_add(k, v, key, key16(key, stream, K_EXTENT, at), val, 24, 0, FRESH);
            if (e) break;
            r = &v->r[i];
            at = r->key.num;
        }
        len = le64(r->v) & LEN_MASK; b = le64(r->v + 8);
        for (j = 0; b && j < len / bs; j++) {           /* seuls les arbres et les instantanes sont notes a ce stade */
            if (v->keep && getbit(v->keep, b + j)) continue;
            if (getbit(k->use, b + j) || (r->old && (getbit(k->data, b + j) || !getbit(k->disk, b + j) || getbit(k->queue, b + j)))) break;
        }
        if (b && j < len / bs) {
            bad(k, "Fichier %llu : donnees ecrasees.", (unsigned long long)stream);
            e = replace(k, r, r->v, 24);
            if (e) break;
            put64(r->v, len | (le64(r->v) & EXT_AHEAD)); put64(r->v + 8, 0); put64(r->v + 16, 0); b = 0;
        }
        flags = v->f->prealloc && at >= size ? EXT_AHEAD : 0;
        if (v->f->key) flags |= le64(r->v) & EXT_TWEAK;     /* un trou peut l'avoir ou non */
        if ((le64(r->v) & ~LEN_MASK) != flags) {
            bad(k, "Fichier %llu : reserve mal notee.", (unsigned long long)stream);
            e = replace(k, r, r->v, 24);
            if (e) break;
            put64(r->v, len | flags);
        }
        if (!v->f->key && (le64(r->v + 16) & ~CRYPTO_SOFT)) {      /* volume en clair : aucune cle a designer */
            bad(k, "Fichier %llu : cle de chiffrement inconnue.", (unsigned long long)stream);
            e = replace(k, r, r->v, 24);
            if (e) break;
            put64(r->v + 16, 0);
        }
        if (!b) *holes += len;
        else if (n && start + n == b) n += len / bs;
        else { if (n) e = ext_note(v, start, n, stream); start = b; n = len / bs; }
        at += len;
    }
    if (!e && n) e = ext_note(v, start, n, stream);
    if (!e && at < size) {
        uint64_t len = ((size + bs - 1) & ~(bs - 1)) - at;
        gap = 1;
        put64(val, len);
        *holes += len;
        e = cat_add(k, v, key, key16(key, stream, K_EXTENT, at), val, 24, 0, FRESH);
        at += len;
    }
    if (gap) bad(k, "Fichier %llu : une partie des donnees a disparu, remplacee par des zeros.", (unsigned long long)stream);
    *total = at;
    return e;
}

struct use { uint64_t stream, size; uint32_t inf, rec; };       /* rec : attribut, si inf vaut ~0 */
static int use_cmp(const void *a, const void *b)
{
    const struct use *x = a, *y = b;
    if (x->stream != y->stream) return x->stream < y->stream ? -1 : 1;
    return x->inf < y->inf ? -1 : x->inf > y->inf ? 1 : x->rec < y->rec ? -1 : x->rec > y->rec;
}

static int check_streams(struct ck *k, struct vol *v)
{
    struct use *u;
    uint32_t i, j, n = 0, end = v->nr;
    uint64_t bs = k->c.block_size;
    int e = HFSP_OK;
    u = malloc((v->ni + (size_t)v->nr + 1) * sizeof(*u));
    if (!u) return HFSP_E_NOMEM;
    for (i = 0; i < v->ni && !e; i++) {
        struct inf *o = &v->i[i];
        struct rec *r = &v->r[o->rec];
        struct ap_ino in = edit(k, r);
        uint32_t sz, at = ap_field(&in, X_DSTREAM, &sz);
        int file = (o->mode & 0xf000) == 0x8000;
        if (o->stream != o->id && (o->stream >= v->limit || !(o->flags & (I_CLONED | I_EVER_CLONED)))) {
            if (file && stream_has_extents(v, o->stream) && !stream_has_extents(v, o->id)) o->flags |= I_CLONED | I_EVER_CLONED;
            else o->stream = o->id;
            bad(k, "Fichier %llu : numero de flux incoherent.", (unsigned long long)o->id);
            put64(in.v + IN_STREAM, o->stream); put64(in.v + IN_FLAGS, o->flags);
            e = replace(k, r, in.v, in.len);
        }
        if (!e && at && (!file || sz != 40)) {
            bad(k, "Fichier %llu : description des donnees invalide.", (unsigned long long)o->id);
            e = set_field(k, &in, X_DSTREAM, 0, NULL, 0);
            if (!e) e = replace(k, r, in.v, in.len);
            at = 0;
        }
        if (!e && !at && file && stream_has_extents(v, o->stream)) {        /* taille perdue : tout ce qui est reserve */
            uint8_t d[40] = { 0 };
            uint64_t total = 0;
            for (j = rec_at(v, o->stream, K_EXTENT, 0, NULL); j < v->sorted && v->r[j].key.id == o->stream && v->r[j].key.type == K_EXTENT; j++)
                if (v->r[j].st != DEAD) total = v->r[j].key.num + (le64(v->r[j].v) & LEN_MASK);
            bad(k, "Fichier %llu : taille perdue, %llu octets repris.", (unsigned long long)o->id, (unsigned long long)total);
            put64(d, total); put64(d + 8, total); put64(d + 16, v->f->key ? CRYPTO_SOFT : 0);
            in = edit(k, r);
            e = set_field(k, &in, X_DSTREAM, 0x20, d, 40);
            if (!e) e = replace(k, r, in.v, in.len);
            at = ap_field(&in, X_DSTREAM, &sz);
        }
        if (at) { u[n].stream = o->stream; u[n].size = le64(in.v + at); u[n].inf = i; u[n++].rec = o->rec; }
    }
    for (i = 0; i < end && !e; i++) {
        struct rec *r = &v->r[i];
        if (r->key.type != K_XATTR || r->st == DEAD || !(le16(r->v) & 1)) continue;
        u[n].stream = le64(r->v + 4); u[n].size = le64(r->v + 12); u[n].inf = ~0u; u[n++].rec = i;
    }
    if (!e && n) qsort(u, n, sizeof(*u), use_cmp);
    if (v->stale) {                 /* blocs des fichiers dont la description est a jour */
        memset(k->data, 0, (size_t)(k->c.blocks + 7) / 8);
        for (i = 0; i < end; i++) {
            const struct rec *r = &v->r[i];
            uint64_t b, m;
            if (r->key.type != K_EXTENT || r->st == DEAD || r->old) continue;
            for (b = le64(r->v + 8), m = b ? (le64(r->v) & LEN_MASK) / bs : 0; m; m--, b++) k->data[b >> 3] |= (uint8_t)(1 << (b & 7));
        }
    }
    for (i = 0; i < n && !e; i = j) {
        uint64_t size = u[i].size, total, holes;
        uint32_t files = 0, m;
        struct rec *s;
        uint8_t key[8], val[4];
        for (j = i; j < n && u[j].stream == u[i].stream; j++) files += u[j].inf != ~0u;
        /* Une taille absurde ne doit pas etre completee par des zeros. */
        if (size >> 55 || size > (k->c.blocks + 1024) * bs * 1024) { size = 0; for (m = rec_at(v, u[i].stream, K_EXTENT, 0, NULL); m < v->sorted && v->r[m].key.id == u[i].stream && v->r[m].key.type == K_EXTENT; m++) if (v->r[m].st != DEAD) size = v->r[m].key.num + (le64(v->r[m].v) & LEN_MASK); }
        e = check_extents(k, v, u[i].stream, size, &total, &holes);
        for (m = i; m < j && !e; m++) {
            struct rec *r = &v->r[u[m].rec];
            if (u[m].inf == ~0u) {
                if (files || m > i) { bad(k, "Attribut \"%s\" : donnees partagees avec un autre objet, attribut retire.", r->key.name); drop(r); continue; }
                if (le64(r->v + 12) == size && le64(r->v + 20) == total && (v->f->key || !(le64(r->v + 28) & ~CRYPTO_SOFT))) continue;
                bad(k, "Attribut \"%s\" : taille incoherente.", r->key.name);
                e = replace(k, r, r->v, r->vlen);
                if (!e) { put64(r->v + 12, size); put64(r->v + 20, total); if (!v->f->key) put64(r->v + 28, 0); }
            } else {
                struct inf *o = &v->i[u[m].inf];
                struct ap_ino in = edit(k, r);
                uint32_t sz, at = ap_field(&in, X_DSTREAM, &sz), sp;
                uint64_t fl = le64(in.v + IN_FLAGS), was;
                int hidden = o->first != ~0u && v->r[o->first].key.id == 3, wrong = 0;
                if (le64(in.v + at) != size || le64(in.v + at + 8) != total) { wrong = 1; put64(in.v + at, size); put64(in.v + at + 8, total); }
                if (!v->f->key && (le64(in.v + at + 16) & ~CRYPTO_SOFT)) { wrong = 1; put64(in.v + at + 16, 0); }
                if (files > 1 && !(fl & (I_CLONED | I_EVER_CLONED))) { wrong = 1; fl |= I_CLONED | I_EVER_CLONED; }
                sp = ap_field(&in, X_SPARSE, &sz);
                was = sp && sz == 8 ? le64(in.v + sp) : 0;
                if (!hidden && was != holes) {
                    uint8_t b[8];
                    wrong = 1;
                    put64(b, holes);
                    e = set_field(k, &in, X_SPARSE, 0x28, holes ? b : NULL, 8);
                    fl = holes ? fl | I_SPARSE : fl & ~I_SPARSE;
                }
                put64(in.v + IN_FLAGS, fl);
                if (!wrong || e) continue;
                bad(k, "Fichier %llu : taille ou place occupee incoherente.", (unsigned long long)o->id);
                e = replace(k, r, in.v, in.len);
            }
        }
        if (e) break;
        s = rec_find(v, u[i].stream, K_DSTREAM, 0, NULL);
        put32(val, files);
        if (!files) { if (s) { bad(k, "Flux %llu : compte inutile.", (unsigned long long)u[i].stream); drop(s); } }
        else if (!s) { bad(k, "Flux %llu : nombre d'utilisateurs absent.", (unsigned long long)u[i].stream); e = cat_add(k, v, key, key8(key, u[i].stream, K_DSTREAM), val, 4, 0, FRESH); }
        else if (le32(s->v) != files) { bad(k, "Flux %llu : nombre d'utilisateurs incoherent.", (unsigned long long)u[i].stream); e = replace(k, s, val, 4); }
    }
    for (i = 0; i < end && !e; i++) {
        struct rec *r = &v->r[i];
        struct use want, *f;
        uint32_t lo = 0, hi = n;
        if (r->st == DEAD || (r->key.type != K_DSTREAM && r->key.type != K_EXTENT)) continue;
        (void)want;
        while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (u[mid].stream < r->key.id) lo = mid + 1; else hi = mid; }
        f = lo < n && u[lo].stream == r->key.id ? &u[lo] : NULL;
        if (!f) { bad(k, "Flux %llu : sans fichier, retire.", (unsigned long long)r->key.id); drop(r); }
    }
    free(u);
    return e ? e : refresh(v);
}

/* Drapeaux d'un inode qui repetent ce que disent ses autres enregistrements. */
static int check_flags(struct ck *k, struct vol *v)
{
    uint32_t i, again, turn;
    int e = HFSP_OK;
    for (i = 0; i < v->ni && !e; i++) {
        struct inf *o = &v->i[i];
        struct rec *r = &v->r[o->rec];
        struct ap_ino in = edit(k, r);
        uint64_t f = le64(in.v + IN_FLAGS), g = f;
        uint32_t sz, bsd = le32(in.v + IN_BSD), b = bsd;
        g = (g & ~(F_RSRC | I_NO_RSRC)) | (o->xattrs & XA_RSRC ? F_RSRC : I_NO_RSRC);
        g = o->xattrs & XA_SEC ? g | F_SECURITY : g & ~F_SECURITY;
        g = o->xattrs & XA_FINDER || ap_field(&in, 7, &sz) ? g | F_FINDER : g & ~F_FINDER;
        g = ap_field(&in, X_SPARSE, &sz) ? g | I_SPARSE : g & ~I_SPARSE;
        g = ap_field(&in, 15, &sz) ? g | 0x2000000 : g & ~0x2000000ull;
        g &= ~I_CUTTING;        /* une reduction interrompue : les plages sont deja controlees */
        if (!is_dir(o)) {
            g &= ~(I_DIRSTATS | F_ORIGIN);
            if (ap_field(&in, X_DIRSTATS, &sz)) e = set_field(k, &in, X_DIRSTATS, 0, NULL, 0);
        }
        if ((g & I_CLONED) && !(g & I_EVER_CLONED) && !(f & I_CLONED)) g |= I_EVER_CLONED;
        /* Compresse. Sans l'attribut mais avec des ressources, le contenu se retrouve peut-etre : voir pack_check.c. Un attribut sans la
         * marque ne compte que si le fichier n'a pas de contenu ordinaire. */
        if (!(o->xattrs & XA_CMP)) { if (!(o->xattrs & XA_RSRC)) b &= ~0x20u; }
        else { uint32_t at = ap_field(&in, X_DSTREAM, &sz); if (!at || !le64(in.v + at)) b |= 0x20; }
        if (in.len == r->vlen && g == f && b == bsd && !le16(in.v + 82) && ((f & F_LONGSIZE) || !le64(in.v + 84))) continue;
        bad(k, "Fichier %llu : indicateurs incoherents.", (unsigned long long)o->id);
        put64(in.v + IN_FLAGS, g); put32(in.v + IN_BSD, b); put16(in.v + 82, 0);
        if (!(f & F_LONGSIZE)) put64(in.v + 84, 0);
        e = replace(k, r, in.v, in.len);
    }
    /* Statistiques de dossiers : un dossier suit son parent. */
    for (turn = 0, again = 1; again && turn < 200 && !e; turn++) {
        if (!turn) for (i = 0, again = 0; i < v->nr; i++) if (v->r[i].key.type == K_DIRSTATS && v->r[i].st != DEAD) { again = 1; break; }
        if (!turn && !again) for (i = 0; i < v->ni; i++) if (le64(v->r[v->i[i].rec].v + IN_FLAGS) & I_DIRSTATS) { again = 1; break; }
        if (!again) break;
        for (i = 0, again = 0; i < v->ni && !e; i++) {
            const struct inf *o = &v->i[i], *up;
            struct rec *r = &v->r[o->rec];
            struct ap_ino in, pin;
            uint32_t sz, at;
            uint64_t f, mine, his = 0, want;
            uint8_t b[8];
            if (!is_dir(o)) continue;
            in = edit(k, r); f = le64(in.v + IN_FLAGS);
            at = ap_field(&in, X_DIRSTATS, &sz); mine = at && sz == 8 ? le64(in.v + at) : 0;
            up = inf_find(v, le64(in.v + IN_PARENT));
            if (up && o->id != 2 && !(o->first != ~0u && v->r[o->first].key.id == 3)) {
                pin = as_ino(&v->r[up->rec]);
                at = ap_field(&pin, X_DIRSTATS, &sz); his = at && sz == 8 ? le64(pin.v + at) : 0;
            }
            want = his ? his : f & F_ORIGIN ? mine : 0;
            if (want && !rec_find(v, want, K_DIRSTATS, 0, NULL)) want = his && want == his ? his : 0;
            if (want == mine && !(f & I_DIRSTATS) == !want) continue;
            if (his && (f & F_ORIGIN)) continue;            /* origine imbriquee : inconnu, laisse tel quel */
            bad(k, "Dossier %llu : statistiques incoherentes.", (unsigned long long)o->id);
            again = 1;
            put64(b, want);
            put64(in.v + IN_FLAGS, want ? f | I_DIRSTATS : f & ~(I_DIRSTATS | F_ORIGIN));
            e = set_field(k, &in, X_DIRSTATS, 0x22, want ? b : NULL, 8);
            if (!e) e = replace(k, r, in.v, in.len);
        }
    }
    for (i = 0; i < v->nr && !e; i++) {
        struct rec *s = &v->r[i];
        uint64_t kids = 0, size = 0;
        uint32_t j, sz, at;
        int origin = 0;
        if (s->key.type != K_DIRSTATS || s->st == DEAD) continue;
        for (j = 0; j < v->ni; j++) {
            const struct inf *o = &v->i[j];
            const struct rec *r = &v->r[o->rec];
            struct ap_ino in = as_ino(r);
            if (o->first != ~0u && v->r[o->first].key.id == 3) continue;
            if (is_dir(o)) {
                at = ap_field(&in, X_DIRSTATS, &sz);
                if (at && le64(in.v + at) == s->key.id) { kids += o->kids; if (le64(in.v + IN_FLAGS) & F_ORIGIN) origin = 1; }
            } else if ((at = ap_field(&in, X_DSTREAM, &sz)) != 0) {
                const struct inf *up = inf_find(v, le64(in.v + IN_PARENT));
                struct ap_ino pin;
                uint32_t pat;
                if (!up) continue;
                pin = as_ino(&v->r[up->rec]);
                pat = ap_field(&pin, X_DIRSTATS, &sz);
                if (pat && le64(pin.v + pat) == s->key.id) size += le64(in.v + at);
            }
        }
        if (!origin) { bad(k, "Statistiques %llu : sans dossier, retirees.", (unsigned long long)s->key.id); drop(s); continue; }
        if (le64(s->v + 16) || (le64(s->v) == kids && le64(s->v + 8) == size)) continue;
        bad(k, "Statistiques du dossier %llu : totaux incoherents.", (unsigned long long)s->key.id);
        e = replace(k, s, s->v, 32);
        if (!e) { put64(s->v, kids); put64(s->v + 8, size); }
    }
    return e;
}

static int phys_cmp(const void *a, const void *b)
{
    const struct phys *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return x->owner < y->owner ? -1 : x->owner > y->owner;
}

/* v->x : une plage par utilisateur -> plages disjointes avec leur nombre d'utilisateurs. */
static int count_refs(struct vol *v)
{
    struct phys *in = v->x, *act = NULL, *out = NULL;
    uint32_t n = v->nx, i = 0, j, na = 0, capa = 0, no = 0, capo = 0;
    uint64_t at = 0;
    int e = HFSP_OK;
    if (n) qsort(in, n, sizeof(*in), phys_cmp);
    while ((i < n || na) && !e) {
        uint64_t to = i < n ? in[i].start : ~0ull;
        uint32_t refs = 0, m;
        if (!na) at = to;
        while (i < n && in[i].start == at) { e = ROOM(act, na, capa); if (e) goto out; act[na++] = in[i++]; }
        to = i < n ? in[i].start : ~0ull;
        for (j = 0; j < na; j++) if (act[j].start + act[j].len < to) to = act[j].start + act[j].len;
        for (j = 0; j < na; j++) { for (m = 0; m < j && act[m].owner != act[j].owner; m++) {} refs += m == j; }   /* un flux ne compte qu'une fois */
        if (no && out[no - 1].start + out[no - 1].len == at && out[no - 1].refs == refs && out[no - 1].owner == act[0].owner) out[no - 1].len += to - at;
        else {
            e = ROOM(out, no, capo);
            if (e) goto out;
            out[no].start = at; out[no].len = to - at; out[no].owner = act[0].owner; out[no++].refs = refs;
        }
        for (j = m = 0; j < na; j++) if (act[j].start + act[j].len > to) act[m++] = act[j];
        na = m; at = to;
    }
out:
    free(act); free(v->x);
    v->x = out; v->nx = no; v->capx = capo;
    return e;
}

/* L'arbre des plages dit-il la meme chose, quel que soit le decoupage ? */
static int refs_equal(const struct vol *v)
{
    uint32_t i = 0, j = 0;
    uint64_t a = 0, b = 0;
    for (; j < v->np; j++) if (v->p[j].owner != NOBODY && (v->p[j].owner < ID_MIN || v->p[j].owner >= v->next_id)) return 0;
    j = 0;
    while (i < v->nx && j < v->np) {
        const struct phys *x = &v->x[i], *p = &v->p[j];
        uint64_t n = x->len - a < p->len - b ? x->len - a : p->len - b;
        if (x->start + a != p->start + b || x->refs != p->refs || (x->owner == NOBODY) != (p->owner == NOBODY)) return 0;
        a += n; b += n;
        if (a == x->len) { i++; a = 0; }
        if (b == p->len) { j++; b = 0; }
    }
    return i == v->nx && j == v->np;
}

/* ---- instantanes ----------------------------------------------------------------------- */

/*
 * Un instantane garde une version ancienne du catalogue et des donnees. Rien de ce qu'il designe n'est jamais
 * reecrit, rendu ni retire ici. Il faut donc savoir exactement ce qu'il garde : si la liste des instantanes, leur
 * table des objets ou leurs listes de blocs sont abimees, le volume n'est que controle.
 */
static void give_up(struct ck *k, struct vol *v)
{
    k->ro = 1;
    if (v->f->ro) return;
    bad(k, "Description des instantanes abimee : ce volume n'est pas repare, pour ne pas les abimer.");
    v->f->ro = HFSP_E_READONLY;
    k->partial = 1; k->r->skipped++;
}

static int snap_cmp(const void *a, const void *b)
{ uint64_t x = ((const struct snap *)a)->xid, y = ((const struct snap *)b)->xid; return x < y ? -1 : x > y; }

static int snap_leaf(struct ck *k, struct vol *v, const struct ap_rec *r, const struct ap_key *key, uint64_t xid)
{
    struct snap *s;
    uint64_t id;
    uint32_t n;
    int e;
    (void)xid; (void)key;                   /* arbre lu sans controle d'ordre : cle non decodee */
    id = r->klen >= 8 ? le64(r->k) : 0;
    if (id >> 60 == K_SNAPNAME) return HFSP_OK;
    if (id >> 60 != 1 || r->vlen < 51) { v->badsnaps = 1; return HFSP_OK; }
    e = room((void **)&v->s, v->ns, &v->caps, sizeof(*v->s));
    if (e) return e;
    s = &v->s[v->ns++];
    memset(s, 0, sizeof(*s));
    s->xid = id & ID_MASK; s->ext = le64(r->v); s->super = le64(r->v + 8);
    for (n = 0; n < sizeof(s->name) - 1 && 50 + n < r->vlen && r->v[50 + n]; n++) s->name[n] = r->v[50 + n] < 32 ? '?' : r->v[50 + n];
    (void)k;
    return HFSP_OK;
}

/* Arbre des instantanes dans la table des objets : leurs transactions, qui doivent etre celles de la liste. */
static int omap_snaps(struct ck *k, struct vol *v, uint64_t ref, uint32_t level, uint32_t *at)
{
    struct apfs_ct *c = &k->c;
    const uint8_t *b;
    uint8_t *d;
    uint32_t i, n, toc, keys, end;
    int e = ap_block(c, ref, level == ~0u ? T_BTREE : T_BTNODE, &b), root = level == ~0u;
    if (e) return e;
    if (le32(b + 28) != 19 || !(le16(b + 32) & N_FIXED) || !(le16(b + 32) & N_ROOT) != !root || (!root && le16(b + 34) != level) || !use(k, ref, 1)) return HFSP_E_CORRUPT;
    v->used++;
    d = malloc(c->block_size);
    if (!d) return HFSP_E_NOMEM;
    memcpy(d, b, c->block_size);
    level = le16(d + 34); n = le32(d + 36);
    toc = NODE_HEAD + le16(d + 40); keys = toc + le16(d + 42); end = c->block_size - (root ? NODE_FOOT : 0);
    if (level > 8 || keys > end || n > (keys - toc) / 4) e = HFSP_E_CORRUPT;
    for (i = 0; i < n && !e; i++) {
        uint32_t ko = keys + le16(d + toc + 4 * i), vo = le16(d + toc + 4 * i + 2);
        if (ko + 8 > end || vo > end - keys || vo < (level ? 8u : 16u)) { e = HFSP_E_CORRUPT; break; }
        if (level) { e = omap_snaps(k, v, le64(d + end - vo), level - 1, at); continue; }
        if (*at >= v->ns || v->s[*at].xid != le64(d + ko) || le32(d + end - vo)) { e = HFSP_E_CORRUPT; break; }
        ++*at;
    }
    free(d);
    return e;
}

/* v->b : plages de chaque arbre d'instantane -> plages disjointes avec la somme de leurs comptes. */
static int sum_base(struct vol *v)
{
    struct phys *in = v->b, *act = NULL, *out = NULL;
    uint32_t n = v->nb, i = 0, j, na = 0, capa = 0, no = 0, capo = 0;
    uint64_t at = 0;
    int e = HFSP_OK;
    if (n) qsort(in, n, sizeof(*in), phys_cmp);
    while ((i < n || na) && !e) {
        uint64_t to, owner = NOBODY;
        uint32_t refs = 0, m, born = 0;
        if (!na) at = in[i].start;
        while (i < n && in[i].start == at) { e = ROOM(act, na, capa); if (e) goto out; act[na++] = in[i++]; }
        to = i < n ? in[i].start : ~0ull;
        for (j = 0; j < na; j++) {
            if (act[j].start + act[j].len < to) to = act[j].start + act[j].len;
            refs += act[j].refs;
            if (act[j].owner != NOBODY) { owner = act[j].owner; born++; }
        }
        if (born != 1 || refs >> 31) { e = HFSP_E_CORRUPT; goto out; }
        e = ROOM(out, no, capo);
        if (e) goto out;
        out[no].start = at; out[no].len = to - at; out[no].owner = owner; out[no++].refs = refs;
        for (j = m = 0; j < na; j++) if (act[j].start + act[j].len > to) act[m++] = act[j];
        na = m; at = to;
    }
out:
    free(act); free(v->b);
    v->b = out; v->nb = no; v->capb = capo;
    return e;
}

/* v->x, utilisateurs actuels de chaque plage -> ce que doit dire l'arbre courant, qui ne note que l'ecart avec les instantanes. */
static int less_base(struct vol *v)
{
    struct phys *x = v->x, *b = v->b, *out = NULL;
    uint32_t i = 0, j = 0, no = 0, capo = 0;
    uint64_t at = 0;
    int e = HFSP_OK;
    while (i < v->nx || j < v->nb) {
        uint64_t to = ~0ull, owner = NOBODY;
        uint32_t refs = 0;
        int inx, inb;
        if (i < v->nx && at >= x[i].start + x[i].len) { i++; continue; }
        if (j < v->nb && at >= b[j].start + b[j].len) { j++; continue; }
        inx = i < v->nx && at >= x[i].start; inb = j < v->nb && at >= b[j].start;
        if (i < v->nx) to = inx ? x[i].start + x[i].len : x[i].start;
        if (j < v->nb) { uint64_t t = inb ? b[j].start + b[j].len : b[j].start; if (t < to) to = t; }
        if (inx) { refs = x[i].refs; owner = x[i].owner; }
        if (inb) { refs -= b[j].refs; owner = NOBODY; }
        if (refs) {
            if (no && out[no - 1].start + out[no - 1].len == at && out[no - 1].refs == refs && out[no - 1].owner == owner) out[no - 1].len += to - at;
            else {
                e = ROOM(out, no, capo);
                if (e) { free(out); return e; }
                out[no].start = at; out[no].len = to - at; out[no].owner = owner; out[no++].refs = refs;
            }
        }
        at = to;
    }
    free(v->x);
    v->x = out; v->nx = no; v->capx = capo;
    return HFSP_OK;
}

/* Lit le catalogue vu par un instantane. Ce qu'il designe est note comme utilise, meme si aucune liste ne le dit. */
static int snap_walk(struct ck *k, struct vol *v, const struct ap_tree *t, uint64_t xid, uint64_t ref, uint32_t level, int root, int *broken)
{
    struct apfs_ct *c = &k->c;
    struct obj *o = obj_at(v, ref, xid);
    const uint8_t *n;
    uint8_t *d;
    uint32_t i, cnt;
    int e;
    if (!o) { *broken = 1; return HFSP_OK; }
    if (o->kept && !level) return HFSP_OK;          /* feuille deja lue pour un autre instantane */
    o->kept = 1;
    e = ap_node(c, t, ref, level, root, &n);
    if (e == HFSP_E_CORRUPT || e == HFSP_E_UNSUPPORTED || e == HFSP_E_NOTFOUND) { *broken = 1; return HFSP_OK; }
    if (e) return e;
    d = malloc(c->block_size);
    if (!d) return HFSP_E_NOMEM;
    memcpy(d, n, c->block_size);
    level = le16(d + 34); cnt = le32(d + 36);
    for (i = 0; i < cnt && !e; i++) {
        struct ap_rec r;
        struct ap_key key;
        if (ap_node_rec(c, t, d, i, &r) || ap_read_key(t, r.k, r.klen, &key)) { *broken = 1; continue; }
        if (level) e = snap_walk(k, v, t, xid, le64(r.v), level - 1, 0, broken);
        else if (key.type == K_EXTENT && r.vlen >= 24 && le64(r.v + 8)) keep(k, v, le64(r.v + 8), (le64(r.v) & LEN_MASK) / c->block_size);
    }
    free(d);
    return e;
}

static int examine_snaps(struct ck *k, struct vol *v)
{
    struct apfs_ct *c = &k->c;
    struct apfs_fs *f = v->f, view;
    struct ap_tree sn = { AP_EXT, f, &f->snaps };
    struct walk w;
    const uint8_t *b;
    uint64_t tree;
    uint32_t i, j, n = 0;
    int e;
    memset(&w, 0, sizeof(w)); w.free_order = 1; w.leaf = snap_leaf;
    if (!f->snaps) { give_up(k, v); return HFSP_OK; }
    v->keep = calloc(1, (size_t)(c->blocks + 7) / 8);
    if (!v->keep) return HFSP_E_NOMEM;
    e = walk(k, v, &sn, f->snaps, ~0u, 1, &w);
    if (e) return e;
    v->used += w.nodes;
    if (v->ns) qsort(v->s, v->ns, sizeof(*v->s), snap_cmp);
    if (w.bad || v->badsnaps || v->ns != f->nsnap || !v->ns || v->s[v->ns - 1].xid != f->snap) goto lost;
    e = ap_block(c, f->s.omap_obj, T_OMAP, &b);
    if (e) goto out;
    tree = le64(b + 56);
    e = omap_snaps(k, v, tree, ~0u, &n);
    if (e) goto out;
    if (n != v->ns) goto lost;
    v->base = 1;
    for (i = 0; i < v->ns; i++) {
        struct ap_tree ext = { AP_EXT, f, &v->s[i].ext };
        if (i && v->s[i].xid == v->s[i - 1].xid) goto lost;
        e = ap_block(c, v->s[i].super, T_FS, &b);
        if (e) goto out;
        if (le32(b + 32) != 0x42535041 || !use(k, v->s[i].super, 1)) goto lost;
        v->s[i].root = le64(b + 136);
        memset(&w, 0, sizeof(w)); w.leaf = ext_leaf;
        e = walk(k, v, &ext, v->s[i].ext, ~0u, 1, &w);
        if (e) return e;
        if (w.bad || v->badext) goto lost;
        v->used += w.nodes;
    }
    v->base = 0;
    e = sum_base(v);
    if (e) goto out;
    for (i = 0; i < v->ns; i++) {
        struct ap_tree cat = { AP_CAT, &view, &v->s[i].root };
        struct apfs_where *m = malloc((v->no + 1) * sizeof(*m));
        int broken = 0, was = k->ro;
        if (!m) return HFSP_E_NOMEM;
        view = *f; view.map = m; view.nmap = 0; view.root = v->s[i].root;
        for (j = 0; j < v->no; j++) {
            const struct obj *o = &v->o[j];
            if (o->xid > v->s[i].xid || (j + 1 < v->no && o[1].oid == o->oid && o[1].xid <= v->s[i].xid) || o->dead) continue;
            m[view.nmap].oid = o->oid; m[view.nmap].block = o->block; m[view.nmap++].xid = o->xid;
        }
        e = snap_walk(k, v, &cat, v->s[i].xid, view.root, ~0u, 1, &broken);
        free(m);
        if (e) return e;
        if (!broken) continue;
        k->ro = 1;                          /* rien a corriger : ces blocs ne bougent pas */
        bad(k, "Instantane \"%s\" : une partie est illisible. Il est laisse tel quel.", (const char *)v->s[i].name);
        k->ro = (uint8_t)was;
        k->partial = 1;                     /* ce qu'il garde n'est pas connu en entier : aucun bloc n'est rendu */
    }
    v->whole = 1;
    return HFSP_OK;
out:
    if (e != HFSP_E_CORRUPT && e != HFSP_E_UNSUPPORTED) return e;
lost:
    v->base = 0; v->badext = v->badsnaps = 0;
    give_up(k, v);
    return HFSP_OK;
}

/* Catalogue actuel illisible en partie : relu avec les versions precedentes de ses noeuds, pour etre refait a neuf. */
static int reread(struct ck *k, struct vol *v)
{
    struct apfs_ct *c = &k->c;
    struct apfs_fs *f = v->f;
    struct ap_tree cat = ap_cat(f);
    uint8_t *hold = k->use;
    struct walk w;
    uint32_t i, n;
    int e;
    k->use = calloc(1, c->w ? (size_t)c->w->nchunks * c->block_size : (size_t)(c->blocks + 7) / 8);
    if (!k->use) { k->use = hold; return HFSP_E_NOMEM; }
    v->live = v->o; v->nlive = v->no;
    v->o = NULL; v->no = v->capo = v->nr = 0;
    e = rescue(c, f, 0);
    if (e == HFSP_E_CORRUPT) e = HFSP_OK;
    if (!e) {
        for (i = n = 0; i < f->nmap; i++) if (is_live(v, f->map[i].oid, 0)) f->map[n++] = f->map[i];      /* sans ce qui ne sert plus qu'a un instantane */
        f->nmap = n;
        memset(&w, 0, sizeof(w)); w.leaf = cat_leaf;
        e = walk(k, v, &cat, f->root, ~0u, 1, &w);
        if (!e && w.bad) e = salvage(k, v);
    }
    if (f->map) c->ops->free(c->ctx, f->map);
    f->map = NULL; f->nmap = 0;
    free(k->use); free(v->o);
    k->use = hold;
    v->o = v->live; v->no = v->capo = v->nlive;
    v->live = NULL; v->nlive = 0;
    v->badcat = 1;
    return e;
}

/* ---- un volume ------------------------------------------------------------------------ */

static int examine_trees(struct ck *k, struct vol *v)
{
    struct apfs_ct *c = &k->c;
    struct apfs_fs *f = v->f;
    struct ap_tree om = ap_omap(c, f), cat = ap_cat(f), ext = ap_ext(f);
    struct walk w;
    uint64_t before;
    uint32_t i;
    size_t bytes = (size_t)(c->blocks + 7) / 8;
    int e, again = 0;
    memcpy(k->data, k->use, bytes);
    v->whole = !f->nsnap;
retry:
    if (!f->map) {
        const uint8_t *b;
        memset(&w, 0, sizeof(w)); w.leaf = omap_leaf;
        e = ap_block(c, f->s.omap_obj, T_OMAP, &b);
        if (!e) e = walk(k, v, &om, f->s.omap, ~0u, 1, &w);
        if (e && e != HFSP_E_CORRUPT) return e;
        if ((e || w.bad || v->oddmap) && f->snap) give_up(k, v);
        if ((e || w.bad) && k->ro) { v->badomap = 1; }
        else if (e || w.bad || v->oddmap) {
            v->no = 0;
            e = rescue(c, f, 0);
            if (e == HFSP_E_CORRUPT) e = HFSP_OK;
            if (e) return e;
        } else {
            v->used = 1 + w.nodes;
            if (!use(k, f->s.omap_obj, 1)) v->badomap = 1;
            for (i = 0; i < v->no; i++) {
                if (v->o[i].dead) continue;
                if (v->o[i].block >= c->blocks) { if (f->snap) give_up(k, v); v->o[i].seen = 1; continue; }
                if (i && v->o[i - 1].block == v->o[i].block) continue;
                (void)use(k, v->o[i].block, 1);
                v->used++;
            }
        }
    }
    if (f->map) v->badomap = 1;
    if (f->snap && !k->ro) { e = examine_snaps(k, v); if (e) return e; }
    memset(&w, 0, sizeof(w)); w.leaf = cat_leaf;
    e = walk(k, v, &cat, f->root, ~0u, 1, &w);
    if (e) return e;
    if (w.bad && f->snap && v->whole && !k->ro) {
        bad(k, "Catalogue du volume abime.");
        e = reread(k, v);
        if (e) return e;
        goto extents;
    }
    if (w.bad && !f->map && !k->ro && c->w) {      /* un noeud illisible a peut-etre une version precedente */
        memcpy(k->use, k->data, bytes);
        v->nr = v->no = 0; again = 1;
        e = rescue(c, f, 0);
        if (e && e != HFSP_E_CORRUPT) return e;
        if (!e) goto retry;
    }
    if (v->badomap && !again) bad(k, "Table des objets du volume illisible.");
    if (again && !w.bad) bad(k, "Catalogue du volume abime : version precedente des parties illisibles reprise.");
    if (w.bad) {
        v->badcat = 1;
        bad(k, "Catalogue du volume abime.");
        e = salvage(k, v);
        if (e) return e;
        if (f->map && v->no) qsort(v->o, v->no, sizeof(*v->o), obj_cmp);
    } else if (!k->ro && !f->map) {
        uint32_t n = 0;
        for (i = 0; i < v->no; i++) {
            if (v->o[i].kept || (f->snap && v->o[i].xid <= f->snap)) v->o[i].seen = 1;
            n += !v->o[i].seen;
        }
        if (n) bad(k, "%u blocs de l'ancien catalogue encore reserves.", n);
    }
    if (f->map) v->used = 1 + v->no;
extents:
    memset(&w, 0, sizeof(w)); w.leaf = ext_leaf;
    e = walk(k, v, &ext, f->s.ext, ~0u, 1, &w);
    if (e) return e;
    if (w.bad) v->badext = 1;
    v->used += w.nodes;
    if (f->snap) return HFSP_OK;
    memset(&w, 0, sizeof(w)); w.free_order = 1;
    before = f->snaps;
    if (f->snaps) {
        struct ap_tree sn = { AP_EXT, f, &before };
        e = walk(k, v, &sn, f->snaps, ~0u, 1, &w);
        if (e) return e;
        v->used += w.nodes;
    }
    if (w.bad || !f->snaps) { v->badsnaps = 1; bad(k, "Liste des instantanes illisible."); }
    return HFSP_OK;
}

static uint64_t higher(const struct vol *v, uint64_t max, uint64_t id) { return id > max && id < v->limit ? id : max; }

static int examine_files(struct ck *k, struct vol *v)
{
    struct apfs_fs *f = v->f;
    uint32_t i;
    uint64_t max = ID_MIN - 1, clash = 0;
    int e;
    v->next_id = f->s.next_id;
    v->limit = v->next_id < 1ull << 48 ? v->next_id + (1ull << 32) : 1ull << 56;
    for (i = 0; i < v->nr; i++) {
        const struct rec *r = &v->r[i];
        if (r->key.type == K_PHYS || r->key.id >= v->limit) continue;
        if (r->key.id > max) max = r->key.id;
        if (r->key.type == K_INODE && r->vlen >= IN_FIELDS) max = higher(v, max, le64(r->v + IN_STREAM));
        if (r->key.type == K_SIBLING) max = higher(v, max, r->key.num);
        if (r->key.type == K_XATTR && r->vlen == 52 && (le16(r->v) & 1)) max = higher(v, max, le64(r->v + 4));
    }
    if (v->next_id <= max) { v->next_id = max + 1; v->count = 1; bad(k, "Prochain numero de fichier incoherent."); }
    e = refresh(v);
    if (!e) e = check_records(k, v);
    if (!e) e = check_missing(k, v);
    if (!e) e = check_tree(k, v);
    if (!e) e = check_links(k, v);
    if (!e) e = check_streams(k, v);
    if (!e) e = check_flags(k, v);
    if (!e) e = count_refs(v);
    if (!e && v->whole && f->snap) e = less_base(v);
    if (e) return e;
    if (v->whole && (v->badext || !refs_equal(v))) { if (!v->badext || v->nx || v->np) bad(k, "Liste des blocs de fichiers incoherente."); else bad(k, "Liste des blocs de fichiers illisible."); v->badext = 1; }
    for (i = 0; i < v->nx; i++) {
        if (v->x[i].owner == NOBODY) continue;          /* deja compte avec les instantanes */
        if (!use(k, v->x[i].start, v->x[i].len) && v->whole) clash++;
        v->used += v->x[i].len;
    }
    if (clash) say(k, "Attention : %llu plages de fichiers servent aussi a un autre volume.", (unsigned long long)clash);
    for (i = 0; i < v->ni; i++) {
        const struct inf *o = &v->i[i];
        if (o->first != ~0u && v->r[o->first].key.id == 3) continue;
        switch (o->mode & 0xf000) {
        case 0x8000: v->files++; break;
        case 0x4000: if (o->id >= ID_MIN) v->dirs++; break;
        case 0xa000: v->links++; break;
        default: v->others++;
        }
    }
    if (v->files != f->s.files || v->dirs != f->s.dirs || v->links != f->s.links || v->others != f->s.others || f->s.freed > f->s.alloced) {
        bad(k, "Nombre de fichiers ou de dossiers du volume incoherent.");
        v->count = 1;
    }
    if (v->whole && v->used != f->s.used) { bad(k, "Espace occupe du volume incoherent : %llu blocs au lieu de %llu.", (unsigned long long)f->s.used, (unsigned long long)v->used); v->count = 1; }
    k->r->files += (uint32_t)(v->files + v->links + v->others); k->r->folders += (uint32_t)v->dirs;
    for (i = 0; i < v->nr; i++) if (v->r[i].st != SAME) break;
    v->fix = i < v->nr || v->badcat || v->badext || v->badomap || v->badsnaps;
    if (v->fix) k->trees = 1;
    return HFSP_OK;
}

/* ---- espace ------------------------------------------------------------------------------ */

static int load_space(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    struct apfs_w *w = c->w;
    uint32_t i;
    for (i = 0; i < w->nchunks; i++) {
        const struct ap_chunk *h = &w->chunk[i];
        int e = h->bitmap ? c->ops->read(c->ctx, h->bitmap * c->block_size, k->disk + (size_t)i * c->block_size, c->block_size) : HFSP_OK;
        if (e) return e;
        if (h->count < w->bpc) for (e = (int)h->count; e < (int)w->bpc; e++) k->disk[(size_t)i * c->block_size + (e >> 3)] &= (uint8_t)~(1 << (e & 7));
    }
    for (i = 0; i < w->fq[1].n; i++) {
        uint64_t b = w->fq[1].r[i].start, n = w->fq[1].r[i].len;
        for (; n; n--, b++) k->queue[b >> 3] |= (uint8_t)(1 << (b & 7));
    }
    return HFSP_OK;
}

static void ip_wanted(struct ck *k, uint8_t *m)
{
    struct apfs_w *w = k->c.w;
    uint32_t i;
    uint64_t n;
#define IPSET(b) do { if ((b) >= w->ipbase && (b) - w->ipbase < w->ipblocks) m[((b) - w->ipbase) >> 3] |= (uint8_t)(1 << (((b) - w->ipbase) & 7)); } while (0)
    for (i = 0; i < w->nchunks; i++) if (w->chunk[i].bitmap) IPSET(w->chunk[i].bitmap);
    for (i = 0; i < w->ncibs; i++) IPSET(le64(w->sm + le32(w->sm + 80) + 8 * i));
    for (i = 0; i < w->fq[0].n; i++) for (n = 0; n < w->fq[0].r[i].len; n++) IPSET(w->fq[0].r[i].start + n);
#undef IPSET
}

static int popcount8(uint8_t b) { int n = 0; for (; b; b &= (uint8_t)(b - 1)) n++; return n; }

static int examine_space(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    struct apfs_w *w = c->w;
    uint64_t miss = 0, leak = 0, both = 0, i, bytes = (c->blocks + 7) / 8;
    uint32_t counts = w->odd, j;
    size_t ipb = (size_t)w->ipmaps * c->block_size;
    uint8_t *ip;
    for (i = 0; i < bytes; i++) {
        uint8_t u = k->use[i], q = k->queue[i], d = k->disk[i];
        if (d == (u | q) && !(u & q)) continue;
        miss += (uint64_t)popcount8((uint8_t)((u | q) & ~d)); leak += (uint64_t)popcount8((uint8_t)(d & ~(u | q))); both += (uint64_t)popcount8(u & q);
    }
    for (j = 0; j < w->nchunks; j++) {
        uint32_t n = w->chunk[j].count, x;
        for (x = 0; x < c->block_size; x++) n -= (uint32_t)popcount8(k->disk[(size_t)j * c->block_size + x]);
        if (n != w->chunk[j].free || w->chunk[j].lost) counts = 1;
    }
    ip = calloc(1, ipb);
    if (!ip) return HFSP_E_NOMEM;
    ip_wanted(k, ip);
    if (memcmp(ip, w->ipmap, ipb)) { bad(k, "Carte interne de l'espace libre incoherente."); k->space = 1; }
    free(ip);
    if (counts) { bad(k, "Comptes de l'espace libre incoherents."); k->space = 1; }
    if (miss) { bad(k, "%llu blocs utilises mais notes libres.", (unsigned long long)miss); k->space = 1; }
    if (both) { bad(k, "%llu blocs utilises mais en attente d'etre rendus.", (unsigned long long)both); k->space = 1; }
    for (j = 0; j < w->nchunks; j++) if (w->chunk[j].lost) miss = 1;
    if (miss && k->partial) {       /* un volume mal connu, et une carte qui dit libres des blocs utilises : ecrire pourrait tomber sur les siens */
        say(k, "Aucune reparation : la carte de l'espace libre n'est pas fiable et un volume n'est pas lisible en entier.");
        k->fixable = 0;
    }
    if (leak && !k->partial) { bad(k, "%llu blocs reserves pour rien.", (unsigned long long)leak); k->space = 1; }
    return HFSP_OK;
}

/* Avant toute allocation : ce qui sert est note comme tel. Rien n'est encore libere. */
static int space_protect(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    struct apfs_w *w = c->w;
    uint32_t i, x, n;
    struct ap_list q = { 0 };
    uint64_t sum = 0;
    for (i = 0; i < w->nchunks; i++) {
        struct ap_chunk *h = &w->chunk[i];
        const uint8_t *d = k->disk + (size_t)i * c->block_size, *u = k->use + (size_t)i * c->block_size, *q1 = k->queue + (size_t)i * c->block_size;
        int wrong = h->lost;
        for (x = 0, n = h->count; x < c->block_size; x++) { if ((u[x] | q1[x]) & ~d[x]) wrong = 1; n -= (uint32_t)popcount8(d[x] | u[x] | q1[x]); }
        if (n != h->free) wrong = 1;
        if (wrong) {
            if (!h->bits && !(h->bits = c->ops->alloc(c->ctx, c->block_size))) return HFSP_E_NOMEM;
            for (x = 0; x < c->block_size; x++) h->bits[x] = d[x] | u[x] | q1[x];
            h->free = n; h->lost = 0;
            if (!h->dirty) { h->dirty = 1; w->ndirty++; }
            w->dirty = 1;
        }
        sum += h->free;
    }
    if (w->free != sum || w->odd) { w->free = sum; w->dirty = 1; w->odd = 0; }
    for (i = 0; i < w->fq[1].n; i++) {
        uint64_t b = w->fq[1].r[i].start, end = b + w->fq[1].r[i].len, from = b;
        for (; b <= end; b++) {
            int e;
            if (b < end && !getbit(k->use, b)) continue;
            if (b < end) w->dirty = 1;
            e = b > from ? ap_list_add(c, &q, w->fq[1].r[i].xid, from, b - from) : HFSP_OK;
            if (e) return e;
            from = b + 1;
        }
    }
    if (w->fq[1].r) c->ops->free(c->ctx, w->fq[1].r);
    w->fq[1] = q;
    memset(w->ipmap, 0, (size_t)w->ipmaps * c->block_size);
    ip_wanted(k, w->ipmap);
    if (memcmp(w->ipmap, w->ipmap + (size_t)w->ipmaps * c->block_size, (size_t)w->ipmaps * c->block_size)) w->dirty = 1;
    return HFSP_OK;
}

/* Rend les blocs que rien n'utilise. */
static int space_release(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    struct apfs_w *w = c->w;
    uint32_t i, x, b;
    int e = HFSP_OK;
    for (i = 0; i < w->nchunks && !e; i++) {
        const size_t at = (size_t)i * c->block_size;
        struct ap_chunk *h = &w->chunk[i];
        for (x = 0; x < c->block_size && !(k->disk[at + x] & ~(k->use[at + x] | k->queue[at + x])); x++) {}
        if (x == c->block_size) continue;
        if (!h->dirty && w->ndirty >= w->maxdirty / 2) e = ap_commit(c);
        if (!e) e = ap_begin(c);
        if (!e) e = ap_chunk_load(c, h);
        if (!e) for (; x < c->block_size; x++) {
            uint8_t gone = k->disk[at + x] & (uint8_t)~(k->use[at + x] | k->queue[at + x]);
            for (b = 0; b < 8; b++) if ((gone >> b & 1) && (h->bits[x] >> b & 1)) { h->bits[x] ^= (uint8_t)(1 << b); h->free++; w->free++; }
        }
        if (!e && !h->dirty) { h->dirty = 1; w->ndirty++; }
        if (!e) w->dirty = 1;
        e = ap_end(c, e);
    }
    return e;
}

/* ---- ecriture des corrections --------------------------------------------------------------- */

static int omap_object(struct apfs_ct *c, uint64_t tree, uint32_t flags, uint64_t *block)
{
    struct ap_page *p;
    uint64_t got;
    int e = ap_alloc(c, NULL, 1, 0, 0, block, &got);
    if (!e) e = ap_page_new(c, *block, 0, &p);
    if (e) return e;
    put64(p->data + 8, *block); put64(p->data + 16, c->xid); put32(p->data + 24, O_PHYSICAL | T_OMAP);
    put32(p->data + 32, flags); put32(p->data + 40, O_PHYSICAL | T_BTREE); put32(p->data + 44, O_PHYSICAL | T_BTREE);
    put64(p->data + 48, tree);
    return HFSP_OK;
}

/* Omap neuve, faite des objets retrouves. */
static int build_omap(struct apfs_ct *c, const struct obj *o, uint32_t n, uint32_t flags, uint32_t kind, uint64_t *root, uint64_t *object)
{
    struct ap_tree t = { AP_OMAP, NULL, root };
    uint32_t i;
    int e;
    AP_RUN(c, e, ap_root_new(c, &t, T_OMAP, root));
    for (i = 0; i < n && !e; i++) {
        uint8_t k[16], v[16];
        put64(k, o[i].oid); put64(k + 8, o[i].xid);
        put32(v, kind); put32(v + 4, c->block_size); put64(v + 8, o[i].block);
        AP_RUN(c, e, ap_put(c, &t, k, 16, v, 16));
    }
    if (!e) AP_RUN(c, e, omap_object(c, *root, flags, object));
    return e;
}

static int put_rec(struct apfs_ct *c, const struct ap_tree *t, const struct rec *r)
{
    int e;
    if (r->st != DEAD) { AP_RUN(c, e, ap_put(c, t, r->k, r->klen, r->v, r->vlen)); }
    else { AP_RUN(c, e, ap_del(c, t, r->k, r->klen)); if (e == HFSP_E_NOTFOUND) e = HFSP_OK; }
    return e;
}

static int drop_object(struct apfs_ct *c, struct apfs_fs *f, const struct obj *o)
{
    struct ap_tree t = ap_omap(c, f);
    uint8_t k[16];
    int e;
    put64(k, o->oid); put64(k + 8, o->xid);
    e = ap_del(c, &t, k, 16);
    return e ? e : ap_free(c, f, o->block, 1);
}

static int repair_volume(struct ck *k, struct vol *v)
{
    struct apfs_ct *c = &k->c;
    struct apfs_fs *f = v->f;
    uint32_t i;
    int e = HFSP_OK;
    f->s.used = v->used; f->s.next_id = v->next_id;
    f->s.files = v->files; f->s.dirs = v->dirs; f->s.links = v->links; f->s.others = v->others;
    if (f->s.freed > f->s.alloced) f->s.alloced = f->s.freed + v->used;
    if (v->badomap) {
        uint64_t root = 0, object = 0;
        if (f->map) {
            e = build_omap(c, v->o, v->no, 0, f->key ? OBJ_CRYPT : 0, &root, &object);
            if (e) return e;
            f->s.omap = root;
            c->ops->free(c->ctx, f->map); f->map = NULL; f->nmap = 0;
        } else {
            AP_RUN(c, e, omap_object(c, f->s.omap, 0, &object));
            if (e) return e;
        }
        f->s.omap_obj = object;
        f->dirty = 1; c->w->dirty = 1;
    }
    if (v->badcat) {
        uint64_t root = 0;
        struct ap_tree t = { AP_CAT, f, &root };
        AP_RUN(c, e, ap_root_new(c, &t, T_FSTREE, &root));
        for (i = 0; i < v->nr && !e; i++) if (v->r[i].st != DEAD) e = put_rec(c, &t, &v->r[i]);
        /* Avec des instantanes, la table des objets reste : l'ancien catalogue en est retire, sauf ce qu'ils gardent. */
        for (i = 0; f->snap && i < v->no && !e; i++)
            if (!v->o[i].dead && (i + 1 == v->no || v->o[i + 1].oid != v->o[i].oid)) {
                struct ap_tree old = ap_cat(f);
                AP_RUN(c, e, ap_node_free(c, &old, v->o[i].oid));
            }
        if (e) return e;
        f->root = root;
    } else {
        struct ap_tree t = ap_cat(f);
        for (i = 0; i < v->nr && !e; i++) if (v->r[i].st == DEAD) e = put_rec(c, &t, &v->r[i]);
        for (i = 0; i < v->nr && !e; i++) if (v->r[i].st == MOD || v->r[i].st == FRESH) e = put_rec(c, &t, &v->r[i]);
        for (i = 0; i < v->no && !e; i++) if (!v->o[i].seen && !v->badomap) {
            if (f->snap && (i + 1 == v->no || v->o[i + 1].oid != v->o[i].oid)) AP_RUN(c, e, ap_node_free(c, &t, v->o[i].oid));
            else AP_RUN(c, e, drop_object(c, f, &v->o[i]));
        }
        if (e) return e;
    }
    if (v->badext) {
        uint64_t root = 0;
        struct ap_tree t = { AP_EXT, f, &root };
        AP_RUN(c, e, ap_root_new(c, &t, T_EXTREF, &root));
        for (i = 0; i < v->nx && !e; i++) {
            uint8_t key[8], val[20];
            put64(val, v->x[i].len | (v->x[i].owner == NOBODY ? 2ull : 1ull) << 60); put64(val + 8, v->x[i].owner); put32(val + 16, v->x[i].refs);
            AP_RUN(c, e, ap_put(c, &t, key, key8(key, v->x[i].start, K_PHYS), val, 20));
        }
        if (e) return e;
        f->s.ext = root;
    }
    if (v->badsnaps) {
        uint64_t root = 0;
        struct ap_tree t = { AP_EXT, f, &root };
        AP_RUN(c, e, ap_root_new(c, &t, T_SNAPS, &root));
        if (e) return e;
        f->snaps = root;
    }
    if (v->fix || v->count) { f->dirty = 1; c->w->dirty = 1; }
    return e;
}

/* tight : rend d'abord les blocs perdus, faute de place pour refaire les arbres. */
static int repair(struct ck *k, int tight)
{
    struct apfs_ct *c = &k->c;
    uint32_t i;
    int e = space_protect(k);
    if (e) return e;
    if (c->xid < c->top) { c->xid = c->top; c->w->dirty = 1; }
    if (c->older) c->w->dirty = 1;
    e = ap_begin(c);
    e = ap_end(c, e);
    if (e) return e;
    if (k->container) {
        uint64_t root = 0, object = 0;
        e = build_omap(c, k->fso, k->nfso, 1, 0, &root, &object);
        if (e) return e;
        c->omap = root; c->w->nxomap = object;
        if (c->map) { c->ops->free(c->ctx, c->map); c->map = NULL; }
        c->w->dirty = 1;
    }
    if (tight) {
        if (k->partial) return HFSP_E_NOSPACE;
        e = space_release(k);
        if (!e) e = ap_commit(c);
        if (e) return e;
    }
    for (i = 0; i < k->nv && !e; i++) if (!k->v[i].f->ro && !k->v[i].f->err) e = repair_volume(k, &k->v[i]);
    if (!e && !k->trees && !k->container && !k->partial) e = space_release(k);
    if (!e) e = ap_commit(c);
    return e ? e : apfs_rw_end(c);
}

/* ---- ensemble ---------------------------------------------------------------------------------- */

static void vol_free(struct vol *v) { free(v->r); free(v->o); free(v->live); free(v->x); free(v->p); free(v->b); free(v->s); free(v->keep); free(v->i); }

static void ck_close(struct ck *k)
{
    uint32_t i;
    apfs_unmount(&k->c);
    for (i = 0; i < k->nv; i++) vol_free(&k->v[i]);
    free(k->v); free(k->data); free(k->use); free(k->disk); free(k->queue); free(k->fso); free(k->scan);
    while (k->mem) { struct chunk_mem *m = k->mem; k->mem = m->next; free(m); }
}

/* Zones fixes du conteneur. */
static void use_fixed(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    const uint8_t *sb = c->sb, *sm = c->w ? c->w->sm : NULL;
    use(k, 0, 1);
    use(k, le64(sb + 112), le32(sb + 104) & 0x7fffffff);
    use(k, le64(sb + 120), le32(sb + 108) & 0x7fffffff);
    if (sm) { use(k, le64(sm + 168), le32(sm + 164)); use(k, le64(sm + 176), le64(sm + 152)); }
    if (le64(sb + 1272)) {              /* demarrage EFI : un bloc, qui decrit des plages */
        const uint8_t *b;
        uint32_t i;
        use(k, le64(sb + 1272), 1);
        if (!ap_block(c, le64(sb + 1272), 20, &b)) {
            uint32_t n = le32(b + 44);
            for (i = 0; i < n && 176 + 16 * (i + 1) <= c->block_size; i++) use(k, le64(b + 176 + 16 * i), le64(b + 184 + 16 * i));
        } else k->partial = 1;
    }
    if (le64(sb + 1296)) {              /* trousseaux : sans eux, le mot de passe n'ouvre plus rien */
        uint64_t runs[100][2];
        uint32_t i, n;
        use(k, le64(sb + 1296), le64(sb + 1304));
        if (ap_bag_runs(c, runs, 100, &n)) k->partial = 1;
        for (i = 0; i < n; i++) use(k, runs[i][0], runs[i][1]);
    }
    if (le64(sb + 1392)) use(k, le64(sb + 1392), le64(sb + 1400));
    if (le64(sb + 1240) || le64(sb + 1256)) k->partial = 1;             /* reduction du conteneur en cours */
}

static int examine(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    struct ap_tree om = ap_omap(c, NULL);
    struct walk w;
    uint32_t i;
    size_t bytes;
    int e = HFSP_OK;
    bytes = c->w ? (size_t)c->w->nchunks * c->block_size : (size_t)(c->blocks + 7) / 8;
    k->use = calloc(1, bytes); k->disk = calloc(1, bytes); k->queue = calloc(1, bytes); k->data = calloc(1, bytes);
    k->v = calloc(c->nfs, sizeof(*k->v));
    if (!k->use || !k->disk || !k->queue || !k->data || !k->v) return HFSP_E_NOMEM;
    if (c->w) e = load_space(k);
    if (e) return e;
    use_fixed(k);
    k->nv = c->nfs;
    k->ro = 0;
    if (!c->map) {
        memset(&w, 0, sizeof(w)); w.leaf = omap_leaf;
        e = walk(k, NULL, &om, c->omap, ~0u, 1, &w);
        if (e) return e;
        use(k, le64(c->sb + 160), 1);
        if (w.bad) { k->nfso = 0; e = rescue(c, NULL, 0); if (e) return e; }
        else {
            const uint8_t *b;
            e = ap_block(c, le64(c->sb + 160), T_OMAP, &b);
            if (e) return e;
            if (le32(b + 32) != 1 || le32(b + 36)) { bad(k, "Table des volumes : indicateurs incoherents."); k->container = 1; }
        }
    }
    if (c->map) {
        bad(k, "Table des volumes illisible.");
        k->container = 1;
        for (i = 0; i < c->nfs; i++) {
            uint64_t block, xid;
            if (ap_omap_find(c, NULL, c->fs[i].oid, &block, &xid)) continue;
            e = ROOM(k->fso, k->nfso, k->capfso);
            if (e) return e;
            k->fso[k->nfso].oid = c->fs[i].oid; k->fso[k->nfso].block = block; k->fso[k->nfso].xid = xid; k->fso[k->nfso++].seen = 1;
        }
        if (k->nfso) qsort(k->fso, k->nfso, sizeof(*k->fso), obj_cmp);
    }
    for (i = 0; i < k->nfso; i++) use(k, k->fso[i].block, 1);
    if (c->older || le64(c->sb + 16) < c->top) bad(k, "Dernier point de controle illisible : reprise du precedent.");
    for (i = 0; i < c->nfs; i++) {
        struct vol *v = &k->v[i];
        v->f = &c->fs[i];
        k->ro = !c->w || v->f->ro;
        if (v->f->err || k->ro) { k->partial = 1; k->r->skipped++; }
        if (v->f->err == HFSP_E_LOCKED) { say(k, "Volume %u : chiffre et verrouille, non controle.", i + 1); continue; }
        if (v->f->err == HFSP_E_UNSUPPORTED) { say(k, "Volume %u : chiffre ou scelle, non controle.", i + 1); continue; }
        if (v->f->err) { bad(k, "Volume %u : illisible.", i + 1); continue; }
        if (k->ro && c->w && v->f->nsnap) say(k, "Volume %u : il a des instantanes et leur description n'est pas sure. Controle sans reparation, pour ne pas les abimer.", i + 1);
        else if (k->ro && c->w) say(k, "Volume %u : controle sans reparation possible (fonction non prise en charge).", i + 1);
        e = examine_trees(k, v);
        if (e) return e;
    }
    for (i = 0; i < c->nfs; i++) {
        struct vol *v = &k->v[i];
        k->ro = !c->w || v->f->ro;
        if (!v->f->err) e = examine_files(k, v);
        if (e) return e;
    }
    k->ro = 0;
    return c->w ? examine_space(k) : HFSP_OK;
}

/* Ouvre les volumes dont la cle est donnee. Une cle qui ne dechiffre rien n'est pas la bonne : la reparation viderait le volume. */
static int use_keys(struct ck *k)
{
    struct apfs_ct *c = &k->c;
    uint32_t i, j;
    for (i = 0; i < c->nfs; i++) {
        struct apfs_fs *f = &c->fs[i];
        const uint8_t *b;
        uint64_t block;
        int e;
        if (f->err != HFSP_E_LOCKED) continue;
        for (j = 0; j < k->r->nkeys && memcmp(k->r->keys[j].volume, f->uuid, 16); j++) {}
        if (j == k->r->nkeys) continue;
        e = apfs_set_key(c, f, k->r->keys[j].key);
        if (f->err == HFSP_E_LOCKED) return e;
        e = ap_omap_find(c, f, f->root, &block, NULL);
        if (!e) e = ap_block_key(c, f->key, block, T_BTREE, &b);
        if (e == HFSP_E_IO || e == HFSP_E_NOMEM) return e;
        if (e) {
            e = scan_disk(k);
            if (e) return e;
            if (!k->found_key[j]) { ap_key_drop(c, f); f->err = HFSP_E_LOCKED; }
        }
    }
    return HFSP_OK;
}

/* Vrai si aucun volume n'est lisible : tous verrouilles ou scelles. */
static int closed(const struct apfs_ct *c)
{
    uint32_t i;
    for (i = 0; i < c->nfs; i++) if (c->fs[i].err != HFSP_E_UNSUPPORTED && c->fs[i].err != HFSP_E_LOCKED) return 0;
    return c->nfs != 0;
}

int apfs_check(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, struct apfs_check *r)
{
    struct ck *k = malloc(sizeof(*k));
    uint64_t below = ~0ull;
    int pass, try, tight = 0, kind, e;
    struct xts_key *keys;
    uint8_t *found_key;
    uint32_t i;
    r->found = r->left = r->files = r->folders = r->skipped = 0;
    e = recognize(ops, ctx, part_size, &kind);
    if (!e && kind != KIND_APFS) e = HFSP_E_NOTHFS;
    if (e) { free(k); return e; }
    keys = malloc((r->nkeys + 1) * sizeof(*keys)); found_key = malloc(r->nkeys + 1);
    if (!k || !keys || !found_key) { free(k); free(keys); free(found_key); return HFSP_E_NOMEM; }
    for (i = 0; i < r->nkeys; i++) xts_init(&keys[i], r->keys[i].key);
    for (pass = 0; pass < PASSES; pass++) {
        r->files = r->folders = r->skipped = 0;
        for (try = 0; ; try++) {
            memset(k, 0, sizeof(*k));
            memset(found_key, 0, r->nkeys + 1);
            k->r = r; k->shown = pass ? LINES + 1 : 0; k->keys = keys; k->found_key = found_key;
            e = apfs_mount_below(&k->c, ops, ctx, part_size, below, rescue);
            if (!e) e = use_keys(k);
            if (e) break;
            e = apfs_rw_begin(&k->c, r->sector, r->now);
            if (e == HFSP_E_READONLY || e == HFSP_E_UNSUPPORTED) e = HFSP_OK;    /* controle seul */
            if (!e && r->repair && apfs_hands_off(&k->c)) { r->skipped = k->c.nfs; e = closed(&k->c) ? k->c.fs[0].err : HFSP_E_UNSUPPORTED; }    /* rien n'est encore ecrit */
            if (!e) e = examine(k);
            if (e != HFSP_E_CORRUPT || try == 16) break;
            below = le64(k->c.sb + 16);     /* gestion de l'espace illisible : point precedent */
            ck_close(k);
        }
        if (e) break;
        if (k->strange) {
            say(k, "Ce conteneur utilise une fonction inconnue : il n'est ni controle ni repare.");
            r->found = r->left = 0; r->skipped = k->c.nfs;
            e = HFSP_E_UNSUPPORTED;
            break;
        }
        if (!pass) r->found = k->found;
        r->left = k->found;
        if (!r->repair || !k->fixable || !k->c.w || pass + 1 == PASSES) break;
        e = repair(k, tight);
        if (e == HFSP_E_NOSPACE && !tight) { tight = 1; e = HFSP_OK; }
        else if (e) break;
        below = ~0ull;
        ck_close(k);
    }
    if (!e && !r->found && closed(&k->c)) e = k->c.fs[0].err;       /* ne pas annoncer un volume sain */
    ck_close(k);
    free(k);
    crypt_wipe(keys, (r->nkeys + 1) * sizeof(*keys));
    free(keys); free(found_key);
    return e;
}

struct apfs_ct *apfs_check_open(const struct hfsp_ops *ops, void *ctx, uint64_t part_size)
{
    struct ck *k = calloc(1, sizeof(*k));
    struct apfs_check quiet = { 0 };
    uint32_t i;
    int kind;
    if (!k) return NULL;
    if (recognize(ops, ctx, part_size, &kind) || kind != KIND_APFS) goto none;
    if (apfs_mount(&k->c, ops, ctx, part_size) != HFSP_E_CORRUPT) { apfs_unmount(&k->c); goto none; }
    memset(k, 0, sizeof(*k));
    k->r = &quiet;
    if (apfs_mount_below(&k->c, ops, ctx, part_size, ~0ull, rescue)) goto none;
    k->r = NULL;                /* il ne sert qu'a la recherche, faite */
    for (i = 0; i < k->c.nfs; i++) if (k->c.fs[i].err == HFSP_E_LOCKED) return &k->c;
    ck_close(k);
none:
    free(k);
    return NULL;
}

void apfs_check_close(struct apfs_ct *c)
{
    struct ck *k = (struct ck *)(void *)c;      /* comme dans rescue */
    if (!k) return;
    ck_close(k);
    free(k);
}
