// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verification et reparation HFS+ et HFS.
 *
 * Les enregistrements des arbres sont lus en memoire, corriges la, puis les arbres a changer sont
 * reecrits entiers, propres, a cote des anciens. Rien n'est corrige sur place.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "hfsp_int.h"
#include "hfsp_check.h"

#define NONE   0xffffffffu
#define LINES  300u             /* messages par passage */
enum { T_EXT, T_CAT, T_ATTR, TREES };
static const char *const tree_name[TREES] = { "des extents", "du catalogue", "des attributs" };

struct rec { uint8_t *p; uint32_t kl, dl; uint8_t gone, seen; };    /* cle complete puis donnees */
struct exts { struct hfsp_extent *e; uint32_t n, cap, blocks; };
struct tree {
    struct hfsp_btree bt;
    struct rec *r;
    uint32_t n, cap, nodes, used_nodes, attrs, fork_blocks;
    uint8_t head[106], user[128];
    uint8_t *map;               /* noeuds atteints */
    struct exts x;
    uint8_t dirty, present, sorted;
};
struct item { uint32_t cnid, parent, rec, thread, kids, dirs; uint8_t dir, state, fresh; };
struct copy { uint32_t item; uint8_t fork; };       /* fork 2 : item est un enregistrement d'attribut */
struct ck {
    struct hfsp_vol v;
    struct hfsp_check *r;
    struct tree t[TREES];
    struct item *it;
    uint32_t nit, capit, *hash, nhash;
    uint8_t vh[512];
    uint8_t *used, *old;        /* blocs utilises : calcules, et selon le disque */
    struct copy *cp;
    uint32_t ncp, capcp;
    struct exts bm, start;      /* carte des blocs et fichier de demarrage (HFS+) */
    uint64_t bm_size, bm_off, codings;      /* codings : alphabets des noms, un bit chacun */
    uint32_t found, next_cnid, lost, private_dir, files, dirs, free_blocks;
    uint8_t need, alt, no_journal, settled, redo;
};

/* ---- messages et memoire ---------------------------------------------------- */

static const char *text(const struct ck *c, const char *s) { return c->r->text ? c->r->text(s) : s; }
static void line(struct ck *c, const char *f, va_list a)
{
    char t[600];
    vsnprintf(t, sizeof(t), text(c, f), a);
    if (c->r->say) c->r->say(c->r->say_ctx, t);
}
__attribute__((format(printf, 2, 3))) static void say(struct ck *c, const char *f, ...)
{ va_list a; va_start(a, f); line(c, f, a); va_end(a); }

/* Une anomalie. */
__attribute__((format(printf, 2, 3))) static void bad(struct ck *c, const char *f, ...)
{
    va_list a;
    c->need = 1;
    if (++c->found == LINES + 1) say(c, "D'autres anomalies ne sont pas affichees.");
    if (c->found > LINES) return;
    va_start(a, f); line(c, f, a); va_end(a);
}

static int room(void **p, uint32_t n, uint32_t *cap, size_t one)
{
    void *q;
    uint32_t k = *cap ? *cap * 2 : 64;
    if (n < *cap) return HFSP_OK;
    q = k > *cap ? realloc(*p, k * one) : NULL;
    if (!q) return HFSP_E_NOMEM;
    *p = q; *cap = k;
    return HFSP_OK;
}

static int bit(const uint8_t *m, uint32_t i) { return m[i >> 3] >> (7 - (i & 7)) & 1; }
static void set(uint8_t *m, uint32_t i) { m[i >> 3] |= (uint8_t)(0x80 >> (i & 7)); }
static void clr(uint8_t *m, uint32_t i) { m[i >> 3] &= (uint8_t)~(0x80 >> (i & 7)); }

/* HFS note l'heure locale, HFS+ l'heure universelle. */
static uint32_t stamp(const struct ck *c) { return c->v.plain ? c->r->now_local : c->r->now_gmt; }

/* ---- acces au disque --------------------------------------------------------- */

static int wr(struct ck *c, uint64_t off, const void *buf, uint32_t len)
{
    const struct hfsp_ops *o = c->v.ops;
    const uint8_t *b = buf;
    uint32_t s = c->r->sector;
    int e = HFSP_OK;
    uint8_t *t;
    if (!(off % s) && !(len % s)) return o->write(c->v.ctx, off, buf, len);
    t = malloc(s);
    if (!t) return HFSP_E_NOMEM;
    while (!e && len) {
        uint32_t in = (uint32_t)(off % s), n = s - in < len ? s - in : len;
        e = o->read(c->v.ctx, off - in, t, s);
        memcpy(t + in, b, n);
        if (!e) e = o->write(c->v.ctx, off - in, t, s);
        off += n; b += n; len -= n;
    }
    free(t);
    return e;
}
static int flush(struct ck *c) { return c->v.ops->flush(c->v.ctx); }

static int exts_add(struct ck *c, struct exts *x, uint32_t s, uint32_t n)
{
    int e;
    if (!n || s >= c->v.total_blocks || n > c->v.total_blocks - s || x->blocks > ~0u - n) return HFSP_E_CORRUPT;
    if (x->n && x->e[x->n - 1].start + x->e[x->n - 1].count == s) { x->e[x->n - 1].count += n; x->blocks += n; return HFSP_OK; }
    e = room((void **)&x->e, x->n, &x->cap, sizeof(*x->e));
    if (e) return e;
    x->e[x->n].start = s; x->e[x->n++].count = n;
    x->blocks += n;
    return HFSP_OK;
}

static int xio(struct ck *c, const struct exts *x, uint64_t off, void *buf, uint32_t len, int write)
{
    uint32_t bs = c->v.block_size, i;
    uint8_t *b = buf;
    for (i = 0; i < x->n && len; i++) {
        uint64_t l = (uint64_t)x->e[i].count * bs;
        if (off >= l) { off -= l; continue; }
        while (len && off < l) {
            uint32_t n = l - off < len ? (uint32_t)(l - off) : len;
            uint64_t at = c->v.base + (uint64_t)x->e[i].start * bs + off;
            int e = write ? wr(c, at, b, n) : hi_read(&c->v, at, b, n);
            if (e) return e;
            b += n; off += n; len -= n;
        }
        off = 0;
    }
    return len ? HFSP_E_CORRUPT : HFSP_OK;
}

/* ---- cles -------------------------------------------------------------------- */

/* Ordre de deux cles completes ; -2 si b est invalide. */
static int keys(const struct tree *t, int which, const uint8_t *a, const uint8_t *b)
{
    int plain = t->bt.plain;
    uint32_t w = plain ? 1 : 2, kb = plain ? b[0] : be16(b), i;
    const uint8_t *k = a + w;
    if (which == T_EXT) {
        struct ext_key x = { plain ? be32(k + 1) : be32(k + 2), plain ? be16(k + 5) : be32(k + 6), k[0] };
        return hi_cmp_ext(&t->bt, &x, b + w, kb);
    }
    if (which == T_CAT) {
        uint16_t n[256];
        struct cat_key x;
        x.parent = plain ? be32(k + 1) : be32(k); x.len = plain ? k[5] : be16(k + 4); x.name = n;
        for (i = 0; i < x.len && i < 255; i++) n[i] = plain ? k[6 + i] : be16(k + 6 + 2 * i);
        return hi_cmp_cat(&t->bt, &x, b + w, kb);
    }
    {
        const uint8_t *l = b + 2;
        uint32_t na, nb;
        if (kb < 12 || (nb = be16(l + 10)) > 127 || 12 + 2 * nb > kb) return -2;
        na = be16(k + 10);
        if (be32(k + 2) != be32(l + 2)) return be32(k + 2) < be32(l + 2) ? -1 : 1;
        for (i = 0; i < na && i < nb; i++)
            if (be16(k + 12 + 2 * i) != be16(l + 12 + 2 * i)) return be16(k + 12 + 2 * i) < be16(l + 12 + 2 * i) ? -1 : 1;
        if (na != nb) return na < nb ? -1 : 1;
        return be32(k + 6) < be32(l + 6) ? -1 : be32(k + 6) > be32(l + 6);
    }
}

static int rec_add(struct tree *t, const uint8_t *k, uint32_t kl, const uint8_t *d, uint32_t dl, uint8_t seen)
{
    struct rec *r;
    int e = room((void **)&t->r, t->n, &t->cap, sizeof(*t->r));
    if (e) return e;
    r = &t->r[t->n];
    r->p = malloc(kl + dl + 1);
    if (!r->p) return HFSP_E_NOMEM;
    memcpy(r->p, k, kl); memcpy(r->p + kl, d, dl);
    r->kl = kl; r->dl = dl; r->gone = 0; r->seen = seen;
    t->n++;
    return HFSP_OK;
}

static const struct tree *sort_tree; static int sort_which;
static int rec_cmp(const void *a, const void *b)
{
    const struct rec *x = a, *y = b;
    int k;
    if (x->gone != y->gone) return x->gone - y->gone;
    k = keys(sort_tree, sort_which, x->p, y->p);
    return k ? k : x->seen - y->seen;
}
/* Trie, oublie ce qui est retire et les cles en double. Les numeros d'enregistrement changent. */
static void rec_sort(struct ck *c, int which)
{
    struct tree *t = &c->t[which];
    uint32_t i, n = 0;
    sort_tree = t; sort_which = which;
    if (t->n > 1) qsort(t->r, t->n, sizeof(*t->r), rec_cmp);
    for (i = 0; i < t->n; i++) {
        if (t->r[i].gone || (n && !keys(t, which, t->r[n - 1].p, t->r[i].p))) { free(t->r[i].p); continue; }
        t->r[n++] = t->r[i];
    }
    t->n = n;
    t->sorted = 1;
}
static const uint8_t *rd_(const struct rec *r) { return r->p + r->kl; }

/* ---- lecture d'un arbre --------------------------------------------------------- */

static int node_get(struct ck *c, struct tree *t, uint32_t node, uint8_t *b)
{ return node < t->nodes ? xio(c, &t->x, (uint64_t)node * t->bt.node_size, b, t->bt.node_size, 0) : HFSP_E_CORRUPT; }

/* La table des enregistrements tient-elle debout ? */
static int node_ok(const struct tree *t, const uint8_t *b, int kind, uint32_t height)
{
    uint32_t ns = t->bt.node_size, nrec = be16(b + 10), prev = 14, i;
    if (b[8] != (uint8_t)kind || b[9] != height || nrec > (ns - 14) / 4) return 0;
    for (i = 0; i <= nrec; i++) {
        uint32_t o = be16(b + ns - 2 * (i + 1));
        if (o < prev || (o & 1) || o > ns - 2 * (nrec + 1) || (!i && o != 14) || (i && o < prev + 2)) return 0;
        prev = o;
    }
    return 1;
}

/* Cle complete (avec sa longueur et son bourrage) et donnees ; 0 si invalide. */
static int node_rec(const struct tree *t, const uint8_t *b, uint32_t i, const uint8_t **k, uint32_t *kl, uint32_t *dl)
{
    const uint8_t *d;
    uint32_t len;
    if (hi_node_rec(&t->bt, b, i, k, &len, &d, dl)) return 0;
    *k -= t->bt.plain ? 1 : 2;
    *kl = (uint32_t)(d - *k);
    return 1;
}

struct walk { struct ck *c; struct tree *t; int which; uint32_t last[17]; uint32_t leaves, recs, first, final; const char *why; uint32_t where; };

static int fault(struct walk *w, uint32_t node, const char *why) { if (!w->why) { w->why = why; w->where = node; } return HFSP_E_CORRUPT; }

/* key : cle de l'index qui mene ici. */
static int walk(struct walk *w, uint32_t node, uint32_t height, const uint8_t *key)
{
    struct tree *t = w->t;
    uint32_t i, n, kl, dl;
    const uint8_t *k;
    uint8_t *b;
    int e;
    if (node >= t->nodes || !node || bit(t->map, node)) return fault(w, node, "lien vers un noeud impossible ou deja vu");
    b = malloc(32768);
    if (!b) return HFSP_E_NOMEM;
    e = node_get(w->c, t, node, b);
    if (e) { free(b); return e == HFSP_E_CORRUPT ? fault(w, node, "noeud hors du fichier") : e; }
    set(t->map, node);
    n = be16(b + 10);
    if (!node_ok(t, b, height == 1 ? 0xff : 0, height) || !n) e = fault(w, node, "noeud illisible");
    if (!e && be32(b + 4) != w->last[height]) e = fault(w, node, "chainage des noeuds faux");
    if (!e && w->last[height]) {
        uint8_t f[4];
        e = xio(w->c, &t->x, (uint64_t)w->last[height] * t->bt.node_size, f, 4, 0);
        if (!e && be32(f) != node) e = fault(w, node, "chainage des noeuds faux");
    }
    w->last[height] = node;
    for (i = 0; i < n && !e; i++) {
        if (!node_rec(t, b, i, &k, &kl, &dl)) { e = fault(w, node, "enregistrement illisible"); break; }
        if (!i && key && keys(t, w->which, key, k)) e = fault(w, node, "index faux");
        if (!e && height == 1) {
            if (t->n) { int o = keys(t, w->which, t->r[t->n - 1].p, k); if (o != -1) e = fault(w, node, "cles en desordre"); }
            else if (keys(t, w->which, k, k)) e = fault(w, node, "cle invalide");
            if (!e) e = rec_add(t, k, kl, k + kl, dl, 0);
        } else if (!e) {
            uint8_t copy[600];
            if (dl < 4 || kl > sizeof(copy) || keys(t, w->which, k, k)) { e = fault(w, node, "index illisible"); break; }
            memcpy(copy, k, kl);
            e = walk(w, be32(k + kl), height - 1, copy);
        }
    }
    if (!e && height == 1) { if (!w->leaves++) w->first = node; w->final = node; w->recs += n; }
    if (!e && !w->last[height]) e = HFSP_E_CORRUPT;
    free(b);
    return e;
}

/* Carte des noeuds de l'arbre. 0 : illisible. */
static int node_map(struct ck *c, struct tree *t, const uint8_t *head, uint8_t *map, uint8_t *b)
{
    uint32_t ns = t->bt.node_size, at = 0, steps = 0, a = be16(head + ns - 6), z = be16(head + ns - 8), next = be32(head), i;
    if (be16(head + 10) != 3 || a < 14 || z <= a || z > ns - 8) return 0;
    memcpy(b, head, ns);
    set(t->map, 0);
    for (;;) {
        for (i = a * 8; i < z * 8; i++, at++) if (bit(b, i)) { if (at >= t->nodes) return 0; set(map, at); }
        if (!next) break;
        if (next >= t->nodes || bit(t->map, next) || ++steps > t->nodes || node_get(c, t, next, b) || b[8] != 2 || !be16(b + 10)) return 0;
        set(t->map, next);
        next = be32(b); a = be16(b + ns - 2); z = be16(b + ns - 4);
        if (a < 14 || z <= a || z > ns - 4) return 0;
    }
    return at >= t->nodes;
}

static uint32_t guess_size(struct ck *c, struct tree *t, uint8_t *b)
{
    uint32_t ns, best = 0, most = 0;
    if (c->v.plain) return 512;
    for (ns = 512; ns <= 32768; ns *= 2) {
        uint32_t i, good = 0;
        t->bt.node_size = ns; t->nodes = (uint32_t)(t->bt.size / ns);
        for (i = 1; i < t->nodes && i < 400; i++)
            if (!node_get(c, t, i, b) && be16(b + 10) && (node_ok(t, b, 0xff, 1) || (b[9] > 1 && b[9] < 16 && node_ok(t, b, 0, b[9])))) good++;
        if ((uint64_t)good * ns > (uint64_t)most) { most = good * ns; best = ns; }
    }
    return best;
}

static int tree_load(struct ck *c, int which, uint64_t size)
{
    struct tree *t = &c->t[which];
    struct walk w;
    uint8_t *h, *b, *map = NULL;
    uint32_t ns, i, wrong = 0, usedn = 0;
    int e = HFSP_OK, head_ok, full = 0;
    t->bt.plain = c->v.plain; t->bt.size = size; t->present = 1; t->dirty = c->redo; c->redo = 0; t->fork_blocks = t->x.blocks;
    if (size > (uint64_t)t->x.blocks * c->v.block_size) {
        bad(c, "Arbre %s : taille superieure a ses blocs.", text(c, tree_name[which]));
        t->bt.size = size = (uint64_t)t->x.blocks * c->v.block_size; t->dirty = 1;
    }
    h = calloc(1, 32768); b = malloc(32768);
    if (!h || !b) { e = HFSP_E_NOMEM; goto out; }
    e = size >= 512 ? xio(c, &t->x, 0, h, size < 32768 ? (uint32_t)size : 32768, 0) : HFSP_E_CORRUPT;
    if (e == HFSP_E_NOMEM) goto out;
    ns = be16(h + 14 + 18);
    head_ok = !e && h[8] == 1 && ns >= 512 && ns <= 32768 && !(ns & (ns - 1)) && (!c->v.plain || ns == 512) && ns <= size;
    if (!head_ok) {
        bad(c, "Arbre %s : en-tete illisible.", text(c, tree_name[which]));
        ns = guess_size(c, t, b);
        t->dirty = 1;
        if (!ns) { say(c, "Arbre %s : aucun noeud reconnu.", text(c, tree_name[which])); ns = c->v.plain ? 512 : which == T_EXT ? 4096 : 8192; t->bt.size = 0; }
        t->attrs = c->v.plain ? 0 : which == T_EXT ? 2 : 6;
        t->bt.max_key = (uint16_t)(which == T_EXT ? (c->v.plain ? 7 : 10) : which == T_CAT ? (c->v.plain ? 37 : 516) : 266);
        t->bt.binary_compare = 0;
        if (which == T_CAT && c->v.hfsx) say(c, "Ordre des noms suppose : sans casse.");
        memset(t->head, 0, sizeof(t->head)); memset(t->user, 0, sizeof(t->user));
        if (which == T_CAT && c->v.hfsx) t->head[37] = 0xcf;
    } else {
        memcpy(t->head, h + 14, 106); memcpy(t->user, h + 120, 128);
        t->attrs = be32(h + 14 + 38); t->bt.max_key = be16(h + 14 + 20);
        t->bt.binary_compare = h[14 + 37] == 0xbc;
        if (!c->v.plain && which != T_EXT && !(t->attrs & 4)) { bad(c, "Arbre %s : genre d'index faux.", text(c, tree_name[which])); t->dirty = 1; t->attrs |= 6; }
        if ((which == T_CAT && t->bt.max_key != (c->v.plain ? 37 : 516)) || (which == T_EXT && t->bt.max_key != (c->v.plain ? 7 : 10))) {
            bad(c, "Arbre %s : longueur de cle fausse.", text(c, tree_name[which])); t->dirty = 1;
            t->bt.max_key = (uint16_t)(which == T_EXT ? (c->v.plain ? 7 : 10) : c->v.plain ? 37 : 516);
        }
    }
    t->bt.node_size = ns;
    t->nodes = (uint32_t)(t->bt.size / ns);
    t->map = calloc(1, t->nodes / 8 + 1); map = calloc(1, t->nodes / 8 + 1);
    if (!t->map || !map) { e = HFSP_E_NOMEM; goto out; }
    memset(&w, 0, sizeof(w));
    w.c = c; w.t = t; w.which = which;
    e = HFSP_OK;
    if (head_ok) {
        uint32_t depth = be16(h + 14), root = be32(h + 16);
        full = node_map(c, t, h, map, b);
        if (depth > 16 || !depth != !root) e = fault(&w, root, "profondeur impossible");
        else if (depth) e = walk(&w, root, depth, NULL);
        if (e && e != HFSP_E_CORRUPT) goto out;
        for (i = 1; !e && i <= depth; i++) {
            uint8_t f[4];
            e = xio(c, &t->x, (uint64_t)w.last[i] * ns, f, 4, 0);
            if (!e && be32(f)) e = fault(&w, w.last[i], "chainage des noeuds faux");
        }
        if (!e && be32(h + 14 + 22) != t->nodes) e = fault(&w, 0, "nombre de noeuds faux");
        if (!e && (be32(h + 20) != w.recs || be32(h + 24) != w.first || be32(h + 28) != w.final)) e = fault(&w, 0, "en-tete faux");
        if (!e && !full) e = fault(&w, 0, "carte des noeuds illisible");
        for (i = 0; !e && i < t->nodes; i++) { wrong += bit(map, i) != bit(t->map, i); usedn += bit(t->map, i); }
        if (!e && wrong) e = fault(&w, 0, "carte des noeuds fausse");
        if (!e && be32(h + 14 + 26) != t->nodes - usedn) e = fault(&w, 0, "nombre de noeuds libres faux");
        for (i = 1; !e && i < t->nodes; i++) {
            uint32_t j;
            if (bit(t->map, i)) continue;
            e = node_get(c, t, i, b);
            for (j = 0; !e && j < ns; j++) if (b[j]) e = fault(&w, i, "reste dans un noeud libre");
        }
        if (e && e != HFSP_E_CORRUPT) goto out;
        if (e) { bad(c, "Arbre %s : %s (noeud %u).", text(c, tree_name[which]), text(c, w.why), w.where); t->dirty = 1; }
    } else e = HFSP_E_CORRUPT;
    if (e) {
        /* Reprend toutes les feuilles lisibles ; sans carte fiable, meme celles qui semblent libres. */
        uint32_t saved = t->n, skipped = 0;
        for (i = 1; i < t->nodes; i++) {
            uint32_t j, n, kl, dl;
            const uint8_t *k;
            if (full && !bit(map, i) && !bit(t->map, i)) continue;
            if (node_get(c, t, i, b) || b[8] != 0xff) continue;
            if (!node_ok(t, b, 0xff, 1)) { skipped++; continue; }
            n = be16(b + 10);
            for (j = 0; j < n; j++) {
                if (!node_rec(t, b, j, &k, &kl, &dl) || keys(t, which, k, k)) { skipped++; continue; }
                if ((e = rec_add(t, k, kl, k + kl, dl, 1))) goto out;
            }
        }
        rec_sort(c, which);
        for (i = 0; i < t->n; i++) t->r[i].seen = 0;
        if (skipped) say(c, "Arbre %s : %u noeuds ou enregistrements illisibles, perdus.", text(c, tree_name[which]), skipped);
        say(c, "Arbre %s : %u enregistrements lus par l'index, %u apres recherche dans tous les noeuds.", text(c, tree_name[which]), saved, t->n);
        e = HFSP_OK;
    }
    t->sorted = 1;
out:
    free(h); free(b); free(map);
    return e;
}

/* Premier enregistrement dont la cle n'est pas avant k. */
static uint32_t lower(const struct tree *t, int which, const uint8_t *k)
{
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) { uint32_t m = lo + (hi - lo) / 2; if (keys(t, which, t->r[m].p, k) < 0) lo = m + 1; else hi = m; }
    return lo;
}

/* ---- fichiers et dossiers --------------------------------------------------------- */

static struct item *item(struct ck *c, uint32_t cnid)
{
    uint32_t h;
    if (!c->nhash) return NULL;
    for (h = cnid * 2654435761u; ; h++) { uint32_t i = c->hash[h & (c->nhash - 1)]; if (i == NONE) return NULL; if (c->it[i].cnid == cnid) return &c->it[i]; }
}
static int item_add(struct ck *c, uint32_t cnid, uint32_t parent, uint32_t rec, int dir)
{
    struct item *x;
    uint32_t h, i;
    int e = room((void **)&c->it, c->nit, &c->capit, sizeof(*c->it));
    if (e) return e;
    if ((c->nit + 1) * 2 > c->nhash) {
        free(c->hash);
        c->nhash = c->nhash ? c->nhash * 2 : 1024;
        c->hash = malloc(c->nhash * sizeof(uint32_t));
        if (!c->hash) { c->nhash = 0; return HFSP_E_NOMEM; }
        for (i = 0; i < c->nhash; i++) c->hash[i] = NONE;
        for (i = 0; i < c->nit; i++) { for (h = c->it[i].cnid * 2654435761u; c->hash[h & (c->nhash - 1)] != NONE; h++) {} c->hash[h & (c->nhash - 1)] = i; }
    }
    x = &c->it[c->nit];
    memset(x, 0, sizeof(*x));
    x->cnid = cnid; x->parent = parent; x->rec = rec; x->thread = NONE; x->dir = (uint8_t)dir;
    for (h = cnid * 2654435761u; c->hash[h & (c->nhash - 1)] != NONE; h++) {}
    c->hash[h & (c->nhash - 1)] = c->nit++;
    return HFSP_OK;
}

static uint8_t *data(struct ck *c, const struct item *x) { struct rec *r = &c->t[T_CAT].r[x->rec]; return r->p + r->kl; }

/* Nom d'un enregistrement du catalogue, pour les messages. */
static const char *show(struct ck *c, const struct rec *r)
{
    static char t[2][400];
    static int k;
    char *o = t[k ^= 1];
    const uint8_t *p = r->p + (c->v.plain ? 1 : 2);
    uint32_t n = c->v.plain ? p[5] : be16(p + 4), i, z = 0;
    for (i = 0; i < n && z < 390; i++) {
        uint32_t u = c->v.plain ? (p[6 + i] < 0x80 ? p[6 + i] : '?') : be16(p + 6 + 2 * i);
        if (u < 0x20) u = '.';
        if (u < 0x80) o[z++] = (char)u;
        else if (u < 0x800) { o[z++] = (char)(0xc0 | u >> 6); o[z++] = (char)(0x80 | (u & 63)); }
        else { o[z++] = (char)(0xe0 | u >> 12); o[z++] = (char)(0x80 | (u >> 6 & 63)); o[z++] = (char)(0x80 | (u & 63)); }
    }
    o[z] = 0;
    return o;
}

static uint32_t cat_key(const struct ck *c, uint8_t *k, uint32_t parent, const uint8_t *name, uint32_t len)
{
    uint32_t n;
    if (c->v.plain) {
        k[0] = (uint8_t)(6 + len); k[1] = 0; wb32(k + 2, parent); k[6] = (uint8_t)len;
        memcpy(k + 7, name, len);
        n = 7 + len;
        if (n & 1) k[n++] = 0;
        return n;
    }
    wb16(k, 6 + 2 * len); wb32(k + 2, parent); wb16(k + 6, len); memcpy(k + 8, name, 2 * len);
    return 8 + 2 * len;
}

static int cat_add(struct ck *c, const uint8_t *k, uint32_t kl, const uint8_t *d, uint32_t dl)
{
    struct tree *t = &c->t[T_CAT];
    t->dirty = 1; t->sorted = 0;
    return rec_add(t, k, kl, d, dl, 0);
}

static int thread_add(struct ck *c, struct item *x)
{
    struct rec *r = &c->t[T_CAT].r[x->rec];
    const uint8_t *k = r->p + (c->v.plain ? 1 : 2);
    uint8_t key[16], d[530];
    uint32_t n = c->v.plain ? k[5] : be16(k + 4), dl;
    int e;
    memset(d, 0, sizeof(d));
    if (c->v.plain) { d[0] = x->dir ? 3 : 4; wb32(d + 10, x->parent); d[14] = (uint8_t)n; memcpy(d + 15, k + 6, n); dl = 46; }
    else { wb16(d, x->dir ? 3 : 4); wb32(d + 4, x->parent); wb16(d + 8, n); memcpy(d + 10, k + 6, 2 * n); dl = 10 + 2 * n; }
    if (x->thread != NONE) c->t[T_CAT].r[x->thread].gone = 1;
    e = cat_add(c, key, cat_key(c, key, x->cnid, key, 0), d, dl);
    x->thread = c->t[T_CAT].n - 1;
    return e;
}

/* Nouveau dossier ; name en caracteres simples. */
static int folder_add(struct ck *c, uint32_t cnid, uint32_t parent, const char *name)
{
    uint8_t k[80], d[88], n[64];
    uint32_t len = (uint32_t)strlen(name), i, z = c->v.plain ? 1 : 2, dl = c->v.plain ? 70 : 88;
    int e;
    memset(d, 0, sizeof(d));
    for (i = 0; i < len; i++) if (z == 1) n[i] = (uint8_t)name[i]; else wb16(n + 2 * i, (uint8_t)name[i]);
    if (c->v.plain) { d[0] = 1; wb32(d + 6, cnid); wb32(d + 10, stamp(c)); wb32(d + 14, stamp(c)); }
    else {
        wb16(d, 1); wb16(d + 2, c->v.hfsx ? 0x10 : 0); wb32(d + 8, cnid);
        for (i = 12; i < 28; i += 4) wb32(d + i, stamp(c));
        wb32(d + 32, 99); wb32(d + 36, 99); wb16(d + 42, 040755);
    }
    e = cat_add(c, k, cat_key(c, k, parent, n, len), d, dl);
    if (!e) e = item_add(c, cnid, parent, c->t[T_CAT].n - 1, 1);
    if (e) return e;
    c->it[c->nit - 1].fresh = 1;
    return thread_add(c, &c->it[c->nit - 1]);
}

/* Le nom existe-t-il dans ce dossier ? Les ajouts recents ne sont pas tries : recherche entiere. */
static int name_taken(struct ck *c, const uint8_t *k)
{
    struct tree *t = &c->t[T_CAT];
    uint32_t i;
    for (i = 0; i < t->n; i++) if (!t->r[i].gone && !keys(t, T_CAT, k, t->r[i].p)) return 1;
    return 0;
}

static int lost_dir(struct ck *c)
{
    static const char name[] = "lost+found";
    uint8_t k[80], n[32];
    uint32_t i, len = sizeof(name) - 1;
    struct tree *t = &c->t[T_CAT];
    if (c->lost) return HFSP_OK;
    for (i = 0; i < len; i++) if (c->v.plain) n[i] = (uint8_t)name[i]; else wb16(n + 2 * i, (uint8_t)name[i]);
    cat_key(c, k, HFSP_ROOT_CNID, n, len);
    for (i = 0; i < t->n; i++) if (!t->r[i].gone && !keys(t, T_CAT, k, t->r[i].p)) {
        const uint8_t *d = rd_(&t->r[i]);
        if ((c->v.plain ? d[0] : be16(d)) != 1) return HFSP_E_UNSUPPORTED;
        c->lost = be32(d + (c->v.plain ? 6 : 8));
        return HFSP_OK;
    }
    c->lost = c->next_cnid++;
    return folder_add(c, c->lost, HFSP_ROOT_CNID, name);
}

/* Change un element de dossier ; son nom est complete s'il est deja pris. */
static int move_item(struct ck *c, uint32_t at, uint32_t parent)
{
    struct item *x = &c->it[at];
    struct rec *r = &c->t[T_CAT].r[x->rec];
    const uint8_t *k = r->p + (c->v.plain ? 1 : 2);
    uint32_t n = c->v.plain ? k[5] : be16(k + 4), z = c->v.plain ? 1 : 2, max = c->v.plain ? 31 : 255, i, kl, try_;
    uint8_t key[530], name[512], d[600];
    uint32_t dl = r->dl;
    int e;
    if (dl > sizeof(d)) return HFSP_E_CORRUPT;
    memcpy(d, r->p + r->kl, dl);
    memcpy(name, k + 6, n * z);
    for (try_ = 0; ; try_++) {
        char s[16];
        uint32_t l = try_ ? (uint32_t)snprintf(s, sizeof(s), " %u", x->cnid + try_ - 1) : 0, keep = n + l > max ? max - l : n;
        for (i = 0; i < l; i++) if (z == 1) name[keep + i] = (uint8_t)s[i]; else wb16(name + 2 * (keep + i), (uint8_t)s[i]);
        kl = cat_key(c, key, parent, name, keep + l);
        if (!name_taken(c, key)) break;
        if (try_ > 1000) return HFSP_E_EXIST;
    }
    r->gone = 1;
    e = cat_add(c, key, kl, d, dl);
    if (e) return e;
    x = &c->it[at];
    x->rec = c->t[T_CAT].n - 1; x->parent = parent;
    return thread_add(c, x);
}

/* ---- blocs d'un fichier ------------------------------------------------------------- */

static uint32_t ext_key_make(const struct ck *c, uint8_t *k, uint32_t cnid, uint8_t fork, uint32_t block)
{
    if (c->v.plain) { k[0] = 7; k[1] = fork; wb32(k + 2, cnid); wb16(k + 6, block); return 8; }
    k[0] = 0; k[1] = 10; k[2] = fork; k[3] = 0; wb32(k + 4, cnid); wb32(k + 8, block);
    return 12;
}

static void fork_read(const struct ck *c, const uint8_t *d, int rsrc, struct hfsp_fork *f)
{
    if (!c->v.plain) hi_parse_fork(d + (rsrc ? 168 : 88), f);
    else if (rsrc) hi_plain_fork(&c->v, be32(d + 36), be32(d + 40), d + 86, f);
    else hi_plain_fork(&c->v, be32(d + 26), be32(d + 30), d + 74, f);
}

/* Toutes les plages, tant qu'elles se tiennent. Rend 0 si tout est juste. */
static int fork_list(struct ck *c, uint32_t cnid, uint8_t fork, const struct hfsp_fork *f, struct exts *x, int *wrong)
{
    struct tree *t = &c->t[T_EXT];
    uint32_t per = c->v.plain ? 3 : 8, i;
    int e;
    x->n = 0; x->blocks = 0; *wrong = 0;
    for (i = 0; i < per && f->ext[i].count && x->blocks < f->blocks; i++) {
        if (f->ext[i].count > f->blocks - x->blocks) { *wrong = 1; return HFSP_OK; }
        e = exts_add(c, x, f->ext[i].start, f->ext[i].count);
        if (e == HFSP_E_CORRUPT) { *wrong = 1; return HFSP_OK; }
        if (e) return e;
    }
    while (x->blocks < f->blocks) {
        uint8_t k[16];
        uint32_t at, was = x->blocks;
        ext_key_make(c, k, cnid, fork, x->blocks);
        at = t->present && cnid != CNID_EXT ? lower(t, T_EXT, k) : t->n;
        if (at >= t->n || keys(t, T_EXT, k, t->r[at].p) || t->r[at].gone || t->r[at].dl < (c->v.plain ? 12u : 64u)) { *wrong = 1; return HFSP_OK; }
        t->r[at].seen = 1;
        for (i = 0; i < per && x->blocks < f->blocks; i++) {
            const uint8_t *d = rd_(&t->r[at]);
            uint32_t s = c->v.plain ? be16(d + 4 * i) : be32(d + 8 * i), n = hi_ext_count(&c->v, d, i);
            if (!n) break;
            if (n > f->blocks - x->blocks) { *wrong = 1; return HFSP_OK; }
            e = exts_add(c, x, s, n);
            if (e == HFSP_E_CORRUPT) { *wrong = 1; return HFSP_OK; }
            if (e) return e;
        }
        if (x->blocks == was) { *wrong = 1; return HFSP_OK; }
        for (; i < per; i++) if (c->v.plain ? be32(rd_(&t->r[at]) + 4 * i) != 0 : be64(rd_(&t->r[at]) + 8 * i) != 0) *wrong = 1;
    }
    return HFSP_OK;
}

/* Restes apres la derniere plage utile d'une description de fichier : fsck_hfs les refuse. */
static int rest(const struct ck *c, const struct hfsp_fork *f)
{
    uint32_t i, got = 0;
    for (i = 0; i < (c->v.plain ? 3u : 8u); i++) {
        if (got >= f->blocks && (f->ext[i].start || f->ext[i].count)) return 1;
        got += f->ext[i].count;
    }
    return 0;
}

static void put_exts(const struct ck *c, uint8_t *d, const struct exts *x, uint32_t from)
{
    uint32_t per = c->v.plain ? 3 : 8, i;
    for (i = 0; i < per; i++) {
        uint32_t s = from + i < x->n ? x->e[from + i].start : 0, n = from + i < x->n ? x->e[from + i].count : 0;
        if (c->v.plain) { wb16(d + 4 * i, s); wb16(d + 4 * i + 2, n); } else { wb32(d + 8 * i, s); wb32(d + 8 * i + 4, n); }
    }
}

/* Remplace les plages d'un fichier. */
static int fork_store(struct ck *c, const struct item *it, uint8_t rsrc, uint64_t size, const struct exts *x)
{
    struct tree *t = &c->t[T_EXT];
    uint8_t *d = data(c, it), fork = rsrc ? 0xff : 0, k[16], v[64];
    uint32_t per = c->v.plain ? 3 : 8, i, at = 0;
    int e;
    c->t[T_CAT].dirty = 1;
    if (c->v.plain) { wb32(d + (rsrc ? 36 : 26), (uint32_t)size); wb32(d + (rsrc ? 40 : 30), x->blocks * c->v.block_size); put_exts(c, d + (rsrc ? 86 : 74), x, 0); }
    else { d += rsrc ? 168 : 88; wb64(d, size); wb32(d + 12, x->blocks); put_exts(c, d + 16, x, 0); }
    for (i = 0; i < t->n; i++) {
        const uint8_t *p = t->r[i].p;
        if (!t->r[i].gone && (c->v.plain ? be32(p + 2) : be32(p + 4)) == it->cnid && (c->v.plain ? p[1] : p[2]) == fork) { t->r[i].gone = 1; t->dirty = 1; }
    }
    for (i = 0; i < x->n; i++) {
        if (i >= per && !(i % per)) {
            memset(v, 0, sizeof(v)); put_exts(c, v, x, i);
            t->dirty = 1; t->sorted = 0;
            e = rec_add(t, k, ext_key_make(c, k, it->cnid, fork, at), v, c->v.plain ? 12 : 64, 1);
            if (e) return e;
        }
        at += x->e[i].count;
    }
    return HFSP_OK;
}

/* Prend les blocs ; rend combien l'etaient deja. */
static uint32_t claim(struct ck *c, const struct exts *x)
{
    uint32_t i, b, twice = 0;
    for (i = 0; i < x->n; i++) for (b = x->e[i].start; b < x->e[i].start + x->e[i].count; b++) { if (bit(c->used, b)) twice++; else set(c->used, b); }
    return twice;
}

static int check_fork(struct ck *c, uint32_t at, uint8_t rsrc, struct exts *x)
{
    struct item *it = &c->it[at];
    struct rec *r = &c->t[T_CAT].r[it->rec];
    struct hfsp_fork f;
    uint32_t bs = c->v.block_size, twice;
    int wrong, e;
    fork_read(c, rd_(r), rsrc, &f);
    e = fork_list(c, it->cnid, rsrc ? 0xff : 0, &f, x, &wrong);
    if (e) return e;
    wrong |= rest(c, &f);
    if (wrong || f.size > (uint64_t)x->blocks * bs) {
        uint64_t size = f.size < (uint64_t)x->blocks * bs ? f.size : (uint64_t)x->blocks * bs;
        bad(c, "Fichier \"%s\" (%u) : liste de blocs %s ; %llu octets sur %llu gardes.", show(c, r), it->cnid, text(c, wrong ? "fausse" : "trop courte"),
            (unsigned long long)size, (unsigned long long)f.size);
        e = fork_store(c, it, rsrc, size, x);
        if (e) return e;
        if (!c->t[T_EXT].sorted) rec_sort(c, T_EXT);
    }
    twice = claim(c, x);
    if (twice) {
        bad(c, "Fichier \"%s\" (%u) : %u blocs appartiennent aussi a un autre fichier.", show(c, r), it->cnid, twice);
        e = room((void **)&c->cp, c->ncp, &c->capcp, sizeof(*c->cp));
        if (e) return e;
        c->cp[c->ncp].item = at; c->cp[c->ncp++].fork = rsrc;
    }
    return HFSP_OK;
}

/* ---- le catalogue ---------------------------------------------------------------------- */

static int cat_items(struct ck *c)
{
    struct tree *t = &c->t[T_CAT];
    uint32_t i, plain = c->v.plain;
    int e;
    c->next_cnid = 16;
    for (i = 0; i < t->n; i++) {
        struct rec *r = &t->r[i];
        const uint8_t *d = rd_(r), *k = r->p + (plain ? 1 : 2);
        uint32_t type = r->dl < 2 ? 0 : plain ? d[0] : be16(d), parent = plain ? be32(k + 1) : be32(k), n = plain ? k[5] : be16(k + 4), cnid;
        static const uint32_t min[2][5] = { { 0, 88, 248, 10, 10 }, { 0, 70, 102, 46, 46 } };
        if (type < 1 || type > 4 || r->dl < min[plain][type] || (type < 3 ? !n : n != 0) ||
            (!plain && type > 2 && (be16(d + 8) > 255 || r->dl < 10u + 2 * be16(d + 8))) || (plain && type > 2 && d[14] > 31)) {
            bad(c, "Catalogue : enregistrement invalide dans le dossier %u, retire.", parent);
            r->gone = 1; t->dirty = 1;
            continue;
        }
        if (type > 2) continue;
        cnid = plain ? be32(d + (type == 1 ? 6 : 20)) : be32(d + 8);
        if (cnid < 16 && cnid != HFSP_ROOT_CNID) { bad(c, "\"%s\" : numero %u reserve, retire.", show(c, r), cnid); r->gone = 1; t->dirty = 1; continue; }
        if (item(c, cnid)) {
            /* Le second change de numero ; ses blocs au-dela des premiers restent a l'autre. */
            bad(c, "\"%s\" : numero %u deja pris.", show(c, r), cnid);
            if (type == 1) { r->gone = 1; t->dirty = 1; continue; }
            r->seen = 2;
            continue;
        }
        if (cnid >= c->next_cnid && cnid < 0xfffffff0u) c->next_cnid = cnid + 1;
        e = item_add(c, cnid, parent, i, type == 1);
        if (e) return e;
    }
    for (i = 0; i < t->n; i++) if (t->r[i].seen == 2) {
        struct rec *r = &t->r[i];
        r->seen = 0; t->dirty = 1;
        wb32(r->p + r->kl + (plain ? 20 : 8), c->next_cnid);
        e = item_add(c, c->next_cnid++, plain ? be32(r->p + 2) : be32(r->p + 2), i, 0);
        if (e) return e;
    }
    return HFSP_OK;
}

static int cat_threads(struct ck *c)
{
    struct tree *t = &c->t[T_CAT];
    uint32_t i, plain = c->v.plain, n = t->n, items;
    int e;
    for (i = 0; i < n; i++) {
        struct rec *r = &t->r[i], *o;
        const uint8_t *d = rd_(r), *k;
        struct item *x;
        uint32_t type = r->gone ? 0 : plain ? d[0] : be16(d), len;
        if (type < 3) continue;
        x = item(c, be32(r->p + 2));
        if (!x || x->dir != (type == 3)) {
            bad(c, "Catalogue : retour du numero %u sans %s, retire.", be32(r->p + 2), text(c, type == 3 ? "dossier" : "fichier"));
            r->gone = 1; t->dirty = 1;
            continue;
        }
        x->thread = i;
        o = &t->r[x->rec]; k = o->p + (plain ? 1 : 2);
        len = plain ? k[5] : be16(k + 4);
        if (plain ? be32(d + 10) != x->parent || d[14] != len || memcmp(d + 15, k + 6, len)
                  : be32(d + 4) != x->parent || be16(d + 8) != len || memcmp(d + 10, k + 6, 2 * len)) {
            bad(c, "\"%s\" (%u) : retour vers un autre nom.", show(c, o), x->cnid);
            e = thread_add(c, x);
            if (e) return e;
        }
    }
    items = c->nit;
    for (i = 0; i < items; i++) {
        struct item *x = &c->it[i];
        if (x->thread != NONE || (plain && !x->dir && !(data(c, x)[2] & 2))) continue;
        bad(c, "\"%s\" (%u) : retour absent.", show(c, &t->r[x->rec]), x->cnid);
        e = thread_add(c, x);
        if (e) return e;
    }
    return HFSP_OK;
}

static int cat_parents(struct ck *c)
{
    struct item *x = item(c, HFSP_ROOT_CNID);
    uint32_t i, k;
    int e;
    if (x && (!x->dir || x->parent != 1)) return HFSP_E_CORRUPT;
    if (!x) {
        bad(c, "Dossier racine absent.");
        e = folder_add(c, HFSP_ROOT_CNID, 1, "Sans nom");
        if (e) return e;
    }
    for (i = 0; i < c->nit; i++) {
        uint32_t p = c->it[i].parent;
        char name[32];
        if (c->it[i].cnid == HFSP_ROOT_CNID) continue;
        x = item(c, p);
        if (x && x->dir) continue;
        if (x || (p < 16 && p != HFSP_ROOT_CNID)) {     /* le "dossier" est un fichier, ou un numero reserve */
            bad(c, "\"%s\" (%u) : range dans %u, qui n'est pas un dossier.", show(c, &c->t[T_CAT].r[c->it[i].rec]), c->it[i].cnid, p);
            e = lost_dir(c);
            if (!e) e = move_item(c, i, c->lost);
            if (e) return e;
            continue;
        }
        bad(c, "Dossier %u absent, son contenu est retrouve dans lost+found.", p);
        if (p >= c->next_cnid && p < 0xfffffff0u) c->next_cnid = p + 1;
        e = lost_dir(c);
        snprintf(name, sizeof(name), "dossier %u", p);
        if (!e) e = folder_add(c, p, c->lost, name);
        if (e) return e;
    }
    /* Dossiers qui se contiennent l'un l'autre. state : 1 en cours, 2 relie a la racine. */
    item(c, HFSP_ROOT_CNID)->state = 2;
    for (i = 0; i < c->nit; i++) {
        for (k = i; !c->it[k].state; ) { c->it[k].state = 1; k = (uint32_t)(item(c, c->it[k].parent) - c->it); }
        if (c->it[k].state == 1) {
            bad(c, "Dossier \"%s\" (%u) : contenu dans lui-meme.", show(c, &c->t[T_CAT].r[c->it[k].rec]), c->it[k].cnid);
            e = lost_dir(c);
            if (!e) e = move_item(c, k, c->lost);
            if (e) return e;
        }
        for (k = i; c->it[k].state == 1; ) { c->it[k].state = 2; k = (uint32_t)(item(c, c->it[k].parent) - c->it); }
    }
    return HFSP_OK;
}

/* Liens physiques : fichiers "iNode..." du dossier cache, et noms qui y menent. */
struct link { uint32_t ref, at; };
static int link_cmp(const void *a, const void *b)
{ const struct link *x = a, *y = b; return x->ref != y->ref ? (x->ref < y->ref ? -1 : 1) : x->at < y->at ? -1 : x->at > y->at; }

static int is_name(const struct rec *r, const uint16_t *n, uint32_t len)
{ uint32_t i; if (be16(r->p + 6) != len) return 0; for (i = 0; i < len; i++) if (be16(r->p + 8 + 2 * i) != n[i]) return 0; return 1; }

static int cat_links(struct ck *c)
{
    struct tree *t = &c->t[T_CAT];
    struct link *l = NULL;
    uint32_t n = 0, cap = 0, i, j, k, items = c->nit;
    uint16_t name[24] = { 0 };
    int e = HFSP_OK;
    if (c->v.plain) return HFSP_OK;
    for (i = 0; i < 17; i++) name[4 + i] = (uint8_t)"HFS+ Private Data"[i];
    for (i = 0; i < c->nit; i++) if (c->it[i].parent == HFSP_ROOT_CNID && c->it[i].dir && is_name(&t->r[c->it[i].rec], name, 21)) c->private_dir = c->it[i].cnid;
    for (i = 0; i < items; i++) if (!c->it[i].dir && !memcmp(data(c, &c->it[i]) + 48, "hlnkhfs+", 8)) {
        e = room((void **)&l, n, &cap, sizeof(*l));
        if (e) goto out;
        l[n].ref = be32(data(c, &c->it[i]) + 44); l[n++].at = i;
    }
    if (n) qsort(l, n, sizeof(*l), link_cmp);
    for (i = 0; i < items; i++) {
        uint8_t *d;
        uint32_t ref = 0, z, first = NONE;
        const struct rec *r = &t->r[c->it[i].rec];
        if (c->it[i].dir) continue;
        if (!c->private_dir || c->it[i].parent != c->private_dir) {
            d = data(c, &c->it[i]);
            if (!memcmp(d + 48, "hlnkhfs+", 8) || !memcmp(d + 48, "fdrpMACS", 8)) continue;
            if (!(be16(d + 2) & 0x20) && ((be16(d + 42) & 0170000) != 0100000 || be32(d + 44) < 2)) continue;
            bad(c, "\"%s\" (%u) : note a tort comme ayant plusieurs noms.", show(c, r), c->it[i].cnid);
            wb16(d + 2, be16(d + 2) & ~0x20u);
            if ((be16(d + 42) & 0170000) == 0100000) wb32(d + 44, 1);
            t->dirty = 1;
            continue;
        }
        z = be16(r->p + 6);
        if (z < 6 || z > 15 || be16(r->p + 8) != 'i' || be16(r->p + 10) != 'N') continue;
        for (j = 5; j < z; j++) ref = ref * 10 + (uint32_t)(be16(r->p + 8 + 2 * j) - '0');
        for (j = 0, k = n; j < k; ) { uint32_t m = (j + k) / 2; if (l[m].ref < ref) j = m + 1; else k = m; }
        for (k = j; k < n && l[k].ref == ref; k++) c->it[l[k].at].state = 3;
        d = data(c, &c->it[i]);
        if (k == j) {
            bad(c, "Contenu \"%s\" sans aucun nom, range dans lost+found.", show(c, r));
            e = lost_dir(c);
            if (!e) e = move_item(c, i, c->lost);
            if (e) goto out;
            d = data(c, &c->it[i]);
            wb32(d + 44, 1); wb16(d + 2, be16(d + 2) & ~0x20u);
            continue;
        }
        if (be32(d + 44) != k - j) {
            bad(c, "Contenu \"%s\" : %u noms annonces, %u trouves.", show(c, r), be32(d + 44), k - j);
            wb32(d + 44, k - j); t->dirty = 1;
        }
        if (be16(d + 2) & 0x20) {                   /* chaine des noms : juste, ou refaite */
            uint32_t at = be32(d + 4), prev = 0, seen = 0;
            while (at && seen <= k - j) {
                struct item *x = item(c, at);
                const uint8_t *q = x && !x->dir ? data(c, x) : NULL;
                if (!q || memcmp(q + 48, "hlnkhfs+", 8) || be32(q + 44) != ref || be32(q + 32) != prev) break;
                prev = at; at = be32(q + 36); seen++;
            }
            if (at || seen != k - j) {
                bad(c, "Contenu \"%s\" : chaine de ses noms fausse.", show(c, r));
                for (z = j; z < k; z++) {
                    uint8_t *q = data(c, &c->it[l[z].at]);
                    wb16(q + 2, be16(q + 2) | 0x20);
                    wb32(q + 32, z > j ? c->it[l[z - 1].at].cnid : 0);
                    wb32(q + 36, z + 1 < k ? c->it[l[z + 1].at].cnid : 0);
                }
                first = c->it[l[j].at].cnid;
                wb32(d + 4, first); t->dirty = 1;
            }
        }
    }
    for (i = 0; i < n; i++) if (c->it[l[i].at].state != 3) {
        struct item *x = &c->it[l[i].at];
        bad(c, "Lien physique \"%s\" (%u) : contenu absent, nom retire.", show(c, &t->r[x->rec]), x->cnid);
        t->r[x->rec].gone = 1; if (x->thread != NONE) t->r[x->thread].gone = 1;
        x->state = 9; t->dirty = 1;
    }
out:
    free(l);
    return e;
}

static int cat_counts(struct ck *c)
{
    uint32_t i;
    c->codings = c->v.plain ? 0 : be64(c->vh + 72);
    for (i = 0; i < c->nit; i++) {
        struct item *p;
        if (c->it[i].state != 9) {
            uint8_t *d = data(c, &c->it[i]);
            uint32_t junk = c->it[i].dir ? be16(d + 2) & 3 : c->v.plain ? be16(d + 24) | be16(d + 34) | be32(d + 98) : 0;
            if (junk) {
                bad(c, "\"%s\" (%u) : valeurs reservees non nulles.", show(c, &c->t[T_CAT].r[c->it[i].rec]), c->it[i].cnid);
                if (c->it[i].dir) wb16(d + 2, be16(d + 2) & ~3u); else { wb16(d + 24, 0); wb16(d + 34, 0); wb32(d + 98, 0); }
                c->t[T_CAT].dirty = 1;
            }
        }
        if (!c->v.plain && c->it[i].state != 9) {
            uint8_t *d = data(c, &c->it[i]);
            uint32_t code = be32(d + 80), type = be16(d + 42) >> 12;
            const char *name = show(c, &c->t[T_CAT].r[c->it[i].rec]);
            if (code >= 48 && code != 152 && code != 140) {
                bad(c, "\"%s\" (%u) : alphabet du nom inconnu.", name, c->it[i].cnid);
                wb32(d + 80, code = 0); c->t[T_CAT].dirty = 1;
            }
            c->codings |= 1ull << (code == 152 ? 48 : code == 140 ? 49 : code);
            if (be16(d + 42) && (c->it[i].dir ? type != 4 : type != 1 && type != 2 && type != 6 && type != 8 && type != 10 && type != 12)) {
                bad(c, "\"%s\" (%u) : genre de fichier faux dans les droits.", name, c->it[i].cnid);
                wb16(d + 42, (be16(d + 42) & 07777) | (c->it[i].dir ? 040000 : 0100000)); c->t[T_CAT].dirty = 1;
            }
        }
        if (c->it[i].state == 9 || c->it[i].cnid == HFSP_ROOT_CNID) continue;
        p = item(c, c->it[i].parent);
        p->kids++; p->dirs += c->it[i].dir;
        if (c->it[i].dir) c->dirs++; else c->files++;
    }
    for (i = 0; i < c->nit; i++) {
        struct item *x = &c->it[i];
        uint8_t *d = data(c, x);
        uint32_t has;
        if (!x->dir) continue;
        has = c->v.plain ? be16(d + 4) : be32(d + 4);
        if (has != x->kids) {
            if (!x->fresh) bad(c, "Dossier \"%s\" (%u) : %u elements annonces, %u trouves.", show(c, &c->t[T_CAT].r[x->rec]), x->cnid, has, x->kids);
            if (c->v.plain) wb16(d + 4, x->kids); else wb32(d + 4, x->kids);
            c->t[T_CAT].dirty = 1;
        }
        if (!c->v.plain && (be16(d + 2) & 0x10) && be32(d + 84) != x->dirs) {
            if (!x->fresh) bad(c, "Dossier \"%s\" (%u) : %u sous-dossiers annonces, %u trouves.", show(c, &c->t[T_CAT].r[x->rec]), x->cnid, be32(d + 84), x->dirs);
            wb32(d + 84, x->dirs); c->t[T_CAT].dirty = 1;
        }
    }
    return HFSP_OK;
}

static int attrs_check(struct ck *c, struct exts *x)
{
    struct tree *t = &c->t[T_ATTR];
    uint32_t i, j, id, last = NONE;
    int e;
    for (i = 0; i < t->n; i++) {
        struct rec *r = &t->r[i];
        const uint8_t *d = rd_(r), *k = r->p + 2;
        struct item *it;
        uint32_t type = r->dl < 4 ? 0 : be32(d);
        id = be32(k + 2); it = item(c, id);
        if (!it || it->state == 9 || (type != 0x10 && type != 0x20 && type != 0x30) || (type == 0x20 && r->dl < 88) || (type == 0x30 && r->dl < 72) ||
            (type == 0x10 && (r->dl < 16 || be32(d + 12) > r->dl - 16))) {
            bad(c, "Attribut %s, retire (numero %u).", text(c, it ? "invalide" : "sans fichier"), id);
            r->gone = 1; t->dirty = 1;
            continue;
        }
        if (type != 0x10) {
            x->n = 0; x->blocks = 0;
            for (j = 0; j < 8; j++) {
                const uint8_t *q = d + (type == 0x20 ? 24 : 8) + 8 * j;
                if (!be32(q + 4)) break;
                e = exts_add(c, x, be32(q), be32(q + 4));
                if (e == HFSP_E_NOMEM) return e;
                if (e) { bad(c, "Attribut du numero %u : blocs impossibles, retire.", id); r->gone = 1; t->dirty = 1; x->n = 0; break; }
            }
            if (claim(c, x)) {
                bad(c, "Attribut du numero %u : blocs partages avec un autre element.", id);
                e = room((void **)&c->cp, c->ncp, &c->capcp, sizeof(*c->cp));
                if (e) return e;
                c->cp[c->ncp].item = i; c->cp[c->ncp++].fork = 2;
            }
        }
        if (id != last && !(be16(data(c, it) + 2) & 4)) {
            bad(c, "\"%s\" (%u) : attributs non signales.", show(c, &c->t[T_CAT].r[it->rec]), id);
            wb16(data(c, it) + 2, be16(data(c, it) + 2) | 4); c->t[T_CAT].dirty = 1;
        }
        it->state = it->state == 9 ? 9 : 5;
        last = id;
    }
    for (i = 0; i < c->nit; i++) {
        uint8_t *d = data(c, &c->it[i]);
        if (c->it[i].state == 9 || c->it[i].state == 5 || !(be16(d + 2) & 4)) continue;
        bad(c, "\"%s\" (%u) : attributs annonces mais absents.", show(c, &c->t[T_CAT].r[c->it[i].rec]), c->it[i].cnid);
        wb16(d + 2, be16(d + 2) & ~0xcu); c->t[T_CAT].dirty = 1;
    }
    return HFSP_OK;
}

/* ---- le volume ---------------------------------------------------------------------------- */

static int head_ok(struct ck *c, const uint8_t *h, uint64_t size)
{
    uint32_t sig = be16(h), bs;
    if (sig == 0x4244) {
        bs = be32(h + 0x14);
        return bs >= 512 && !(bs % 512) && be16(h + 0x12) && h[0x24] <= 27 && (uint64_t)be16(h + 0x1c) * 512 + (uint64_t)be16(h + 0x12) * bs <= size &&
               (uint64_t)be16(h + 0x0e) * 512 + (be16(h + 0x12) + 7) / 8 <= (uint64_t)be16(h + 0x1c) * 512;
    }
    (void)c;
    if (!((sig == 0x482b && be16(h + 2) == 4) || (sig == 0x4858 && be16(h + 2) == 5))) return 0;
    bs = be32(h + 40);
    return bs >= 512 && !(bs & (bs - 1)) && bs <= 1u << 30 && be32(h + 44) && (uint64_t)be32(h + 44) * bs <= size;
}

static int volume_open(struct ck *c, const struct hfsp_ops *ops, void *ctx, uint64_t size)
{
    struct hfsp_vol *v = &c->v;
    uint8_t *h = c->vh, a[512];
    int e;
    memset(v, 0, sizeof(*v));
    v->ops = ops; v->ctx = ctx; v->part_size = size;
    if (size < 4096) return HFSP_E_NOTHFS;
    e = ops->read(ctx, 1024, h, 512);
    if (e) return e;
    /* La copie de secours en fin de volume ne suffit pas : elle peut survivre a un formatage dans un autre format. */
    if (!(be16(h) == 0x4244 ? be16(h + 0x7c) != 0x4858 : be32(h) == 0x482b0004 || be32(h) == 0x48580005)) return HFSP_E_NOTHFS;
    if (be16(h) == 0x4244 && be16(h + 0x7c) == 0x482b) {
        v->base = (uint64_t)be16(h + 0x1c) * 512 + (uint64_t)be16(h + 0x7e) * be32(h + 0x14);
        if (v->base > size - 4096) return HFSP_E_CORRUPT;
        if (c->r->repair) return HFSP_E_UNSUPPORTED;            /* volume HFS+ dans une enveloppe HFS */
        e = ops->read(ctx, v->base + 1024, h, 512);
        if (e) return e;
    }
    if (!head_ok(c, h, size - v->base)) {
        uint64_t at = size - 1024;
        if (v->base) return HFSP_E_CORRUPT;
        e = ops->read(ctx, at, a, 512);
        if (e) return e;
        if (!head_ok(c, a, size)) return HFSP_E_NOTHFS;
        bad(c, "En-tete du volume illisible, copie de secours utilisee.");
        memcpy(h, a, 512);
        c->alt = 1;
    } else {
        v->plain = be16(h) == 0x4244;
        e = hi_log_replay(v, h);
        if (e) return e;
        if (v->w) { e = hi_read(v, v->base + 1024, h, 512); if (e) return e; }
        if (!head_ok(c, h, size - v->base)) return HFSP_E_CORRUPT;
    }
    v->plain = be16(h) == 0x4244;
    if (v->plain) {
        v->base = (uint64_t)be16(h + 0x1c) * 512; v->block_size = be32(h + 0x14); v->total_blocks = be16(h + 0x12);
        c->bm_off = (uint64_t)be16(h + 0x0e) * 512; c->bm_size = (v->total_blocks + 7) / 8;
    } else {
        v->hfsx = be16(h) == 0x4858; v->block_size = be32(h + 40); v->total_blocks = be32(h + 44); v->journaled = be32(h + 4) >> 13 & 1;
    }
    return HFSP_OK;
}

static int special(struct ck *c, struct exts *x, const struct hfsp_fork *f, uint32_t cnid, const char *name)
{
    int wrong, e = fork_list(c, cnid, 0, f, x, &wrong);
    if (!e && (wrong || rest(c, f))) { bad(c, "%s : liste de blocs fausse.", text(c, name)); c->redo = 1; }
    return e;
}

/* Blocs des deux en-tetes du volume. */
static void claim_ends(struct ck *c)
{
    uint64_t bs = c->v.block_size, end = c->v.base ? c->v.total_blocks * bs : c->v.part_size;
    uint32_t i;
    for (i = 0; i < c->v.total_blocks && i * bs < 1536; i++) set(c->used, i);
    for (i = c->v.total_blocks; i && i * bs > end - 1024; i--) set(c->used, i - 1);
}

/* Blocs defectueux du disque, notes au numero 5. */
static void claim_bad(struct ck *c, const struct rec *r)
{
    uint32_t j, b;
    for (j = 0; j < (c->v.plain ? 3u : 8u); j++) {
        uint32_t s = c->v.plain ? be16(rd_(r) + 4 * j) : be32(rd_(r) + 8 * j), n = hi_ext_count(&c->v, rd_(r), j);
        for (b = 0; b < n && s < c->v.total_blocks - b; b++) set(c->used, s + b);
    }
}
static uint32_t ext_cnid(const struct ck *c, const struct rec *r) { return be32(r->p + (c->v.plain ? 2 : 4)); }

static int check_all(struct ck *c)
{
    struct hfsp_vol *v = &c->v;
    const uint8_t *h = c->vh;
    struct hfsp_fork f;
    struct exts x = { NULL, 0, 0, 0 };
    uint32_t i, n, extra = 0, lack = 0;
    uint64_t size[TREES] = { 0, 0, 0 };
    int e;
    c->used = calloc(1, v->total_blocks / 8 + 1); c->old = calloc(1, v->total_blocks / 8 + 1);
    if (!c->used || !c->old) return HFSP_E_NOMEM;
    if (!c->alt && !(v->plain ? h[0x0a] & 1 : be32(h + 4) >> 8 & 1) && !(v->w && v->w->trusted)) { if (c->settled) c->need = 1; else bad(c, "Le volume n'a pas ete ferme proprement."); }
    if (!v->plain && be32(h + 4) >> 11 & 1) bad(c, "Le volume est marque comme abime.");
    if (v->journaled && !v->w && !c->alt && !memcmp(h + 8, "HFSJ", 4)) { bad(c, "Journal illisible : le volume n'en aura plus."); c->no_journal = 1; }

    /* arbres : celui des extents d'abord, il decrit la suite des deux autres */
    if (v->plain) hi_plain_fork(v, be32(h + 0x82), be32(h + 0x82), h + 0x86, &f); else hi_parse_fork(h + 192, &f);
    e = special(c, &c->t[T_EXT].x, &f, CNID_EXT, "Arbre des extents");
    if (!e) e = tree_load(c, T_EXT, f.size);
    if (e) goto out;
    if (v->plain) hi_plain_fork(v, be32(h + 0x92), be32(h + 0x92), h + 0x96, &f); else hi_parse_fork(h + 272, &f);
    size[T_CAT] = f.size;
    e = special(c, &c->t[T_CAT].x, &f, CNID_CAT, "Catalogue");
    if (!e) e = tree_load(c, T_CAT, size[T_CAT]);
    if (e) goto out;
    if (!v->plain) {
        hi_parse_fork(h + 352, &f);
        if (f.blocks) {
            e = special(c, &c->t[T_ATTR].x, &f, CNID_ATTR, "Arbre des attributs");
            if (!e) e = tree_load(c, T_ATTR, f.size);
            if (e) goto out;
        }
        hi_parse_fork(h + 112, &f);
        c->bm_size = f.size;
        e = special(c, &c->bm, &f, CNID_ALLOC, "Carte des blocs");
        if (e) goto out;
        if (c->bm_size < ((uint64_t)v->total_blocks + 7) / 8) { bad(c, "Carte des blocs trop petite."); c->bm_size = ((uint64_t)v->total_blocks + 7) / 8; }
        hi_parse_fork(h + 432, &f);
        if (f.blocks) { e = special(c, &c->start, &f, 7, "Fichier de demarrage"); if (e) goto out; }
        claim_ends(c);
        if (claim(c, &c->bm) || claim(c, &c->start)) bad(c, "Carte des blocs ou fichier de demarrage : blocs partages.");
    }
    for (i = 0; i < TREES; i++) if (claim(c, &c->t[i].x)) { bad(c, "Arbre %s : blocs partages avec un autre arbre.", text(c, tree_name[i])); c->t[i].dirty = 1; }

    e = cat_items(c);
    if (!e) e = cat_threads(c);
    if (!e) e = cat_parents(c);
    if (!e) e = cat_links(c);
    if (e) goto out;
    n = c->nit;
    for (i = 0; i < n; i++) {
        if (c->it[i].dir || c->it[i].state == 9) continue;
        e = check_fork(c, i, 0, &x);
        if (!e) e = check_fork(c, i, 1, &x);
        if (e) goto out;
    }
    /* suites de plages sans fichier */
    for (i = 0; i < c->t[T_EXT].n; i++) {
        struct rec *r = &c->t[T_EXT].r[i];
        uint32_t id = ext_cnid(c, r);
        if (r->gone || r->seen) continue;
        if (id == 5) { claim_bad(c, r); continue; }
        bad(c, "Liste de blocs du numero %u sans fichier, retiree.", id);
        r->gone = 1; c->t[T_EXT].dirty = 1;
    }
    e = attrs_check(c, &x);
    if (!e) e = cat_counts(c);
    if (e) goto out;

    /* carte des blocs */
    n = (v->total_blocks + 7) / 8;
    if (v->plain) e = hi_read(v, c->bm_off, c->old, n);
    else for (i = 0; i < n && !e; i += 65536) if (xio(c, &c->bm, i, c->old + i, n - i < 65536 ? n - i : 65536, 0)) { bad(c, "Carte des blocs illisible."); break; }
    if (e) goto out;
    for (i = 0; i < v->total_blocks; i++) {
        int u = bit(c->used, i);
        if (!u) c->free_blocks++;
        if (u && !bit(c->old, i)) lack++;
        if (!u && bit(c->old, i)) extra++;
    }
    if (lack) bad(c, "Carte des blocs : %u blocs utilises y sont notes libres.", lack);
    if (extra) bad(c, "Carte des blocs : %u blocs libres y sont notes utilises.", extra);
    if (v->plain) {
        struct item *root = item(c, HFSP_ROOT_CNID);
        const uint8_t *k = c->t[T_CAT].r[root->rec].p;      /* le nom du volume est celui de sa racine */
        n = k[6] < 27 ? k[6] : 27;
        if (h[0x24] != n || memcmp(h + 0x25, k + 7, n)) {
            bad(c, "Nom du volume different de celui de sa racine.");
            memset(c->vh + 0x24, 0, 28); c->vh[0x24] = (uint8_t)n; memcpy(c->vh + 0x25, k + 7, n);
        }
        if (be16(h + 0x22) != c->free_blocks) bad(c, "Blocs libres : %u annonces, %u trouves.", be16(h + 0x22), c->free_blocks);
        if (be32(h + 0x54) != c->files || be32(h + 0x58) != c->dirs) bad(c, "Fichiers et dossiers : %u et %u annonces, %u et %u trouves.", be32(h + 0x54), be32(h + 0x58), c->files, c->dirs);
        if (be16(h + 0x0c) != (uint16_t)(root->kids - root->dirs) || be16(h + 0x52) != (uint16_t)root->dirs) bad(c, "Nombre d'elements de la racine faux.");
        if (be32(h + 0x1e) < c->next_cnid) bad(c, "Prochain numero de fichier deja pris."); else c->next_cnid = be32(h + 0x1e);
    } else {
        if (be64(h + 72) != c->codings) bad(c, "Liste des alphabets utilises incomplete.");
        if (be32(h + 48) != c->free_blocks) bad(c, "Blocs libres : %u annonces, %u trouves.", be32(h + 48), c->free_blocks);
        if (be32(h + 32) != c->files || be32(h + 36) != c->dirs) bad(c, "Fichiers et dossiers : %u et %u annonces, %u et %u trouves.", be32(h + 32), be32(h + 36), c->files, c->dirs);
        if (!(be32(h + 4) & 0x1000)) { if (be32(h + 64) < c->next_cnid) bad(c, "Prochain numero de fichier deja pris."); else c->next_cnid = be32(h + 64); }
        else if (be32(h + 64) >= 16) c->next_cnid = be32(h + 64);
    }
out:
    free(x.e);
    return e;
}

/* ---- reparation ------------------------------------------------------------------------------ */

/* Blocs libres pour want blocs, en au plus max plages, pris dans la carte calculee. D'abord ceux que le
 * disque aussi dit libres : les autres contiennent peut-etre des restes d'un fichier perdu. */
static int take(struct ck *c, uint32_t want, uint32_t max, struct exts *x)
{
    int pass, e;
    uint32_t top = c->v.total_blocks - (c->v.plain ? 1 : 0);
    x->n = 0; x->blocks = 0;
    for (pass = 0; pass < 2; pass++) {
        while (x->blocks < want && x->n < max) {
            uint32_t i, run = 0, best = 0, at = 0;
            for (i = 0; i <= top; i++) {
                if (i < top && !bit(c->used, i) && (pass || !bit(c->old, i))) { run++; if (run >= want - x->blocks) { best = run; at = i + 1 - run; break; } continue; }
                if (run > best) { best = run; at = i - run; }
                run = 0;
            }
            if (!best) break;
            for (i = at; i < at + best; i++) set(c->used, i);
            e = exts_add(c, x, at, best);
            if (e) return e;
        }
        if (x->blocks >= want) return HFSP_OK;
        { uint32_t i, b; for (i = 0; i < x->n; i++) for (b = 0; b < x->e[i].count; b++) clr(c->used, x->e[i].start + b); }
        x->n = 0; x->blocks = 0;
    }
    return HFSP_E_NOSPACE;
}
/* Un fichier dont des blocs servent aussi a un autre recoit sa copie. */
static int unshare(struct ck *c)
{
    struct exts x = { NULL, 0, 0, 0 }, y = x;
    uint8_t *b = malloc(1u << 20);
    uint32_t i;
    int e = b ? HFSP_OK : HFSP_E_NOMEM, wrong;
    rec_sort(c, T_EXT);
    for (i = 0; !e && i < c->ncp; i++) {
        struct item *it = c->cp[i].fork == 2 ? NULL : &c->it[c->cp[i].item];
        struct hfsp_fork f = { 0 };
        uint64_t at, all;
        uint8_t *q = NULL;
        if (c->cp[i].fork == 2) {
            struct rec *r = &c->t[T_ATTR].r[c->cp[i].item];
            uint32_t j;
            q = r->p + r->kl + (be32(rd_(r)) == 0x20 ? 24 : 8);
            for (x.n = x.blocks = j = 0; !e && j < 8 && be32(q + 8 * j + 4); j++) e = exts_add(c, &x, be32(q + 8 * j), be32(q + 8 * j + 4));
            c->t[T_ATTR].dirty = 1;
        } else {
        fork_read(c, data(c, it), c->cp[i].fork, &f);
        e = fork_list(c, it->cnid, c->cp[i].fork ? 0xff : 0, &f, &x, &wrong);
        }
        if (!e) e = take(c, x.blocks, q ? 8 : NONE, &y);
        all = (uint64_t)x.blocks * c->v.block_size;
        for (at = 0; !e && at < all; at += 1u << 20) {
            uint32_t n = all - at < 1u << 20 ? (uint32_t)(all - at) : 1u << 20;
            e = xio(c, &x, at, b, n, 0);
            if (!e) e = xio(c, &y, at, b, n, 1);
        }
        if (!e && q) put_exts(c, q, &y, 0);
        else if (!e) e = fork_store(c, it, c->cp[i].fork, f.size, &y);
        if (!c->t[T_EXT].sorted) rec_sort(c, T_EXT);
    }
    free(b); free(x.e); free(y.e);
    return e;
}

struct plan { uint32_t *first; uint32_t n, cap; };      /* premier enregistrement de chaque noeud, par niveau */

/* Enregistrement en tete du noeud i du niveau lev. */
static const struct rec *head_rec(const struct tree *t, const struct plan *p, uint32_t lev, uint32_t i)
{ for (; lev; lev--) i = p[lev].first[i]; return &t->r[i]; }

static uint32_t index_key(const struct tree *t, const struct rec *r, uint8_t *k)
{
    uint32_t kl = r->kl, max = (uint32_t)t->bt.max_key + (t->bt.plain ? 1 : 2);
    memcpy(k, r->p, kl);
    if (t->bt.plain || !(t->attrs & 4)) {
        max += max & 1;
        if (kl < max) { memset(k + kl, 0, max - kl); kl = max; }
        if (t->bt.plain) k[0] = (uint8_t)t->bt.max_key; else wb16(k, t->bt.max_key);
    }
    return kl;
}

static int tree_write(struct ck *c, int which)
{
    struct tree *t = &c->t[which];
    uint32_t ns = t->bt.node_size, bs = c->v.block_size, i, j, lev, depth = 0, need, maps, total, node, usedn, first[17], count[17];
    struct plan p[17];
    struct exts x = { NULL, 0, 0, 0 };
    uint8_t *b = malloc(ns), k[600];
    uint64_t size;
    int e = b ? HFSP_OK : HFSP_E_NOMEM;
    memset(p, 0, sizeof(p)); memset(first, 0, sizeof(first)); memset(count, 0, sizeof(count));
    rec_sort(c, which);
    /* repartition : un noeud garde un dixieme de libre */
    for (lev = 1; !e && lev <= 16; lev++) {
        uint32_t n = lev == 1 ? t->n : p[lev - 1].n, left = 0;
        if (!n || (lev > 1 && n == 1)) break;
        depth = lev;
        for (i = 0; i < n && !e; i++) {
            const struct rec *r = head_rec(t, p, lev - 1, i);
            uint32_t l = lev == 1 ? r->kl + r->dl : index_key(t, r, k) + 4;
            l += (l & 1) + 2;
            if (l > ns - 14 - 2) { e = HFSP_E_CORRUPT; break; }
            if (l > left) {
                e = room((void **)&p[lev].first, p[lev].n, &p[lev].cap, sizeof(uint32_t));
                if (e) break;
                p[lev].first[p[lev].n++] = i;
                left = ns - 14 - 2 - (ns - 16) / 10;
                if (l > left) left = l;
            }
            left -= l;
        }
    }
    if (e) goto out;
    need = 1;
    for (lev = 1; lev <= depth; lev++) need += p[lev].n;
    need += need / 8 + 8;
    if (need < t->nodes) need = t->nodes;
    for (i = 0; ; i++) {
        uint32_t cap = (ns - 14 - 106 - 128 - 8) * 8, unit = bs > ns ? bs / ns : 1, more = (ns - 20) * 8;
        total = (need + unit - 1) / unit * unit;
        if (bs < ns) total = need;
        maps = total > cap ? (total - cap + more - 1) / more : 0;
        for (usedn = 1 + maps, lev = 1; lev <= depth; lev++) usedn += p[lev].n;
        if (usedn < total) break;
        need = usedn + 8;
    }
    size = (uint64_t)total * ns;
    e = take(c, (uint32_t)((size + bs - 1) / bs), c->v.plain ? 3 : 8, &x);
    if (e == HFSP_E_NOSPACE && need > usedn + 8) {      /* au plus juste */
        total = usedn + 8; if (bs > ns) total = (total + bs / ns - 1) / (bs / ns) * (bs / ns);
        maps = total > (ns - 256) * 8 ? maps : 0;
        for (usedn = 1 + maps, lev = 1; lev <= depth; lev++) usedn += p[lev].n;
        size = (uint64_t)total * ns;
        e = take(c, (uint32_t)((size + bs - 1) / bs), c->v.plain ? 3 : 8, &x);
    }
    if (e) goto out;
    /* place : en-tete, cartes, feuilles, puis chaque niveau */
    for (node = 1 + maps, lev = 1; lev <= depth; lev++) { first[lev] = node; count[lev] = p[lev].n; node += p[lev].n; }
    for (lev = 1; !e && lev <= depth; lev++) {
        /* i : noeud du niveau ; les enregistrements d'un index sont les noeuds du niveau d'en dessous */
        for (i = 0; !e && i < count[lev]; i++) {
            uint32_t from = p[lev].first[i], to = i + 1 < count[lev] ? p[lev].first[i + 1] : lev == 1 ? t->n : count[lev - 1], o = 14;
            memset(b, 0, ns);
            wb32(b, i + 1 < count[lev] ? first[lev] + i + 1 : 0); wb32(b + 4, i ? first[lev] + i - 1 : 0);
            b[8] = lev == 1 ? 0xff : 0; b[9] = (uint8_t)lev; wb16(b + 10, to - from);
            for (j = from; j < to; j++) {
                wb16(b + ns - 2 * (j - from + 1), o);
                if (lev == 1) { memcpy(b + o, t->r[j].p, t->r[j].kl + t->r[j].dl); o += t->r[j].kl + t->r[j].dl; }
                else { uint32_t kl = index_key(t, head_rec(t, p, lev - 1, j), b + o); wb32(b + o + kl, first[lev - 1] + j); o += kl + 4; }
                o += o & 1;
            }
            wb16(b + ns - 2 * (to - from + 1), o);
            e = xio(c, &x, (uint64_t)(first[lev] + i) * ns, b, ns, 1);
        }
    }
    /* noeuds libres a zero, puis cartes et en-tete */
    memset(b, 0, ns);
    for (i = usedn; !e && i < total; i++) e = xio(c, &x, (uint64_t)i * ns, b, ns, 1);
    for (i = 0; !e && i <= maps; i++) {
        uint32_t cap = (ns - 256) * 8, more = (ns - 20) * 8, lo = i ? cap + (i - 1) * more : 0, n = i ? more : cap;
        memset(b, 0, ns);
        wb32(b, i < maps ? i + 1 : 0); wb32(b + 4, 0);
        b[8] = i ? 2 : 1;
        if (i) { wb16(b + 10, 1); wb16(b + ns - 2, 14); wb16(b + ns - 4, 14 + ns - 20); }
        else {
            uint8_t *q = b + 14;
            memcpy(q, t->head, 106); memcpy(b + 120, t->user, 128);
            wb16(b + 10, 3); wb16(b + ns - 2, 14); wb16(b + ns - 4, 120); wb16(b + ns - 6, 248); wb16(b + ns - 8, ns - 8);
            wb16(q, depth); wb32(q + 2, depth ? first[depth] : 0); wb32(q + 6, t->n);
            wb32(q + 10, depth ? first[1] : 0); wb32(q + 14, depth ? first[1] + count[1] - 1 : 0);
            wb16(q + 18, ns); wb16(q + 20, t->bt.max_key); wb32(q + 22, total); wb32(q + 26, total - usedn);
            if (!be32(q + 32)) wb32(q + 32, (bs > ns ? bs : ns) * 4);
            wb32(q + 38, t->attrs);
        }
        for (j = lo; j < usedn && j < lo + n; j++) set(b + (i ? 14 : 248), j - lo);
        e = xio(c, &x, (uint64_t)i * ns, b, ns, 1);
    }
    if (e) goto out;
    {
        uint8_t *h = c->vh, *q = h + (which == T_EXT ? 192 : which == T_CAT ? 272 : 352);
        if (c->v.plain) { q = h + (which == T_EXT ? 0x82 : 0x92); wb32(q, (uint32_t)size); put_exts(c, q + 4, &x, 0); }
        else { wb64(q, size); wb32(q + 12, x.blocks); put_exts(c, q + 16, &x, 0); }
    }
    free(t->x.e); t->x = x; x.e = NULL;
out:
    for (lev = 0; lev < 17; lev++) free(p[lev].first);
    free(b); free(x.e);
    return e;
}

/* Dans c->used : tout sauf les arbres et la carte. A appeler avant de reecrire le catalogue. */
static int claim_files(struct ck *c)
{
    struct exts x = { NULL, 0, 0, 0 };
    uint32_t i, j;
    int e = HFSP_OK, wrong;
    if (!c->v.plain) claim_ends(c);
    (void)claim(c, &c->start);
    for (i = 0; !e && i < c->nit; i++) for (j = 0; !e && j < 2; j++) {
        struct hfsp_fork f;
        if (c->it[i].dir || c->it[i].state == 9) continue;
        fork_read(c, data(c, &c->it[i]), (int)j, &f);
        e = fork_list(c, c->it[i].cnid, j ? 0xff : 0, &f, &x, &wrong);
        if (!e && (wrong || claim(c, &x))) e = HFSP_E_CORRUPT;      /* encore un partage : la copie a echoue */
    }
    for (i = 0; i < c->t[T_EXT].n; i++) if (!c->t[T_EXT].r[i].gone && ext_cnid(c, &c->t[T_EXT].r[i]) == 5) claim_bad(c, &c->t[T_EXT].r[i]);
    for (i = 0; !e && i < c->t[T_ATTR].n; i++) {
        const struct rec *r = &c->t[T_ATTR].r[i];
        const uint8_t *d = rd_(r);
        if (r->gone || be32(d) == 0x10) continue;
        x.n = 0; x.blocks = 0;
        for (d += be32(d) == 0x20 ? 24 : 8, j = 0; !e && j < 8 && be32(d + 8 * j + 4); j++) e = exts_add(c, &x, be32(d + 8 * j), be32(d + 8 * j + 4));
        if (!e && claim(c, &x)) e = HFSP_E_CORRUPT;
    }
    free(x.e);
    return e;
}

/* Un fichier systeme reecrit n'a plus de suite dans l'arbre des extents. */
static void drop_more(struct ck *c, uint32_t cnid)
{
    struct tree *t = &c->t[T_EXT];
    uint32_t i;
    for (i = 0; i < t->n; i++) if (!t->r[i].gone && ext_cnid(c, &t->r[i]) == cnid) { t->r[i].gone = 1; t->dirty = 1; }
}

static int repair(struct ck *c)
{
    struct hfsp_vol *v = &c->v;
    uint8_t *h = c->vh, *busy = c->used, *keep;
    struct exts nb = { NULL, 0, 0, 0 };
    uint32_t i, n = (v->total_blocks + 7) / 8;
    int e;
    /* La racine : ses compteurs, tant que les numeros d'enregistrement sont valables. */
    const struct item root = *item(c, HFSP_ROOT_CNID);
    e = unshare(c);
    if (e) return e;
    keep = c->used = calloc(1, n + 1);
    if (!keep) { c->used = busy; return HFSP_E_NOMEM; }
    e = claim_files(c);
    c->used = busy;                                 /* les anciens arbres restent occupes jusqu'a l'en-tete */
    if (e) goto out;
    if (c->start.n) {                               /* fichier de demarrage : seulement ses plages lisibles */
        uint64_t all = (uint64_t)c->start.blocks * v->block_size;
        if (be64(h + 432) > all) wb64(h + 432, all);
        if (c->start.n <= 8) { wb32(h + 444, c->start.blocks); put_exts(c, h + 448, &c->start, 0); }
    }
    if (c->t[T_CAT].dirty) drop_more(c, CNID_CAT);
    if (c->t[T_ATTR].dirty) drop_more(c, CNID_ATTR);
    if (!v->plain) drop_more(c, CNID_ALLOC);
    for (i = 0; i < TREES && !e; i++) if (c->t[i].present && c->t[i].dirty) e = tree_write(c, (int)i);
    if (!e && !v->plain) {
        e = take(c, (uint32_t)((c->bm_size + v->block_size - 1) / v->block_size), 8, &nb);
        wb64(h + 112, c->bm_size); wb32(h + 124, nb.blocks); put_exts(c, h + 128, &nb, 0);
    }
    if (e) goto out;
    if (v->plain) {                                 /* carte a place fixe : d'abord tout ce qui sert, avant et apres */
        for (i = 0; i < n; i++) c->old[i] |= busy[i];
        e = wr(c, c->bm_off, c->old, n);
        if (e) goto out;
    }
    c->used = keep; keep = busy;
    for (i = 0; i < TREES; i++) (void)claim(c, &c->t[i].x);
    (void)claim(c, &nb);
    for (c->free_blocks = 0, i = 0; i < v->total_blocks; i++) c->free_blocks += !bit(c->used, i);
    if (!v->plain) {
        uint8_t *z = calloc(nb.blocks, v->block_size);
        if (!z) { e = HFSP_E_NOMEM; goto out; }
        memcpy(z, c->used, n);
        for (i = 0; !e && i < nb.blocks; i++) e = xio(c, &nb, (uint64_t)i * v->block_size, z + (size_t)i * v->block_size, v->block_size, 1);
        free(z);
    }
    if (!e) e = flush(c);
    if (e) goto out;
    if (v->plain) {
        wb16(h + 0x0a, be16(h + 0x0a) | 0x100); wb16(h + 0x22, c->free_blocks);
        wb32(h + 0x54, c->files); wb32(h + 0x58, c->dirs); wb32(h + 0x1e, c->next_cnid);
        wb16(h + 0x0c, root.kids - root.dirs); wb16(h + 0x52, root.dirs);
        wb32(h + 6, stamp(c));
    } else {
        uint32_t a = (be32(h + 4) | 0x100) & ~0x800u;
        if (c->no_journal) { a &= ~0x2000u; memcpy(h + 8, "10.0", 4); wb32(h + 12, 0); }
        wb32(h + 4, a);
        wb32(h + 32, c->files); wb32(h + 36, c->dirs); wb32(h + 48, c->free_blocks); wb32(h + 64, c->next_cnid);
        wb64(h + 72, c->codings);
        wb32(h + 52, 0); wb32(h + 68, be32(h + 68) + 1); wb32(h + 24, stamp(c));
    }
    e = wr(c, 1024, h, 512);
    if (!e) e = flush(c);
    if (!e) e = wr(c, v->part_size - 1024, h, 512);
    if (!e && v->plain) e = wr(c, c->bm_off, c->used, n);
    if (!e) e = flush(c);
out:
    free(keep); free(nb.e);
    return e;
}

static void ck_free(struct ck *c)
{
    uint32_t i, j;
    for (i = 0; i < TREES; i++) { for (j = 0; j < c->t[i].n; j++) free(c->t[i].r[j].p); free(c->t[i].r); free(c->t[i].map); free(c->t[i].x.e); }
    free(c->it); free(c->hash); free(c->used); free(c->old); free(c->cp); free(c->bm.e); free(c->start.e);
    hi_w_close(&c->v);
    free(c);
}

int hfsp_check(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, struct hfsp_check *r)
{
    int turn, done = 0, first = 1, e;
    r->found = r->left = 0;
    for (turn = 0; ; turn++) {
        struct ck *c = calloc(1, sizeof(*c));
        if (!c) return HFSP_E_NOMEM;
        c->r = r;
        e = volume_open(c, ops, ctx, part_size);
        if (!e && r->repair && !turn && !c->alt) {  /* le contenu du journal va a sa place, puis tout est relu */
            e = hi_log_settle(&c->v, r->sector, &done);
            if (!e && done) {
                say(c, "Journal : dernieres ecritures remises en place.");
                ck_free(c);
                continue;
            }
        }
        /* Le journal garantissait un volume juste, il ne reste qu'a le noter ferme. */
        c->settled = done && first;
        if (!e) e = check_all(c);
        if (first) r->found = c->found;
        r->left = c->found; r->files = c->files; r->folders = c->dirs;
        if (!e && r->repair && c->need && turn < 4) {
            first = 0;
            e = repair(c);
            if (!e) { say(c, "Corrections ecrites, nouvelle verification."); ck_free(c); continue; }
        }
        ck_free(c);
        return e;
    }
}
