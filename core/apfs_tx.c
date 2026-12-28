// SPDX-License-Identifier: GPL-2.0-only
/*
 * Transactions APFS : pages modifiees en memoire, espace libre, points de controle.
 *
 * Une transaction regroupe des operations. Aucun bloc utilise par le point de
 * controle precedent n'est reecrit : les blocs rendus passent par une file
 * d'attente, et ne servent a nouveau qu'une fois le nouveau point en place.
 * Ordre d'ecriture : blocs neufs, objets ephemeres et leur carte, flush,
 * en-tete du conteneur, flush. Seul cet en-tete rend le reste visible.
 */
#include "apfs_int.h"

#define SM_CIBS     64              /* champs du gestionnaire d'espace */
#define SM_FREE     72
#define SM_ADDR     80
#define SM_FQ(q)    (200 + 40 * (q))
#define SM_HEAD     320
#define SM_TAIL     322
#define SM_IPXID    324
#define SM_IPMAP    328
#define SM_IPNEXT   332
#define NX_NEXT_OID 88
#define MAX_PAGES   2048u

static void *get(struct apfs_ct *c, size_t n)
{
    void *p = c->ops->alloc(c->ctx, n);
    if (p) memset(p, 0, n);
    return p;
}
static void put(struct apfs_ct *c, void *p) { if (p) c->ops->free(c->ctx, p); }
static int read_block(struct apfs_ct *c, uint64_t b, void *d) { return c->ops->read(c->ctx, b * c->block_size, d, c->block_size); }
static int write_block(struct apfs_ct *c, uint64_t b, const void *d) { return c->ops->write(c->ctx, b * c->block_size, d, c->block_size); }

/* ---- listes de plages --------------------------------------------------- */

int ap_list_add(struct apfs_ct *c, struct ap_list *l, uint64_t xid, uint64_t start, uint64_t len)
{
    if (l->n == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 64;
        struct ap_range *r = c->ops->alloc(c->ctx, cap * sizeof(*r));
        if (!r) return HFSP_E_NOMEM;
        if (l->r) { memcpy(r, l->r, l->n * sizeof(*r)); put(c, l->r); }
        l->r = r; l->cap = cap;
    }
    l->r[l->n].xid = xid; l->r[l->n].start = start; l->r[l->n++].len = len;
    return HFSP_OK;
}

/* Trie par bloc et reunit les plages voisines a partir de from. Un bloc rendu deux fois : HFSP_E_CORRUPT. */
static int list_sort(struct ap_list *l, uint32_t from)
{
    struct ap_range *r = l->r + from;
    uint32_t n = l->n - from, gap, i, j, k = 0;
    if (!n) return HFSP_OK;
    for (gap = n / 2; gap; gap = gap == 2 ? 1 : gap * 5 / 11)
        for (i = gap; i < n; i++) {
            struct ap_range x = r[i];
            for (j = i; j >= gap && r[j - gap].start > x.start; j -= gap) r[j] = r[j - gap];
            r[j] = x;
        }
    for (i = 1; i < n; i++) {
        if (r[k].start + r[k].len > r[i].start) return HFSP_E_CORRUPT;
        if (r[k].start + r[k].len == r[i].start) r[k].len += r[i].len; else r[++k] = r[i];
    }
    l->n = from + k + 1;
    return HFSP_OK;
}

static uint64_t list_sum(const struct ap_list *l)
{
    uint64_t s = 0;
    uint32_t i;
    for (i = 0; i < l->n; i++) s += l->r[i].len;
    return s;
}

/* ---- pages --------------------------------------------------------------- */

struct ap_page *ap_page_find(const struct apfs_w *w, uint64_t block)
{
    struct ap_page *p = w->hash[block % AP_HASH];
    while (p && p->block != block) p = p->hnext;
    return p;
}

static int undo_room(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    struct ap_undo *u;
    uint32_t cap = w->capundo ? w->capundo * 2 : 64;
    if (w->nundo < w->capundo) return HFSP_OK;
    u = c->ops->alloc(c->ctx, cap * sizeof(*u));
    if (!u) return HFSP_E_NOMEM;
    if (w->undo) { memcpy(u, w->undo, w->nundo * sizeof(*u)); put(c, w->undo); }
    w->undo = u; w->capundo = cap;
    return HFSP_OK;
}

int ap_page_new(struct apfs_ct *c, uint64_t block, int raw, struct ap_page **out)
{
    struct apfs_w *w = c->w;
    struct ap_page *p;
    int e = undo_room(c);
    if (e) return e;
    p = get(c, sizeof(*p));
    if (!p) return HFSP_E_NOMEM;
    p->data = get(c, c->block_size);
    if (!p->data) { put(c, p); return HFSP_E_NOMEM; }
    ap_cache_drop(c, block);
    p->block = block; p->raw = (uint8_t)raw; p->op = w->op;
    p->next = w->pages; w->pages = p;
    p->hnext = w->hash[block % AP_HASH]; w->hash[block % AP_HASH] = p;
    w->npages++;
    w->undo[w->nundo].p = p; w->undo[w->nundo++].old = NULL;
    *out = p;
    return HFSP_OK;
}

int ap_touch(struct apfs_ct *c, struct ap_page *p)
{
    struct apfs_w *w = c->w;
    uint8_t *old;
    int e;
    if (p->op == w->op) return HFSP_OK;
    e = undo_room(c);
    if (e) return e;
    old = c->ops->alloc(c->ctx, c->block_size);
    if (!old) return HFSP_E_NOMEM;
    memcpy(old, p->data, c->block_size);
    w->undo[w->nundo].p = p; w->undo[w->nundo].old = old; w->undo[w->nundo++].dead = p->dead;
    p->op = w->op;
    return HFSP_OK;
}

/* ---- espace ------------------------------------------------------------- */

int ap_chunk_load(struct apfs_ct *c, struct ap_chunk *k)
{
    uint32_t i, n;
    int e;
    if (k->bits) return HFSP_OK;
    k->bits = get(c, c->block_size);
    if (!k->bits) return HFSP_E_NOMEM;
    if (!k->bitmap) return HFSP_OK;
    e = read_block(c, k->bitmap, k->bits);
    for (i = 0, n = k->count; !e && i < c->block_size; i++) {
        uint8_t b = k->bits[i];
        for (; b; b &= (uint8_t)(b - 1)) n--;
    }
    if (!e && n != k->free) e = HFSP_E_CORRUPT;
    if (e) { put(c, k->bits); k->bits = NULL; }
    return e;
}

static int bit(const struct ap_chunk *k, uint32_t i) { return k->bits[i >> 3] >> (i & 7) & 1; }

/* Les bitmaps concernes sont deja en memoire. */
static int mark(struct apfs_ct *c, uint64_t start, uint64_t len, int used)
{
    struct apfs_w *w = c->w;
    int bad = 0;
    while (len) {
        struct ap_chunk *k = &w->chunk[start / w->bpc];
        uint32_t i = (uint32_t)(start % w->bpc);
        if (!k->dirty) { k->dirty = 1; w->ndirty++; }
        for (; i < w->bpc && len; i++, start++, len--) {
            if (bit(k, i) == used) { bad = 1; continue; }
            k->bits[i >> 3] ^= (uint8_t)(1 << (i & 7));
            if (used) { k->free--; w->free--; } else { k->free++; w->free++; }
        }
    }
    return bad ? HFSP_E_CORRUPT : HFSP_OK;
}

/* Remet dans l'espace libre les blocs rendus avant le dernier point de controle. */
static int flush_queue(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    struct ap_list *l = &w->fq[1];
    uint32_t i, j;
    int e = HFSP_OK;
    for (i = 0; i < l->n && !e; ) {
        struct ap_range *r = &l->r[i];
        struct ap_chunk *k;
        uint64_t n;
        if (r->start >= c->blocks || r->len > c->blocks - r->start) return HFSP_E_CORRUPT;
        k = &w->chunk[r->start / w->bpc];
        if (!k->dirty && w->ndirty >= w->maxdirty / 2) break;   /* le reste attendra la suivante */
        e = ap_chunk_load(c, k);
        if (e) break;
        n = w->bpc - r->start % w->bpc;
        if (n > r->len) n = r->len;
        e = mark(c, r->start, n, 0);
        if (!e && c->ops->discard) (void)ap_list_add(c, &w->trim, 0, r->start, n);   /* sans memoire : pas de TRIM */
        r->start += n; r->len -= n;
        if (!r->len) i++;
    }
    for (j = i; i && j < l->n; j++) l->r[j - i] = l->r[j];
    l->n -= i;
    return e;
}

/* Plus longue suite de blocs libres du morceau, au plus want ; premiere trouvee si assez longue. */
static uint32_t best_run(const struct ap_chunk *k, uint32_t want, uint32_t *at)
{
    uint32_t i = 0, best = 0;
    while (i < k->count) {
        uint32_t s;
        if (k->bits[i >> 3] == 0xff && !(i & 7)) { i += 8; continue; }
        if (bit(k, i)) { i++; continue; }
        for (s = i; i < k->count && i - s < want && !bit(k, i); i++) {}
        if (i - s > best) { best = i - s; *at = s; if (best >= want) break; }
    }
    return best;
}

int ap_find_run(struct apfs_ct *c, uint64_t want, uint64_t *start)
{
    struct apfs_w *w = c->w;
    uint32_t pass, i, j;
    for (pass = 0; pass < 2; pass++) {
        uint64_t from = pass ? 0 : *start, run = 0;
        for (i = (uint32_t)(from / w->bpc); i < w->nchunks; i++) {
            struct ap_chunk *k = &w->chunk[i];
            uint64_t base = (uint64_t)i * w->bpc;
            int had = k->bits != NULL, e;
            if (!k->free) { run = 0; continue; }
            if (k->free == k->count && base >= from) { run += k->count; if (run >= want) { *start = base + k->count - run; return HFSP_OK; } continue; }
            e = ap_chunk_load(c, k);
            if (e) return e;
            for (j = 0; j < k->count && run < want; j++) run = base + j < from || bit(k, j) ? 0 : run + 1;
            if (!had && !k->dirty && k->bits) { put(c, k->bits); k->bits = NULL; }
            if (run >= want) { *start = base + j - run; return HFSP_OK; }
        }
        if (!from) break;
    }
    return HFSP_E_NOSPACE;
}

int ap_alloc(struct apfs_ct *c, struct apfs_fs *f, uint64_t want, int data, uint64_t goal, uint64_t *start, uint64_t *got)
{
    struct apfs_w *w = c->w;
    uint64_t keep = 0, best = 0, bn = 0;
    uint32_t i, n, seen = 0;
    int e;
    if (data) {
        keep = w->reserve;
        for (i = 0; i < c->nfs; i++)
            if (&c->fs[i] != f && c->fs[i].held > c->fs[i].s.used) keep += c->fs[i].held - c->fs[i].s.used;
    } else if (!w->committing) {
        /* Avec un instantane, une modification peut ne rien rendre : garder de quoi valider. */
        for (i = 0; i < c->nfs; i++) if (c->fs[i].snap) { keep = 8 + 3ull * c->nfs; break; }
    }
    if (w->free <= keep || !want) return HFSP_E_NOSPACE;
    if (want > w->free - keep) want = w->free - keep;
    if (f && f->quota) {
        if (f->s.used >= f->quota) return HFSP_E_NOSPACE;
        if (want > f->quota - f->s.used) want = f->quota - f->s.used;
    }
    if (want > w->bpc) want = w->bpc;

    if (goal && goal < c->blocks) {
        struct ap_chunk *k = &w->chunk[goal / w->bpc];
        uint32_t at = (uint32_t)(goal % w->bpc);
        if (k->free && (k->dirty || w->ndirty < w->maxdirty)) {
            e = ap_chunk_load(c, k);
            if (e) return e;
            for (n = 0; n < want && at + n < k->count && !bit(k, at + n); n++) {}
            if (n) { best = goal; bn = n; goto found; }
        }
    }
    for (i = 0; i < w->nchunks; i++) {
        /* donnees : du debut vers la fin ; metadonnees : de la fin vers le debut */
        uint32_t ci = data ? (uint32_t)((w->data_hint / w->bpc + i) % w->nchunks)
                           : (uint32_t)((w->meta_hint / w->bpc + w->nchunks - i) % w->nchunks), at = 0;
        struct ap_chunk *k = &w->chunk[ci];
        if (!k->free || (!k->dirty && w->ndirty >= w->maxdirty)) continue;
        e = ap_chunk_load(c, k);
        if (e) return e;
        if (!data) {
            for (n = k->count; n; n--) {
                if (!(n & 7) && k->bits[(n >> 3) - 1] == 0xff) { n -= 7; continue; }
                if (!bit(k, n - 1)) break;
            }
            if (!n) return HFSP_E_CORRUPT;
            best = (uint64_t)ci * w->bpc + n - 1; bn = 1;
            w->meta_hint = best;
            break;
        }
        n = best_run(k, (uint32_t)want, &at);
        if (n > bn) { bn = n; best = (uint64_t)ci * w->bpc + at; }
        if (bn >= want || ++seen == 8) { w->data_hint = best; break; }
    }
    if (!bn) return HFSP_E_NOSPACE;
found:
    e = ap_list_add(c, &w->allocs, 0, best, bn);
    if (e) return e;
    e = mark(c, best, bn, 1);
    if (f) { f->s.used += bn; f->s.alloced += bn; f->dirty = 1; }   /* toute modification commence par une copie */
    *start = best; *got = bn;
    return e;
}

int ap_all_used(struct apfs_ct *c, uint64_t start, uint64_t len)
{
    struct apfs_w *w = c->w;
    if (!start || start >= c->blocks || len > c->blocks - start) return 0;
    for (; len; start++, len--) {
        struct ap_chunk *k = &w->chunk[start / w->bpc];
        int e = ap_chunk_load(c, k);
        if (e) return e;
        if (!bit(k, (uint32_t)(start % w->bpc))) return 0;
    }
    return 1;
}

int ap_free(struct apfs_ct *c, struct apfs_fs *f, uint64_t start, uint64_t len)
{
    struct apfs_w *w = c->w;
    struct ap_range *r = w->freed.n > w->freed_mark ? &w->freed.r[w->freed.n - 1] : NULL;
    if (!start || start >= c->blocks || len > c->blocks - start) return HFSP_E_CORRUPT;
    if (start < w->ipbase + w->ipblocks && start + len > w->ipbase) return HFSP_E_CORRUPT;
    if (f) {
        if (f->s.used < len) return HFSP_E_CORRUPT;
        f->s.used -= len; f->s.freed += len;
    }
    if (r && r->start + r->len == start) { r->len += len; return HFSP_OK; }
    return ap_list_add(c, &w->freed, 0, start, len);
}

/* ---- operations --------------------------------------------------------- */

static void op_start(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    uint32_t i;
    w->op++; w->nundo = 0; w->allocs.n = 0; w->freed_mark = w->freed.n;
    w->save_oid = w->next_oid; w->save_omap = c->omap; w->save_nxomap = w->nxomap;
    for (i = 0; i < c->nfs; i++) c->fs[i].save = c->fs[i].s;
}

static void op_undo(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    uint32_t i;
    while (w->nundo) {
        struct ap_undo *u = &w->undo[--w->nundo];
        struct ap_page *p = u->p, **h;
        if (u->old) {
            memcpy(p->data, u->old, c->block_size);
            p->dead = u->dead;
            put(c, u->old);
            continue;
        }
        w->pages = p->next;             /* nee dans l'operation : la derniere de la liste */
        for (h = &w->hash[p->block % AP_HASH]; *h != p; h = &(*h)->hnext) {}
        *h = p->hnext;
        put(c, p->data); put(c, p);
        w->npages--;
    }
    for (i = 0; i < w->allocs.n; i++) mark(c, w->allocs.r[i].start, w->allocs.r[i].len, 0);
    w->allocs.n = 0;
    w->freed.n = w->freed_mark;
    w->next_oid = w->save_oid; c->omap = w->save_omap; w->nxomap = w->save_nxomap;
    for (i = 0; i < c->nfs; i++) c->fs[i].s = c->fs[i].save;
}

static void op_keep(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    while (w->nundo) put(c, w->undo[--w->nundo].old);
}

int ap_begin(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    int e;
    if (!w) return HFSP_E_READONLY;
    if (w->broken) return HFSP_E_IO;
    if (!w->open) {
        c->xid++;
        w->open = 1;
        w->meta_hint = c->blocks - 1; w->data_hint = 0;
        memset(w->ipmap + w->ipmaps * c->block_size, 0, w->ipmaps * c->block_size);
        while (w->fq[0].n) {            /* pool interne : tout ce qui attend est libre */
            struct ap_range *r = &w->fq[0].r[--w->fq[0].n];
            uint64_t b = r->start - w->ipbase, n;
            for (n = 0; n < r->len; n++, b++) w->ipmap[b >> 3] &= (uint8_t)~(1 << (b & 7));
        }
        e = flush_queue(c);
        if (e) { op_start(c); return e; }
    }
    op_start(c);
    return HFSP_OK;
}

int ap_end(struct apfs_ct *c, int e)
{
    struct apfs_w *w = c->w;
    if (!w || w->broken) return e;
    /* La file des blocs rendus a une taille maximale. */
    if (!e && w->fq[1].n + w->freed.n > w->capfree) e = w->dirty ? HFSP_E_NOSPACE : HFSP_E_UNSUPPORTED;
    if (e) { op_undo(c); return e; }
    if (w->nundo || w->allocs.n || w->freed.n > w->freed_mark) w->dirty = 1;
    op_keep(c);
    if (w->npages > MAX_PAGES || w->fq[1].n + w->freed.n > w->capfree / 2 || w->ndirty > w->maxdirty - w->maxdirty / 4)
        ap_commit(c);           /* un echec sera rendu par la prochaine validation demandee */
    return HFSP_OK;
}

/* ---- file d'attente sur le disque ---------------------------------------- */

static uint32_t fq_max(const struct apfs_ct *c) { return (c->block_size - NODE_HEAD) / 28; }      /* cle 16, valeur 8, table 4 */
static uint32_t fq_root_max(const struct apfs_ct *c) { return (c->block_size - NODE_HEAD - NODE_FOOT - 4 * fq_max(c)) / 24; }

static uint32_t fq_nodes(const struct apfs_ct *c, uint32_t n)
{
    uint32_t k = 1;
    while (n > fq_root_max(c)) { n = (n + fq_max(c) - 1) / fq_max(c); k += n; }
    return k;
}

static uint32_t fq_capacity(const struct apfs_ct *c, uint32_t nodes)
{
    uint32_t n = nodes * fq_max(c);
    if (!nodes) return 0;
    while (n > fq_root_max(c) && fq_nodes(c, n) > nodes) n = n > fq_max(c) ? n - fq_max(c) : 0;
    return n < fq_root_max(c) ? fq_root_max(c) : n;
}

/* Un noeud : feuille si child est nul, sinon les cles viennent des noeuds de dessous. */
static void fq_fill(const struct apfs_ct *c, uint8_t *d, const struct ap_range *r, uint8_t *const *below, const uint64_t *child,
                    uint32_t n, uint32_t level, int root)
{
    uint32_t end = c->block_size - (root ? NODE_FOOT : 0), toc = 4 * fq_max(c), keys = NODE_HEAD + toc, i, vo = 0;
    memset(d + 32, 0, end - 32);
    put16(d + 32, (root ? N_ROOT : 0) | (level ? 0 : N_LEAF) | N_FIXED);
    put16(d + 34, level); put32(d + 36, n); put16(d + 42, toc);
    for (i = 0; i < n; i++) {
        uint8_t *e = d + NODE_HEAD + 4 * i, *k = d + keys + 16 * i;
        put16(e, 16 * i); put16(e + 2, 0xffff);
        if (level) memcpy(k, below[i] + NODE_HEAD + toc, 16);
        else { put64(k, r[i].xid); put64(k + 8, r[i].start); if (r[i].len == 1) continue; }     /* un seul bloc : sans valeur */
        vo += 8;
        put16(e + 2, vo);
        put64(d + end - vo, level ? child[i] : r[i].len);
    }
    put16(d + 44, 16 * n);
    put16(d + 46, end - vo - keys - 16 * n);
    put16(d + 48, 0xffff); put16(d + 52, 0xffff);
}

/* Construit l'arbre de la file q : nodes[0] est la racine. */
static int fq_build(struct apfs_ct *c, int q, const struct ap_list *l, uint8_t **nodes, uint32_t cnt)
{
    struct apfs_w *w = c->w;
    uint32_t n = l->n, at = cnt, prev = 0, prevn = 0, level = 0, i, longest = 0;
    uint64_t *ids = w->fqchild[q];          /* ids[i] : oid de nodes[i], i > 0 */
    uint8_t *f;
    for (i = 1; i < cnt; i++) if (i >= w->nfqchild[q]) { ids[i] = w->next_oid++; w->nfqchild[q] = i + 1; }
    for (i = 0; i < l->n; i++) if (l->r[i].len > 1) longest = 8;
    while (n > fq_root_max(c)) {
        uint32_t k = (n + fq_max(c) - 1) / fq_max(c), done = 0;
        at -= k;
        for (i = 0; i < k; i++) {
            uint32_t m = n / k + (i < n % k);
            uint8_t *d = nodes[at + i];
            put64(d + 8, ids[at + i]);
            put32(d + 24, O_EPHEMERAL | T_BTNODE); put32(d + 28, T_FREEQ);
            fq_fill(c, d, l->r + done, nodes + prev + done, ids + prev + done, m, level, 0);
            done += m;
        }
        prev = at; prevn = k; n = k; level++;
    }
    (void)prevn;
    memcpy(nodes[0], w->fqroot[q], c->block_size);
    fq_fill(c, nodes[0], l->r, nodes + prev, ids + prev, n, level, 1);
    f = nodes[0] + c->block_size - NODE_FOOT;
    if (le32(f + 20) < longest) put32(f + 20, longest);
    put64(f + 24, l->n); put64(f + 32, cnt);
    return at == 1 || cnt == 1 ? HFSP_OK : HFSP_E_CORRUPT;
}

/* ---- point de controle -------------------------------------------------- */

struct commit {
    uint8_t *sm, *ip, *nx, *map, **node;
    struct ap_list q[2];
    uint32_t nn[2], nnode;
    uint64_t desc_next, data_next, data_len;
};

static int ip_alloc(struct apfs_ct *c, struct commit *m, uint64_t *block)
{
    struct apfs_w *w = c->w;
    uint64_t i;
    for (i = 0; i < w->ipblocks; i++)
        if (!(m->ip[i >> 3] >> (i & 7) & 1)) { m->ip[i >> 3] |= (uint8_t)(1 << (i & 7)); *block = w->ipbase + i; return HFSP_OK; }
    return HFSP_E_NOSPACE;
}

/* Bitmaps modifies et blocs qui les decrivent, dans le pool interne. */
static int commit_space(struct apfs_ct *c, struct commit *m)
{
    struct apfs_w *w = c->w;
    uint32_t i, j;
    int e;
    for (i = 0; i < w->ncibs; i++) {
        uint32_t first = i * w->per_cib, n = w->nchunks - first < w->per_cib ? w->nchunks - first : w->per_cib, hit = 0;
        uint8_t *a = m->sm + le32(m->sm + SM_ADDR) + 8 * i;
        struct ap_page *p;
        uint64_t block;
        for (j = first; j < first + n; j++) {
            struct ap_chunk *k = &w->chunk[j];
            if (!k->dirty) continue;
            hit = 1;
            e = ip_alloc(c, m, &k->moved);
            if (!e) e = ap_page_new(c, k->moved, 1, &p);
            if (!e && k->bitmap) e = ap_list_add(c, &m->q[0], c->xid, k->bitmap, 1);
            if (e) return e;
            memcpy(p->data, k->bits, c->block_size);
        }
        if (!hit) continue;
        e = ip_alloc(c, m, &block);
        if (!e) e = ap_page_new(c, block, 0, &p);
        if (!e) e = ap_list_add(c, &m->q[0], c->xid, le64(a), 1);
        if (e) return e;
        put64(p->data + 8, block); put64(p->data + 16, c->xid); put32(p->data + 24, O_PHYSICAL | T_CIB);
        put32(p->data + 32, i); put32(p->data + 36, n);
        for (j = 0; j < n; j++) {
            const struct ap_chunk *k = &w->chunk[first + j];
            uint8_t *d = p->data + 40 + 32 * j;
            put64(d, k->dirty ? c->xid : k->xid);
            put64(d + 8, (uint64_t)(first + j) * w->bpc);
            put32(d + 16, k->count); put32(d + 20, k->free);
            put64(d + 24, k->dirty ? k->moved : k->bitmap);
        }
        put64(a, block);
    }
    put64(m->sm + SM_FREE, w->free);

    for (i = 0; i < w->ipmaps; i++) {       /* bitmaps du pool lui-meme : 16 exemplaires qui tournent */
        uint8_t *next = m->sm + le32(m->sm + SM_IPNEXT), *cur = m->sm + le32(m->sm + SM_IPMAP) + 2 * i;
        uint32_t cnt = 16 * w->ipmaps, head = le16(m->sm + SM_HEAD), tail = le16(m->sm + SM_TAIL), old = le16(cur);
        struct ap_page *p;
        if (!memcmp(m->ip + i * c->block_size, w->ipmap + (w->ipmaps + i) * c->block_size, c->block_size)) continue;
        if (head >= cnt || tail >= cnt || old >= cnt || head == tail || le16(next + 2 * head) >= cnt) return HFSP_E_CORRUPT;
        put16(m->sm + SM_HEAD, le16(next + 2 * head));
        put16(next + 2 * head, 0xffff);
        put16(next + 2 * tail, old);
        put16(next + 2 * old, 0xffff);
        put16(m->sm + SM_TAIL, old);
        put16(cur, head);
        put64(m->sm + le32(m->sm + SM_IPXID) + 8 * i, c->xid);
        e = ap_page_new(c, le64(m->sm + 168) + head, 1, &p);
        if (e) return e;
        memcpy(p->data, m->ip + i * c->block_size, c->block_size);
    }
    return HFSP_OK;
}

/* Copie un bloc de metadonnees physique dans un bloc neuf. */
static int move_block(struct apfs_ct *c, struct apfs_fs *f, uint64_t old, uint32_t type, struct ap_page **p, uint64_t *block)
{
    const uint8_t *b;
    uint64_t got;
    int e = ap_alloc(c, f, 1, 0, 0, block, &got);
    if (!e) e = ap_page_new(c, *block, 0, p);
    if (!e) e = ap_block(c, old, type, &b);
    if (e) return e;
    memcpy((*p)->data, b, c->block_size);
    put64((*p)->data + 16, c->xid);
    return ap_free(c, f, old, 1);
}

static int commit_volume(struct apfs_ct *c, struct apfs_fs *f)
{
    static const char name[] = "apfshfsd";
    struct apfs_w *w = c->w;
    struct ap_page *p;
    uint64_t block, sblock;
    uint8_t *b;
    int e = move_block(c, f, f->s.omap_obj, T_OMAP, &p, &block);
    if (e) return e;
    put64(p->data + 8, block);
    put64(p->data + 48, f->s.omap);
    f->s.omap_obj = block;
    /* L'en-tete du volume ne compte pas dans les blocs du volume. */
    e = move_block(c, NULL, f->s.sblock, T_FS, &p, &sblock);
    if (!e) e = ap_omap_set(c, NULL, f->oid, sblock);
    if (e) return e;
    f->s.sblock = sblock;
    b = p->data;
    if (w->closing) put64(b + 64, (uint64_t)w->now);
    put64(b + 88, f->s.used);
    put64(b + 128, f->s.omap_obj); put64(b + 136, f->root); put64(b + 144, f->s.ext); put64(b + 152, f->snaps);
    put64(b + 176, f->s.next_id);
    put64(b + 184, f->s.files); put64(b + 192, f->s.dirs); put64(b + 200, f->s.links); put64(b + 208, f->s.others);
    put64(b + 224, f->s.alloced); put64(b + 232, f->s.freed);
    put64(b + 256, (uint64_t)w->now);
    if (f->key) put64(b + 264, (le64(b + 264) & ~1ull) | 8);       /* deja ainsi, sauf quand le formatage vient de chiffrer le volume */
    /* 4 : chiffre apres coup, comme le note macOS. */
    if (f->mixed) put64(b + 56, le64(b + 56) | FS_MIXED | 4); else put64(b + 56, le64(b + 56) & ~FS_MIXED);
    if (memcmp(b + 320, name, sizeof(name))) {
        memmove(b + 320 + 48, b + 320, 7 * 48);
        memset(b + 320, 0, 48);
        memcpy(b + 320, name, sizeof(name));
    }
    put64(b + 352, (uint64_t)w->now); put64(b + 360, c->xid);
    if (f->relabel) {
        uint32_t n;
        uint8_t t[256];
        memset(t, 0, sizeof(t));
        if (!ap_to_utf8(f->label, f->label_len, t, 256, &n)) memcpy(b + 704, t, 256);
    }
    return HFSP_OK;
}

static int write_pages(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    uint32_t n = 0, i, j, gap, max = 64;
    struct ap_page **a = c->ops->alloc(c->ctx, (w->npages + 1) * sizeof(*a)), *p;
    uint8_t *buf;
    int e = HFSP_OK;
    if (!a) return HFSP_E_NOMEM;
    buf = c->ops->alloc(c->ctx, (size_t)max * c->block_size);
    if (!buf) { put(c, a); return HFSP_E_NOMEM; }
    for (p = w->pages; p; p = p->next) if (!p->dead) {
        if (!p->raw) put64(p->data, ap_checksum(p->data, c->block_size));
        a[n++] = p;
    }
    for (gap = n / 2; gap; gap = gap == 2 ? 1 : gap * 5 / 11)
        for (i = gap; i < n; i++) {
            p = a[i];
            for (j = i; j >= gap && a[j - gap]->block > p->block; j -= gap) a[j] = a[j - gap];
            a[j] = p;
        }
    for (i = 0; i < n && !e; i += j) {
        for (j = 0; j < max && i + j < n && a[i + j]->block == a[i]->block + j; j++) {
            uint8_t *d = buf + (size_t)j * c->block_size;
            p = a[i + j];
            memcpy(d, p->data, c->block_size);
            if (p->key) xts_encrypt(p->key, p->block * (c->block_size / XTS_SECTOR), d, c->block_size);
        }
        e = c->ops->write(c->ctx, a[i]->block * c->block_size, buf, j * c->block_size);
    }
    put(c, buf); put(c, a);
    return e;
}

static int write_eph(struct apfs_ct *c, struct commit *m, uint8_t *d, uint32_t size, uint32_t type, uint32_t sub, uint32_t pad,
                     uint64_t fs, uint64_t oid, uint32_t idx, uint32_t total)
{
    uint8_t *nx = m->nx;
    uint32_t per = (c->block_size - 40) / 40, i, dn = le32(nx + 104), nd = le32(nx + 108);
    uint64_t at = le64(nx + 120) + m->data_next;
    uint8_t *x = m->map + 40 + 40 * (idx % per);
    int e;
    if (!(idx % per)) memset(m->map, 0, c->block_size);
    put32(x, type); put32(x + 4, sub); put32(x + 8, size); put32(x + 12, pad);
    put64(x + 16, fs); put64(x + 24, oid); put64(x + 32, at);
    put64(d + 16, c->xid);
    put64(d, ap_checksum(d, size));
    for (i = 0; i < size / c->block_size; i++) {
        e = write_block(c, le64(nx + 120) + m->data_next, d + (size_t)i * c->block_size);
        if (e) return e;
        m->data_next = (m->data_next + 1) % nd;
        m->data_len++;
    }
    if ((idx + 1) % per && idx + 1 < total) return HFSP_OK;
    at = le64(nx + 112) + m->desc_next;
    put64(m->map + 8, at); put64(m->map + 16, c->xid);
    put32(m->map + 24, O_PHYSICAL | T_CPMAP);
    put32(m->map + 32, idx + 1 == total);
    put32(m->map + 36, idx % per + 1);
    put64(m->map, ap_checksum(m->map, c->block_size));
    m->desc_next = (m->desc_next + 1) % dn;
    return write_block(c, at, m->map);
}

/* Cartes et objets ephemeres, puis en-tete. *done : l'en-tete a pu atteindre le disque. */
static int write_checkpoint(struct apfs_ct *c, struct commit *m, int *done)
{
    struct apfs_w *w = c->w;
    uint8_t *nx = m->nx;
    uint32_t i, total = w->neph + m->nnode, per = (c->block_size - 40) / 40, maps = (total + per - 1) / per, blocks = m->nnode;
    uint32_t dn = le32(nx + 104), nd = le32(nx + 108), idx = le32(nx + 128), didx = le32(nx + 132);
    uint64_t at;
    int e = HFSP_OK;
    for (i = 0; i < w->neph; i++) blocks += w->eph[i].size / c->block_size;
    /* Le point precedent doit rester entier. */
    if (maps + 1 + le32(nx + 140) > dn || blocks + le32(nx + 148) > nd || idx >= dn || didx >= nd) return HFSP_E_UNSUPPORTED;
    m->desc_next = idx; m->data_next = didx; m->data_len = 0;
    for (i = 0; i < w->neph && !e; i++) {
        struct ap_eph *p = &w->eph[i];
        e = write_eph(c, m, p->data == w->sm ? m->sm : p->data, p->size, p->type, p->subtype, p->pad, p->fs, p->oid, i, total);
    }
    for (i = 0; i < m->nnode && !e; i++) {
        uint8_t *d = m->node[i];
        e = write_eph(c, m, d, c->block_size, le32(d + 24), le32(d + 28), 0, 0, le64(d + 8), w->neph + i, total);
    }
    if (!e) e = c->ops->flush(c->ctx);
    if (e) return e;
    put64(nx + 16, c->xid);
    put64(nx + NX_NEXT_OID, w->next_oid); put64(nx + 96, c->xid + 1);
    put64(nx + 160, w->nxomap);
    put32(nx + 136, idx); put32(nx + 140, maps + 1);
    put32(nx + 144, didx); put32(nx + 148, (uint32_t)m->data_len);
    put32(nx + 128, (uint32_t)((m->desc_next + 1) % dn)); put32(nx + 132, (uint32_t)m->data_next);
    put64(nx, ap_checksum(nx, c->block_size));
    at = le64(nx + 112) + m->desc_next;
    *done = 1;
    e = write_block(c, at, nx);
    if (!e) e = c->ops->flush(c->ctx);
    if (!e) c->sb_block = at;
    return e;
}

static int commit_all(struct apfs_ct *c, struct commit *m, int *done)
{
    struct apfs_w *w = c->w;
    struct ap_page *p;
    uint32_t i, q;
    int e;
    m->sm = get(c, w->smlen); m->nx = get(c, c->block_size); m->map = get(c, c->block_size);
    m->ip = get(c, (size_t)w->ipmaps * c->block_size);
    if (!m->sm || !m->nx || !m->map || !m->ip) return HFSP_E_NOMEM;
    memcpy(m->sm, w->sm, w->smlen);
    memcpy(m->nx, c->sb, c->block_size);
    memcpy(m->ip, w->ipmap, (size_t)w->ipmaps * c->block_size);
    for (i = 0; i < c->nfs; i++) if (c->fs[i].dirty && (e = commit_volume(c, &c->fs[i])) != 0) return e;
    e = move_block(c, NULL, w->nxomap, T_OMAP, &p, &w->nxomap);
    if (e) return e;
    put64(p->data + 8, w->nxomap);
    put64(p->data + 48, c->omap);

    for (i = 0; i < w->fq[1].n + w->freed.n; i++) {
        const struct ap_range *r = i < w->fq[1].n ? &w->fq[1].r[i] : &w->freed.r[i - w->fq[1].n];
        e = ap_list_add(c, &m->q[1], i < w->fq[1].n ? r->xid : c->xid, r->start, r->len);
        if (e) return e;
    }
    e = list_sort(&m->q[1], w->fq[1].n);
    if (!e) e = commit_space(c, m);
    if (!e) e = list_sort(&m->q[0], 0);
    if (e) return e;
    for (q = 0; q < 2; q++) {
        m->nn[q] = fq_nodes(c, m->q[q].n);
        if (m->nn[q] > w->fqlimit[q]) return HFSP_E_UNSUPPORTED;
        m->nnode += m->nn[q];
    }
    m->node = get(c, m->nnode * sizeof(*m->node));
    if (!m->node) return HFSP_E_NOMEM;
    for (i = 0; i < m->nnode; i++) if (!(m->node[i] = get(c, c->block_size))) return HFSP_E_NOMEM;
    for (q = 0; q < 2; q++) {
        uint8_t *f = m->sm + SM_FQ(q);
        e = fq_build(c, (int)q, &m->q[q], m->node + (q ? m->nn[0] : 0), m->nn[q]);
        if (e) return e;
        put64(f, list_sum(&m->q[q]));
        put64(f + 16, m->q[q].n ? m->q[q].r[0].xid : 0);
    }
    e = write_pages(c);
    return e ? e : write_checkpoint(c, m, done);
}

/* Les pages ecrites servent de cache de lecture. */
static void retire_pages(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    while (w->pages) {
        struct ap_page *p = w->pages;
        w->pages = p->next;
        if (!p->raw && !p->dead) {
            struct apfs_slot *s = &c->cache[0];
            uint32_t i;
            for (i = 1; i < APFS_CACHE_NODES; i++)
                if (s->block && (!c->cache[i].block || c->cache[i].stamp < s->stamp)) s = &c->cache[i];
            put(c, s->data);
            s->data = p->data; s->block = p->block; s->stamp = ++c->stamp;
        } else put(c, p->data);
        put(c, p);
    }
    memset(w->hash, 0, sizeof(w->hash));
    w->npages = 0;
}

static void trim_add(struct apfs_ct *c, struct hfsp_span *s, uint32_t *n, uint64_t start, uint64_t len)
{
    if (len) { s[*n].off = start * c->block_size; s[(*n)++].len = len * c->block_size; }
    if (*n == HFSP_SPANS || (!len && *n)) { c->ops->discard(c->ctx, s, *n); *n = 0; }
}

/* Le point de controle est ecrit : TRIM de ce qu'il laisse libre parmi les blocs qu'il a rendus. */
static void trim_freed(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    struct hfsp_span s[HFSP_SPANS];
    uint32_t i, n = 0;
    if (!w->trim.n) return;
    for (i = 0; i < w->trim.n; i++) {
        uint64_t b = w->trim.r[i].start, end = b + w->trim.r[i].len, from = b;
        for (; b < end; b++) {
            const struct ap_chunk *k = &w->chunk[b / w->bpc];
            if (k->bits && !bit(k, (uint32_t)(b % w->bpc))) continue;
            if (b > from) trim_add(c, s, &n, from, b - from);
            from = b + 1;
        }
        if (end > from) trim_add(c, s, &n, from, end - from);
    }
    trim_add(c, s, &n, 0, 0);
    w->trim.n = 0;
}

int ap_zero(struct apfs_ct *c, uint64_t start, uint64_t len)
{
    uint32_t n = 64;
    int e = HFSP_OK;
    uint8_t *b = c->ops->alloc(c->ctx, (size_t)n * c->block_size);
    if (!b) return HFSP_E_NOMEM;
    memset(b, 0, (size_t)n * c->block_size);
    for (; len && !e; start += n, len -= n) {
        if (n > len) n = (uint32_t)len;
        e = c->ops->write(c->ctx, start * c->block_size, b, n * c->block_size);
    }
    c->ops->free(c->ctx, b);
    return e;
}

int ap_wipe_free(struct apfs_ct *c, uint64_t *at)
{
    struct apfs_w *w = c->w;
    uint32_t j, from, end;
    struct ap_chunk *k;
    uint64_t base;
    int had, e = ap_commit(c);
    if (e) return e;
    if (*at >= c->blocks) { *at = ~0ull; return HFSP_OK; }
    k = &w->chunk[*at / w->bpc]; base = *at - *at % w->bpc; from = j = (uint32_t)(*at - base);
    if (!k->free) { *at = base + w->bpc; return HFSP_OK; }
    end = k->count - j > 2048 ? j + 2048 : k->count;
    had = k->bits != NULL;
    e = ap_chunk_load(c, k);
    if (e) return e;
    for (; j <= end && !e; j++) {
        if (j < end && !bit(k, j)) continue;
        if (j > from) e = ap_zero(c, base + from, j - from);
        from = j + 1;
    }
    if (!had && k->bits) { put(c, k->bits); k->bits = NULL; }
    if (!e) *at = end < k->count ? base + end : base + w->bpc;
    return e;
}

int apfs_trim(struct apfs_ct *c, uint64_t *bytes)
{
    struct apfs_w *w = c->w;
    struct hfsp_span s[HFSP_SPANS];
    uint32_t i, j, n = 0;
    int e;
    *bytes = 0;
    if (!w) return HFSP_E_READONLY;
    if (!c->ops->discard) return HFSP_E_UNSUPPORTED;
    e = ap_commit(c);
    for (i = 0; !e && i < w->nchunks; i++) {
        struct ap_chunk *k = &w->chunk[i];
        uint64_t base = (uint64_t)i * w->bpc;
        uint32_t from = 0;
        int had = k->bits != NULL;
        if (!k->free) continue;
        e = ap_chunk_load(c, k);
        for (j = 0; !e && j <= k->count; j++) {
            if (j < k->count && !bit(k, j)) continue;
            if (j > from) { trim_add(c, s, &n, base + from, j - from); *bytes += (uint64_t)(j - from) * c->block_size; }
            from = j + 1;
        }
        if (!had && k->bits) { put(c, k->bits); k->bits = NULL; }
    }
    trim_add(c, s, &n, 0, 0);
    return e;
}

int ap_commit(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    struct commit m;
    uint32_t i, q, kept = 0;
    int e, done = 0;
    if (!w) return HFSP_E_READONLY;
    if (w->broken) return HFSP_E_IO;
    if (!w->dirty) return HFSP_OK;
    memset(&m, 0, sizeof(m));
    op_start(c);
    w->committing = 1;
    e = commit_all(c, &m, &done);
    w->committing = 0;
    if (e) {
        op_undo(c);
        if (done) w->broken = 1;        /* on ne sait plus quel point est sur le disque */
    } else {
        op_keep(c);
        w->allocs.n = 0; w->freed.n = 0;
        trim_freed(c);
        memcpy(w->sm, m.sm, w->smlen);
        memcpy(c->sb, m.nx, c->block_size);
        memcpy(w->ipmap, m.ip, (size_t)w->ipmaps * c->block_size);
        memcpy(w->ipmap + (size_t)w->ipmaps * c->block_size, m.ip, (size_t)w->ipmaps * c->block_size);
        for (q = 0; q < 2; q++) { struct ap_list t = w->fq[q]; w->fq[q] = m.q[q]; m.q[q] = t; }
        for (i = 0; i < w->nchunks; i++) {
            struct ap_chunk *k = &w->chunk[i];
            if (k->dirty) { k->dirty = 0; k->bitmap = k->moved; k->xid = c->xid; }
            if (k->bits && ++kept > 16) { put(c, k->bits); k->bits = NULL; }
        }
        for (i = 0; i < c->nfs; i++) if (c->fs[i].dirty) { c->fs[i].dirty = c->fs[i].relabel = 0; c->fs[i].xid = c->xid; }
        w->ndirty = 0; w->dirty = 0; w->open = 0;
        retire_pages(c);
        c->free_blocks = w->free + list_sum(&w->fq[1]);
    }
    for (i = 0; m.node && i < m.nnode; i++) put(c, m.node[i]);
    put(c, m.node); put(c, m.sm); put(c, m.nx); put(c, m.map); put(c, m.ip);
    put(c, m.q[0].r); put(c, m.q[1].r);
    return e;
}

/* ---- ouverture ---------------------------------------------------------- */

static struct ap_eph *eph_find(struct apfs_w *w, uint64_t oid)
{
    uint32_t i;
    for (i = 0; i < w->neph; i++) if (w->eph[i].oid == oid) return &w->eph[i];
    return NULL;
}

/* Verification : l'exemplaire precedent d'un objet ephemere illisible, encore dans la zone tournante. */
static int eph_older(struct apfs_ct *c, struct ap_eph *p, uint64_t data, uint32_t nd)
{
    uint32_t i, j, n = p->size / c->block_size;
    uint64_t best = 0;
    uint8_t *b = c->ops->alloc(c->ctx, p->size);
    int e = b ? HFSP_OK : HFSP_E_NOMEM;
    for (i = 0; i < nd && !e; i++) {
        e = read_block(c, data + i, b);
        if (e || le64(b + 8) != p->oid || le32(b + 24) != p->type || le64(b + 16) >= c->xid || le64(b + 16) <= best) continue;
        for (j = 1; j < n && !e; j++) e = read_block(c, data + (i + j) % nd, b + (size_t)j * c->block_size);
        if (e || ap_checksum(b, p->size) != le64(b)) continue;
        best = le64(b + 16);
        memcpy(p->data, b, p->size);
    }
    put(c, b);
    return e ? e : best ? HFSP_OK : HFSP_E_CORRUPT;
}

static int eph_load(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    const uint8_t *sb = c->sb, *b;
    uint32_t dn = le32(sb + 104), nd = le32(sb + 108), idx = le32(sb + 136), maps = le32(sb + 140), i, j, k, per = (c->block_size - 40) / 40;
    uint64_t base = le64(sb + 112), data = le64(sb + 120);
    int e;
    if (nd >> 31) return HFSP_E_READONLY;       /* zone en plusieurs morceaux */
    if (!maps || maps > dn || idx >= dn || !nd || data >= c->blocks || nd > c->blocks - data) return HFSP_E_CORRUPT;
    maps--;
    w->eph = get(c, (size_t)maps * per * sizeof(*w->eph) + 1);
    if (!w->eph) return HFSP_E_NOMEM;
    for (i = 0; i < maps; i++) {
        e = ap_block(c, base + (idx + i) % dn, T_CPMAP, &b);
        if (e) return e;
        if (le64(b + 16) != c->xid || le32(b + 36) > per) return HFSP_E_CORRUPT;
        for (j = 0; j < le32(b + 36); j++) {
            const uint8_t *m = b + 40 + 40 * j;
            struct ap_eph *p = &w->eph[w->neph];
            uint64_t at = le64(m + 32);
            p->type = le32(m); p->subtype = le32(m + 4); p->size = le32(m + 8); p->pad = le32(m + 12);
            p->fs = le64(m + 16); p->oid = le64(m + 24);
            if (!p->size || p->size % c->block_size || p->size / c->block_size > nd || at < data || at - data >= nd) return HFSP_E_CORRUPT;
            p->data = c->ops->alloc(c->ctx, p->size);
            if (!p->data) return HFSP_E_NOMEM;
            w->neph++;
            for (k = 0; k < p->size / c->block_size; k++) {
                e = read_block(c, data + (at - data + k) % nd, p->data + (size_t)k * c->block_size);
                if (e) return e;
            }
            if (ap_checksum(p->data, p->size) != le64(p->data) || le64(p->data + 8) != p->oid || le64(p->data + 16) != c->xid) {
                if (!c->rescue) return HFSP_E_CORRUPT;
                w->odd = 1;
                if (p->subtype == T_FREEQ) { put(c, p->data); w->neph--; continue; }     /* file d'attente : sera refaite */
                e = eph_older(c, p, data, nd);
                if (e) return e;
                if ((p->type & 0xffff) == T_SPACEMAN) w->stale = 1;
            }
        }
    }
    return HFSP_OK;
}

/* Lit une file d'attente, et retire ses noeuds de la liste des objets ephemeres. */
static int fq_load(struct apfs_ct *c, int q, uint64_t oid, uint32_t level, int root)
{
    struct apfs_w *w = c->w;
    struct ap_eph *p = eph_find(w, oid);
    uint8_t *d;
    uint32_t i, n, toc, keys, end;
    int e = HFSP_OK;
    if (!p || p->size != c->block_size || p->subtype != T_FREEQ) return HFSP_E_CORRUPT;
    d = p->data;
    *p = w->eph[--w->neph];
    n = le32(d + 36); toc = NODE_HEAD + le16(d + 40); keys = toc + le16(d + 42);
    end = c->block_size - (root ? NODE_FOOT : 0);
    if (!(le16(d + 32) & N_ROOT) != !root || !(le16(d + 32) & N_FIXED) || (level != ~0u && le16(d + 34) != level) ||
        le16(d + 34) >= APFS_DEPTH_MAX || keys > end || n > (keys - toc) / 4) { put(c, d); return HFSP_E_CORRUPT; }
    level = le16(d + 34);
    for (i = 0; i < n && !e; i++) {
        uint32_t ko = keys + le16(d + toc + 4 * i), vo = le16(d + toc + 4 * i + 2);
        const uint8_t *k = d + ko;
        uint64_t v = 1;
        if (ko + 16 > end || (vo != 0xffff && (vo < 8 || vo > end - keys)) || (level && vo == 0xffff)) { e = HFSP_E_CORRUPT; break; }
        if (vo != 0xffff) v = le64(d + end - vo);
        if (level) e = fq_load(c, q, v, level - 1, 0);
        else if (!v || le64(k + 8) >= c->blocks || v > c->blocks - le64(k + 8) || le64(k) > c->xid) e = HFSP_E_CORRUPT;
        else e = ap_list_add(c, &w->fq[q], le64(k), le64(k + 8), v);
    }
    if (root) w->fqroot[q] = d; else put(c, d);
    return e;
}

static int space_load(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    struct ap_eph *p = eph_find(w, le64(c->sb + 152)), *r = eph_find(w, le64(c->sb + 168));
    uint8_t *sm;
    const uint8_t *b;
    uint64_t sum = 0;
    uint32_t i, j, q, cnt, blocks, half, n;
    int e;
    if (!p || p->size < c->block_size || (p->type & 0xffff) != T_SPACEMAN || !r) return HFSP_E_CORRUPT;
    if (le32(r->data + 64) & 2) return HFSP_E_READONLY;         /* suppression d'un volume en cours */
    sm = w->sm = p->data; w->smlen = p->size;
    w->bpc = le32(sm + 36); w->per_cib = le32(sm + 40);
    w->ncibs = le32(sm + SM_CIBS);
    if (le32(sm + 68) || le64(sm + 96)) return HFSP_E_READONLY; /* plus de 8 To environ, ou Fusion */
    if ((le32(sm + 144) & ~1u) || (!le32(sm + 144) && le32(sm + SM_ADDR) < 344)) return HFSP_E_READONLY;    /* autre version */
    if (le32(sm + 32) != c->block_size || w->bpc != c->block_size * 8 || !w->per_cib || w->per_cib > (c->block_size - 40) / 32 ||
        le64(sm + 48) != c->blocks || le64(sm + 56) != (c->blocks + w->bpc - 1) / w->bpc ||
        w->ncibs != (le64(sm + 56) + w->per_cib - 1) / w->per_cib) return HFSP_E_CORRUPT;
    w->nchunks = (uint32_t)le64(sm + 56);
    w->ipblocks = le64(sm + 152); w->ipmaps = le32(sm + 160); w->ipbase = le64(sm + 176);
    cnt = 16 * w->ipmaps;
    if (!w->ipmaps || w->ipmaps > 256 || le32(sm + 164) != cnt || w->ipblocks > (uint64_t)w->ipmaps * w->bpc ||
        w->ipblocks < (uint64_t)w->nchunks + w->ncibs || w->ipbase >= c->blocks || w->ipblocks > c->blocks - w->ipbase ||
        le64(sm + 168) >= c->blocks || cnt > c->blocks - le64(sm + 168) ||
        le32(sm + SM_ADDR) < 344 || le32(sm + SM_ADDR) > w->smlen || w->ncibs > (w->smlen - le32(sm + SM_ADDR)) / 8 ||
        le32(sm + SM_IPXID) > w->smlen - 8 * w->ipmaps || le32(sm + SM_IPMAP) > w->smlen - 2 * w->ipmaps ||
        le32(sm + SM_IPNEXT) > w->smlen - 2 * cnt) return HFSP_E_CORRUPT;

    w->chunk = get(c, w->nchunks * sizeof(*w->chunk));
    w->ipmap = get(c, 2 * (size_t)w->ipmaps * c->block_size);   /* l'etat courant, puis celui du disque */
    if (!w->chunk || !w->ipmap) return HFSP_E_NOMEM;
    for (i = 0; i < w->ncibs; i++) {
        n = w->nchunks - i * w->per_cib < w->per_cib ? w->nchunks - i * w->per_cib : w->per_cib;
        e = ap_block(c, le64(sm + le32(sm + SM_ADDR) + 8 * i), T_CIB, &b);
        if (c->rescue && (e == HFSP_E_CORRUPT || w->stale || (!e && (le32(b + 32) != i || le32(b + 36) != n)))) {
            for (j = 0; j < n; j++) {       /* a recalculer */
                struct ap_chunk *k = &w->chunk[i * w->per_cib + j];
                uint64_t start = (uint64_t)(i * w->per_cib + j) * w->bpc;
                k->lost = 1;
                k->count = k->free = (uint32_t)(c->blocks - start < w->bpc ? c->blocks - start : w->bpc);
                sum += k->free;
            }
            w->odd = 1;
            continue;
        }
        if (e) return e;
        if (le32(b + 32) != i || le32(b + 36) != n) return HFSP_E_CORRUPT;
        for (j = 0; j < n; j++) {
            struct ap_chunk *k = &w->chunk[i * w->per_cib + j];
            const uint8_t *d = b + 40 + 32 * j;
            uint64_t start = (uint64_t)(i * w->per_cib + j) * w->bpc;
            k->xid = le64(d); k->count = le32(d + 16) & 0xfffff; k->free = le32(d + 20) & 0xfffff; k->bitmap = le64(d + 24);
            if (le64(d + 8) != start || k->count != (c->blocks - start < w->bpc ? c->blocks - start : w->bpc) || k->free > k->count ||
                (k->bitmap && (k->bitmap < w->ipbase || k->bitmap >= w->ipbase + w->ipblocks))) return HFSP_E_CORRUPT;
            sum += k->free;
        }
    }
    if (sum != le64(sm + SM_FREE)) { if (!c->rescue) return HFSP_E_CORRUPT; w->odd = 1; }
    w->free = sum;
    for (i = 0; i < w->ipmaps; i++) {
        uint32_t at = le16(sm + le32(sm + SM_IPMAP) + 2 * i);
        if (at >= cnt) return HFSP_E_CORRUPT;
        e = read_block(c, le64(sm + 168) + at, w->ipmap + (size_t)i * c->block_size);
        if (e) return e;
    }
    memcpy(w->ipmap + (size_t)w->ipmaps * c->block_size, w->ipmap, (size_t)w->ipmaps * c->block_size);

    for (q = 0; q < 2; q++) {
        const uint8_t *f = sm + SM_FQ(q);
        w->fqoid[q] = le64(f + 8);
        if (!w->fqoid[q]) return HFSP_E_READONLY;
        e = fq_load(c, (int)q, w->fqoid[q], ~0u, 1);
        if (c->rescue && (e == HFSP_E_CORRUPT || (!e && (w->stale || list_sum(&w->fq[q]) != le64(f))))) {
            /* File perdue : ses blocs seront retrouves comme inutilises. */
            uint8_t *d = w->fqroot[q] ? w->fqroot[q] : (w->fqroot[q] = get(c, c->block_size));
            if (!d) return HFSP_E_NOMEM;
            memset(d, 0, c->block_size);
            put64(d + 8, w->fqoid[q]); put32(d + 24, O_EPHEMERAL | T_BTREE); put32(d + 28, T_FREEQ);
            d += c->block_size - NODE_FOOT;
            put32(d, 0xc); put32(d + 4, c->block_size); put32(d + 8, 16); put32(d + 12, 8); put32(d + 16, 16); put32(d + 20, 8);
            w->fq[q].n = 0; w->odd = 1;
            continue;
        }
        if (e) return e;
        if (list_sum(&w->fq[q]) != le64(f)) return HFSP_E_CORRUPT;
        for (i = 0; !q && i < w->fq[0].n; i++) {
            const struct ap_range *x = &w->fq[0].r[i];
            if (x->start < w->ipbase || x->start - w->ipbase + x->len > w->ipblocks) return HFSP_E_CORRUPT;
        }
    }
    for (i = 0; c->rescue && i < w->neph; ) {      /* restes d'une file perdue */
        if (w->eph[i].subtype != T_FREEQ) { i++; continue; }
        put(c, w->eph[i].data);
        w->eph[i] = w->eph[--w->neph];
    }
    p = eph_find(w, le64(c->sb + 152));     /* fq_load a deplace des entrees */
    if (!p || p->data != sm) return HFSP_E_CORRUPT;
    /* Le point precedent et le nouveau doivent tenir ensemble dans la zone des objets ephemeres. */
    for (i = 0, blocks = 0; i < w->neph; i++) blocks += w->eph[i].size / c->block_size;
    half = le32(c->sb + 108) / 2;
    if (half < blocks + 2) return HFSP_E_READONLY;
    w->fqlimit[0] = le16(sm + SM_FQ(0) + 24); w->fqlimit[1] = le16(sm + SM_FQ(1) + 24);
    if (!w->fqlimit[0] || !w->fqlimit[1]) return HFSP_E_READONLY;
    if (w->fqlimit[0] > (half - blocks) / 2) w->fqlimit[0] = (half - blocks) / 2;
    if (w->fqlimit[1] > half - blocks - w->fqlimit[0]) w->fqlimit[1] = half - blocks - w->fqlimit[0];
    w->capfree = fq_capacity(c, w->fqlimit[1]) - 24;    /* 24 : ce que la validation rend elle-meme */
    n = fq_capacity(c, w->fqlimit[0]);
    w->maxdirty = w->ncibs < n / 2 ? n - w->ncibs : n / 2;
    if (w->maxdirty > w->nchunks) w->maxdirty = w->nchunks * 2;     /* sans effet */
    for (q = 0; q < 2; q++) if (!(w->fqchild[q] = get(c, (w->fqlimit[q] + 1u) * sizeof(uint64_t)))) return HFSP_E_NOMEM;
    w->reserve = c->blocks / 256;
    if (w->reserve < 32) w->reserve = 32;
    if (w->reserve > 4096) w->reserve = 4096;
    return HFSP_OK;
}

/* Un volume qu'on ne sait pas modifier sans risque reste en lecture seule. */
static int volume_check(struct apfs_ct *c, struct apfs_fs *f)
{
    const uint8_t *b;
    uint64_t ext, snaps;
    int e, bare;
    if (f->err) return f->err;
    e = ap_block(c, f->s.sblock, T_FS, &b);
    if (e) return e;
    f->quota = le64(b + 80); f->held = le64(b + 72);
    f->prealloc = (le64(b + 56) & 0x80) != 0;
    if (f->strange || (le64(b + 56) & ~(0x8full | FS_MIXED))) return HFSP_E_READONLY;
    if ((le32(b + 116) & 0xffff) != T_BTREE || (le32(b + 120) & 0xffffffffu) != (O_PHYSICAL | T_BTREE)) return HFSP_E_READONLY;
    ext = f->s.ext; snaps = f->nsnap; bare = (le64(b + 56) & 2) != 0;
    e = ap_block(c, f->s.omap_obj, T_OMAP, &b);
    if (c->rescue && e == HFSP_E_CORRUPT) return snaps ? HFSP_E_READONLY : HFSP_OK;
    if (e) return e;
    if ((le32(b + 32) & ~1u) || le32(b + 36) != snaps || le64(b + 72)) return HFSP_E_READONLY;
    /* Instantanes sans donnees : regles non documentees. */
    if (snaps && (bare || !le64(b + 64) || le64(b + 64) > c->xid)) return HFSP_E_READONLY;
    f->snap = snaps ? le64(b + 64) : 0;
    return c->rescue ? HFSP_OK : ap_block(c, ext, T_BTREE, &b);
}

static void w_free(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    uint32_t i;
    if (!w) return;
    /* Seulement s'il reste une operation a defaire : sinon c'est la derniere validation qui serait oubliee. */
    if (w->nundo) op_undo(c);
    while (w->pages) { struct ap_page *p = w->pages; w->pages = p->next; put(c, p->data); put(c, p); }
    for (i = 0; w->chunk && i < w->nchunks; i++) put(c, w->chunk[i].bits);
    for (i = 0; i < w->neph; i++) put(c, w->eph[i].data);
    for (i = 0; i < 2; i++) {
        put(c, w->fq[i].r); put(c, w->fqroot[i]); put(c, w->fqchild[i]);
        put(c, w->s[i].copy); put(c, w->s[i].copy2); put(c, w->s[i].rec);
    }
    put(c, w->undo); put(c, w->chunk); put(c, w->freed.r); put(c, w->allocs.r); put(c, w->trim.r); put(c, w->ipmap); put(c, w->eph);
    put(c, w->ino); put(c, w->key); put(c, w->val);
    put(c, w);
    c->w = NULL;
}
void ap_close(struct apfs_ct *c) { w_free(c); }

int apfs_rw_begin(struct apfs_ct *c, uint32_t sector, int64_t now)
{
    struct apfs_w *w;
    uint32_t i, ok = 0;
    int e;
    if (c->w) return HFSP_OK;
    if ((c->older && !c->rescue) || sector > c->block_size || c->strange) return HFSP_E_READONLY;
    w = c->w = get(c, sizeof(*w));
    if (!w) return HFSP_E_NOMEM;
    w->sector = sector; w->now = now;
    /* Ce que la session precedente a ecrit sans passer par ce cache (cartes d'espace, points de controle) l'a perime. */
    for (i = 0; i < APFS_CACHE_NODES; i++) c->cache[i].block = 0;
    w->next_oid = le64(c->sb + NX_NEXT_OID);
    w->nxomap = le64(c->sb + 160);
    e = eph_load(c);
    if (!e) e = space_load(c);
    for (i = 0; i < 2 && !e; i++) {
        w->s[i].copy = get(c, c->block_size); w->s[i].copy2 = get(c, c->block_size);
        w->s[i].rec = get(c, (c->block_size / 6 + 8) * sizeof(*w->s[i].rec));   /* deux noeuds reunis */
        if (!w->s[i].copy || !w->s[i].copy2 || !w->s[i].rec) e = HFSP_E_NOMEM;
    }
    if (!e && (!(w->ino = get(c, AP_INO_MAX)) || !(w->key = get(c, AP_INO_MAX)) || !(w->val = get(c, AP_INO_MAX)))) e = HFSP_E_NOMEM;
    for (i = 0; i < c->nfs && !e; i++) {
        c->fs[i].ro = volume_check(c, &c->fs[i]);
        if (c->fs[i].ro == HFSP_E_NOMEM || c->fs[i].ro == HFSP_E_IO) e = c->fs[i].ro;
        if (!c->fs[i].ro) ok = 1;
    }
    if (!e && !ok && !c->rescue) e = HFSP_E_READONLY;
    if (e) w_free(c);
    else c->free_blocks = w->free + list_sum(&w->fq[1]);
    return e;
}

int apfs_rw_end(struct apfs_ct *c)
{
    struct apfs_w *w = c->w;
    uint8_t *b;
    int e;
    if (!w) return HFSP_OK;
    w->closing = 1;
    e = ap_commit(c);
    w->closing = 0;
    if (e) return e;
    /* Bloc 0 : copie du dernier en-tete. En general seul son premier secteur change : ecriture d'un seul coup. */
    b = c->ops->alloc(c->ctx, c->block_size);
    if (!b) return HFSP_E_NOMEM;
    e = read_block(c, 0, b);
    if (!e && memcmp(b, c->sb, c->block_size)) {
        uint32_t n = memcmp(b + w->sector, c->sb + w->sector, c->block_size - w->sector) ? c->block_size : w->sector;
        e = c->ops->write(c->ctx, 0, c->sb, n);
        if (!e) e = c->ops->flush(c->ctx);
    }
    put(c, b);
    if (!e) w_free(c);
    return e;
}

void apfs_now(struct apfs_ct *c, int64_t now) { if (c->w) c->w->now = now; }
int  apfs_sync(struct apfs_ct *c) { return ap_commit(c); }
int  apfs_is_dirty(const struct apfs_ct *c) { return c->w && c->w->dirty; }

uint64_t apfs_free(const struct apfs_ct *c)
{
    const struct apfs_w *w = c->w;
    uint64_t n;
    if (!w) return c->free_blocks;
    n = w->free + list_sum(&w->fq[1]) + list_sum(&w->freed);
    return n > w->reserve ? n - w->reserve : 0;
}

/* Vrai si le dernier point de controle du disque est celui que ce montage connait. */
int apfs_unchanged(struct apfs_ct *c)
{
    uint32_t i, cnt = le32(c->sb + 104);
    uint64_t xid = le64(c->sb + 16);
    uint8_t *b = c->ops->alloc(c->ctx, c->block_size);
    int ok;
    if (!b) return 0;
    ok = !read_block(c, c->sb_block, b) && !memcmp(b, c->sb, c->block_size);
    for (i = 0; ok && i < cnt; i++) {
        ok = !read_block(c, le64(c->sb + 112) + i, b);
        if (ok && le32(b + 32) == 0x4253584e && le64(b + 16) > xid && ap_is_nxsb(b, c->block_size)) ok = 0;
    }
    if (ok) ok = !read_block(c, 0, b) && !memcmp(b + 72, c->sb + 72, 16) && le64(b + 16) <= xid;
    put(c, b);
    return ok;
}
