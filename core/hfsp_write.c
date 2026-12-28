// SPDX-License-Identifier: GPL-2.0-only
/*
 * Moteur HFS+ et HFS simple : ecriture.
 * Format : Apple Technical Note TN1150 ; Inside Macintosh, Files.
 *
 * Tout passe par les pages de hfsp_log.c. Une operation publique est annulee en
 * entier si elle echoue ; plusieurs operations forment une transaction.
 */
#include "hfsp_int.h"

#define SCAN_MAX   (4u << 20)   /* blocs examines pour trouver une plage assez longue */

/* ---- carte des blocs -------------------------------------------------- */

static int bm_io(struct hfsp_vol *v, uint32_t byte, uint8_t *b, uint32_t n, int write)
{
    struct hfsp_w *w = v->w;
    if (v->plain) return write ? hi_write(v, w->bitmap_off + byte, b, n) : hi_read(v, w->bitmap_off + byte, b, n);
    while (n) {
        uint64_t disk, run;
        uint32_t k;
        int e = hfsp_map_offset(v, &w->bitmap, byte, &disk, &run);
        if (e) return e;
        k = run < n ? (uint32_t)run : n;
        e = write ? hi_write(v, disk, b, k) : hi_read(v, disk, b, k);
        if (e) return e;
        byte += k; b += k; n -= k;
    }
    return HFSP_OK;
}

/* Un bit deja dans l'etat demande revele une carte fausse : on s'arrete la. */
static int bm_set(struct hfsp_vol *v, uint32_t start, uint32_t count, int used)
{
    uint8_t *b = v->w->bm;
    if (!count || start >= v->total_blocks || count > v->total_blocks - start) return HFSP_E_CORRUPT;
    while (count) {
        uint32_t byte = start / 8, n = (start % 8 + (uint64_t)count + 7) / 8 > v->w->ps ? v->w->ps
                                       : (uint32_t)((start % 8 + (uint64_t)count + 7) / 8), i;
        int e = bm_io(v, byte, b, n, 0);
        if (e) return e;
        for (i = start % 8; i < n * 8 && count; ) {
            if (!(i & 7) && count >= 8) {
                if (b[i / 8] != (used ? 0 : 0xff)) return HFSP_E_CORRUPT;
                b[i / 8] = used ? 0xff : 0;
                i += 8; start += 8; count -= 8;
            } else {
                uint8_t m = (uint8_t)(0x80 >> (i & 7));
                if (!(b[i / 8] & m) == !used) return HFSP_E_CORRUPT;
                b[i / 8] ^= m;
                i++; start++; count--;
            }
        }
        e = bm_io(v, byte, b, n, 1);
        if (e) return e;
    }
    return HFSP_OK;
}

/* Plage libre dans [from, to[ : la premiere de want blocs, sinon la plus longue vue.
 * here : HERE, seulement celle qui commence a from, meme plus courte ; ALL, sans se lasser. */
enum { HERE = 1, ALL };
static int bm_find(struct hfsp_vol *v, uint32_t from, uint32_t to, uint32_t want, int here, uint32_t *s, uint32_t *c)
{
    struct hfsp_w *w = v->w;
    uint32_t pos = from, run = 0, first = 0, have = 0;
    *c = 0;
    while (pos < to) {
        uint32_t base = pos & ~7u, n = w->ps, i;
        int e;
        if (n > (to - base + 7) / 8) n = (to - base + 7) / 8;
        e = bm_io(v, base / 8, w->bm, n, 0);
        if (e) return e;
        for (i = pos - base; i < n * 8 && base + i < to; ) {
            uint32_t p = base + i, step = 1;
            uint8_t x = w->bm[i / 8];
            int used;
            if (w->res_count && p >= w->res_start && p < w->res_start + w->res_count) used = 1;
            else if (!(i & 7) && to - p >= 8 && (x == 0 || x == 0xff) &&
                     !(w->res_count && p < w->res_start && w->res_start - p < 8)) { used = x != 0; step = 8; }
            else used = (x & (0x80 >> (i & 7))) != 0;
            if (used) { if (here == HERE) return HFSP_OK; run = 0; }
            else {
                if (!run) first = p;
                run += step;
                if (run > *c) { *s = first; *c = run; }
                if (run >= want) { *c = want; return HFSP_OK; }
                if (!have) have = p + 1;
            }
            i += step;
        }
        pos = base + n * 8;
        if (here != ALL && have && pos > have && pos - have > SCAN_MAX && *c) break;
    }
    return HFSP_OK;
}

static int blocks_alloc(struct hfsp_vol *v, uint32_t hint, uint32_t want, uint32_t *s, uint32_t *c)
{
    /* HFS simple : fsck_hfs juge invalide un fichier qui occupe le dernier bloc. */
    uint32_t top = v->total_blocks - (v->plain ? 1 : 0);
    struct hi_state *st = &v->w->st;
    uint32_t na = st->next_alloc < top ? st->next_alloc : 0;
    int e;
    *c = 0;
    if (hint && hint < top) {
        /* Prolonge le fichier sur place. */
        e = bm_find(v, hint, want > top - hint ? top : hint + want, want, HERE, s, c);
        if (e) return e;
    }
    if (!*c) {
        uint32_t s2 = 0, c2 = 0;
        e = bm_find(v, na, top, want, 0, s, c);
        if (!e && *c < want && na) {
            e = bm_find(v, 0, na, want, 0, &s2, &c2);
            if (!e && c2 > *c) { *s = s2; *c = c2; }
        }
        if (e) return e;
        if (!*c) return HFSP_E_NOSPACE;
        st->next_alloc = *s + *c < top ? *s + *c : 0;
    }
    e = bm_set(v, *s, *c, 1);
    if (e) return e;
    if (st->free_blocks < *c) return HFSP_E_CORRUPT;
    st->free_blocks -= *c;
    return HFSP_OK;
}

/* Les blocs ne redeviennent libres qu'a la validation : une coupure avant doit
 * retrouver l'ancien contenu intact. */
static int blocks_free(struct hfsp_vol *v, uint32_t start, uint32_t count)
{
    struct hfsp_w *w = v->w;
    struct hi_state *st = &w->st;
    if (!count || start >= v->total_blocks || count > v->total_blocks - start) return HFSP_E_CORRUPT;
    if (st->npend > w->saved.npend && w->pend[st->npend - 1].start == start + count) {
        w->pend[st->npend - 1].start = start; w->pend[st->npend - 1].count += count;
    } else if (st->npend > w->saved.npend && w->pend[st->npend - 1].start + w->pend[st->npend - 1].count == start) {
        w->pend[st->npend - 1].count += count;
    } else {
        if (st->npend == w->pend_cap) {
            uint32_t cap = w->pend_cap ? w->pend_cap * 2 : 64;
            struct hfsp_extent *n = v->ops->alloc(v->ctx, cap * sizeof(*n));
            if (!n) return HFSP_E_NOMEM;
            if (w->pend) { memcpy(n, w->pend, st->npend * sizeof(*n)); v->ops->free(v->ctx, w->pend); }
            w->pend = n; w->pend_cap = cap;
        }
        w->pend[st->npend].start = start;
        w->pend[st->npend++].count = count;
    }
    st->pend_blocks += count;
    return HFSP_OK;
}

/* ---- arbres B : modification ------------------------------------------ */

struct path { uint32_t node[18], idx[18]; int exact; };

/* Chemin vers want ; au niveau 1, idx est la place ou l'inserer (ou l'enregistrement exact). */
static int bt_path(struct hfsp_vol *v, struct hfsp_btree *bt, const void *want, key_cmp cmp, struct path *p)
{
    uint32_t cur = bt->root, level;
    p->exact = 0;
    if (!bt->depth) return HFSP_OK;
    for (level = bt->depth; level; level--) {
        const uint8_t *n, *k, *d;
        uint32_t kl, dl, lo = 0, hi;
        int e = hi_get_node(v, bt, cur, &n), c;
        if (e) return e;
        if (n[9] != level || n[8] != (level == 1 ? 0xff : 0) || !be16(n + 10)) return HFSP_E_CORRUPT;
        hi = be16(n + 10);
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            e = hi_node_rec(bt, n, mid, &k, &kl, &d, &dl);
            if (e) return e;
            c = cmp(bt, want, k, kl);
            if (c == -2) return HFSP_E_CORRUPT;
            if (!c && level == 1) p->exact = 1;
            if (c < 0) hi = mid; else lo = mid + 1;
        }
        p->node[level] = cur;
        if (level == 1) { p->idx[1] = p->exact ? lo - 1 : lo; break; }
        p->idx[level] = lo ? lo - 1 : 0;
        e = hi_node_rec(bt, n, p->idx[level], &k, &kl, &d, &dl);
        if (e) return e;
        if (dl < 4 || !be32(d)) return HFSP_E_CORRUPT;
        cur = be32(d);
    }
    return HFSP_OK;
}

static int tree_write(struct hfsp_vol *v, struct hfsp_btree *bt, uint64_t off, const uint8_t *b, uint32_t n)
{
    while (n) {
        uint64_t disk, run;
        uint32_t k;
        int e = hfsp_map_offset(v, &bt->map, off, &disk, &run);
        if (e) return e;
        k = run < n ? (uint32_t)run : n;
        e = hi_write(v, disk, b, k);
        if (e) return e;
        off += k; b += k; n -= k;
    }
    return HFSP_OK;
}

static int node_write(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node, uint32_t off, const uint8_t *b, uint32_t n)
{
    hi_drop_nodes(v, bt, node);
    if (node >= bt->node_count || off + n > bt->node_size) return HFSP_E_CORRUPT;
    return tree_write(v, bt, (uint64_t)node * bt->node_size + off, b, n);
}

static int bt_header(struct hfsp_vol *v, struct hfsp_btree *bt)
{
    uint8_t h[30];
    wb16(h, bt->depth); wb32(h + 2, bt->root); wb32(h + 6, bt->leaf_recs);
    wb32(h + 10, bt->first_leaf); wb32(h + 14, bt->last_leaf);
    wb16(h + 18, bt->node_size); wb16(h + 20, bt->max_key);
    wb32(h + 22, bt->node_count); wb32(h + 26, bt->free_nodes);
    v->w->changed = 1;
    return node_write(v, bt, 0, 14, h, sizeof(h));
}

/* Carte des noeuds : enregistrement 2 de l'en-tete, puis noeuds de carte chaines. */
struct mapnode { uint32_t node, off, len, next; };

static int map_next(struct hfsp_vol *v, struct hfsp_btree *bt, struct mapnode *m, int first)
{
    const uint8_t *n;
    uint32_t r = first ? 2 : 0, a, b;
    int e;
    m->node = first ? 0 : m->next;
    if (!first && !m->node) return HFSP_E_END;
    e = hi_get_node(v, bt, m->node, &n);
    if (e) return e;
    if (n[8] != (first ? 1 : 2) || be16(n + 10) <= r) return HFSP_E_CORRUPT;
    a = be16(n + bt->node_size - 2 * (r + 1));
    b = be16(n + bt->node_size - 2 * (r + 2));
    m->off = a; m->len = b - a; m->next = be32(n);
    return HFSP_OK;
}

/* Trouve (want = ~0) ou bascule un bit de la carte des noeuds. */
static int node_bit(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t want, int used, uint32_t *found)
{
    struct mapnode m = { 0, 0, 0, 0 };
    uint32_t base = 0, steps = 0, i, k;
    uint8_t b[64];
    int e = map_next(v, bt, &m, 1);
    for (; !e; base += m.len * 8, e = map_next(v, bt, &m, 0)) {
        uint32_t lo = want == ~0u ? bt->hint : want;
        if (++steps > bt->node_count) return HFSP_E_CORRUPT;
        if (lo >= base + m.len * 8) continue;
        lo = lo > base ? (lo - base) / 8 : 0;
        for (i = lo; i < m.len && base + i * 8 < bt->node_count; i += k) {
            uint32_t j;
            k = m.len - i < sizeof(b) ? m.len - i : (uint32_t)sizeof(b);
            e = hi_read_mapped(v, &bt->map, (uint64_t)m.node * bt->node_size + m.off + i, b, k);
            if (e) return e;
            for (j = 0; j < k * 8; j++) {
                uint32_t n = base + i * 8 + j;
                int bit = (b[j / 8] >> (7 - (j & 7))) & 1;
                if (n >= bt->node_count) break;
                if (want == ~0u ? bit : n != want) continue;
                if (bit == used) return HFSP_E_CORRUPT;
                b[j / 8] ^= (uint8_t)(0x80 >> (j & 7));
                *found = n;
                return node_write(v, bt, m.node, m.off + i + j / 8, b + j / 8, 1);
            }
        }
    }
    return e == HFSP_E_END ? (want == ~0u ? HFSP_E_NOSPACE : HFSP_E_CORRUPT) : e;
}

static int node_alloc(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t *node)
{
    int e;
    if (!bt->free_nodes) return HFSP_E_NOSPACE;
    e = node_bit(v, bt, ~0u, 1, node);
    if (e) return e == HFSP_E_NOSPACE ? HFSP_E_CORRUPT : e;
    bt->hint = *node + 1;
    bt->free_nodes--;
    return HFSP_OK;
}

static int node_free(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node)
{
    uint32_t n, k;
    int e = node_bit(v, bt, node, 0, &n);
    if (e) return e;
    if (node < bt->hint) bt->hint = node;
    bt->free_nodes++;
    memset(v->w->bm, 0, v->w->ps);              /* un noeud libre est a zero, sinon fsck proteste */
    for (n = 0; !e && n < bt->node_size; n += k) {
        k = bt->node_size - n < v->w->ps ? bt->node_size - n : v->w->ps;
        e = node_write(v, bt, node, n, v->w->bm, k);
    }
    return e;
}

static int fork_extend(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, struct hfsp_fork *f, uint32_t add);

/* Zeros ecrits tout de suite : ces blocs etaient libres et personne ne les designe encore. */
static int zero_blocks(struct hfsp_vol *v, const struct hfsp_map *m, uint64_t from, uint64_t to)
{
    memset(v->w->io, 0, HI_IO);
    while (from < to) {
        uint64_t disk, run;
        uint32_t n;
        int e = hfsp_map_offset(v, m, from, &disk, &run);
        if (e) return e;
        if (run > to - from) run = to - from;
        n = run < HI_IO ? (uint32_t)run : HI_IO;
        e = v->ops->write(v->ctx, disk, v->w->io, n);
        if (e) return e;
        from += n;
    }
    return HFSP_OK;
}

/* Agrandit l'arbre pour garder au moins need noeuds libres. Jamais au milieu d'une modification. */
static int bt_reserve(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t need)
{
    struct hfsp_w *w = v->w;
    struct hfsp_fork *f = bt == &v->cat ? &w->st.cat : bt == &v->ext ? &w->st.ext : &w->st.attr;
    uint32_t bs = v->block_size, ns = bt->node_size, old = bt->node_count, count, cap = 0, last = 0, add, min, n, i;
    uint64_t oldsize = bt->size;
    struct mapnode m = { 0, 0, 0, 0 };
    struct hfsp_map map;
    int e;
    if (bt->free_nodes >= need) return HFSP_OK;
    min = (uint32_t)(((uint64_t)(need + 2) * ns + bs - 1) / bs);
    add = bt->clump / bs;
    if (add > (32u << 20) / bs) add = (32u << 20) / bs;
    if (add < min) add = min;
    if (add % (ns > bs ? ns / bs : 1)) add += ns / bs - add % (ns / bs);
    /* Volume presque plein : se contenter du necessaire. */
    if (add > (w->st.free_blocks > w->res_count ? w->st.free_blocks - w->res_count : 0) / 4) {
        add = min;
        if (add % (ns > bs ? ns / bs : 1)) add += ns / bs - add % (ns / bs);
    }
    e = map_next(v, bt, &m, 1);
    for (i = 0; !e; e = map_next(v, bt, &m, 0)) {
        if (++i > old) return HFSP_E_CORRUPT;
        cap += m.len * 8; last = m.node;
    }
    if (e != HFSP_E_END) return e;

    e = fork_extend(v, bt->cnid, 0, f, add);
    if (e) return e;
    f->size = (uint64_t)f->blocks * bs / ns * ns;
    e = hfsp_map_fork(v, bt->cnid, 0, f, &map);
    if (e) return e;
    hfsp_map_free(v, &bt->map);
    bt->map = map;
    bt->size = f->size;
    w->st.alt = 1;
    w->changed = 1;
    e = zero_blocks(v, &bt->map, oldsize, bt->size);
    if (e) return e;
    if (bt->size / ns > 0xffffffffu || (v->plain && f->size > 0x7fffffffu)) return HFSP_E_NOSPACE;
    count = (uint32_t)(bt->size / ns);
    bt->node_count = count;
    bt->free_nodes += count - old;
    if (bt->hint > old) bt->hint = old;
    for (n = old; cap < count; n++) {           /* la carte ne suffit plus : noeud de carte */
        uint8_t h[14], t[4];
        memset(h, 0, sizeof(h));
        h[8] = 2; h[11] = 1;
        wb16(t + 2, 14); wb16(t, ns - 6);
        e = node_write(v, bt, n, 0, h, sizeof(h));
        if (!e) e = node_write(v, bt, n, ns - 4, t, 4);
        wb32(t, n);
        if (!e) e = node_write(v, bt, last, 0, t, 4);
        if (e) return e;
        last = n;
        cap += (ns - 20) * 8;
        bt->free_nodes--;
    }
    for (i = old; i < n; i++) {
        uint32_t x;
        e = node_bit(v, bt, i, 1, &x);
        if (e) return e;
    }
    return bt_header(v, bt);
}

struct ents { uint8_t *p; uint32_t n, len[3]; };
struct vnode { const struct hfsp_btree *bt; const uint8_t *src; const struct ents *in; uint32_t nrec, idx, del, total; };

/* Enregistrement i du noeud tel qu'il sera apres la modification. */
static const uint8_t *vrec(const struct vnode *x, uint32_t i, uint32_t *len)
{
    uint32_t o, ns = x->bt->node_size;
    if (i >= x->idx && i < x->idx + x->in->n) {
        const uint8_t *p = x->in->p;
        for (o = 0; o < i - x->idx; o++) p += x->in->len[o];
        *len = x->in->len[o];
        return p;
    }
    if (i >= x->idx) i = i - x->in->n + x->del;
    o = be16(x->src + ns - 2 * (i + 1));
    *len = be16(x->src + ns - 2 * (i + 2)) - o;
    return x->src + o;
}

/* Remplit un noeud avec les enregistrements [from, to[. */
static void node_fill(const struct vnode *x, uint8_t *out, uint32_t from, uint32_t to, uint8_t kind, uint8_t height)
{
    uint32_t pos = 14, i, len, ns = x->bt->node_size;
    memset(out, 0, ns);
    out[8] = kind; out[9] = height;
    wb16(out + 10, to - from);
    for (i = from; i < to; i++) {
        const uint8_t *p = vrec(x, i, &len);
        wb16(out + ns - 2 * (i - from + 1), pos);
        memcpy(out + pos, p, len);
        pos += len;
    }
    wb16(out + ns - 2 * (to - from + 1), pos);
}

/* Enregistrement d'index : premiere cle du noeud et son numero. */
static uint32_t index_rec(const struct hfsp_btree *bt, const uint8_t *node, uint32_t num, uint8_t *out)
{
    uint32_t w = bt->plain ? 1 : 2, kl = bt->plain ? node[14] : be16(node + 14), n;
    if (bt->big_index) n = w + kl;
    else {
        n = w + bt->max_key;
        if (kl > bt->max_key) kl = bt->max_key;
    }
    memset(out, 0, n + 1);
    memcpy(out + w, node + 14 + w, kl);
    if (bt->plain) out[0] = (uint8_t)(n - 1); else wb16(out, n - 2);
    n += n & 1;
    wb32(out + n, num);
    return n + 4;
}

/*
 * Au niveau 1 du chemin : retire del enregistrements a la place idx et met rec
 * a la place (rlen = 0 : rien). Partage, vide et regroupe les noeuds en montant.
 */
static int bt_edit(struct hfsp_vol *v, struct hfsp_btree *bt, struct path *p, const uint8_t *rec, uint32_t rlen, uint32_t del)
{
    struct hfsp_w *w = v->w;
    uint32_t ns = bt->node_size, l, i;
    uint8_t *src = w->nb;
    struct ents in;
    int e;

    in.p = w->ents; in.n = rlen ? 1 : 0;
    if (rlen > sizeof(w->ents)) return HFSP_E_INVAL;
    if (rlen) memcpy(w->ents, rec, rlen);
    in.len[0] = rlen;
    w->changed = 1;                             /* les champs de bt ne valent plus rien si l'operation echoue */
    bt->leaf_recs += in.n - del;
    if (!bt->depth) {                           /* premier enregistrement de l'arbre */
        struct vnode x = { bt, src, &in, 0, 0, 0, 1 };
        uint32_t n;
        if (!rlen) return HFSP_E_CORRUPT;
        e = node_alloc(v, bt, &n);
        if (e) return e;
        node_fill(&x, w->nb + ns, 0, 1, 0xff, 1);
        bt->depth = 1; bt->root = bt->first_leaf = bt->last_leaf = n;
        e = node_write(v, bt, n, 0, w->nb + ns, ns);
        return e ? e : bt_header(v, bt);
    }
    for (l = 1;; l++) {
        const uint8_t *n;
        struct vnode x;
        uint32_t node = p->node[l], cut[4], k, prev, next, num[3], sum, len, first_changed;
        e = hi_get_node(v, bt, node, &n);
        if (e) return e;
        memcpy(src, n, ns);
        x.bt = bt; x.src = src; x.in = &in; x.nrec = be16(src + 10); x.idx = p->idx[l]; x.del = del;
        if (x.idx + del > x.nrec) return HFSP_E_CORRUPT;
        x.total = x.nrec + in.n - del;
        next = be32(src); prev = be32(src + 4);
        first_changed = !x.idx;

        if (!x.total) {                         /* noeud vide */
            uint8_t t[4];
            if (l == bt->depth) {
                bt->depth = 0; bt->root = bt->first_leaf = bt->last_leaf = 0;
                e = node_free(v, bt, node);
                return e ? e : bt_header(v, bt);
            }
            wb32(t, next);
            e = prev ? node_write(v, bt, prev, 0, t, 4) : HFSP_OK;
            wb32(t, prev);
            if (!e && next) e = node_write(v, bt, next, 4, t, 4);
            if (!e) e = node_free(v, bt, node);
            if (e) return e;
            if (l == 1) {
                if (bt->first_leaf == node) bt->first_leaf = next;
                if (bt->last_leaf == node) bt->last_leaf = prev;
            }
            in.n = 0; del = 1;
            continue;
        }

        /* Decoupe en 1, 2 ou 3 noeuds. */
        for (sum = 16, i = 0; i < x.total; i++) { vrec(&x, i, &len); sum += len + 2; }
        cut[0] = 0;
        if (sum <= ns) { k = 1; cut[1] = x.total; }
        else {
            /* Ajout a la fin (cas courant) : garder le noeud plein. Sinon, moitie-moitie. */
            uint32_t goal = x.idx + del >= x.nrec && !next ? ns : (sum + 16) / 2, acc = 16;
            for (k = 0, i = 0; i < x.total; i++) {
                vrec(&x, i, &len);
                if (acc + len + 2 > ns || (k == 0 && acc >= goal)) {
                    if (++k == 3 || acc == 16) return HFSP_E_CORRUPT;
                    cut[k] = i; acc = 16;
                }
                acc += len + 2;
            }
            if (++k > 3) return HFSP_E_CORRUPT;
            cut[k] = x.total;
        }
        num[0] = node;
        for (i = 1; i < k; i++) { e = node_alloc(v, bt, &num[i]); if (e) return e; }
        for (i = 0; i < k; i++) {
            uint8_t *o = w->nb + ns * (i + 1);
            node_fill(&x, o, cut[i], cut[i + 1], src[8], src[9]);
            wb32(o + 4, i ? num[i - 1] : prev);
            wb32(o, i + 1 < k ? num[i + 1] : next);
        }
        for (i = 0; i < k; i++) { e = node_write(v, bt, num[i], 0, w->nb + ns * (i + 1), ns); if (e) return e; }
        if (k > 1) {
            uint8_t t[4];
            wb32(t, num[k - 1]);
            if (next) { e = node_write(v, bt, next, 4, t, 4); if (e) return e; }
            if (l == 1 && bt->last_leaf == node) bt->last_leaf = num[k - 1];
        }

        if (l == bt->depth) {
            if (k == 1) {                       /* racine a un seul fils : un etage de moins */
                while (bt->depth > 1) {
                    const uint8_t *kk, *d;
                    uint32_t kl, dl, child, r = bt->root;
                    e = hi_get_node(v, bt, r, &n);
                    if (e) return e;
                    if (be16(n + 10) != 1) break;
                    e = hi_node_rec(bt, n, 0, &kk, &kl, &d, &dl);
                    if (e) return e;
                    if (dl < 4) return HFSP_E_CORRUPT;
                    child = be32(d);
                    e = node_free(v, bt, r);
                    if (e) return e;
                    bt->root = child; bt->depth--;
                }
                return bt_header(v, bt);
            }
        } else if (k == 1 && !first_changed) return bt_header(v, bt);

        in.n = k;
        for (i = 0, sum = 0; i < k; i++) {
            in.len[i] = index_rec(bt, w->nb + ns * (i + 1), num[i], w->ents + sum);
            sum += in.len[i];
        }
        if (l == bt->depth) {                   /* nouvelle racine */
            struct vnode r = { bt, src, &in, 0, 0, 0, k };
            uint32_t root;
            if (bt->depth >= 16) return HFSP_E_NOSPACE;
            e = node_alloc(v, bt, &root);
            if (e) return e;
            node_fill(&r, w->nb + ns, 0, k, 0, (uint8_t)(l + 1));
            e = node_write(v, bt, root, 0, w->nb + ns, ns);
            if (e) return e;
            bt->root = root; bt->depth++;
            return bt_header(v, bt);
        }
        del = 1;
    }
}

static int bt_insert(struct hfsp_vol *v, struct hfsp_btree *bt, const void *want, key_cmp cmp,
                     const uint8_t *rec, uint32_t len)
{
    struct path p;
    int e = bt_reserve(v, bt, bt->depth + 3u);
    if (!e) e = bt_path(v, bt, want, cmp, &p);
    if (e) return e;
    if (p.exact) return HFSP_E_EXIST;
    return bt_edit(v, bt, &p, rec, len, 0);
}

static int bt_delete(struct hfsp_vol *v, struct hfsp_btree *bt, const void *want, key_cmp cmp)
{
    struct path p;
    int e;
    /* Une cle d'index plus longue peut demander un noeud, sauf si les cles sont fixes. */
    if (bt->big_index && bt->depth > 1 && bt->free_nodes < bt->depth + 1u) {
        uint32_t avail = v->w->st.free_blocks > v->w->res_count ? v->w->st.free_blocks - v->w->res_count : 0;
        if ((uint64_t)avail * v->block_size > (uint64_t)(bt->depth + 8u) * bt->node_size * 2) {
            e = bt_reserve(v, bt, bt->depth + 1u);
            if (e) return e;
        }
    }
    e = bt_path(v, bt, want, cmp, &p);
    if (e) return e;
    if (!p.exact) return HFSP_E_NOTFOUND;
    return bt_edit(v, bt, &p, NULL, 0, 1);
}

/* Modifie sur place les donnees d'un enregistrement, sans changer sa taille. */
static int bt_poke(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node, uint32_t rec, const uint8_t *data, uint32_t n)
{
    const uint8_t *nd, *k, *d;
    uint32_t kl, dl, off;
    int e = hi_get_node(v, bt, node, &nd);
    if (!e) e = hi_node_rec(bt, nd, rec, &k, &kl, &d, &dl);
    if (e) return e;
    if (n > dl) return HFSP_E_CORRUPT;
    off = (uint32_t)(d - nd);
    return node_write(v, bt, node, off, data, n);
}

/* ---- extents ---------------------------------------------------------- */

static uint32_t per_rec(const struct hfsp_vol *v) { return v->plain ? 3 : 8; }

static void put_ext(const struct hfsp_vol *v, uint8_t *d, uint32_t i, uint32_t s, uint32_t c)
{
    if (v->plain) { wb16(d + 4 * i, s); wb16(d + 4 * i + 2, c); }
    else { wb32(d + 8 * i, s); wb32(d + 8 * i + 4, c); }
}
static uint32_t ext_start(const struct hfsp_vol *v, const uint8_t *d, uint32_t i)
{ return v->plain ? be16(d + 4 * i) : be32(d + 8 * i); }

/* Dernier enregistrement d'extents hors catalogue de ce fichier. */
struct ovf { uint32_t node, rec, block, len; uint8_t d[64]; };

static int ovf_last(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, struct ovf *o)
{
    struct ext_key w;
    const uint8_t *n, *k, *d;
    uint32_t kl, dl;
    int exact, e;
    w.cnid = cnid; w.fork = fork; w.block = 0xffffffffu;
    e = hi_bt_find(v, &v->ext, &w, hi_cmp_ext, &o->node, &o->rec, &exact);
    if (e) return e;
    e = hi_get_node(v, &v->ext, o->node, &n);
    if (!e) e = hi_node_rec(&v->ext, n, o->rec, &k, &kl, &d, &dl);
    if (e) return e;
    o->len = v->plain ? 12 : 64;
    if (dl < o->len) return HFSP_E_CORRUPT;
    if (k[0] != fork || be32(k + (v->plain ? 1 : 2)) != cnid) return HFSP_E_NOTFOUND;
    o->block = v->plain ? be16(k + 5) : be32(k + 6);
    memcpy(o->d, d, o->len);
    return HFSP_OK;
}

static uint32_t inline_blocks(const struct hfsp_vol *v, const struct hfsp_fork *f, uint32_t *used)
{
    uint32_t i, n = 0;
    for (i = 0; i < per_rec(v) && f->ext[i].count; i++) n += f->ext[i].count;
    *used = i;
    return n;
}

static int fork_add(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, struct hfsp_fork *f, uint32_t s, uint32_t c)
{
    uint32_t i, per = per_rec(v), used, n;
    struct ovf o;
    struct ext_key w;
    uint8_t r[12 + 64];
    int e;
    inline_blocks(v, f, &used);
    if (inline_blocks(v, f, &i) >= f->blocks) {
        if (inline_blocks(v, f, &i) != f->blocks) return HFSP_E_CORRUPT;
        if (used && f->ext[used - 1].start + f->ext[used - 1].count == s) {
            f->ext[used - 1].count += c; f->blocks += c;
            return HFSP_OK;
        }
        if (used < per) {
            f->ext[used].start = s; f->ext[used].count = c; f->blocks += c;
            return HFSP_OK;
        }
    } else {
        e = ovf_last(v, cnid, fork, &o);
        if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
        for (i = 0, n = 0; i < per && hi_ext_count(v, o.d, i); i++) n += hi_ext_count(v, o.d, i);
        if (!i || o.block + n != f->blocks) return HFSP_E_CORRUPT;
        if (ext_start(v, o.d, i - 1) + hi_ext_count(v, o.d, i - 1) == s) {
            put_ext(v, o.d, i - 1, ext_start(v, o.d, i - 1), hi_ext_count(v, o.d, i - 1) + c);
            f->blocks += c;
            return bt_poke(v, &v->ext, o.node, o.rec, o.d, o.len);
        }
        if (i < per) {
            put_ext(v, o.d, i, s, c);
            f->blocks += c;
            return bt_poke(v, &v->ext, o.node, o.rec, o.d, o.len);
        }
    }
    if (cnid == CNID_EXT) return HFSP_E_NOSPACE;
    memset(r, 0, sizeof(r));
    if (v->plain) { r[0] = 7; r[1] = fork; wb32(r + 2, cnid); wb16(r + 6, f->blocks); put_ext(v, r + 8, 0, s, c); n = 20; }
    else { r[1] = 10; r[2] = fork; wb32(r + 4, cnid); wb32(r + 8, f->blocks); put_ext(v, r + 12, 0, s, c); n = 76; }
    w.cnid = cnid; w.fork = fork; w.block = f->blocks;
    e = bt_insert(v, &v->ext, &w, hi_cmp_ext, r, n);
    if (e) return e == HFSP_E_EXIST ? HFSP_E_CORRUPT : e;
    f->blocks += c;
    return HFSP_OK;
}

static int fork_extend(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, struct hfsp_fork *f, uint32_t add)
{
    struct hfsp_w *w = v->w;
    uint32_t avail = w->st.free_blocks > w->res_count ? w->st.free_blocks - w->res_count : 0;
    if (add > avail) return HFSP_E_NOSPACE;
    if (f->blocks > 0xffffffffu - add || (v->plain && f->blocks + add > 65535)) return HFSP_E_NOSPACE;
    while (add) {
        uint32_t used, hint = 0, s = 0, c = 0;
        struct ovf o;
        int e;
        if (inline_blocks(v, f, &used) == f->blocks) { if (used) hint = f->ext[used - 1].start + f->ext[used - 1].count; }
        else {
            uint32_t i;
            e = ovf_last(v, cnid, fork, &o);
            if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
            for (i = per_rec(v); i && !hi_ext_count(v, o.d, i - 1); i--) {}
            if (i) hint = ext_start(v, o.d, i - 1) + hi_ext_count(v, o.d, i - 1);
        }
        e = blocks_alloc(v, hint, add, &s, &c);
        if (!e) e = fork_add(v, cnid, fork, f, s, c);
        if (e) return e;
        add -= c;
    }
    return HFSP_OK;
}

/* s : les k derniers blocs du fichier. */
static int cut_free(struct hfsp_vol *v, const struct hfsp_fork *f, uint32_t s, uint32_t k, uint32_t spare)
{
    uint32_t first = f->blocks - k;
    if (first >= spare) return HFSP_OK;
    return blocks_free(v, s, k < spare - first ? k : spare - first);
}

/* Enregistrements d'extents rendus par operation, pour que la carte modifiee tienne dans le journal. */
static uint32_t step_recs(const struct hfsp_vol *v)
{
    uint64_t n = v->w->log == LOG_NONE ? 48 : v->w->log_cap / v->w->ps / 64;
    return n < 1 ? 1 : n > 48 ? 48 : (uint32_t)n;
}

/* Rend les blocs au-dela de keep, sauf a partir de spare (~0 : aucun a garder). Sans spare, s'arrete
 * apres step_recs enregistrements : *more = 1. */
static int fork_cut(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, struct hfsp_fork *f, uint32_t keep, uint32_t spare, int *more)
{
    uint32_t used, in = inline_blocks(v, f, &used), recs = 0;
    int e;
    *more = 0;
    while (f->blocks > keep && f->blocks > in) {
        struct ovf o;
        struct ext_key w;
        uint32_t i, n, k;
        e = ovf_last(v, cnid, fork, &o);
        if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
        for (i = 0, n = 0; i < per_rec(v) && hi_ext_count(v, o.d, i); i++) n += hi_ext_count(v, o.d, i);
        if (!i || o.block + n != f->blocks || o.block < in) return HFSP_E_CORRUPT;
        while (i && f->blocks > keep) {
            uint32_t s = ext_start(v, o.d, i - 1), c = hi_ext_count(v, o.d, i - 1);
            k = f->blocks - keep < c ? f->blocks - keep : c;
            e = cut_free(v, f, s + c - k, k, spare);
            if (e) return e;
            f->blocks -= k;
            if (k == c) { put_ext(v, o.d, i - 1, 0, 0); i--; }
            else put_ext(v, o.d, i - 1, s, c - k);
        }
        if (i) e = bt_poke(v, &v->ext, o.node, o.rec, o.d, o.len);
        else {
            w.cnid = cnid; w.fork = fork; w.block = o.block;
            e = bt_delete(v, &v->ext, &w, hi_cmp_ext);
        }
        if (e) return e;
        if (++recs >= step_recs(v) && spare == ~0u && f->blocks > keep) { *more = 1; return HFSP_OK; }
    }
    while (f->blocks > keep) {
        uint32_t c, k;
        if (!used) return HFSP_E_CORRUPT;
        c = f->ext[used - 1].count;
        k = f->blocks - keep < c ? f->blocks - keep : c;
        e = cut_free(v, f, f->ext[used - 1].start + c - k, k, spare);
        if (e) return e;
        f->blocks -= k;
        f->ext[used - 1].count -= k;
        if (k == c) { f->ext[used - 1].start = 0; used--; }
    }
    return HFSP_OK;
}

/* ---- catalogue -------------------------------------------------------- */

/* Cle complete, avec sa longueur ; rend le nombre d'octets, toujours pair. */
static uint32_t put_cat_key(const struct hfsp_vol *v, uint8_t *b, uint32_t parent, const uint16_t *name, uint32_t len)
{
    uint32_t i, n;
    if (v->plain) {
        b[0] = (uint8_t)(6 + len); b[1] = 0; wb32(b + 2, parent); b[6] = (uint8_t)len;
        for (i = 0; i < len; i++) b[7 + i] = (uint8_t)name[i];
        n = 7 + len;
        if (n & 1) b[n++] = 0;
        return n;
    }
    wb16(b, 6 + 2 * len); wb32(b + 2, parent); wb16(b + 6, len);
    for (i = 0; i < len; i++) wb16(b + 8 + 2 * i, name[i]);
    return 8 + 2 * len;
}

static int cat_insert(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, const uint8_t *d, uint32_t dl)
{
    struct cat_key w;
    uint8_t *r = v->w->rec;
    uint32_t n = put_cat_key(v, r, parent, name, len);
    if (n + dl > sizeof(v->w->rec)) return HFSP_E_CORRUPT;
    memcpy(r + n, d, dl);
    w.parent = parent; w.name = name; w.len = len;
    return bt_insert(v, &v->cat, &w, hi_cmp_cat, r, n + dl);
}

static int cat_delete(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len)
{
    struct cat_key w;
    w.parent = parent; w.name = name; w.len = len;
    return bt_delete(v, &v->cat, &w, hi_cmp_cat);
}

static int thread_insert(struct hfsp_vol *v, uint32_t cnid, int dir, uint32_t parent, const uint16_t *name, uint32_t len)
{
    struct cat_key w;
    uint8_t *r = v->w->rec, *d = r + put_cat_key(v, r, cnid, NULL, 0);
    uint32_t i, n;
    if (v->plain) {
        memset(d, 0, 46);
        d[0] = dir ? 3 : 4;
        wb32(d + 10, parent);
        d[14] = (uint8_t)len;
        for (i = 0; i < len; i++) d[15 + i] = (uint8_t)name[i];
        n = 46;
    } else {
        wb16(d, dir ? 3 : 4); wb16(d + 2, 0); wb32(d + 4, parent); wb16(d + 8, len);
        for (i = 0; i < len; i++) wb16(d + 10 + 2 * i, name[i]);
        n = 10 + 2 * len;
    }
    w.parent = cnid; w.name = NULL; w.len = 0;
    i = (uint32_t)bt_insert(v, &v->cat, &w, hi_cmp_cat, r, (uint32_t)(d - r) + n);
    return (int)i == HFSP_E_EXIST ? HFSP_E_CORRUPT : (int)i;
}

/* Copie d'un enregistrement de dossier ou de fichier, avec sa place. */
struct loc { uint32_t node, rec, dl; uint8_t d[248]; };

static int loc_read(struct hfsp_vol *v, struct loc *l)
{
    const uint8_t *n, *k, *d;
    uint32_t kl, dl, t, want;
    int e = hi_get_node(v, &v->cat, l->node, &n);
    if (!e) e = hi_node_rec(&v->cat, n, l->rec, &k, &kl, &d, &dl);
    if (e) return e;
    if (dl < 2) return HFSP_E_CORRUPT;
    t = v->plain ? d[0] : be16(d);
    if (t != 1 && t != 2) return HFSP_E_NOTFOUND;
    want = v->plain ? (t == 1 ? 70 : 102) : (t == 1 ? 88 : 248);
    if (dl < want) return HFSP_E_CORRUPT;
    l->dl = want;
    memcpy(l->d, d, want);
    return HFSP_OK;
}
static int loc_name(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, struct loc *l)
{
    struct cat_key w;
    int exact, e;
    w.parent = parent; w.name = name; w.len = len;
    e = hi_bt_find(v, &v->cat, &w, hi_cmp_cat, &l->node, &l->rec, &exact);
    if (e) return e;
    return exact ? loc_read(v, l) : HFSP_E_NOTFOUND;
}
static int loc_put(struct hfsp_vol *v, const struct loc *l) { return bt_poke(v, &v->cat, l->node, l->rec, l->d, l->dl); }
static int loc_isdir(const struct hfsp_vol *v, const struct loc *l) { return (v->plain ? l->d[0] : be16(l->d)) == 1; }
static uint32_t loc_cnid(const struct hfsp_vol *v, const struct loc *l)
{ return be32(l->d + (v->plain ? (l->d[0] == 1 ? 6 : 20) : 8)); }

/* Par numero ; hors ligne pour ne pas garder le nom sur la pile. HFS simple :
 * un fichier peut ne pas avoir de fil, il est alors cherche dans son dossier. */
static __attribute__((noinline)) int loc_cnid_find(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, struct loc *l)
{
    uint16_t name[HFSP_NAME_MAX];
    uint32_t len, p, steps = 0;
    struct cat_key w;
    int exact, e = hi_get_thread(v, cnid, &p, name, &len);
    if (!e) {
        e = loc_name(v, p, name, len, l);
        if (e == HFSP_E_NOTFOUND || (!e && loc_cnid(v, l) != cnid)) e = HFSP_E_CORRUPT;
        return e;
    }
    if (e != HFSP_E_NOTFOUND || !v->plain) return e;
    w.parent = parent; w.name = NULL; w.len = 0;
    e = hi_bt_find(v, &v->cat, &w, hi_cmp_cat, &l->node, &l->rec, &exact);
    if (e || !exact) return e ? e : HFSP_E_NOTFOUND;
    for (l->rec++;;) {
        const uint8_t *n, *k, *d;
        uint32_t kl, dl;
        e = hi_get_node(v, &v->cat, l->node, &n);
        if (e) return e;
        if (l->rec >= be16(n + 10)) {
            l->node = be32(n); l->rec = 0;
            if (!l->node) return HFSP_E_NOTFOUND;
            if (++steps > v->cat.node_count) return HFSP_E_CORRUPT;
            continue;
        }
        e = hi_node_rec(&v->cat, n, l->rec, &k, &kl, &d, &dl);
        if (e) return e;
        if (kl < 6 || be32(k + 1) != parent) return HFSP_E_NOTFOUND;
        if (dl >= 102 && d[0] == 2 && be32(d + 20) == cnid) return loc_read(v, l);
        l->rec++;
    }
}

static uint32_t now(const struct hfsp_vol *v) { return v->plain ? v->w->now_local : v->w->now_gmt; }

/* Nombre d'elements d'un dossier, et ses dates. */
static int dir_touch(struct hfsp_vol *v, uint32_t dir, int items, int folders)
{
    struct loc l;
    int e = loc_cnid_find(v, 0, dir, &l);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    if (!loc_isdir(v, &l)) return HFSP_E_CORRUPT;
    if (v->plain) {
        uint32_t n = be16(l.d + 4);
        if (items > 0 && n >= 32767) return HFSP_E_NOSPACE;
        if (items < 0 && !n) return HFSP_E_CORRUPT;
        wb16(l.d + 4, n + (uint32_t)items);
        wb32(l.d + 14, now(v));
        if (dir == HFSP_ROOT_CNID) {
            v->w->st.root_dirs += (uint32_t)folders;
            v->w->st.root_files += (uint32_t)(items - folders);
        }
    } else {
        uint32_t n = be32(l.d + 4), c = be32(l.d + 84);
        if (items < 0 && !n) return HFSP_E_CORRUPT;
        wb32(l.d + 4, n + (uint32_t)items);
        wb32(l.d + 16, now(v)); wb32(l.d + 20, now(v));
        if (folders && (be16(l.d + 2) & 0x10)) {
            if (folders < 0 && !c) return HFSP_E_CORRUPT;
            wb32(l.d + 84, c + (uint32_t)folders);
        }
    }
    return loc_put(v, &l);
}

static int dir_empty(struct hfsp_vol *v, uint32_t cnid)
{
    struct path p;
    struct cat_key w;
    const uint8_t *n, *k, *d;
    uint32_t kl, dl, node, rec;
    int e;
    w.parent = cnid; w.name = NULL; w.len = 0;
    e = bt_path(v, &v->cat, &w, hi_cmp_cat, &p);
    if (e) return e;
    if (!p.exact) return HFSP_E_CORRUPT;
    node = p.node[1]; rec = p.idx[1] + 1;
    e = hi_get_node(v, &v->cat, node, &n);
    if (e) return e;
    if (rec >= be16(n + 10)) {
        node = be32(n); rec = 0;
        if (!node) return HFSP_OK;
        e = hi_get_node(v, &v->cat, node, &n);
        if (e) return e;
        if (!be16(n + 10)) return HFSP_E_CORRUPT;
    }
    e = hi_node_rec(&v->cat, n, rec, &k, &kl, &d, &dl);
    if (e) return e;
    if (kl < 6) return HFSP_E_CORRUPT;
    return be32(k + (v->plain ? 1 : 0)) == cnid ? HFSP_E_NOTEMPTY : HFSP_OK;
}

/* ---- attributs etendus ------------------------------------------------ */

/* only : ce nom seulement, et *left dit s'il reste d'autres attributs. */
static __attribute__((noinline)) int attrs_delete(struct hfsp_vol *v, uint32_t cnid, const char *only, int *left)
{
    struct hfsp_btree *bt = &v->w->attr;
    struct attr_key w;
    if (!v->w->st.attr.blocks) return HFSP_OK;
    w.id = cnid; w.start = 0; w.len = 0;
    for (;;) {
        struct path p;
        const uint8_t *n, *k, *d;
        uint32_t kl, dl, t, i, node, rec;
        int e;
        if (!bt->depth) return HFSP_OK;
        e = bt_path(v, bt, &w, hi_cmp_attr, &p);
        if (e) return e;
        node = p.node[1]; rec = p.idx[1];
        e = hi_get_node(v, bt, node, &n);
        if (e) return e;
        if (rec >= be16(n + 10)) {
            node = be32(n); rec = 0;
            if (!node) return HFSP_OK;
            e = hi_get_node(v, bt, node, &n);
            if (e) return e;
            if (!be16(n + 10)) return HFSP_E_CORRUPT;
        }
        e = hi_node_rec(bt, n, rec, &k, &kl, &d, &dl);
        if (e) return e;
        if (kl < 12 || be16(k + 10) > 127 || 12u + 2 * be16(k + 10) > kl) return HFSP_E_CORRUPT;
        if (be32(k + 2) != cnid) return HFSP_OK;
        w.start = be32(k + 6); w.len = be16(k + 10);
        memcpy(w.name, k + 12, 2 * w.len);
        if (only) {
            for (i = 0; i < w.len && only[i] && be16(w.name + 2 * i) == (uint8_t)only[i]; i++) {}
            if (i < w.len || only[i]) {                 /* un autre : passer a la suite */
                *left = 1;
                if (w.start == ~0u) return HFSP_E_CORRUPT;
                w.start = ~0u;
                continue;
            }
        }
        t = dl >= 4 ? be32(d) : 0;
        if ((t == 0x20 && dl >= 88) || (t == 0x30 && dl >= 72)) {
            const uint8_t *x = d + (t == 0x20 ? 24 : 8);
            for (i = 0; i < 8 && be32(x + 8 * i + 4); i++) {
                e = blocks_free(v, be32(x + 8 * i), be32(x + 8 * i + 4));
                if (e) return e;
            }
        }
        e = bt_delete(v, bt, &w, hi_cmp_attr);
        if (e) return e;
    }
}

/* ---- transactions ----------------------------------------------------- */

static void put_forks(uint8_t *p, const struct hfsp_fork *f)
{
    int i;
    wb64(p, f->size); wb32(p + 12, f->blocks);
    for (i = 0; i < 8; i++) { wb32(p + 16 + 8 * i, f->ext[i].start); wb32(p + 20 + 8 * i, f->ext[i].count); }
}
static void put_plain_exts(uint8_t *p, const struct hfsp_fork *f)
{
    int i;
    for (i = 0; i < 3; i++) { wb16(p + 4 * i, f->ext[i].start); wb16(p + 4 * i + 2, f->ext[i].count); }
}

/* En-tete du volume, dans la transaction. */
static __attribute__((noinline)) int put_header(struct hfsp_vol *v, int clean)
{
    struct hi_state *st = &v->w->st;
    uint8_t h[512];
    uint32_t t;
    int e = hi_read(v, hi_vh_off(v), h, 512);
    if (e) return e;
    if (v->plain) {
        wb32(h + 6, now(v));
        wb16(h + 10, clean ? be16(h + 10) | 0x100 : be16(h + 10) & ~0x100u);
        wb16(h + 12, st->root_files); wb16(h + 82, st->root_dirs);
        wb16(h + 16, st->next_alloc);
        wb32(h + 30, st->next_cnid); wb16(h + 34, st->free_blocks);
        wb32(h + 70, be32(h + 70) + 1);
        wb32(h + 84, st->file_count); wb32(h + 88, st->folder_count);
        wb32(h + 130, (uint32_t)st->ext.size); put_plain_exts(h + 134, &st->ext);
        wb32(h + 146, (uint32_t)st->cat.size); put_plain_exts(h + 150, &st->cat);
    } else {
        t = be32(h + 4);
        wb32(h + 4, clean ? t | 0x100 : t & ~0x100u);
        memcpy(h + 8, v->journaled ? "HFSJ" : "10.0", 4);
        wb32(h + 20, now(v));
        wb32(h + 32, st->file_count); wb32(h + 36, st->folder_count);
        wb32(h + 48, st->free_blocks); wb32(h + 52, st->next_alloc);
        wb32(h + 64, st->next_cnid); wb32(h + 68, be32(h + 68) + 1);
        put_forks(h + 192, &st->ext); put_forks(h + 272, &st->cat); put_forks(h + 352, &st->attr);
        if (st->attr.blocks && !be32(h + 360)) wb32(h + 360, v->w->attr.clump);        /* arbre des attributs cree : voir attr_tree */
    }
    e = hi_write(v, hi_vh_off(v), h, 512);
    if (!e && st->alt) e = hi_write(v, v->part_size - 1024, h, 512);
    return e;
}

/* TRIM des plages r ; elles sont libres sur le disque. */
static void discard(struct hfsp_vol *v, const struct hfsp_extent *r, uint32_t n)
{
    struct hfsp_span s[HFSP_SPANS];
    uint32_t i, k = 0;
    if (!v->ops->discard) return;
    for (i = 0; i < n; i++) {
        if (!r[i].count) continue;
        s[k].off = v->base + (uint64_t)r[i].start * v->block_size;
        s[k++].len = (uint64_t)r[i].count * v->block_size;
        if (k == HFSP_SPANS) { v->ops->discard(v->ctx, s, k); k = 0; }
    }
    if (k) v->ops->discard(v->ctx, s, k);
}

static int commit(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    uint32_t i, freed = w->st.npend;
    int e = HFSP_OK;
    if (w->dead) return HFSP_E_IO;
    if (!w->ndirty && !w->st.npend) return v->ops->flush(v->ctx);
    /* Preparation annulable : si la memoire manque, rien n'est perdu et l'appelant peut recommencer. */
    hi_op_begin(v);
    w->in_op = 2;
    for (i = 0; !e && i < w->st.npend; i++) e = bm_set(v, w->pend[i].start, w->pend[i].count, 0);
    if (!e) {
        w->st.free_blocks += w->st.pend_blocks;
        w->st.npend = 0; w->st.pend_blocks = 0;
        e = put_header(v, 0);
        w->st.alt = 0;
    }
    e = hi_op_end(v, e);
    if (e) return e;
    w->marked = 1;
    e = hi_log_commit(v);
    if (e) w->dead = 1;
    else discard(v, w->pend, freed);
    v->free_blocks = w->st.free_blocks > w->res_count ? w->st.free_blocks - w->res_count : 0;
    return e;
}

typedef int (*op_fn)(struct hfsp_vol *v, void *arg);

static int run(struct hfsp_vol *v, op_fn fn, void *arg)
{
    struct hfsp_w *w = v->w;
    int e, retry;
    if (!w || !w->rw) return HFSP_E_READONLY;
    if (w->dead) return HFSP_E_IO;
    for (retry = 0;; retry++) {
        hi_op_begin(v);
        e = hi_op_end(v, fn(v, arg));
        if (retry || w->dead) break;
        /* Des blocs attendent d'etre rendus, ou la transaction est trop grosse : valider puis refaire. */
        if (!((e == HFSP_E_NOSPACE && w->st.npend) || (e == HI_E_LOG && (w->ndirty || w->st.npend)))) break;
        e = commit(v);
        if (e) return e;
    }
    if (e == HI_E_LOG) e = HFSP_E_NOSPACE;
    v->file_count = w->st.file_count; v->folder_count = w->st.folder_count;
    v->free_blocks = w->st.free_blocks + w->st.pend_blocks;
    v->free_blocks = v->free_blocks > w->res_count ? v->free_blocks - w->res_count : 0;
    if (e) return e;
    if (w->log != LOG_NONE ? hi_tx_pages(v) * w->ps > w->log_cap / 4
                           : (uint64_t)w->ndirty * w->ps > (8u << 20) || w->st.npend > 4096) e = commit(v);
    /* L'operation est faite ; la validation sera retentee. */
    return e == HFSP_E_NOMEM ? HFSP_OK : e;
}

/* ---- operations ------------------------------------------------------- */

static int disk_name(struct hfsp_vol *v, const uint16_t *in, uint32_t len, uint16_t *out, uint32_t *n)
{
    uint32_t i;
    int e;
    if (!len || len > HFSP_NAME_MAX) return HFSP_E_INVAL;
    for (i = 0; i < len; i++) if (!in[i] || (v->plain && hfsp_from_win(in[i]) == ':')) return HFSP_E_INVAL;
    if (v->plain) { e = hi_plain_to_disk(in, len, out); *n = len; }
    else e = hfsp_name_to_disk(in, len, out, n);
    return e == HFSP_E_NOTFOUND ? HFSP_E_INVAL : e;
}

/* Ne se touche pas : dossier interne, ou journal. */
static int hidden_dir(const struct hfsp_vol *v, uint32_t cnid)
{ return hi_is_journal(v, cnid) || (cnid < 16 && cnid != HFSP_ROOT_CNID) || (v->private_dir && cnid == v->private_dir); }

/* text : contenu d'un lien symbolique, NULL pour un fichier ou un dossier. swap : remplace l'element vide de ce nom. */
struct create { uint32_t parent, len, cnid; const uint16_t *name; int dir; struct hfsp_info *out;
                const uint8_t *text; uint32_t size; int swap; };

static int link_text(struct hfsp_vol *v, struct loc *l, uint32_t cnid, const uint8_t *text, uint32_t size);
static int swap_out(struct hfsp_vol *v, const struct create *a);

static int do_create(struct hfsp_vol *v, void *arg)
{
    struct create *a = arg;
    struct hi_state *st = &v->w->st;
    struct loc l;
    uint32_t id = st->next_cnid, uid = 99, gid = 99, t = now(v);
    int e = a->swap ? swap_out(v, a) : HFSP_OK;
    if (!e) e = loc_cnid_find(v, 0, a->parent, &l);
    if (e) return e;
    if (!loc_isdir(v, &l)) return HFSP_E_INVAL;
    if (!v->plain) { uid = be32(l.d + 32); gid = be32(l.d + 36); }
    if (id < 16 || id >= 0xfffffff0u) return HFSP_E_NOSPACE;
    memset(l.d, 0, sizeof(l.d));
    if (v->plain) {
        l.d[0] = a->dir ? 1 : 2;
        if (a->dir) { wb32(l.d + 6, id); wb32(l.d + 10, t); wb32(l.d + 14, t); l.dl = 70; }
        else { l.d[2] = 2; wb32(l.d + 20, id); wb32(l.d + 44, t); wb32(l.d + 48, t); l.dl = 102; }
    } else {
        wb16(l.d, a->dir ? 1 : 2);
        wb16(l.d + 2, a->dir ? (v->hfsx ? 0x10 : 0) : 2);
        wb32(l.d + 8, id);
        wb32(l.d + 12, t); wb32(l.d + 16, t); wb32(l.d + 20, t); wb32(l.d + 24, t);
        wb32(l.d + 32, uid); wb32(l.d + 36, gid);
        wb16(l.d + 42, a->dir ? 040755 : 0100644);
        if (!a->dir) wb32(l.d + 44, 1);
        l.dl = a->dir ? 88 : 248;
        if (a->text) {
            wb16(l.d + 42, 0120755);
            memcpy(l.d + 48, "slnkrhap", 8);
            e = link_text(v, &l, id, a->text, a->size);
            if (e) return e;
        }
    }
    e = cat_insert(v, a->parent, a->name, a->len, l.d, l.dl);
    if (!e) e = thread_insert(v, id, a->dir, a->parent, a->name, a->len);
    if (!e) e = dir_touch(v, a->parent, 1, a->dir ? 1 : 0);
    if (e) return e;
    st->next_cnid = id + 1;
    if (a->dir) st->folder_count++; else st->file_count++;
    a->cnid = id;
    if (!a->out) return HFSP_OK;
    e = hi_parse_rec(v, l.d, l.dl, a->out, NULL);
    a->out->parent = a->parent;
    return e;
}

static void fork_get(const struct hfsp_vol *v, const struct loc *l, int rsrc, struct hfsp_fork *f)
{
    if (!v->plain) hi_parse_fork(l->d + (rsrc ? 168 : 88), f);
    else if (rsrc) hi_plain_fork(v, be32(l->d + 36), be32(l->d + 40), l->d + 86, f);
    else hi_plain_fork(v, be32(l->d + 26), be32(l->d + 30), l->d + 74, f);
}
static void fork_put(const struct hfsp_vol *v, struct loc *l, int rsrc, const struct hfsp_fork *f)
{
    if (!v->plain) { put_forks(l->d + (rsrc ? 168 : 88), f); return; }
    wb32(l->d + (rsrc ? 36 : 26), (uint32_t)f->size);
    wb32(l->d + (rsrc ? 40 : 30), f->blocks * v->block_size);
    put_plain_exts(l->d + (rsrc ? 86 : 74), f);
}

/* Les blocs sont neufs : leur contenu part tout de suite, la validation les designera ensuite. */
static int link_text(struct hfsp_vol *v, struct loc *l, uint32_t cnid, const uint8_t *text, uint32_t size)
{
    uint32_t blocks = (size + v->block_size - 1) / v->block_size, at = 0;
    struct hfsp_fork f;
    struct hfsp_map m;
    int e;
    memset(&f, 0, sizeof(f));
    e = fork_extend(v, cnid, 0, &f, blocks);
    if (e) return e;
    f.size = (uint64_t)blocks * v->block_size;
    e = hfsp_map_fork(v, cnid, 0, &f, &m);
    if (e) return e;
    while (!e && at < f.size) {
        uint64_t disk, run;
        uint32_t n;
        e = hfsp_map_offset(v, &m, at, &disk, &run);
        if (e) break;
        n = run < HI_IO ? (uint32_t)run : HI_IO;
        memset(v->w->io, 0, n);
        if (at < size) memcpy(v->w->io, text + at, size - at < n ? size - at : n);
        e = v->ops->write(v->ctx, disk, v->w->io, n);
        at += n;
    }
    hfsp_map_free(v, &m);
    f.size = size;
    fork_put(v, l, 0, &f);
    return e;
}

struct resize { uint32_t parent, cnid; uint64_t size; int mode; int rsrc, more; struct hfsp_info *out; struct hfsp_fork *fork; };
enum { RS_SIZE, RS_USED, RS_RESERVE, RS_EMPTY, RS_TRIM };

static int info_out(struct hfsp_vol *v, uint32_t parent, const struct loc *l, struct hfsp_info *out)
{
    int e;
    if (!out) return HFSP_OK;
    e = hi_parse_rec(v, l->d, l->dl, out, NULL);
    out->parent = parent;
    if (!v->plain && be32(l->d + 44) > 1) out->links = be32(l->d + 44);
    return e;
}

static int do_resize(struct hfsp_vol *v, void *arg)
{
    struct resize *a = arg;
    struct loc l;
    struct hfsp_fork f;
    uint64_t need = a->size / v->block_size + (a->size % v->block_size != 0);
    int e = loc_cnid_find(v, a->parent, a->cnid, &l);
    a->more = 0;
    if (e) return e;
    if (loc_isdir(v, &l) || hi_is_journal(v, a->cnid)) return HFSP_E_INVAL;
    if (!v->plain && a->mode != RS_EMPTY && (l.d[41] & 0x20) && !v->w->unpack) return HFSP_E_UNSUPPORTED;   /* compresse */
    if (v->plain && a->size > 0x7fffffffu) return HFSP_E_NOSPACE;
    if (need > 0xffffffffu) return HFSP_E_NOSPACE;
    fork_get(v, &l, a->rsrc, &f);
    if (a->fork) *a->fork = f;
    if (a->mode == RS_RESERVE) {
        if (need <= f.blocks) return info_out(v, a->parent, &l, a->out);
        if (v->plain && need * v->block_size > 0x7fffffffu) return HFSP_E_NOSPACE;
        e = fork_extend(v, a->cnid, a->rsrc ? 0xff : 0, &f, (uint32_t)need - f.blocks);
    } else {
        if (need > f.blocks) return HFSP_E_INVAL;
        if (a->mode == RS_SIZE || a->mode == RS_EMPTY || a->mode == RS_TRIM)
            e = fork_cut(v, a->cnid, a->rsrc ? 0xff : 0, &f, (uint32_t)need, ~0u, &a->more);
        /* En plusieurs etapes : jamais plus long qu'avant (place reservee, contenu pas encore valable). */
        if (a->mode == RS_TRIM) { if (f.size > a->size) return HFSP_E_INVAL; }
        else if (!a->more) f.size = a->size;
        else if (f.size > (uint64_t)f.blocks * v->block_size) f.size = (uint64_t)f.blocks * v->block_size;
    }
    if (e) return e;
    if (a->fork) *a->fork = f;
    fork_put(v, &l, a->rsrc, &f);
    if (a->mode != RS_RESERVE && !v->w->unpack) {
        if (v->plain) wb32(l.d + 48, now(v));
        else { wb32(l.d + 16, now(v)); wb32(l.d + 20, now(v)); }
    }
    /* L'arbre des extents a pu bouger, pas le catalogue : l.node reste juste. */
    e = loc_put(v, &l);
    return e ? e : info_out(v, a->parent, &l, a->out);
}

static int resize(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, int mode, int rsrc, struct hfsp_info *out)
{
    struct resize a;
    int e;
    a.parent = parent; a.cnid = cnid; a.size = size; a.mode = mode; a.rsrc = rsrc; a.out = out; a.fork = NULL;
    do { e = run(v, do_resize, &a); } while (!e && a.more);
    return e;
}

/* Arbre des attributs d'un volume qui n'en a pas (formate avant Mac OS X 10.4) : vide, un noeud d'en-tete. */
#define ATTR_NODE 8192u
static __attribute__((noinline)) int attr_tree(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    struct hfsp_btree *bt = &w->attr;
    struct hfsp_fork *f = &w->st.attr;
    uint32_t bs = v->block_size, unit = ATTR_NODE > bs ? ATTR_NODE / bs : 1, avail, add;
    uint64_t want = (uint64_t)v->total_blocks * bs / 256;
    uint8_t *n = w->nb;
    int e;
    if (want > 4u << 20) want = 4u << 20;
    add = (uint32_t)(want / bs / unit + 1) * unit;
    while (add < 8 * ATTR_NODE / bs) add += unit;
    avail = w->st.free_blocks > w->res_count ? w->st.free_blocks - w->res_count : 0;
    if (add > avail / 4) add = (8 * ATTR_NODE / bs / unit + 1) * unit;
    memset(f, 0, sizeof(*f));
    w->changed = 1;
    e = fork_extend(v, CNID_ATTR, 0, f, add);
    if (e) return e;
    f->size = (uint64_t)f->blocks * bs / ATTR_NODE * ATTR_NODE;
    hfsp_map_free(v, &bt->map);
    memset(bt, 0, sizeof(*bt));
    e = hfsp_map_fork(v, CNID_ATTR, 0, f, &bt->map);
    if (e) return e;
    bt->size = f->size; bt->node_size = ATTR_NODE; bt->max_key = 266; bt->big_index = 1; bt->cnid = CNID_ATTR;
    bt->node_count = (uint32_t)(f->size / ATTR_NODE); bt->free_nodes = bt->node_count - 1; bt->clump = (uint32_t)f->size;
    e = zero_blocks(v, &bt->map, 0, (uint64_t)f->blocks * bs);
    if (e) return e;
    memset(n, 0, ATTR_NODE);
    n[8] = 1; wb16(n + 10, 3);
    wb16(n + 32, ATTR_NODE); wb16(n + 34, bt->max_key); wb32(n + 36, bt->node_count); wb32(n + 40, bt->free_nodes);
    wb32(n + 46, bt->clump); wb32(n + 52, 6);
    n[248] = 0x80;                              /* le noeud d'en-tete */
    wb16(n + ATTR_NODE - 2, 14); wb16(n + ATTR_NODE - 4, 120); wb16(n + ATTR_NODE - 6, 248); wb16(n + ATTR_NODE - 8, ATTR_NODE - 8);
    w->st.alt = 1;
    return node_write(v, bt, 0, 0, n, ATTR_NODE);
}

/* Attribut range dans l'arbre ; remplace celui de ce nom. rec : tampon de la taille d'un noeud. */
static __attribute__((noinline)) int attr_put(struct hfsp_vol *v, uint32_t cnid, const char *name, const uint8_t *data, uint32_t len, uint8_t *rec)
{
    struct attr_key w;
    uint32_t i, n;
    int left, e = v->w->st.attr.blocks ? attrs_delete(v, cnid, name, &left) : attr_tree(v);
    if (e) return e;
    w.id = cnid; w.start = 0; w.len = (uint32_t)strlen(name);
    n = 14 + 2 * w.len;
    if (n + 17 + len > v->w->attr.node_size / 2) return HFSP_E_INVAL;
    memset(rec, 0, n + 17 + len);
    wb16(rec, n - 2); wb32(rec + 4, cnid); wb16(rec + 12, w.len);
    for (i = 0; i < w.len; i++) { w.name[2 * i] = 0; w.name[2 * i + 1] = rec[15 + 2 * i] = (uint8_t)name[i]; }
    wb32(rec + n, 0x10); wb32(rec + n + 12, len);
    memcpy(rec + n + 16, data, len);
    return bt_insert(v, &v->w->attr, &w, hi_cmp_attr, rec, (n + 16 + len + 1) & ~1u);
}

uint32_t hfsp_attr_max(const struct hfsp_vol *v, const char *name)
{
    uint32_t n = 14 + 2 * (uint32_t)strlen(name) + 17, max;
    if (v->plain || !v->w || !v->w->rw) return 0;
    max = (v->w->st.attr.blocks ? v->w->attr.node_size : ATTR_NODE) / 2;
    if (max > sizeof(v->w->ents)) max = sizeof(v->w->ents);
    return max > n + 8 ? max - n - 8 : 0;
}

struct packed { uint32_t parent, cnid, len; int marked; uint64_t size, packed; const uint8_t *attr; const char *name; uint8_t *rec; struct hfsp_info *out; };

/* L'inverse de do_unpacked. */
static int do_packed(struct hfsp_vol *v, void *arg)
{
    struct packed *a = arg;
    struct loc l;
    struct hfsp_fork f;
    int more = 0, e = loc_cnid_find(v, a->parent, a->cnid, &l);
    if (e) return e;
    if (v->plain || loc_isdir(v, &l) || (l.d[41] & 0x20) || hi_is_journal(v, a->cnid)) return HFSP_E_INVAL;
    fork_get(v, &l, 0, &f);
    if (f.size != a->size) return HFSP_E_INVAL;
    e = fork_cut(v, a->cnid, 0, &f, 0, ~0u, &more);
    if (!e && more && !a->marked) e = HFSP_E_UNSUPPORTED;       /* trop morcele pour une operation : hfsp_packed le note d'abord */
    if (e) return e;
    f.size = 0;
    fork_put(v, &l, 0, &f);
    fork_get(v, &l, 1, &f);
    if (f.size || a->packed > (uint64_t)f.blocks * v->block_size) return HFSP_E_INVAL;
    if (a->packed && f.blocks != (a->packed + v->block_size - 1) / v->block_size) return HFSP_E_INVAL;     /* deja coupe */
    f.size = a->packed;
    fork_put(v, &l, 1, &f);
    e = attr_put(v, a->cnid, a->name, a->attr, a->len, a->rec);
    if (e) return e;
    l.d[41] |= 0x20;
    wb16(l.d + 2, be16(l.d + 2) | 4u);
    wb32(l.d + 20, now(v));
    e = loc_put(v, &l);
    return e ? e : info_out(v, a->parent, &l, a->out);
}

static int do_mark(struct hfsp_vol *v, void *arg)
{
    struct packed *a = arg;
    struct loc l;
    int left = 0, e = loc_cnid_find(v, a->parent, a->cnid, &l);
    if (e) return e;
    e = a->len ? attr_put(v, a->cnid, a->name, a->attr, a->len, a->rec) : attrs_delete(v, a->cnid, a->name, &left);
    if (e) return e;
    wb16(l.d + 2, a->len || left ? be16(l.d + 2) | 4u : be16(l.d + 2) & ~4u);
    return loc_put(v, &l);
}

static int with_rec(struct hfsp_vol *v, struct packed *a, op_fn fn)
{
    int e;
    if (!hfsp_attr_max(v, a->name)) return HFSP_E_UNSUPPORTED;
    a->rec = v->ops->alloc(v->ctx, v->w->st.attr.blocks ? v->w->attr.node_size : ATTR_NODE);
    if (!a->rec) return HFSP_E_NOMEM;
    e = run(v, fn, a);
    v->ops->free(v->ctx, a->rec);
    return e;
}

/* Blocs d'un fichier trop morcele pour etre rendus en une operation. Un attribut de la racine nomme le fichier pendant ce temps ;
 * apres une coupure, l'ouverture suivante finit. Ce qui reste ne sert a rien : contenu vide d'un fichier compresse, ou ressources
 * vides d'un fichier ordinaire. */
static const char freeing[] = "apfshfs.freeing";

static int parent_of(struct hfsp_vol *v, uint32_t cnid, uint32_t *parent)
{
    uint16_t *name = v->ops->alloc(v->ctx, HFSP_NAME_MAX * sizeof(*name));
    uint32_t len;
    int e = name ? hi_get_thread(v, cnid, parent, name, &len) : HFSP_E_NOMEM;
    if (name) v->ops->free(v->ctx, name);
    return e;
}

static int note_freeing(struct hfsp_vol *v, uint32_t cnid)
{
    struct packed a;
    uint8_t b[4];
    int e;
    memset(&a, 0, sizeof(a));
    wb32(b, cnid);
    a.cnid = HFSP_ROOT_CNID; a.attr = b; a.len = cnid ? 4 : 0; a.name = freeing;
    e = parent_of(v, HFSP_ROOT_CNID, &a.parent);
    return e ? e : with_rec(v, &a, do_mark);
}

static void finish_freeing(struct hfsp_vol *v)
{
    uint8_t b[8];
    uint32_t len, cnid, parent;
    struct hfsp_fork f;
    struct loc l;
    int e, rsrc, was = v->w->unpack;
    if (v->plain || !v->w->st.attr.blocks || hfsp_xattr(v, HFSP_ROOT_CNID, freeing, b, sizeof(b), &len)) return;
    cnid = len == 4 ? be32(b) : 0;
    e = cnid >= 16 ? parent_of(v, cnid, &parent) : HFSP_E_NOTFOUND;
    if (e == HFSP_E_NOMEM) return;
    if (!e && !loc_cnid_find(v, parent, cnid, &l) && !loc_isdir(v, &l)) {
        rsrc = !(l.d[41] & 0x20);
        fork_get(v, &l, rsrc, &f);
        v->w->unpack = 1;
        e = f.blocks && !f.size ? resize(v, parent, cnid, 0, RS_SIZE, rsrc, NULL) : HFSP_OK;
        v->w->unpack = (uint8_t)was;
        if (e) return;
    }
    (void)note_freeing(v, 0);
}

int hfsp_part(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t bytes, struct hfsp_fork *fork)
{
    struct resize a;
    a.parent = parent; a.cnid = cnid; a.size = bytes; a.mode = RS_RESERVE; a.rsrc = 1; a.out = NULL; a.fork = fork;
    return run(v, do_resize, &a);
}

int hfsp_part_drop(struct hfsp_vol *v, uint32_t parent, uint32_t cnid)
{
    int e;
    v->w->unpack = 1;           /* sans changer les dates */
    e = resize(v, parent, cnid, 0, RS_SIZE, 1, NULL);
    v->w->unpack = 0;
    return e;
}

int hfsp_packed(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, const uint8_t *attr, uint32_t len, uint64_t packed,
                struct hfsp_info *out)
{
    struct packed a;
    int e = HFSP_OK;
    a.parent = parent; a.cnid = cnid; a.size = size; a.attr = attr; a.len = len; a.packed = packed; a.out = out; a.name = "com.apple.decmpfs";
    a.marked = 0;
    if (packed) {
        v->w->unpack = 1;           /* sans changer les dates */
        e = resize(v, parent, cnid, packed, RS_TRIM, 1, NULL);
        v->w->unpack = 0;
    }
    if (!e) e = with_rec(v, &a, do_packed);
    if (e == HFSP_E_UNSUPPORTED && !(e = note_freeing(v, cnid))) {
        a.marked = 1;
        e = with_rec(v, &a, do_packed);
        finish_freeing(v);
    }
    return e;
}

int hfsp_mark(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, const char *name, int on)
{
    struct packed a;
    uint8_t b = (uint8_t)('0' + on);
    a.parent = parent; a.cnid = cnid; a.name = name; a.attr = &b; a.len = on != 0;
    return with_rec(v, &a, do_mark);
}

/* Le contenu decompresse est dans les blocs du fichier : il devient un fichier ordinaire. */
static int do_unpacked(struct hfsp_vol *v, void *arg)
{
    struct resize *a = arg;
    struct loc l;
    struct hfsp_fork f;
    int left = 0, e = loc_cnid_find(v, a->parent, a->cnid, &l);
    a->more = 0;
    if (e) return e;
    if (v->plain || loc_isdir(v, &l) || (!(l.d[41] & 0x20) && !v->w->unpack)) return HFSP_E_INVAL;
    fork_get(v, &l, 0, &f);
    if (a->size == ~0ull) a->size = f.size;     /* que la marque */
    if (a->size > (uint64_t)f.blocks * v->block_size) return HFSP_E_INVAL;
    f.size = a->size;
    fork_put(v, &l, 0, &f);
    if (a->rsrc) {
        fork_get(v, &l, 1, &f);
        e = fork_cut(v, a->cnid, 0xff, &f, 0, ~0u, &a->more);
        if (!e && a->more && a->mode != RS_EMPTY) e = HFSP_E_UNSUPPORTED;   /* comme do_packed */
        if (e) return e;
        f.size = 0;
        fork_put(v, &l, 1, &f);
    }
    e = attrs_delete(v, a->cnid, "com.apple.decmpfs", &left);
    if (e) return e;
    l.d[41] &= (uint8_t)~0x20;
    if (!left) wb16(l.d + 2, be16(l.d + 2) & ~4u);      /* plus aucun attribut */
    wb32(l.d + 20, now(v));
    e = loc_put(v, &l);
    return e ? e : info_out(v, a->parent, &l, a->out);
}

void hfsp_unpack(struct hfsp_vol *v, int on) { if (v->w) v->w->unpack = (uint8_t)on; }

int hfsp_unpacked(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, int rsrc, struct hfsp_info *out)
{
    struct resize a;
    int e;
    a.parent = parent; a.cnid = cnid; a.size = size; a.mode = RS_SIZE; a.rsrc = rsrc; a.out = out; a.fork = NULL;
    e = run(v, do_unpacked, &a);
    if (e == HFSP_E_UNSUPPORTED && !(e = note_freeing(v, cnid))) {
        a.mode = RS_EMPTY;
        e = run(v, do_unpacked, &a);
        finish_freeing(v);
    }
    if (e && size != ~0ull) (void)resize(v, parent, cnid, 0, RS_SIZE, 0, NULL);          /* toujours compresse : rendre ses blocs */
    return e;
}

int hfsp_reserve(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t bytes, struct hfsp_info *out)
{ return resize(v, parent, cnid, bytes, RS_RESERVE, 0, out); }
struct place { uint32_t parent, cnid, start, count; struct hfsp_info *out; };

static int do_place(struct hfsp_vol *v, void *arg)
{
    struct place *a = arg;
    struct loc l;
    struct hfsp_fork f;
    uint32_t i, s, c;
    int e = loc_cnid_find(v, a->parent, a->cnid, &l);
    if (e) return e;
    if (loc_isdir(v, &l) || a->start >= v->total_blocks || a->count > v->total_blocks - a->start) return HFSP_E_INVAL;
    for (i = 0; i < a->count; i++) {            /* aucun bloc libre */
        e = bm_find(v, a->start + i, a->start + i + 1, 1, HERE, &s, &c);
        if (e || c) return e ? e : HFSP_E_INVAL;
    }
    fork_get(v, &l, 0, &f);
    if (v->plain && f.blocks + a->count > 65535) return HFSP_E_NOSPACE;
    e = fork_add(v, a->cnid, 0, &f, a->start, a->count);
    if (e) return e;
    fork_put(v, &l, 0, &f);
    e = loc_put(v, &l);
    return e ? e : info_out(v, a->parent, &l, a->out);
}

int hfsp_place(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint32_t start, uint32_t count, struct hfsp_info *out)
{
    struct place a = { parent, cnid, start, count, out };
    return run(v, do_place, &a);
}

int hfsp_set_size(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, struct hfsp_info *out)
{ return resize(v, parent, cnid, size, RS_SIZE, 0, out); }
int hfsp_set_used(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, struct hfsp_info *out)
{ return resize(v, parent, cnid, size, RS_USED, 0, out); }

#ifndef GATHER_STEP
#define GATHER_STEP (8u << 20)      /* octets par morceau */
#endif
#define GATHER_BUF  (1u << 20)

/* Va de la fin du fichier vers son debut : seule la fin de la liste des extents change, et la partie
 * deja rassemblee y tient en un seul. */
struct gather { uint32_t parent, cnid; struct hfsp_gather *g; uint8_t *buf; uint32_t buflen; struct hfsp_info *out; };

static int do_gather(struct hfsp_vol *v, void *arg)
{
    struct gather *a = arg;
    struct hfsp_gather *g = a->g;
    struct loc l;
    struct hfsp_fork f;
    struct hfsp_map m;
    uint32_t bs = v->block_size, end, from, n, i, s = 0, c = 0, max;
    int more, e = loc_cnid_find(v, a->parent, a->cnid, &l);
    if (e) return e;
    if (loc_isdir(v, &l) || hidden_dir(v, a->cnid) || (!v->plain && (l.d[41] & 0x20))) return HFSP_E_UNSUPPORTED;
    fork_get(v, &l, 0, &f);
    memset(&m, 0, sizeof(m));
    e = f.blocks ? hfsp_map_fork(v, a->cnid, 0, &f, &m) : HFSP_OK;
    if (e) goto out;
    if (!g->at) {
        uint32_t top = v->total_blocks - (v->plain ? 1 : 0), start = g->target < top ? (uint32_t)g->target : 0;
        g->extents = m.nruns;
        if (m.nruns < 2) { g->done = 1; e = info_out(v, a->parent, &l, a->out); goto out; }
        e = bm_find(v, start, top, f.blocks, ALL, &s, &c);
        if (!e && c < f.blocks && start) e = bm_find(v, 0, top, f.blocks, ALL, &s, &c);
        if (!e && c < f.blocks) e = HFSP_E_NOSPACE;
        if (e) goto out;
        g->target = s;
    }
    if (g->at >= f.blocks || g->target >= v->total_blocks || f.blocks > v->total_blocks - g->target) { e = HFSP_E_INVAL; goto out; }
    end = f.blocks - (uint32_t)g->at;
    max = GATHER_STEP / bs ? GATHER_STEP / bs : 1;
    /* Pas plus d'extents que fork_cut n'en retire en une fois. */
    n = step_recs(v) * per_rec(v);
    for (i = m.nruns, from = end; i && n && end - from < max; i--) {
        if (m.runs[i - 1].file_block >= from) continue;
        from = m.runs[i - 1].file_block; n--;
    }
    if (end - from > max) from = end - max;
    e = blocks_alloc(v, (uint32_t)g->target + from, end - from, &s, &c);
    if (!e && (s != g->target + from || c != end - from)) e = HFSP_E_NOSPACE;
    for (i = from; !e && i < end; i += n) {
        uint64_t disk, run;
        e = hfsp_map_offset(v, &m, (uint64_t)i * bs, &disk, &run);
        if (e) break;
        n = a->buflen / bs < end - i ? a->buflen / bs : end - i;
        if (run / bs < n) n = (uint32_t)(run / bs);
        if (!n) { e = HFSP_E_CORRUPT; break; }
        e = v->ops->read(v->ctx, disk, a->buf, n * bs);
        if (!e) e = v->ops->write(v->ctx, v->base + (g->target + i) * bs, a->buf, n * bs);
    }
    n = f.blocks;
    if (!e) e = fork_cut(v, a->cnid, 0, &f, from, end, &more);
    if (!e) e = fork_add(v, a->cnid, 0, &f, (uint32_t)g->target + from, n - from);
    if (e) goto out;
    fork_put(v, &l, 0, &f);
    e = loc_put(v, &l);
    if (!e) e = info_out(v, a->parent, &l, a->out);
    if (!e) { g->at = n - from; g->done = !from; }
out:
    hfsp_map_free(v, &m);
    return e;
}

int hfsp_gather(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, struct hfsp_gather *g, struct hfsp_info *out)
{
    struct gather a;
    struct hfsp_gather was = *g;
    int e;
    a.parent = parent; a.cnid = cnid; a.g = g; a.out = out;
    a.buflen = v->block_size > GATHER_BUF ? v->block_size : GATHER_BUF;
    a.buf = v->ops->alloc(v->ctx, a.buflen);
    if (!a.buf) return HFSP_E_NOMEM;
    e = run(v, do_gather, &a);
    if (e) *g = was;
    v->ops->free(v->ctx, a.buf);
    return e;
}

/* Fichier sans autre nom : contenu, attributs, fil et enregistrement. */
static int file_erase(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, const struct loc *l)
{
    struct hfsp_fork f;
    uint32_t cnid = loc_cnid(v, l);
    int more, e, i;
    for (i = 0; i < 2; i++) {
        fork_get(v, l, i, &f);
        e = fork_cut(v, cnid, i ? 0xff : 0, &f, 0, ~0u, &more);
        if (e) return e;
        if (more) return HFSP_E_CORRUPT;        /* deja raccourci par l'appelant */
    }
    if (!v->plain) { e = attrs_delete(v, cnid, NULL, NULL); if (e) return e; }
    e = cat_delete(v, cnid, NULL, 0);
    if (e && !(e == HFSP_E_NOTFOUND && v->plain)) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    e = cat_delete(v, parent, name, len);
    if (e) return e;
    if (!v->w->st.file_count) return HFSP_E_CORRUPT;
    v->w->st.file_count--;
    return HFSP_OK;
}

static uint32_t inode_name(uint32_t link, uint16_t *name)
{
    char dig[10];
    uint32_t n = 5, i = 0;
    name[0] = 'i'; name[1] = 'N'; name[2] = 'o'; name[3] = 'd'; name[4] = 'e';
    do { dig[i++] = (char)('0' + link % 10); link /= 10; } while (link);
    while (i) name[n++] = (uint16_t)dig[--i];
    return n;
}

/* Change le precedent (32) ou le suivant (36) d'un lien de la chaine. */
static int chain_set(struct hfsp_vol *v, uint32_t cnid, uint32_t field, uint32_t val)
{
    struct loc l;
    int e = loc_cnid_find(v, 0, cnid, &l);
    if (e) return e;
    wb32(l.d + field, val);
    return loc_put(v, &l);
}

static int is_link(const struct hfsp_vol *v, const struct loc *l)
{ return !v->plain && !loc_isdir(v, l) && !memcmp(l->d + 48, "hlnkhfs+", 8) && v->private_dir; }

/* Un des noms d'un fichier a plusieurs noms. */
static int link_erase(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, const struct loc *l)
{
    uint32_t link = be32(l->d + 44), cnid = loc_cnid(v, l), prev = be32(l->d + 32), next = be32(l->d + 36), n, count;
    int chained = (be16(l->d + 2) & 0x20) != 0, e;
    uint16_t in[16];
    struct loc i;
    n = inode_name(link, in);
    e = cat_delete(v, cnid, NULL, 0);
    if (!e) e = cat_delete(v, parent, name, len);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    if (!v->w->st.file_count) return HFSP_E_CORRUPT;
    v->w->st.file_count--;
    e = loc_name(v, v->private_dir, in, n, &i);
    if (e == HFSP_E_NOTFOUND) return HFSP_OK;   /* lien deja casse */
    if (e) return e;
    count = be32(i.d + 44);
    if (count <= 1) {
        e = file_erase(v, v->private_dir, in, n, &i);
        return e ? e : dir_touch(v, v->private_dir, -1, 0);
    }
    wb32(i.d + 44, count - 1);
    wb32(i.d + 20, now(v));
    if (chained && (be16(i.d + 2) & 0x20) && !prev && be32(i.d + 4) == cnid) wb32(i.d + 4, next);
    e = loc_put(v, &i);
    if (!e && chained && prev) e = chain_set(v, prev, 36, next);
    if (!e && chained && next) e = chain_set(v, next, 32, prev);
    return e;
}

/* Supprime l'element, sans toucher a son dossier. *dir : c'etait un dossier. */
static int erase(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, int *dir)
{
    struct loc l;
    uint32_t cnid;
    int e = loc_name(v, parent, name, len, &l);
    if (e) return e;
    cnid = loc_cnid(v, &l);
    if (hidden_dir(v, cnid) || cnid == HFSP_ROOT_CNID) return HFSP_E_INVAL;
    *dir = loc_isdir(v, &l);
    if (*dir) {
        e = dir_empty(v, cnid);
        if (e) return e;
        if (!v->plain) { e = attrs_delete(v, cnid, NULL, NULL); if (e) return e; }
        e = cat_delete(v, cnid, NULL, 0);
        if (!e) e = cat_delete(v, parent, name, len);
        if (e) return e;
        if (!v->w->st.folder_count) return HFSP_E_CORRUPT;
        v->w->st.folder_count--;
        return HFSP_OK;
    }
    if (!v->plain && !memcmp(l.d + 48, "fdrpMACS", 8) && (be16(l.d + 2) & 0x20)) return HFSP_E_UNSUPPORTED;
    if (is_link(v, &l)) return link_erase(v, parent, name, len, &l);
    return file_erase(v, parent, name, len, &l);
}

/* Ote un dossier vide, un fichier vide ou un lien symbolique avant d'en creer un autre au meme nom. */
static int swap_out(struct hfsp_vol *v, const struct create *a)
{
    struct loc l;
    struct hfsp_fork f;
    int dir = 0, e = loc_name(v, a->parent, a->name, a->len, &l);
    if (e) return e;
    if (!loc_isdir(v, &l)) {
        if (is_link(v, &l)) return HFSP_E_UNSUPPORTED;
        fork_get(v, &l, 0, &f);
        if (f.size && (be16(l.d + 42) & 0xf000) != 0xa000) return HFSP_E_NOTEMPTY;
    }
    e = erase(v, a->parent, a->name, a->len, &dir);
    return e ? e : dir_touch(v, a->parent, -1, dir ? -1 : 0);
}

struct named { uint32_t parent, len; const uint16_t *name; uint32_t to, nlen; const uint16_t *nname; int replace; };

static int do_remove(struct hfsp_vol *v, void *arg)
{
    struct named *a = arg;
    int dir = 0, e = erase(v, a->parent, a->name, a->len, &dir);
    return e ? e : dir_touch(v, a->parent, -1, dir ? -1 : 0);
}

/* Un fichier tres morcele est d'abord vide en plusieurs transactions. */
static __attribute__((noinline)) int shorten(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len)
{
    struct loc l;
    struct hfsp_fork f;
    uint32_t used, cnid, i;
    int e = loc_name(v, parent, name, len, &l);
    if (e || loc_isdir(v, &l)) return e;
    if (is_link(v, &l)) {
        uint16_t in[16];
        used = inode_name(be32(l.d + 44), in);
        parent = v->private_dir;
        e = loc_name(v, parent, in, used, &l);
        if (e == HFSP_E_NOTFOUND) return HFSP_OK;
        if (e || be32(l.d + 44) > 1) return e;
    }
    cnid = loc_cnid(v, &l);
    for (i = 0; i < 2 && !e; i++) {
        struct ovf o;
        fork_get(v, &l, (int)i, &f);
        if (inline_blocks(v, &f, &used) == f.blocks) continue;
        e = ovf_last(v, cnid, i ? 0xff : 0, &o);
        if (!e) e = resize(v, parent, cnid, 0, RS_EMPTY, (int)i, NULL);
    }
    return e;
}

int hfsp_remove(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len)
{
    uint16_t dn[HFSP_NAME_MAX + 3];
    struct named a;
    int e;
    if (!v->w || !v->w->rw) return HFSP_E_READONLY;
    e = disk_name(v, name, len, dn, &a.len);
    if (e) return e == HFSP_E_INVAL ? HFSP_E_NOTFOUND : e;
    a.parent = parent; a.name = dn;
    e = shorten(v, parent, dn, a.len);
    return e ? e : run(v, do_remove, &a);
}

static __attribute__((noinline)) int is_inside(struct hfsp_vol *v, uint32_t dir, uint32_t top)
{
    uint16_t name[HFSP_NAME_MAX];
    uint32_t len, n;
    for (n = 0; dir != HFSP_ROOT_CNID; n++) {
        int e;
        if (dir == top) return 1;
        if (n > 100000) return HFSP_E_CORRUPT;
        e = hi_get_thread(v, dir, &dir, name, &len);
        if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    }
    return 0;
}

static int do_rename(struct hfsp_vol *v, void *arg)
{
    struct named *a = arg;
    struct loc l, t;
    uint32_t cnid;
    int dir, e = loc_name(v, a->parent, a->name, a->len, &l), tdir = 0, thread;
    if (e) return e;
    cnid = loc_cnid(v, &l);
    dir = loc_isdir(v, &l);
    if (hidden_dir(v, cnid) || cnid == HFSP_ROOT_CNID) return HFSP_E_INVAL;
    if (a->to != a->parent) {
        e = loc_cnid_find(v, 0, a->to, &t);
        if (e) return e;
        if (!loc_isdir(v, &t)) return HFSP_E_INVAL;
        if (dir) { e = is_inside(v, a->to, cnid); if (e) return e > 0 ? HFSP_E_INVAL : e; }
    }
    e = loc_name(v, a->to, a->nname, a->nlen, &t);
    if (e && e != HFSP_E_NOTFOUND) return e;
    if (!e && loc_cnid(v, &t) != cnid) {        /* un autre element porte deja ce nom */
        if (!a->replace || loc_isdir(v, &t) != dir) return HFSP_E_EXIST;
        e = erase(v, a->to, a->nname, a->nlen, &tdir);
        if (!e) e = dir_touch(v, a->to, -1, tdir ? -1 : 0);
        if (e) return e;
    }
    if (!v->plain) wb32(l.d + 20, now(v));
    e = cat_delete(v, a->parent, a->name, a->len);
    if (!e) e = cat_insert(v, a->to, a->nname, a->nlen, l.d, l.dl);
    if (e) return e;
    e = cat_delete(v, cnid, NULL, 0);
    thread = !e;
    if (e && !(e == HFSP_E_NOTFOUND && v->plain && !dir)) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    if (thread) { e = thread_insert(v, cnid, dir, a->to, a->nname, a->nlen); if (e) return e; }
    if (a->to != a->parent) {
        e = dir_touch(v, a->parent, -1, dir ? -1 : 0);
        return e ? e : dir_touch(v, a->to, 1, dir ? 1 : 0);
    }
    return dir_touch(v, a->to, 0, 0);
}

int hfsp_rename(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                uint32_t to, const uint16_t *nname, uint32_t nlen, int replace)
{
    const uint32_t each = HFSP_NAME_MAX + 3;
    uint16_t *dn;
    struct named a;
    int e;
    if (!v->w || !v->w->rw) return HFSP_E_READONLY;
    if (hidden_dir(v, to)) return HFSP_E_INVAL;
    dn = v->ops->alloc(v->ctx, 2 * each * sizeof(*dn));     /* trop pour la pile du noyau */
    if (!dn) return HFSP_E_NOMEM;
    e = disk_name(v, name, len, dn, &a.len);
    if (e == HFSP_E_INVAL) e = HFSP_E_NOTFOUND;
    if (!e) e = disk_name(v, nname, nlen, dn + each, &a.nlen);
    a.parent = parent; a.name = dn; a.to = to; a.nname = dn + each; a.replace = replace;
    if (!e) e = run(v, do_rename, &a);
    v->ops->free(v->ctx, dn);
    return e;
}

int hfsp_create(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, int dir, struct hfsp_info *out)
{
    uint16_t dn[HFSP_NAME_MAX + 3];
    struct create a;
    int e;
    if (!v->w || !v->w->rw) return HFSP_E_READONLY;
    e = disk_name(v, name, len, dn, &a.len);
    if (e) return e;
    if (hidden_dir(v, parent)) return HFSP_E_INVAL;
    a.parent = parent; a.name = dn; a.dir = dir; a.cnid = 0; a.out = out; a.text = NULL; a.size = 0; a.swap = 0;
    return run(v, do_create, &a);
}

int hfsp_swap(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, int dir,
              const uint8_t *text, uint32_t size, struct hfsp_info *out)
{
    uint16_t dn[HFSP_NAME_MAX + 3];
    struct create a;
    int e;
    if (!v->w || !v->w->rw) return HFSP_E_READONLY;
    if (v->plain) return HFSP_E_UNSUPPORTED;            /* HFS simple n'a pas de liens symboliques */
    e = disk_name(v, name, len, dn, &a.len);
    if (e) return e;
    if (hidden_dir(v, parent)) return HFSP_E_INVAL;
    a.parent = parent; a.name = dn; a.dir = dir; a.cnid = 0; a.out = out; a.text = text; a.size = size; a.swap = 1;
    return run(v, do_create, &a);
}

int hfsp_trim(struct hfsp_vol *v, uint64_t *bytes)
{
    struct hfsp_w *w = v->w;
    struct hfsp_extent run = { 0, 0 };
    uint32_t b = 0, i, n;
    uint8_t map[256];
    int e;
    *bytes = 0;
    if (!w || !w->rw) return HFSP_E_READONLY;
    if (!v->ops->discard) return HFSP_E_UNSUPPORTED;
    e = commit(v);
    while (!e && b < v->total_blocks) {
        n = (v->total_blocks - b + 7) / 8;
        if (n > sizeof(map)) n = sizeof(map);
        e = bm_io(v, b / 8, map, n, 0);
        for (i = 0; !e && i < n * 8 && b < v->total_blocks; i++, b++) {
            int used = map[i >> 3] & 0x80 >> (i & 7) || (b >= w->res_start && b < w->res_start + w->res_count);
            if (!used && run.start + run.count == b && run.count) { run.count++; continue; }
            if (run.count) { discard(v, &run, 1); *bytes += (uint64_t)run.count * v->block_size; }
            run.start = b; run.count = !used;
        }
    }
    if (!e && run.count) { discard(v, &run, 1); *bytes += (uint64_t)run.count * v->block_size; }
    return e;
}

/* ---- liens physiques --------------------------------------------------- */

/* Dossier cache ou HFS+ range les fichiers a plusieurs noms ; cree au premier besoin. */
static __attribute__((noinline)) int private_make(struct hfsp_vol *v)
{
    static const char text[] = "HFS+ Private Data";
    struct hi_state *st = &v->w->st;
    uint16_t name[4 + sizeof(text) - 1];
    uint32_t id = st->next_cnid, created, i, n = 4 + sizeof(text) - 1;
    struct loc l;
    int e;
    if (v->private_dir) return HFSP_OK;
    memset(name, 0, sizeof(name));
    for (i = 4; i < n; i++) name[i] = (uint8_t)text[i - 4];
    if (id < 16 || id >= 0xfffffff0u) return HFSP_E_NOSPACE;
    e = loc_cnid_find(v, 0, HFSP_ROOT_CNID, &l);
    if (e) return e;
    created = be32(l.d + 12);
    memset(l.d, 0, sizeof(l.d));
    l.dl = 88;
    wb16(l.d, 1); wb16(l.d + 2, v->hfsx ? 0x10 : 0);
    wb32(l.d + 8, id);
    wb32(l.d + 12, created); wb32(l.d + 16, now(v)); wb32(l.d + 20, now(v)); wb32(l.d + 24, now(v));
    l.d[41] = 2;                                    /* ne pas modifier */
    wb16(l.d + 42, 041555);
    wb16(l.d + 48 + 8, 0x5000);                     /* invisible, nom verrouille */
    wb16(l.d + 48 + 10, 0x4000); wb16(l.d + 48 + 12, 0x4000);
    e = cat_insert(v, HFSP_ROOT_CNID, name, n, l.d, l.dl);
    if (!e) e = thread_insert(v, id, 1, HFSP_ROOT_CNID, name, n);
    if (!e) e = dir_touch(v, HFSP_ROOT_CNID, 1, 1);
    if (e) return e;
    st->next_cnid = id + 1;
    st->folder_count++;
    v->private_dir = id;
    return HFSP_OK;
}

/* Enregistrement d'un nom qui mene au fichier range sous "iNode<ref>". */
static __attribute__((noinline)) int name_make(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                                              uint32_t ref, int chained, uint32_t next, uint32_t *id)
{
    struct hi_state *st = &v->w->st;
    struct loc l;
    uint32_t created;
    int e = loc_cnid_find(v, 0, v->private_dir, &l);
    if (e) return e;
    created = be32(l.d + 12);                       /* c'est a cette date que le Mac reconnait un tel nom */
    *id = st->next_cnid;
    if (*id < 16 || *id >= 0xfffffff0u) return HFSP_E_NOSPACE;
    memset(l.d, 0, sizeof(l.d));
    l.dl = 248;
    wb16(l.d, 2); wb16(l.d + 2, chained ? 0x22 : 2);
    wb32(l.d + 8, *id);
    wb32(l.d + 12, created); wb32(l.d + 16, now(v)); wb32(l.d + 20, now(v)); wb32(l.d + 24, now(v));
    wb32(l.d + 36, chained ? next : 0);
    l.d[41] = 2;
    wb16(l.d + 42, 0100444);
    wb32(l.d + 44, ref);
    memcpy(l.d + 48, "hlnkhfs+", 8);
    wb16(l.d + 48 + 8, 0x100);
    e = cat_insert(v, parent, name, len, l.d, l.dl);
    if (!e) e = thread_insert(v, *id, 0, parent, name, len);
    if (e) return e;
    st->next_cnid = *id + 1;
    st->file_count++;
    return HFSP_OK;
}

static int link_steps(struct hfsp_vol *v, const struct named *a)
{
    struct loc l;
    uint16_t in[16];
    uint32_t n, ref, was, id, cnid;
    int chained, e = loc_cnid_find(v, 0, a->to, &l);
    if (e) return e;
    if (!loc_isdir(v, &l)) return HFSP_E_INVAL;
    e = loc_name(v, a->to, a->nname, a->nlen, &l);
    if (e != HFSP_E_NOTFOUND) return e ? e : HFSP_E_EXIST;
    e = private_make(v);
    if (!e) e = loc_name(v, a->parent, a->name, a->len, &l);
    if (e) return e;
    if (is_link(v, &l)) {
        ref = be32(l.d + 44);
        n = inode_name(ref, in);
    } else {
        uint32_t mode = be16(l.d + 42) & 0xf000;
        if (loc_isdir(v, &l) || (mode && mode != 0x8000) || !memcmp(l.d + 48, "fdrpMACS", 8)) return HFSP_E_UNSUPPORTED;
        /* Premier lien : le fichier part dans le dossier cache avec son numero, un lien prend sa place. */
        ref = cnid = loc_cnid(v, &l);
        n = inode_name(ref, in);
        e = cat_delete(v, a->parent, a->name, a->len);
        if (!e) e = cat_delete(v, cnid, NULL, 0);
        if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
        wb32(l.d + 44, 1);
        wb32(l.d + 4, 0);
        wb16(l.d + 2, be16(l.d + 2) | 0x22);
        e = cat_insert(v, v->private_dir, in, n, l.d, l.dl);
        if (!e) e = thread_insert(v, cnid, 0, v->private_dir, in, n);
        if (!e) e = dir_touch(v, v->private_dir, 1, 0);
        if (!e) e = name_make(v, a->parent, a->name, a->len, ref, 1, 0, &id);
        if (!e) e = dir_touch(v, a->parent, 0, 0);
        if (!e) e = loc_name(v, v->private_dir, in, n, &l);
        if (e) return e;
        wb32(l.d + 4, id);
        e = loc_put(v, &l);
        if (e) return e;
    }
    e = loc_name(v, v->private_dir, in, n, &l);
    if (e) return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
    chained = (be16(l.d + 2) & 0x20) != 0;          /* les vieux systemes ne tenaient pas de chaine */
    was = be32(l.d + 4);
    e = name_make(v, a->to, a->nname, a->nlen, ref, chained, was, &id);
    if (!e) e = dir_touch(v, a->to, 1, 0);
    if (!e && chained && was) e = chain_set(v, was, 32, id);
    if (!e) e = loc_name(v, v->private_dir, in, n, &l);
    if (e) return e;
    if (chained) wb32(l.d + 4, id);
    wb32(l.d + 44, be32(l.d + 44) + 1);
    wb32(l.d + 20, now(v));
    return loc_put(v, &l);
}

static int do_link(struct hfsp_vol *v, void *arg)
{
    uint32_t was = v->private_dir;
    int e = link_steps(v, arg);
    if (e) v->private_dir = was;
    return e;
}

int hfsp_link(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
              uint32_t to, const uint16_t *nname, uint32_t nlen)
{
    const uint32_t each = HFSP_NAME_MAX + 3;
    uint16_t *dn;
    struct named a;
    int e;
    if (!v->w || !v->w->rw) return HFSP_E_READONLY;
    if (v->plain) return HFSP_E_UNSUPPORTED;            /* HFS simple n'a pas de liens physiques */
    if (hidden_dir(v, to) || hidden_dir(v, parent)) return HFSP_E_INVAL;
    dn = v->ops->alloc(v->ctx, 2 * each * sizeof(*dn));
    if (!dn) return HFSP_E_NOMEM;
    e = disk_name(v, name, len, dn, &a.len);
    if (e == HFSP_E_INVAL) e = HFSP_E_NOTFOUND;
    if (!e) e = disk_name(v, nname, nlen, dn + each, &a.nlen);
    a.parent = parent; a.name = dn; a.to = to; a.nname = dn + each; a.replace = 0;
    if (!e) e = run(v, do_link, &a);
    v->ops->free(v->ctx, dn);
    return e;
}

struct label { const uint16_t *name; uint32_t len; };

static int do_label(struct hfsp_vol *v, void *arg)
{
    struct label *a = arg;
    struct loc l;
    uint16_t old[HFSP_NAME_MAX];
    uint32_t parent, len, i;
    int e = hi_get_thread(v, HFSP_ROOT_CNID, &parent, old, &len);
    if (!e) e = loc_name(v, parent, old, len, &l);
    if (!e) e = cat_delete(v, parent, old, len);
    if (!e) e = cat_insert(v, parent, a->name, a->len, l.d, l.dl);
    if (!e) e = cat_delete(v, HFSP_ROOT_CNID, NULL, 0);
    if (!e) e = thread_insert(v, HFSP_ROOT_CNID, 1, parent, a->name, a->len);
    if (!e && v->plain) {
        uint8_t n[28];
        memset(n, 0, sizeof(n));
        n[0] = (uint8_t)a->len;
        for (i = 0; i < a->len; i++) n[1 + i] = (uint8_t)a->name[i];
        e = hi_write(v, hi_vh_off(v) + 36, n, sizeof(n));
        v->w->st.alt = 1;
    }
    return e == HFSP_E_NOTFOUND ? HFSP_E_CORRUPT : e;
}

int hfsp_set_label(struct hfsp_vol *v, const uint16_t *name, uint32_t len)
{
    uint16_t dn[HFSP_NAME_MAX + 3];
    struct label a;
    int e;
    if (!v->w || !v->w->rw) return HFSP_E_READONLY;
    e = disk_name(v, name, len, dn, &a.len);
    if (e) return e;
    if (v->plain && a.len > 27) return HFSP_E_INVAL;
    a.name = dn;
    e = run(v, do_label, &a);
    if (e) return e;
    memcpy(v->label, name, len * sizeof(*name));
    v->label_len = (uint16_t)len;
    return HFSP_OK;
}

struct setinfo { uint32_t parent, cnid, mask; const struct hfsp_info *i; };

static int do_setinfo(struct hfsp_vol *v, void *arg)
{
    struct setinfo *a = arg;
    const struct hfsp_info *i = a->i;
    struct loc l;
    uint32_t f;
    int dir, e = loc_cnid_find(v, a->parent, a->cnid, &l);
    if (e) return e;
    dir = loc_isdir(v, &l);
    if (v->plain) {
        uint32_t c = dir ? 10 : 44;
        f = dir ? 30 : 12;
        if (a->mask & HFSP_SET_CREATE) wb32(l.d + c, i->create);
        if (a->mask & HFSP_SET_MODIFY) wb32(l.d + c + 4, i->modify);
        if ((a->mask & HFSP_SET_LOCKED) && !dir) l.d[2] = (uint8_t)((l.d[2] & ~1) | (i->locked ? 1 : 0));
    } else {
        f = 56;
        if (a->mask & HFSP_SET_CREATE) wb32(l.d + 12, i->create);
        if (a->mask & HFSP_SET_MODIFY) wb32(l.d + 16, i->modify);
        if (a->mask & HFSP_SET_ACCESS) wb32(l.d + 24, i->access);
        if ((a->mask & HFSP_SET_LOCKED) && !dir) {
            l.d[41] = (uint8_t)((l.d[41] & ~2) | (i->locked ? 2 : 0));
            wb16(l.d + 2, (be16(l.d + 2) & ~1u) | (i->locked ? 1 : 0));
        }
        wb32(l.d + 20, now(v));
    }
#ifdef ESSAI_ALIAS                      /* tests/alias.c : faire un alias du Finder, que le pilote ne sait que lire */
    if (a->mask & 0x100) l.d[f] |= 0x80;
    if (a->mask & 0x200) {              /* contenu dans la branche de ressources */
        static const uint8_t zero[80];
        if (v->plain) { memcpy(l.d + 34, l.d + 24, 10); memset(l.d + 24, 0, 10); memcpy(l.d + 86, l.d + 74, 12); memset(l.d + 74, 0, 12); }
        else { memcpy(l.d + 168, l.d + 88, 80); memcpy(l.d + 88, zero, 80); }
    }
    if (a->mask & 0x400) { l.d[41] |= 0x20; l.d[3] |= 4; }       /* compresse, avec attribut */
#endif
    if (a->mask & HFSP_SET_HIDDEN) wb16(l.d + f, (be16(l.d + f) & ~0x4000u) | (i->invisible ? 0x4000 : 0));
    return loc_put(v, &l);
}

int hfsp_set_info(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint32_t mask, const struct hfsp_info *i)
{
    struct setinfo a;
    a.parent = parent; a.cnid = cnid; a.mask = mask; a.i = i;
    return run(v, do_setinfo, &a);
}

#ifdef ESSAI_ALIAS                      /* tests/compresse.c */
struct essai_attr { uint32_t cnid, len; const char *name; const uint8_t *data; };
static int do_essai_attr(struct hfsp_vol *v, void *arg)
{
    static uint8_t r[8192];
    struct essai_attr *a = arg;
    struct attr_key w;
    uint32_t n, i;
    w.id = a->cnid; w.start = 0; w.len = (uint32_t)strlen(a->name);
    memset(r, 0, sizeof(r));
    wb32(r + 4, a->cnid); wb16(r + 12, w.len);
    for (i = 0; i < w.len; i++) { w.name[2 * i] = 0; r[15 + 2 * i] = w.name[2 * i + 1] = (uint8_t)a->name[i]; }
    n = 14 + 2 * w.len;
    wb16(r, n - 2);
    wb32(r + n, 0x10); wb32(r + n + 12, a->len); memcpy(r + n + 16, a->data, a->len);
    return bt_insert(v, &v->w->attr, &w, hi_cmp_attr, r, (n + 16 + a->len + 1) & ~1u);
}
int hfsp_essai_attr(struct hfsp_vol *v, uint32_t cnid, const char *name, const uint8_t *data, uint32_t len)
{ struct essai_attr a = { cnid, len, name, data }; return run(v, do_essai_attr, &a); }
#endif

/* ---- ouverture et fermeture ------------------------------------------- */

void hfsp_now(struct hfsp_vol *v, uint32_t gmt, uint32_t local)
{ if (v->w) { v->w->now_gmt = gmt; v->w->now_local = local; } }

int hfsp_is_dirty(const struct hfsp_vol *v) { return v->w && v->w->rw && (v->w->ndirty || v->w->st.npend); }

int hfsp_sync(struct hfsp_vol *v) { return v->w && v->w->rw ? commit(v) : HFSP_OK; }

/* Place libre d'un seul tenant pour notre journal. Rien n'est inscrit dans la carte. */
static int pick_log(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    uint64_t want = (uint64_t)v->total_blocks * v->block_size / 128;
    uint32_t s = 0, c = 0, n;
    int e;
    if (want < 65536) want = 65536;
    if (want > (4u << 20)) want = 4u << 20;
    n = (uint32_t)(want / v->block_size);
    if (n < 2) n = 2;
    /* Loin du debut, ou les fichiers grandissent. */
    e = bm_find(v, v->total_blocks / 8 * 7, v->total_blocks - 1, n, 0, &s, &c);
    if (!e && c < n) e = bm_find(v, 0, v->total_blocks - 1, n, 0, &s, &c);
    if (e) return e;
    if ((uint64_t)c * v->block_size < 32768) return HFSP_OK;
    w->res_start = s; w->res_count = c;
    return HFSP_OK;
}

static __attribute__((noinline)) int load_state(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    struct hi_state *st = &w->st;
    struct hfsp_fork f;
    uint8_t h[512];
    int e = hi_read(v, hi_vh_off(v), h, 512);
    if (e) return e;
    hi_attr_close(v);           /* w->attr suit les changements */
    hfsp_map_free(v, &w->bitmap);           /* d'une ecriture precedente */
    hfsp_map_free(v, &w->attr.map);
    memset(st, 0, sizeof(*st));
    if (v->plain) {
        st->free_blocks = be16(h + 34); st->next_alloc = be16(h + 16); st->next_cnid = be32(h + 30);
        st->file_count = be32(h + 84); st->folder_count = be32(h + 88);
        st->root_files = be16(h + 12); st->root_dirs = be16(h + 82);
        hi_plain_fork(v, be32(h + 130), be32(h + 130), h + 134, &st->ext);
        hi_plain_fork(v, be32(h + 146), be32(h + 146), h + 150, &st->cat);
        w->bitmap_off = (uint64_t)be16(h + 14) * 512;
        if (w->bitmap_off + (v->total_blocks + 7) / 8 > v->base) return HFSP_E_CORRUPT;
    } else {
        st->free_blocks = be32(h + 48); st->next_alloc = be32(h + 52); st->next_cnid = be32(h + 64);
        st->file_count = be32(h + 32); st->folder_count = be32(h + 36);
        hi_parse_fork(h + 112, &f);
        hi_parse_fork(h + 192, &st->ext); hi_parse_fork(h + 272, &st->cat); hi_parse_fork(h + 352, &st->attr);
        e = hfsp_map_fork(v, CNID_ALLOC, 0, &f, &w->bitmap);
        if (e) return e;
        if (f.size < ((uint64_t)v->total_blocks + 7) / 8) return HFSP_E_CORRUPT;
        if (st->attr.blocks) e = hi_bt_open(v, &w->attr, &st->attr, CNID_ATTR);
    }
    if (st->free_blocks > v->total_blocks) return HFSP_E_CORRUPT;
    return e;
}

/* Les derniers 1024 octets sont a la copie de secours et a notre journal. S'ils sont dans un bloc libre, ou qu'autre chose y est ecrit
 * (partition agrandie, volume mal repare, partition remise a sa taille), un fichier peut les tenir : a reparer d'abord. */
static int end_ours(struct hfsp_vol *v)
{
    uint32_t bs = v->block_size, last = v->total_blocks - 1, s, n;
    uint8_t *a = v->w->nb;
    int out = (uint64_t)v->total_blocks * bs <= v->part_size - 1024, e = HFSP_OK;
    if (bs == 512 && last) last--;
    if (!out) {
        e = bm_find(v, last, v->total_blocks, 1, 0, &s, &n);
        if (!e && n) e = HFSP_E_CORRUPT;
    }
    if (!e) e = hi_read(v, v->part_size - 1024, a, 512);
    if (e || (be16(a) == 0x482b && be16(a + 2) == 4) || (be16(a) == 0x4858 && be16(a + 2) == 5)) return e;
    if (!out) return HFSP_E_CORRUPT;
    v->w->st.alt = 1;           /* apres le volume, a personne : la copie y sera ecrite avec l'en-tete */
    return HFSP_OK;
}

int hfsp_rw_begin(struct hfsp_vol *v, uint32_t sector, uint32_t now_gmt, uint32_t now_local)
{
    struct hfsp_w *w;
    int e = HFSP_OK;
    if (v->w && v->w->rw) return HFSP_OK;
    if (v->locked || v->unclean || v->strange || !v->ops->write || !v->ops->flush || (!v->plain && v->base)) return HFSP_E_READONLY;
    if (sector < 512 || sector > 4096 || (sector & (sector - 1)) || v->part_size % sector) return HFSP_E_READONLY;
    if (!v->w) e = hi_w_open(v, sector);
    if (e) return e;
    w = v->w;
    w->sector = sector;
    if (w->ps < sector) return HFSP_E_READONLY;
    if (!w->io) w->io = v->ops->alloc(v->ctx, HI_IO);
    if (!w->nb) w->nb = v->ops->alloc(v->ctx, 4 * 32768);
    if (!w->bm) w->bm = v->ops->alloc(v->ctx, w->ps);
    if (!w->io || !w->nb || !w->bm) return HFSP_E_NOMEM;
    e = load_state(v);
    if (!e && !v->plain) e = end_ours(v);
    if (!e && !v->journaled) e = pick_log(v);
    if (!e) e = hi_log_begin(v);
    if (e) return e;
    w->now_gmt = now_gmt; w->now_local = now_local;
    w->rw = 1;
    v->free_blocks = w->st.free_blocks > w->res_count ? w->st.free_blocks - w->res_count : 0;
    finish_freeing(v);
    return HFSP_OK;
}

int hfsp_rw_end(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    int e;
    if (!w || !w->rw) return HFSP_OK;
    e = commit(v);
    /* Volume deja marque ouvert avant nous (coupure relue) : le fermer aussi. */
    if (!e && (w->marked || w->trusted)) {
        e = put_header(v, 1);
        if (!e) e = hi_log_commit(v);
        if (!e) e = hi_log_end(v);
    }
    if (!v->plain) { hi_attr_close(v); v->attr_fork = w->st.attr; }     /* lu desormais par v->attr */
    w->rw = 0;
    return e;
}
