// SPDX-License-Identifier: GPL-2.0-only
/*
 * Moteur HFS : pages de metadonnees en memoire et journal.
 *
 * Une transaction arrive sur le disque toute ou aucune :
 *   1. les pages modifiees sont ecrites dans le journal, puis vidage ;
 *   2. l'en-tete du journal les declare valables, puis vidage ;
 *   3. elles sont ecrites a leur place, puis vidage ;
 *   4. l'en-tete du journal le declare vide, puis vidage.
 * Une coupure avant 2 laisse l'ancien etat ; apres 2, le montage suivant relit
 * le journal. Volume journalise : c'est le journal d'Apple, relu aussi par
 * macOS. Sinon, journal a nous, dans des blocs libres, designe par le dernier
 * secteur du volume, que le format laisse inutilise. Il n'est relu que si
 * l'en-tete du volume est celui que nous avons laisse : un volume modifie entre
 * temps par un autre systeme n'est jamais touche.
 *
 * Format du journal d'Apple : decrit par hfs_journal.h ; code ecrit pour ce projet.
 */
#include "hfsp_int.h"

#define JMAGIC   0x4a4e4c78u
#define JENDIAN  0x12345678u
#define JSUM_LEN 44u
#define BSUM_LEN 32u
#define BINFO    16u
#define JOFF     1024u          /* taille maximale raisonnable d'un journal, en Mio */
#define REPLAY_MAX (128ull << 20)

/* ---- pages ------------------------------------------------------------ */

static void ring_init(struct hi_page *h) { h->prev = h->next = h; }
static void ring_del(struct hi_page *p) { p->prev->next = p->next; p->next->prev = p->prev; }
static void ring_add(struct hi_page *h, struct hi_page *p)
{ p->next = h->next; p->prev = h; h->next->prev = p; h->next = p; }

static uint32_t page_len(const struct hfsp_vol *v, uint64_t no)
{
    uint64_t left = v->part_size - no * v->w->ps;
    return left < v->w->ps ? (uint32_t)left : v->w->ps;
}

static void page_drop(struct hfsp_vol *v, struct hi_page *p)
{
    struct hi_page **q = &v->w->hash[p->no % HI_HASH];
    while (*q != p) q = &(*q)->hnext;
    *q = p->hnext;
    ring_del(p);
    if (p->dirty) v->w->ndirty--; else v->w->nclean--;
    if (p->undo) v->ops->free(v->ctx, p->undo);
    v->ops->free(v->ctx, p->data);
    v->ops->free(v->ctx, p);
}

static int page_get(struct hfsp_vol *v, uint64_t no, int fill, struct hi_page **out)
{
    struct hfsp_w *w = v->w;
    struct hi_page *p;
    int e;
    for (p = w->hash[no % HI_HASH]; p; p = p->hnext)
        if (p->no == no) {
            if (!p->dirty) { ring_del(p); ring_add(&w->clean, p); }
            *out = p;
            return HFSP_OK;
        }
    while (w->nclean >= w->maxclean) page_drop(v, w->clean.prev);
    p = v->ops->alloc(v->ctx, sizeof(*p));
    if (!p) return HFSP_E_NOMEM;
    memset(p, 0, sizeof(*p));
    p->data = v->ops->alloc(v->ctx, w->ps);
    if (!p->data) { v->ops->free(v->ctx, p); return HFSP_E_NOMEM; }
    p->no = no;
    if (fill) {
        e = v->ops->read(v->ctx, no * w->ps, p->data, page_len(v, no));
        if (e) { v->ops->free(v->ctx, p->data); v->ops->free(v->ctx, p); return e; }
    }
    p->hnext = w->hash[no % HI_HASH];
    w->hash[no % HI_HASH] = p;
    ring_add(&w->clean, p);
    w->nclean++;
    *out = p;
    return HFSP_OK;
}

int hi_read(struct hfsp_vol *v, uint64_t off, void *buf, uint32_t len)
{
    uint8_t *b = buf;
    if (!v->w) return v->ops->read(v->ctx, off, buf, len);
    if (off > v->part_size || len > v->part_size - off) return HFSP_E_CORRUPT;
    while (len) {
        struct hi_page *p;
        uint32_t in = (uint32_t)(off % v->w->ps), n = v->w->ps - in;
        int e;
        if (n > len) n = len;
        e = page_get(v, off / v->w->ps, 1, &p);
        if (e) return e;
        memcpy(b, p->data + in, n);
        off += n; b += n; len -= n;
    }
    return HFSP_OK;
}

int hi_write(struct hfsp_vol *v, uint64_t off, const void *buf, uint32_t len)
{
    const uint8_t *b = buf;
    struct hfsp_w *w = v->w;
    if (!w || off > v->part_size || len > v->part_size - off) return HFSP_E_CORRUPT;
    while (len) {
        struct hi_page *p;
        uint32_t in = (uint32_t)(off % w->ps), n = w->ps - in;
        int e;
        if (n > len) n = len;
        e = page_get(v, off / w->ps, n != page_len(v, off / w->ps), &p);
        if (e) return e;
        if (w->in_op && !p->undo) {
            p->undo = v->ops->alloc(v->ctx, w->ps);
            if (!p->undo) return HFSP_E_NOMEM;
            memcpy(p->undo, p->data, w->ps);
            p->was_dirty = p->dirty;
            p->unext = w->undo;
            w->undo = p;
        }
        if (!p->dirty) {
            ring_del(p); w->nclean--;
            ring_add(&w->dirty, p); w->ndirty++;
            p->dirty = 1;
        }
        memcpy(p->data + in, b, n);
        off += n; b += n; len -= n;
    }
    return HFSP_OK;
}

void hi_drop_nodes(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node)
{
    uint32_t i;
    for (i = 0; i < HFSP_CACHE_NODES; i++)
        if (!bt || (v->cache[i].bt == bt && v->cache[i].node == node)) v->cache[i].bt = NULL;
}

int hi_w_open(struct hfsp_vol *v, uint32_t sector)
{
    struct hfsp_w *w = v->ops->alloc(v->ctx, sizeof(*w));
    if (!w) return HFSP_E_NOMEM;
    memset(w, 0, sizeof(*w));
    ring_init(&w->clean); ring_init(&w->dirty);
    w->sector = sector;
    /* La page divise le bloc et l'alignement des blocs : elle ne contient
     * jamais a la fois des metadonnees et des donnees de fichier. */
    for (w->ps = 4096; w->ps > 512 && (v->block_size % w->ps || v->base % w->ps); w->ps /= 2) {}
    w->maxclean = (4u << 20) / w->ps;
    v->w = w;
    return HFSP_OK;
}

void hi_w_close(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    if (!w) return;
    while (w->clean.next != &w->clean) page_drop(v, w->clean.next);
    while (w->dirty.next != &w->dirty) page_drop(v, w->dirty.next);
    hfsp_map_free(v, &w->attr.map);
    hfsp_map_free(v, &w->bitmap);
    if (w->pend) v->ops->free(v->ctx, w->pend);
    if (w->io) v->ops->free(v->ctx, w->io);
    if (w->nb) v->ops->free(v->ctx, w->nb);
    if (w->bm) v->ops->free(v->ctx, w->bm);
    v->ops->free(v->ctx, w);
    v->w = NULL;
}

/* ---- operation annulable ---------------------------------------------- */

void hi_op_begin(struct hfsp_vol *v)
{
    v->w->saved = v->w->st;
    v->w->in_op = 1;
    v->w->changed = 0;
    v->gen++;
}

static int reopen(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    int e;
    hi_drop_nodes(v, NULL, 0);
    hfsp_map_free(v, &v->ext.map);
    hfsp_map_free(v, &v->cat.map);
    hfsp_map_free(v, &w->attr.map);
    e = hi_bt_open(v, &v->ext, &w->st.ext, CNID_EXT);
    if (!e) {
        uint8_t bin = v->cat.binary_compare;
        e = hi_bt_open(v, &v->cat, &w->st.cat, CNID_CAT);
        v->cat.binary_compare = bin;
    }
    if (!e && w->st.attr.blocks) e = hi_bt_open(v, &w->attr, &w->st.attr, CNID_ATTR);
    return e;
}

/* Pages qu'une validation ecrirait, blocs a rendre et en-tetes compris. */
uint64_t hi_tx_pages(const struct hfsp_vol *v)
{
    const struct hfsp_w *w = v->w;
    uint64_t bits = 2ull * w->st.npend, all = v->total_blocks / 8 / w->ps + 2;
    return w->ndirty + (bits < all ? bits : all) + 4;
}

int hi_op_end(struct hfsp_vol *v, int e)
{
    struct hfsp_w *w = v->w;
    struct hi_page *p, *n;
    int touched = w->undo != NULL;
    if (!e && w->in_op == 1 && w->log != LOG_NONE &&
        hi_tx_pages(v) * w->ps > w->log_cap) e = HI_E_LOG;
    w->in_op = 0;
    for (p = w->undo; p; p = n) {
        n = p->unext;
        if (e) {
            memcpy(p->data, p->undo, w->ps);
            if (!p->was_dirty) {
                ring_del(p); w->ndirty--;
                ring_add(&w->clean, p); w->nclean++;
                p->dirty = 0;
            }
        }
        v->ops->free(v->ctx, p->undo);
        p->undo = NULL; p->unext = NULL;
    }
    w->undo = NULL;
    if (e) {
        w->st = w->saved;
        if ((touched || w->changed) && reopen(v)) w->dead = 1;
    }
    return e;
}

/* ---- sommes de controle ----------------------------------------------- */

static uint32_t jsum(const uint8_t *p, uint32_t len)
{
    uint32_t c = 0;
    while (len--) c = (c << 8) ^ (c + *p++);
    return ~c;
}

static uint32_t crc32c(uint32_t c, const uint8_t *p, uint32_t len)
{
    static const uint32_t t[16] = {
        0x00000000,0x105ec76f,0x20bd8ede,0x30e349b1,0x417b1dbc,0x5125dad3,0x61c69362,0x7198540d,
        0x82f63b78,0x92a8fc17,0xa24bb5a6,0xb21572c9,0xc38d26c4,0xd3d3e1ab,0xe330a81a,0xf36e6f75 };
    while (len--) {
        c ^= *p++;
        c = (c >> 4) ^ t[c & 15];
        c = (c >> 4) ^ t[c & 15];
    }
    return c;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
static void w64(uint8_t *p, uint64_t v) { w32(p, (uint32_t)v); w32(p + 4, (uint32_t)(v >> 32)); }

/* ---- relecture -------------------------------------------------------- */

struct area {
    uint64_t off, size;         /* dans la partition */
    uint64_t first;             /* debut utile, apres l'en-tete du journal */
    uint32_t unit, blhdr;
    uint8_t big;                /* ecrit par un Mac PowerPC */
};

static uint32_t a16(const struct area *a, const uint8_t *p) { return a->big ? be16(p) : p[0] | (uint32_t)p[1] << 8; }
static uint32_t a32(const struct area *a, const uint8_t *p) { return a->big ? be32(p) : le32(p); }
static uint64_t a64(const struct area *a, const uint8_t *p) { return a->big ? be64(p) : le64(p); }

/* Lit dans le journal, qui reprend a son debut quand il arrive a sa fin. */
static int area_read(struct hfsp_vol *v, const struct area *a, uint64_t *pos, uint8_t *b, uint32_t len)
{
    while (len) {
        uint64_t left = a->size - *pos;
        uint32_t n = left < len ? (uint32_t)left : len;
        int e = v->ops->read(v->ctx, a->off + *pos, b, n);
        if (e) return e;
        *pos += n; b += n; len -= n;
        if (*pos >= a->size) *pos = a->first;
    }
    return HFSP_OK;
}

struct replay { uint64_t end; uint64_t bytes; uint32_t last_seq; };

/* apply = 0 : controle, et cherche la fin des transactions valables. */
static int walk(struct hfsp_vol *v, const struct area *a, uint64_t start, struct replay *r, int extra, int apply,
                uint8_t *h, uint8_t *b)
{
    uint64_t pos = start, end = r->end, tx = start, done = 0;
    uint32_t seq = 0, nb, i, used;
    int past = 0, e;
    if (start == end && !extra) return HFSP_OK;
    r->bytes = 0;
    for (;;) {
        uint64_t p = pos;
        uint32_t sum, s;
        uint8_t k[BSUM_LEN];
        if (pos == end) { past = 1; if (!extra) break; }
        if (done > a->size) return HFSP_E_CORRUPT;      /* boucle */
        e = area_read(v, a, &p, h, a->blhdr);
        if (e) return e;
        memcpy(k, h, BSUM_LEN);
        sum = a32(a, k + 8);
        memset(k + 8, 0, 4);
        s = a32(a, h + 16 + 8);
        nb = a16(a, h + 2);
        used = a32(a, h + 4);
        e = sum != jsum(k, BSUM_LEN) || (seq && s && s != seq && s != seq + 1) || (past && !s) ||
            !nb || nb > a16(a, h) || 16 + (uint64_t)nb * BINFO > a->blhdr || used < a->blhdr || used > a->size;
        if (e) {
            if (past) { r->end = pos; break; }
            if (pos == start) return HFSP_E_CORRUPT;
            r->end = (a32(a, h + 12) & 2) ? pos : tx;
            break;
        }
        if (a32(a, h + 12) & 2) tx = pos;
        for (i = 1; i < nb; i++) {
            const uint8_t *bi = h + 16 + i * BINFO;
            uint64_t num = a64(a, bi), at;
            uint32_t len = a32(a, bi + 8), ck = a32(a, bi + 12), off = 0, c = 0;
            if (!len || len % 512 || len > a->size) goto bad;
            at = num == ~0ull ? 0 : num * a->unit;
            if (num != ~0ull && (num > v->part_size / a->unit || at > v->part_size || len > v->part_size - at)) goto bad;
            while (off < len) {
                uint32_t n = len - off < 65536 ? len - off : 65536, j;
                e = area_read(v, a, &p, b, n);
                if (e) return e;
                if (!apply) for (j = 0; j < n; j++) c = (c << 8) ^ (c + b[j]);
                else if (num != ~0ull) { e = hi_write(v, at + off, b, n); if (e) return e; }
                off += n;
            }
            if (!apply && num != ~0ull && (a32(a, h + 12) & 1) && ck && ~c != ck) goto bad;
            r->bytes += len;
        }
        seq = s; r->last_seq = s;
        done += used;
        pos += used;
        if (pos >= a->size && pos != end) pos = pos - a->size + a->first;
        continue;
bad:
        /* La transaction entiere est ecartee, avec tout ce qui la suit. */
        if (tx == start) return HFSP_E_CORRUPT;
        r->end = tx;
        break;
    }
    return HFSP_OK;
}

static int replay_area(struct hfsp_vol *v, const struct area *a, uint64_t start, uint64_t end, int extra)
{
    struct replay r = { end, 0, 0 };
    uint8_t *h = v->ops->alloc(v->ctx, a->blhdr), *b = v->ops->alloc(v->ctx, 65536);
    int e = h && b ? HFSP_OK : HFSP_E_NOMEM;
    if (!e) e = walk(v, a, start, &r, extra, 0, h, b);
    if (!e && r.bytes > REPLAY_MAX) e = HFSP_E_UNSUPPORTED;
    if (!e) e = walk(v, a, start, &r, 0, 1, h, b);
    if (!e) v->w->log_seq = r.last_seq;
    if (h) v->ops->free(v->ctx, h);
    if (b) v->ops->free(v->ctx, b);
    return e;
}

/* Emplacement et en-tete du journal d'Apple. *init : jamais utilise encore. */
static int apple_area(struct hfsp_vol *v, const uint8_t *vh, struct area *a, uint64_t *start, uint64_t *end,
                      uint32_t *seq, int *init)
{
    uint8_t j[52];
    uint32_t bs = be32(vh + 40), sum;
    uint64_t jib = v->base + (uint64_t)be32(vh + 12) * bs;
    uint32_t flags;
    int e;
    *init = 0;
    if (!be32(vh + 12) || jib > v->part_size - 512) return HFSP_E_CORRUPT;
    e = v->ops->read(v->ctx, jib, j, sizeof(j));
    if (e) return e;
    flags = be32(j);
    if ((flags & ~4u) == 2) return HFSP_E_UNSUPPORTED;  /* journal sur un autre disque */
    if (!(flags & 1)) return HFSP_E_CORRUPT;
    *init = (flags & 4) != 0;
    a->off = v->base + be64(j + 36);
    a->size = be64(j + 44);
    if (be64(j + 36) > v->part_size || a->size < 65536 || a->size > ((uint64_t)JOFF << 20) || a->size % 512 ||
        a->off % 512 || a->off > v->part_size || a->size > v->part_size - a->off) return HFSP_E_CORRUPT;
    if (*init) return flags & ~7u ? HFSP_E_UNSUPPORTED : HFSP_OK;
    e = v->ops->read(v->ctx, a->off, j, 48);
    if (e) return e;
    a->big = be32(j) == JMAGIC;
    if (!a->big && le32(j) != JMAGIC) return HFSP_E_CORRUPT;
    if (a32(a, j + 4) != JENDIAN) return HFSP_E_CORRUPT;
    sum = a32(a, j + 36);
    memset(j + 36, 0, 4);
    if (sum != jsum(j, JSUM_LEN)) return HFSP_E_CORRUPT;
    *start = a64(a, j + 8); *end = a64(a, j + 16);
    a->blhdr = a32(a, j + 32);
    a->unit = a32(a, j + 40);
    *seq = a32(a, j + 44);
    a->first = a->unit;
    if (a64(a, j + 24) != a->size || a->unit < 512 || a->unit > 65536 || (a->unit & (a->unit - 1)) ||
        a->blhdr < 512 || a->blhdr > (1u << 20) || a->blhdr % 512 || a->blhdr > a->size) return HFSP_E_CORRUPT;
    if (*start == a->size) *start = a->first;
    if (*end == a->size) *end = a->first;
    if (*start < a->first || *start > a->size || *start % 512 || *end < a->first || *end > a->size || *end % 512)
        return HFSP_E_CORRUPT;
    /* Tout le reste est juste : ces indicateurs ne sont pas une erreur, mais une fonction inconnue. */
    return flags & ~7u ? HFSP_E_UNSUPPORTED : HFSP_OK;
}

/* Notre journal, dans le dernier secteur :
 *  0 "OHFPLOG1"   8 etat (1 a relire, 2 vide)   12 CRC-32C du secteur, ce champ a zero
 * 16 debut        24 longueur                   32 numero
 * 36 CRC-32C de l'en-tete du volume avant, 40 apres   44 CRC-32C du contenu */
static const char own_magic[] = "OHFPLOG1";

static int own_read(struct hfsp_vol *v, const uint8_t *vh, uint8_t *s, uint32_t *state)
{
    uint32_t c, now;
    int e = v->ops->read(v->ctx, v->part_size - 512, s, 512);
    *state = 0;
    if (e) return e;
    if (memcmp(s, own_magic, 8)) return HFSP_OK;
    c = le32(s + 12);
    memset(s + 12, 0, 4);
    if (c != ~crc32c(~0u, s, 512)) return HFSP_OK;
    now = crc32c(~0u, vh, 512);
    if (now == le32(s + 40) || (le32(s + 8) == 1 && now == le32(s + 36))) *state = le32(s + 8);
    return HFSP_OK;
}

/* Vrai si le contenu annonce est bien la. */
static int own_check(struct hfsp_vol *v, const uint8_t *s, struct area *a)
{
    uint8_t *b;
    uint32_t c = ~0u;
    uint64_t done = 0;
    int ok = 1;
    memset(a, 0, sizeof(*a));
    a->off = le64(s + 16); a->size = le64(s + 24);
    a->unit = 512; a->blhdr = 4096;
    if (a->size < a->blhdr || a->size > REPLAY_MAX || a->off > v->part_size || a->size > v->part_size - a->off) return 0;
    b = v->ops->alloc(v->ctx, 65536);
    if (!b) return -1;
    while (ok == 1 && done < a->size) {
        uint32_t n = a->size - done < 65536 ? (uint32_t)(a->size - done) : 65536;
        if (v->ops->read(v->ctx, a->off + done, b, n)) ok = -1;
        c = crc32c(c, b, n);
        done += n;
    }
    v->ops->free(v->ctx, b);
    return ok == 1 ? c == le32(s + 44) : ok;
}

/* Hors ligne : la pile du noyau est petite. */
static __attribute__((noinline)) int own_replay(struct hfsp_vol *v, const uint8_t *vh)
{
    uint8_t s[512];
    uint32_t state;
    struct area a;
    int e = own_read(v, vh, s, &state), ok;
    if (e || !state) return e;
    if (state == 1) {
        ok = own_check(v, s, &a);
        if (ok < 0) return HFSP_E_IO;
        if (!ok) return HFSP_OK;                /* volume traite comme mal ferme */
    }
    e = hi_w_open(v, 512);
    if (e) return e;
    if (state == 1) {
        e = replay_area(v, &a, 0, a.size, 0);
        /* Notre secteur, compris dans une page relue, doit rester celui du disque. */
        if (!e) e = v->ops->read(v->ctx, v->part_size - 512, s, 512);
        if (!e) e = hi_write(v, v->part_size - 512, s, 512);
    }
    if (!e) v->w->log_seq = le32(s + 32);
    v->w->trusted = !e;
    return e;
}

int hi_log_replay(struct hfsp_vol *v, const uint8_t *vh)
{
    struct area a;
    uint64_t start = 0, end = 0;
    uint32_t seq = 0, attr = be32(vh + 4), bs = v->plain ? be32(vh + 0x14) : be32(vh + 40);
    int e, init;
    if (bs < 512 || bs % 512) return HFSP_OK;   /* le montage le refusera */
    v->block_size = bs;
    if (v->plain || !(attr & 0x2000)) return own_replay(v, vh);
    memset(&a, 0, sizeof(a));
    e = apple_area(v, vh, &a, &start, &end, &seq, &init);
    if (e == HFSP_E_UNSUPPORTED) v->strange = 1;
    /* Un systeme qui ignore le journal a pu modifier le volume : le journal ne vaut plus rien. */
    if (memcmp(vh + 8, "HFSJ", 4)) return HFSP_OK;
    if (e == HFSP_E_IO || e == HFSP_E_NOMEM) return e;
    if (e == HFSP_E_CORRUPT) v->damaged = 1;
    if (e) return HFSP_OK;                      /* lisible quand meme ; l'ecriture sera refusee */
    e = hi_w_open(v, 512);
    if (e) return e;
    if (!init && start != end) {
        e = replay_area(v, &a, start, end, 1);
        if (e == HFSP_E_CORRUPT) v->damaged = 1;
        if (e == HFSP_E_UNSUPPORTED) v->strange = 1;    /* trop long pour etre relu ici ; un Mac le peut */
        if (e == HFSP_E_CORRUPT || e == HFSP_E_UNSUPPORTED) { hi_w_close(v); return HFSP_OK; }
        if (e) return e;
    }
    if (v->w->log_seq < seq) v->w->log_seq = seq;
    v->w->trusted = !init;
    return HFSP_OK;
}

/* ---- ecriture --------------------------------------------------------- */

static int flush(struct hfsp_vol *v) { return v->ops->flush(v->ctx); }

/* En-tete du journal d'Apple, toujours dans l'ordre d'octets des PC. */
static int apple_header(struct hfsp_vol *v, uint64_t end)
{
    struct hfsp_w *w = v->w;
    uint8_t *h = w->io;
    int e;
    memset(h, 0, w->log_unit);
    w32(h, JMAGIC); w32(h + 4, JENDIAN);
    w64(h + 8, w->log_unit); w64(h + 16, end); w64(h + 24, w->log_size);
    w32(h + 32, w->log_blhdr); w32(h + 40, w->log_unit); w32(h + 44, w->log_seq);
    w32(h + 36, jsum(h, JSUM_LEN));
    e = v->ops->write(v->ctx, w->log_off, h, w->log_unit);
    return e ? e : flush(v);
}

/* Le secteur physique contient aussi l'en-tete de secours : il est relu avant. */
static int own_header(struct hfsp_vol *v, uint32_t state, uint64_t len, uint32_t before, uint32_t after, uint32_t body)
{
    struct hfsp_w *w = v->w;
    uint8_t *h = w->io, *s = h + w->sector - 512;
    struct hi_page *p;
    uint64_t at = v->part_size - w->sector;
    int e = v->ops->read(v->ctx, at, h, w->sector);
    if (e) return e;
    memset(s, 0, 512);
    if (state) {
        memcpy(s, own_magic, 8);
        w32(s + 8, state); w64(s + 16, w->log_off); w64(s + 24, len); w32(s + 32, w->log_seq);
        w32(s + 36, before); w32(s + 40, after); w32(s + 44, body);
        w32(s + 12, ~crc32c(~0u, s, 512));
    }
    /* La page en memoire suit, sinon elle remettrait l'ancien secteur. */
    for (p = w->hash[(at / w->ps) % HI_HASH]; p; p = p->hnext)
        if (p->no == at / w->ps) memcpy(p->data + (v->part_size - 512) % w->ps, s, 512);
    e = v->ops->write(v->ctx, at, h, w->sector);
    return e ? e : flush(v);
}

/* Trie la liste des pages modifiees par emplacement. */
static void sort_dirty(struct hfsp_w *w)
{
    struct hi_page *list, *tail;
    uint32_t k, merges;
    if (w->ndirty < 2) return;
    list = w->dirty.next;
    w->dirty.prev->next = NULL;
    for (k = 1;; k *= 2) {
        struct hi_page *p = list;
        list = tail = NULL; merges = 0;
        while (p) {
            struct hi_page *q = p, *x;
            uint32_t ps = 0, qs = k;
            merges++;
            while (ps < k && q) { ps++; q = q->next; }
            while (ps || (qs && q)) {
                if (!ps || (qs && q && q->no < p->no)) { x = q; q = q->next; qs--; }
                else { x = p; p = p->next; ps--; }
                if (tail) tail->next = x; else list = x;
                tail = x;
            }
            p = q;
        }
        tail->next = NULL;
        if (merges <= 1) break;
    }
    w->dirty.next = list;
    tail = &w->dirty;
    for (; list; list = list->next) { list->prev = tail; tail = list; }
    tail->next = &w->dirty;
    w->dirty.prev = tail;
}

struct stream { uint64_t at; uint32_t n; uint32_t crc; };

static int stream_out(struct hfsp_vol *v, struct stream *s)
{
    int e = HFSP_OK;
    if (s->n) e = v->ops->write(v->ctx, s->at, v->w->io, s->n);
    s->at += s->n; s->n = 0;
    return e;
}
static int stream_put(struct hfsp_vol *v, struct stream *s, const uint8_t *b, uint32_t n)
{
    int e = HFSP_OK;
    s->crc = crc32c(s->crc, b, n);
    if (s->n + n > HI_IO) e = stream_out(v, s);
    memcpy(v->w->io + s->n, b, n);
    s->n += n;
    return e;
}

/* Listes de blocs et contenu, a partir de *pos. */
static int write_body(struct hfsp_vol *v, struct stream *s, uint64_t *bytes, uint8_t *h)
{
    struct hfsp_w *w = v->w;
    struct hi_page *p = w->dirty.next, *q;
    uint32_t max = w->log_blhdr / BINFO - 1, i, first = 1;
    int e;
    *bytes = 0;
    while (p != &w->dirty) {
        uint32_t used = w->log_blhdr;
        memset(h, 0, w->log_blhdr);
        for (i = 1, q = p; i < max && q != &w->dirty; i++, q = q->next) {
            uint32_t len = page_len(v, q->no);
            w64(h + 16 + i * BINFO, q->no * w->ps / w->log_unit);
            w32(h + 16 + i * BINFO + 8, len);
            w32(h + 16 + i * BINFO + 12, jsum(q->data, len));
            used += len;
        }
        w16(h, max); w16(h + 2, i); w32(h + 4, used);
        w32(h + 12, 1 | (first ? 2 : 0));
        w32(h + 16 + 8, w->log_seq);
        w32(h + 8, jsum(h, BSUM_LEN));
        first = 0;
        e = stream_put(v, s, h, w->log_blhdr);
        for (; !e && p != q; p = p->next) e = stream_put(v, s, p->data, page_len(v, p->no));
        if (e) return e;
        *bytes += used;
    }
    return stream_out(v, s);
}

/* Les pages voisines partent ensemble. */
static int write_home(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    struct hi_page *p = w->dirty.next;
    while (p != &w->dirty) {
        uint64_t at = p->no * w->ps, next = p->no;
        uint32_t n = 0;
        int e;
        while (p != &w->dirty && p->no == next && n + w->ps <= HI_IO) {
            uint32_t len = page_len(v, p->no);
            memcpy(w->io + n, p->data, len);
            n += len; next++; p = p->next;
        }
        e = v->ops->write(v->ctx, at, w->io, n);
        if (e) return e;
    }
    return flush(v);
}

static uint64_t body_size(const struct hfsp_w *w)
{
    uint32_t per = w->log_blhdr / BINFO - 2;
    return (uint64_t)w->ndirty * w->ps + ((uint64_t)w->ndirty / per + 1) * w->log_blhdr;
}

static __attribute__((noinline)) int vh_sum(struct hfsp_vol *v, uint32_t *out)
{
    uint8_t vh[512];
    int e = hi_read(v, hi_vh_off(v), vh, 512);
    *out = crc32c(~0u, vh, 512);
    return e;
}

int hi_log_commit(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    struct stream s = { 0, 0, ~0u };
    uint64_t bytes = 0;
    uint32_t after = 0;
    uint8_t *h = w->nb;                         /* libre hors operation */
    int e;
    if (w->dead) return HFSP_E_IO;
    if (!w->ndirty) return flush(v);
    sort_dirty(w);
    e = vh_sum(v, &after);
    if (e) return e;
    w->log_seq++;
    if (!w->log_seq) w->log_seq = 1;
    if (w->log == LOG_APPLE) {
        if (body_size(w) > w->log_size - w->log_unit) e = HFSP_E_UNSUPPORTED;
        else {
            s.at = w->log_off + w->log_unit;
            e = write_body(v, &s, &bytes, h);
            if (!e) e = flush(v);
            if (!e) e = apple_header(v, w->log_unit + bytes);
        }
        if (!e) e = write_home(v);
        if (!e) e = apple_header(v, w->log_unit);
    } else if (w->log == LOG_OWN) {
        if (body_size(w) > w->log_size) e = HFSP_E_UNSUPPORTED;
        else {
            s.at = w->log_off;
            e = write_body(v, &s, &bytes, h);
            if (!e) e = flush(v);
            if (!e) e = own_header(v, 1, bytes, w->vh_sum, after, s.crc);
        }
        if (!e) e = write_home(v);
        if (!e) e = own_header(v, 2, bytes, after, after, 0);
    } else {
        e = flush(v);
        if (!e) e = write_home(v);
    }
    /* L'etat du disque n'est plus connu : ne plus rien ecrire. Le prochain montage relira le journal. */
    if (e) { w->dead = 1; return e; }
    w->vh_sum = after;
    while (w->dirty.next != &w->dirty) {
        struct hi_page *p = w->dirty.next;
        ring_del(p); w->ndirty--;
        p->dirty = 0;
        ring_add(&w->clean, p); w->nclean++;
    }
    while (w->nclean > w->maxclean) page_drop(v, w->clean.prev);
    return HFSP_OK;
}

int hfsp_unchanged(struct hfsp_vol *v)
{
    uint8_t vh[512];
    if (!v->w || v->ops->read(v->ctx, hi_vh_off(v), vh, 512)) return 0;
    return crc32c(~0u, vh, 512) == v->w->vh_sum;
}

/* Journal d'Apple jamais ouvert, ou laisse dans un etat perime : remis a neuf. */
static __attribute__((noinline)) int apple_reset(struct hfsp_vol *v, uint32_t jib)
{
    struct hfsp_w *w = v->w;
    uint64_t at = v->base + (uint64_t)jib * v->block_size;
    int e;
    w->log_unit = w->sector;
    w->log_blhdr = 4096;
    if (w->log_blhdr < w->log_unit || w->log_blhdr / BINFO - 1 > w->log_size / w->log_unit) return HFSP_E_READONLY;
    w->log_seq += 1000;
    e = apple_header(v, w->log_unit);
    if (e) return e;
    e = v->ops->read(v->ctx, at, w->io, w->ps < w->sector ? w->sector : w->ps);
    if (e) return e;
    if (!(be32(w->io) & 4)) return HFSP_OK;
    wb32(w->io, be32(w->io) & ~4u);
    e = v->ops->write(v->ctx, at, w->io, w->ps < w->sector ? w->sector : w->ps);
    return e ? e : flush(v);
}

int hi_log_begin(struct hfsp_vol *v)
{
    struct hfsp_w *w = v->w;
    struct area a;
    uint64_t start = 0, end = 0;
    uint32_t seq = 0;
    uint8_t *vh = w->nb;
    int e, init = 0;

    /* Pages venues du journal relu : a leur place d'abord, puis le journal est vide. */
    if (w->ndirty) { sort_dirty(w); e = write_home(v); if (e) return e; }
    while (w->dirty.next != &w->dirty) {
        struct hi_page *p = w->dirty.next;
        ring_del(p); w->ndirty--; p->dirty = 0;
        ring_add(&w->clean, p); w->nclean++;
    }
    e = vh_sum(v, &w->vh_sum);
    if (!e) e = hi_read(v, hi_vh_off(v), vh, 512);
    if (e) return e;
    if (v->journaled) {
        memset(&a, 0, sizeof(a));
        e = apple_area(v, vh, &a, &start, &end, &seq, &init);
        if (e) return e == HFSP_E_CORRUPT || e == HFSP_E_UNSUPPORTED ? HFSP_E_READONLY : e;
        w->log = LOG_APPLE;
        w->log_off = a.off; w->log_size = a.size; w->log_unit = a.unit; w->log_blhdr = a.blhdr;
        if (w->log_seq < seq) w->log_seq = seq;
        /* Un numero saute : une transaction abandonnee par une coupure ne peut pas suivre les notres. */
        w->log_seq = (w->log_seq + 16) & 0x7fffffff;
        if (init || a.unit < w->sector || a.unit > w->ps || a.blhdr < 512 || a.blhdr > 65536 || a.blhdr % w->sector)
            e = apple_reset(v, be32(vh + 12));
        else e = apple_header(v, w->log_unit);
        if (e) return e;
        w->log_cap = (w->log_size - w->log_unit) / 8 * 7 - w->log_blhdr;
    } else if (w->res_count) {
        w->log = LOG_OWN;
        w->log_off = v->base + (uint64_t)w->res_start * v->block_size;
        w->log_size = (uint64_t)w->res_count * v->block_size;
        w->log_unit = 512; w->log_blhdr = 4096;
        w->log_seq += 16;
        w->log_cap = w->log_size / 8 * 7 - w->log_blhdr;
        if (w->trusted) return own_header(v, 2, 0, w->vh_sum, w->vh_sum, 0);
    } else w->log = LOG_NONE;
    if (w->log_cap > (32u << 20)) w->log_cap = 32u << 20;
    return HFSP_OK;
}

int hi_log_end(struct hfsp_vol *v)
{
    return v->w->log == LOG_OWN && !v->w->dead ? own_header(v, 0, 0, 0, 0, 0) : HFSP_OK;
}

int hi_log_settle(struct hfsp_vol *v, uint32_t sector, int *done)
{
    struct hfsp_w *w = v->w;
    int e;
    *done = 0;
    if (!w || (!w->ndirty && !w->trusted)) return HFSP_OK;
    *done = w->ndirty != 0;
    if (!*done && v->journaled) return HFSP_OK;
    w->sector = sector;
    if (w->ps < sector) return HFSP_E_UNSUPPORTED;
    if (!w->io) w->io = v->ops->alloc(v->ctx, HI_IO);
    if (!w->nb) w->nb = v->ops->alloc(v->ctx, 4 * 32768);
    if (!w->io || !w->nb) return HFSP_E_NOMEM;
    e = hi_log_begin(v);
    if (e) return e;
    e = flush(v);
    if (e || v->journaled) return e;
    *done = 1;
    return own_header(v, 0, 0, 0, 0, 0);
}
