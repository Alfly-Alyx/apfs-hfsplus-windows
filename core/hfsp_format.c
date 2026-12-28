// SPDX-License-Identifier: GPL-2.0-only
/* Creation de volumes HFS+, HFSX (Apple TN1150) et HFS (Inside Macintosh : Files). */
#include <string.h>
#include "hfsp_format.h"

#define CHUNK   (1u << 20)
#define MB      (1ull << 20)
#define GB      (1ull << 30)

struct out {
    const struct hfsfmt_ops *ops;
    void *ctx;
    const struct hfsfmt_opts *o;
    uint8_t *buf;               /* CHUNK octets */
};

static uint8_t *p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; return p + 2; }
static uint8_t *p32(uint8_t *p, uint32_t v) { return p16(p16(p, v >> 16), v & 0xffff); }
static uint8_t *p64(uint8_t *p, uint64_t v) { return p32(p32(p, (uint32_t)(v >> 32)), (uint32_t)v); }
static uint64_t up(uint64_t v, uint64_t m) { return (v + m - 1) / m * m; }
static uint64_t clamp(uint64_t v, uint64_t lo, uint64_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static int zero(struct out *w, uint64_t off, uint64_t len)
{
    int e = 0;
    memset(w->buf, 0, CHUNK);
    while (len && !e) {
        uint32_t n = len > CHUNK ? CHUNK : (uint32_t)len;
        e = w->ops->write(w->ctx, off, w->buf, n);
        off += n;
        len -= n;
    }
    return e;
}

/* Efface les anciennes signatures de tous les systemes de fichiers courants. */
static int wipe(struct out *w)
{
    uint64_t s = w->o->size / w->o->sector * w->o->sector, n = s < MB ? s : MB;
    int e = zero(w, 0, n);
    if (!e) e = zero(w, s - n, n);
    return e ? e : w->ops->flush(w->ctx);
}

/* Ecrit un en-tete de 512 octets a l'offset at, entoure de zeros sur ses secteurs. */
static int put_header(struct out *w, uint64_t at, const uint8_t *h)
{
    uint32_t s = w->o->sector;
    uint64_t a = at / s * s, b = up(at + 512, s);
    memset(w->buf, 0, (size_t)(b - a));
    memcpy(w->buf + (at - a), h, 512);
    return w->ops->write(w->ctx, a, w->buf, (uint32_t)(b - a));
}

/* Alternatif, vidage, puis principal, vidage. */
static int commit(struct out *w, const uint8_t *h)
{
    int e = put_header(w, w->o->size - 1024, h);
    if (!e) e = w->ops->flush(w->ctx);
    if (!e) e = put_header(w, 1024, h);
    return e ? e : w->ops->flush(w->ctx);
}

static void set_bits(uint8_t *map, uint64_t from, uint64_t n)
{
    for (; n; n--, from++) map[from / 8] |= (uint8_t)(0x80 >> (from & 7));
}

/* Ecrit une carte de bits de `bytes` octets ou seules les plages donnees sont occupees. */
static int put_bitmap(struct out *w, uint64_t off, uint64_t bytes, const struct fs_zone *r, uint32_t nr)
{
    uint64_t pos;
    uint32_t i;
    int e = 0;
    for (pos = 0; pos < bytes && !e; pos += CHUNK) {
        uint32_t n = bytes - pos > CHUNK ? CHUNK : (uint32_t)(bytes - pos);
        uint64_t lo = pos * 8, hi = lo + (uint64_t)n * 8;
        memset(w->buf, 0, n);
        for (i = 0; i < nr; i++) {
            uint64_t a = r[i].off > lo ? r[i].off : lo, b = r[i].off + r[i].len;
            if (b > hi) b = hi;
            if (a < b) set_bits(w->buf, a - lo, b - a);
        }
        e = w->ops->write(w->ctx, off + pos, w->buf, n);
    }
    return e;
}

/* ---- arbres B --------------------------------------------------------- */

struct tree {
    uint32_t node_size, nodes, max_key, clump, attrs;
    uint8_t compare;
    uint16_t recs;              /* enregistrements de la feuille racine, 0 si arbre vide */
};

static uint32_t map_nodes(const struct tree *t)
{
    uint32_t first = (t->node_size - 256) * 8, more = (t->node_size - 20) * 8;
    return t->nodes <= first ? 0 : (t->nodes - first + more - 1) / more;
}

/* leaf : noeud 1 deja rempli, ou NULL. Le fichier entier est ecrit. */
static int put_tree(struct out *w, uint64_t off, const struct tree *t, const uint8_t *leaf)
{
    uint32_t ns = t->node_size, maps = map_nodes(t), used = 1u + (t->recs ? 1u : 0u) + maps, i;
    uint32_t firstmap = t->recs ? 2 : 1, head = ((used * ns + CHUNK - 1) / CHUNK) * CHUNK;
    uint64_t total = (uint64_t)ns * t->nodes;
    uint8_t *n = w->buf, *p;
    int e = zero(w, off, total);
    if (e) return e;
    if (head > CHUNK) return HFSP_E_INVAL;      /* impossible avec les tailles choisies ici */

    memset(n, 0, used * ns);
    p32(n, maps ? firstmap : 0);
    n[8] = 1;                                   /* noeud d'en-tete */
    p16(n + 10, 3);
    p = p16(n + 14, t->recs ? 1 : 0);           /* profondeur */
    p = p32(p, t->recs ? 1 : 0);                /* racine */
    p = p32(p, t->recs);
    p = p32(p, t->recs ? 1 : 0);                /* premiere et derniere feuille */
    p = p32(p, t->recs ? 1 : 0);
    p = p16(p, ns);
    p = p16(p, t->max_key);
    p = p32(p, t->nodes);
    p = p32(p, t->nodes - used);
    p += 2;
    p = p32(p, t->clump);
    *p++ = 0;                                   /* arbre du systeme */
    *p++ = t->compare;
    p32(p, t->attrs);
    set_bits(n + 248, 0, used);                 /* used est toujours dans la premiere carte */
    p16(n + ns - 2, 14);
    p16(n + ns - 4, 120);
    p16(n + ns - 6, 248);
    p16(n + ns - 8, ns - 8);
    if (t->recs) memcpy(n + ns, leaf, ns);
    for (i = 0; i < maps; i++) {
        uint8_t *m = n + (firstmap + i) * ns;
        p32(m, i + 1 < maps ? firstmap + i + 1 : 0);
        p32(m + 4, i ? firstmap + i - 1 : 0);
        m[8] = 2;
        p16(m + 10, 1);
        p16(m + ns - 2, 14);
        p16(m + ns - 4, ns - 6);
    }
    return w->ops->write(w->ctx, off, n, (uint32_t)up((uint64_t)used * ns, w->o->sector));
}

struct leaf { uint8_t *n; uint32_t size, pos, recs; };

static void leaf_begin(struct leaf *l, uint8_t *n, uint32_t size)
{
    memset(n, 0, size);
    n[8] = 0xff;                                /* feuille */
    n[9] = 1;
    l->n = n; l->size = size; l->pos = 14; l->recs = 0;
    p16(n + size - 2, 14);
}
static uint8_t *leaf_pos(struct leaf *l) { return l->n + l->pos; }
static void leaf_end(struct leaf *l, const uint8_t *end)
{
    l->pos = (uint32_t)(end - l->n);
    l->recs++;
    p16(l->n + l->size - 2 * (l->recs + 1), l->pos);
    p16(l->n + 10, l->recs);
}

/* Premiere place de count blocs a partir de next, hors des zones a eviter. */
static uint64_t place(const struct fs_zone *avoid, uint32_t na, uint64_t next, uint64_t count)
{
    for (; na--; avoid++) if (next < avoid->off + avoid->len && avoid->off < next + count) next = avoid->off + avoid->len;
    return next;
}

/* ---- HFS+ ------------------------------------------------------------- */

struct file { uint32_t start, blocks, clump; uint64_t size; };

static uint8_t *put_fork(uint8_t *p, const struct file *f)
{
    memset(p, 0, 80);
    p64(p, f->size);
    p32(p + 8, f->clump);
    p32(p + 12, f->blocks);
    p32(p + 16, f->start);
    p32(p + 20, f->blocks);
    return p + 80;
}

static uint8_t *put_key(uint8_t *p, uint32_t parent, const uint16_t *name, uint32_t len)
{
    uint32_t i;
    p = p16(p, 6 + 2 * len);
    p = p32(p, parent);
    p = p16(p, len);
    for (i = 0; i < len; i++) p = p16(p, name[i]);
    return p;
}

static uint8_t *put_thread(uint8_t *p, uint32_t cnid, int dir, uint32_t parent, const uint16_t *name, uint32_t len)
{
    uint32_t i;
    p = put_key(p, cnid, NULL, 0);
    p = p16(p, dir ? 3 : 4);
    p = p16(p, 0);
    p = p32(p, parent);
    p = p16(p, len);
    for (i = 0; i < len; i++) p = p16(p, name[i]);
    return p;
}

/* Dates, droits et informations du Finder communs aux dossiers et aux fichiers. */
static void put_common(uint8_t *r, uint32_t now, uint32_t uid, uint32_t mode)
{
    int i;
    for (i = 0; i < 4; i++) p32(r + 12 + 4 * i, now);
    p32(r + 32, uid);
    p32(r + 36, uid);
    p16(r + 42, mode);
}

static uint8_t *put_journal_file(uint8_t *p, const uint16_t *name, uint32_t len, uint32_t cnid, uint32_t now,
                                 const struct file *f)
{
    uint8_t *r = put_key(p, HFSP_ROOT_CNID, name, len);
    p16(r, 2);
    p16(r + 2, 2);                              /* possede un fil */
    p32(r + 8, cnid);
    put_common(r, now, 0, 0100000);
    memcpy(r + 48, "jrnlhfs+", 8);
    p16(r + 56, 0x5000);                        /* invisible, nom verrouille */
    put_fork(r + 88, f);
    return r + 248;
}

static uint32_t ascii(const char *s, uint16_t *o)
{
    uint32_t n = 0;
    while (s[n]) { o[n] = (uint8_t)s[n]; n++; }
    return n;
}

int hfsp_format(const struct hfsfmt_ops *ops, void *ctx, const struct hfsfmt_opts *o)
{
    static const uint16_t def[] = { 'S','a','n','s',' ','t','i','t','r','e' };
    struct out w = { ops, ctx, o, NULL };
    struct file alloc, ext, cat, attr, jib = {0}, jrn = {0};
    struct fs_zone used[BITLOCKER_ZONES + 8], avoid[BITLOCKER_ZONES];
    struct tree te, tc, ta;
    struct leaf l;
    uint16_t name[HFSP_NAME_MAX + 3], jn[24];
    uint32_t bs = o->block_size, total, next, len, nu = 0, na = 0, tail = 0, i;
    uint64_t t, sys;
    uint8_t *leaf = NULL, h[512], *p;
    int e;

    if (!o->sector || (o->sector & (o->sector - 1)) || o->sector < 512 || o->sector > 65536 ||
        (bs & (bs - 1)) || (bs && (bs < 512 || bs > 65536)) || (o->size & 511)) return HFSP_E_INVAL;
    if (o->size < 4 * MB) return HFSP_E_UNSUPPORTED;
    if (!bs) {
        bs = o->sector > 4096 ? o->sector : 4096;
        while (o->size / bs > 0xfffffffeu && bs < 65536) bs *= 2;
    }
    if (bs < o->sector) return HFSP_E_INVAL;
    if (o->size / bs > 0xfffffffeu) return HFSP_E_UNSUPPORTED;
    /* Seul un volume aligne garde son en-tete alternatif hors d'un secteur partage. */
    if (o->size % o->sector) return HFSP_E_INVAL;
    total = (uint32_t)(o->size / bs);

    if (o->label_len) e = hfsp_name_to_disk(o->label, o->label_len, name, &len);
    else e = hfsp_name_to_disk(def, sizeof(def) / 2, name, &len);
    if (e || !len || len > HFSP_NAME_MAX) return HFSP_E_INVAL;

    if (o->navoid && !(na = zones_blocks(o->avoid, o->navoid, 0, bs, total, avoid))) return HFSP_E_UNSUPPORTED;

    /* Plan : en-tete, carte, journal, extents, attributs, catalogue, contigus sauf la ou une zone est a eviter. */
    next = (1536 + bs - 1) / bs;
    if (na && avoid[0].off < next) return HFSP_E_UNSUPPORTED;
    used[nu].off = 0; used[nu++].len = next;
#define PLACE(f, bytes, cl) do { uint64_t b_ = up((bytes), bs); (f).size = b_; (f).blocks = (uint32_t)(b_ / bs); \
        b_ = place(avoid, na, next, (f).blocks); \
        if (b_ + (f).blocks > total) return HFSP_E_UNSUPPORTED; \
        next = (uint32_t)b_; \
        used[nu].off = next; used[nu++].len = (f).blocks; \
        (f).start = next; (f).clump = (uint32_t)(cl); next += (f).blocks; } while (0)
    PLACE(alloc, ((uint64_t)total + 7) / 8, 0);
    alloc.clump = (uint32_t)(alloc.size > 0x40000000u ? 0x40000000u : alloc.size);
    if (o->journaled) {
        t = o->size < GB ? clamp(o->size / 128, 512 * 1024, 8 * MB)
                         : clamp((o->size / (100 * GB) + 1) * 8 * MB, 8 * MB, 512 * MB);
        PLACE(jib, bs, bs);
        PLACE(jrn, up(t, 65536), bs);
    }
    te.node_size = 4096; tc.node_size = ta.node_size = 8192;
    sys = up(clamp(o->size / 512, 32768, 32 * MB), 65536);
    PLACE(ext, sys, sys);
    sys = up(clamp(o->size / 128, 65536, 256 * MB), 65536);
    PLACE(attr, sys, sys);
    PLACE(cat, sys, sys);
#undef PLACE
    te.nodes = (uint32_t)(ext.size / te.node_size); te.max_key = 10; te.attrs = 2; te.compare = 0; te.recs = 0;
    ta.nodes = (uint32_t)(attr.size / ta.node_size); ta.max_key = 266; ta.attrs = 6; ta.compare = 0; ta.recs = 0;
    tc.nodes = (uint32_t)(cat.size / tc.node_size); tc.max_key = 516; tc.attrs = 6;
    tc.compare = o->case_sensitive ? 0xbc : 0;
    te.clump = ext.clump; ta.clump = attr.clump; tc.clump = cat.clump;

    t = (o->size - 1024) / bs;                  /* blocs de l'en-tete alternatif et de la reserve */
    if (t >= total) t = total - 1;              /* fsck attend toujours le dernier bloc occupe */
    used[nu].off = t; used[nu++].len = tail = (uint32_t)(total - t);
    if ((uint64_t)next + tail + 16 > total || (na && avoid[na - 1].off + avoid[na - 1].len > t)) return HFSP_E_UNSUPPORTED;
    for (i = 0; i < na; i++) used[nu++] = avoid[i];
    for (i = 0, t = total; i < nu; i++) t -= used[i].len;       /* blocs libres */

    w.buf = ops->alloc(ctx, CHUNK);
    leaf = ops->alloc(ctx, tc.node_size);
    if (!w.buf || !leaf) { e = HFSP_E_NOMEM; goto done; }

    e = wipe(&w);
    if (e) goto done;
    {   /* Au-dela du dernier bloc, les bits de la carte restent a zero. */
        e = put_bitmap(&w, (uint64_t)alloc.start * bs, alloc.size, used, nu);
        if (e) goto done;
    }
    if (o->journaled) {
        e = zero(&w, (uint64_t)jrn.start * bs, jrn.size);
        if (e) goto done;
        memset(w.buf, 0, bs);
        p32(w.buf, 1 | 4);                      /* journal sur ce volume, a initialiser au montage */
        p64(w.buf + 36, (uint64_t)jrn.start * bs);
        p64(w.buf + 44, jrn.size);
        e = ops->write(ctx, (uint64_t)jib.start * bs, w.buf, bs);
        if (e) goto done;
    }
    e = put_tree(&w, (uint64_t)ext.start * bs, &te, NULL);
    if (!e) e = put_tree(&w, (uint64_t)attr.start * bs, &ta, NULL);
    if (e) goto done;

    leaf_begin(&l, leaf, tc.node_size);
    p = put_key(leaf_pos(&l), 1, name, len);    /* dossier racine */
    p16(p, 1);
    p16(p + 2, o->case_sensitive ? 0x10 : 0);   /* HFSX : le nombre de sous-dossiers est tenu */
    p32(p + 4, o->journaled ? 2 : 0);
    p32(p + 8, HFSP_ROOT_CNID);
    put_common(p, o->now_gmt, 99, 040755);
    leaf_end(&l, p + 88);
    leaf_end(&l, put_thread(leaf_pos(&l), HFSP_ROOT_CNID, 1, 1, name, len));
    if (o->journaled) {
        i = ascii(".journal", jn);
        leaf_end(&l, put_journal_file(leaf_pos(&l), jn, i, 17, o->now_gmt, &jrn));
        i = ascii(".journal_info_block", jn);
        leaf_end(&l, put_journal_file(leaf_pos(&l), jn, i, 16, o->now_gmt, &jib));
        leaf_end(&l, put_thread(leaf_pos(&l), 16, 0, HFSP_ROOT_CNID, jn, i));
        i = ascii(".journal", jn);
        leaf_end(&l, put_thread(leaf_pos(&l), 17, 0, HFSP_ROOT_CNID, jn, i));
    }
    tc.recs = (uint16_t)l.recs;
    e = put_tree(&w, (uint64_t)cat.start * bs, &tc, leaf);
    if (e) goto done;

    memset(h, 0, sizeof(h));
    memcpy(h, o->case_sensitive ? "HX" : "H+", 2);
    p16(h + 2, o->case_sensitive ? 5 : 4);
    p32(h + 4, 0x100u | (o->journaled ? 0x2000u : 0));
    memcpy(h + 8, o->journaled ? "HFSJ" : "10.0", 4);
    p32(h + 12, jib.start);
    p32(h + 16, o->now_local);
    p32(h + 20, o->now_gmt);
    p32(h + 28, o->now_gmt);
    p32(h + 32, o->journaled ? 2 : 0);
    p32(h + 40, bs);
    p32(h + 44, total);
    p32(h + 48, (uint32_t)t);
    p32(h + 52, next);
    p32(h + 56, 65536);
    p32(h + 60, 65536);
    p32(h + 64, o->journaled ? 18 : 16);
    p32(h + 68, 1);
    p64(h + 72, 1);                             /* encodage Mac Roman */
    memcpy(h + 104, o->uuid, 8);
    put_fork(h + 112, &alloc);
    put_fork(h + 192, &ext);
    put_fork(h + 272, &cat);
    put_fork(h + 352, &attr);
    e = commit(&w, h);
done:
    if (leaf) ops->free(ctx, leaf);
    if (w.buf) ops->free(ctx, w.buf);
    return e;
}

/* ---- HFS -------------------------------------------------------------- */

/* Mac Roman, 0x80 a 0xff. */
static const uint16_t roman[128] = {
    0x00c4,0x00c5,0x00c7,0x00c9,0x00d1,0x00d6,0x00dc,0x00e1,0x00e0,0x00e2,0x00e4,0x00e3,0x00e5,0x00e7,0x00e9,0x00e8,
    0x00ea,0x00eb,0x00ed,0x00ec,0x00ee,0x00ef,0x00f1,0x00f3,0x00f2,0x00f4,0x00f6,0x00f5,0x00fa,0x00f9,0x00fb,0x00fc,
    0x2020,0x00b0,0x00a2,0x00a3,0x00a7,0x2022,0x00b6,0x00df,0x00ae,0x00a9,0x2122,0x00b4,0x00a8,0x2260,0x00c6,0x00d8,
    0x221e,0x00b1,0x2264,0x2265,0x00a5,0x00b5,0x2202,0x2211,0x220f,0x03c0,0x222b,0x00aa,0x00ba,0x03a9,0x00e6,0x00f8,
    0x00bf,0x00a1,0x00ac,0x221a,0x0192,0x2248,0x2206,0x00ab,0x00bb,0x2026,0x00a0,0x00c0,0x00c3,0x00d5,0x0152,0x0153,
    0x2013,0x2014,0x201c,0x201d,0x2018,0x2019,0x00f7,0x25ca,0x00ff,0x0178,0x2044,0x20ac,0x2039,0x203a,0xfb01,0xfb02,
    0x2021,0x00b7,0x201a,0x201e,0x2030,0x00c2,0x00ca,0x00c1,0x00cb,0x00c8,0x00cd,0x00ce,0x00cf,0x00cc,0x00d3,0x00d4,
    0xf8ff,0x00d2,0x00da,0x00db,0x00d9,0x0131,0x02c6,0x02dc,0x00af,0x02d8,0x02d9,0x02da,0x00b8,0x02dd,0x02db,0x02c7
};

static int to_roman(uint16_t c, uint8_t *o)
{
    uint32_t i;
    if (c < 0x20 || c == ':') return HFSP_E_INVAL;
    if (c < 0x80) { *o = (uint8_t)c; return 0; }
    for (i = 0; i < 128; i++) if (roman[i] == c) { *o = (uint8_t)(0x80 + i); return 0; }
    return HFSP_E_INVAL;
}

int hfs_check_label(const uint16_t *label, uint32_t len)
{
    uint8_t c;
    uint32_t i;
    if (len > 27) return HFSP_E_INVAL;
    for (i = 0; i < len; i++) if (to_roman(label[i], &c)) return HFSP_E_INVAL;
    return 0;
}

int hfs_format(const struct hfsfmt_ops *ops, void *ctx, const struct hfsfmt_opts *o)
{
    struct out w = { ops, ctx, o, NULL };
    struct tree te, tc;
    struct leaf l;
    struct fs_zone used[2 + BITLOCKER_ZONES];
    uint8_t label[28], leaf[512], h[512], *p;
    uint32_t len, i, abs, start, n, xb, cb, xs, cs, na = 0, taken;
    uint64_t sectors = o->size / 512, clump, v;
    int e;

    if (o->sector != 512 || (o->size & 511) || o->case_sensitive || o->journaled) return HFSP_E_INVAL;
    if (o->size < 800 * 1024 || o->size > 2048 * GB) return HFSP_E_UNSUPPORTED;
    memset(label, 0, sizeof(label));
    if (o->label_len > 27) return HFSP_E_INVAL;
    len = o->label_len;
    for (i = 0; i < len; i++) if (to_roman(o->label[i], label + 1 + i)) return HFSP_E_INVAL;
    if (!len) { memcpy(label + 1, "Sans titre", 10); len = 10; }
    label[0] = (uint8_t)len;

    /* Au plus 65535 blocs : la taille de bloc suit celle du volume. */
    abs = o->block_size ? o->block_size : 512;
    if (abs & 511) return HFSP_E_INVAL;
    for (;; abs += 512) {
        /* Compte sur tout le volume, comme les outils d'Apple : leur fsck l'exige. */
        v = sectors / (abs / 512);
        if (v <= 65535) break;
        if (o->block_size) return HFSP_E_INVAL;
    }
    start = 3 + (uint32_t)((v + 4095) / 4096);  /* premier secteur des blocs */
    n = (uint32_t)((sectors - 2 - start) / (abs / 512));

    clump = up(clamp(o->size / 128, 4 * 512, 8 * MB), abs);
    xb = cb = (uint32_t)(clump / abs);
    if (xb + cb + 4 > n) return HFSP_E_UNSUPPORTED;
    if (o->navoid && !(na = zones_blocks(o->avoid, o->navoid, (uint64_t)start * 512, abs, n - 1, used + 2))) return HFSP_E_UNSUPPORTED;
    xs = (uint32_t)place(used + 2, na, 0, xb);
    cs = (uint32_t)place(used + 2, na, (uint64_t)xs + xb, cb);
    if ((uint64_t)cs + cb + 4 > n) return HFSP_E_UNSUPPORTED;
    used[0].off = xs; used[0].len = xb;
    used[1].off = cs; used[1].len = cb;
    for (i = 0, taken = 0; i < 2 + na; i++) taken += (uint32_t)used[i].len;
    te.node_size = tc.node_size = 512;
    te.nodes = tc.nodes = (uint32_t)(clump / 512);
    te.max_key = 7; tc.max_key = 37;
    te.clump = tc.clump = (uint32_t)clump;
    te.attrs = tc.attrs = 0; te.compare = tc.compare = 0;
    te.recs = 0;

    w.buf = ops->alloc(ctx, CHUNK);
    if (!w.buf) return HFSP_E_NOMEM;
    e = wipe(&w);
    if (!e) e = put_bitmap(&w, 3 * 512, (uint64_t)(start - 3) * 512, used, 2 + na);
    if (!e) e = put_tree(&w, (uint64_t)start * 512 + (uint64_t)xs * abs, &te, NULL);

    leaf_begin(&l, leaf, 512);
    p = leaf_pos(&l);                           /* dossier racine : cle (1, nom) */
    p[0] = (uint8_t)(6 + len);
    p32(p + 2, 1);
    memcpy(p + 6, label, len + 1);
    p += (7 + len + 1) & ~1u;
    p[0] = 1;
    p32(p + 6, HFSP_ROOT_CNID);
    p32(p + 10, o->now_local);
    p32(p + 14, o->now_local);
    leaf_end(&l, p + 70);
    p = leaf_pos(&l);                           /* fil : cle (2, "") */
    p[0] = 6;
    p32(p + 2, HFSP_ROOT_CNID);
    p += 8;
    p[0] = 3;
    p32(p + 10, 1);
    memcpy(p + 14, label, len + 1);
    leaf_end(&l, p + 46);
    tc.recs = (uint16_t)l.recs;
    if (!e) e = put_tree(&w, (uint64_t)start * 512 + (uint64_t)cs * abs, &tc, leaf);

    memset(h, 0, sizeof(h));
    memcpy(h, "BD", 2);
    p32(h + 2, o->now_local);
    p32(h + 6, o->now_local);
    p16(h + 10, 0x100);                         /* demonte proprement */
    p16(h + 14, 3);
    p16(h + 16, cs + cb);
    p16(h + 18, n);
    p32(h + 20, abs);
    p32(h + 24, abs * 4 > MB ? abs : abs * 4);
    p16(h + 28, start);
    p32(h + 30, 16);
    p16(h + 34, n - taken);
    memcpy(h + 36, label, 28);
    p32(h + 70, 1);
    p32(h + 74, (uint32_t)clump);
    p32(h + 78, (uint32_t)clump);
    p32(h + 130, (uint32_t)clump);
    p16(h + 134, xs);
    p16(h + 136, xb);
    p32(h + 146, (uint32_t)clump);
    p16(h + 150, cs);
    p16(h + 152, cb);
    if (!e) e = commit(&w, h);
    ops->free(ctx, w.buf);
    return e;
}
