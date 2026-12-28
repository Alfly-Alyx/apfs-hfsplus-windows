// SPDX-License-Identifier: GPL-2.0-only
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fs_int.h"
#include "pack.h"
#include "pack_check.h"

#define LINES 40u
#define DEEP  2000u             /* dossiers les uns dans les autres */
#define MANY  (1u << 24)        /* morceaux : 1 To */

struct entry { struct fs_info i; char *name; };
struct ck {
    struct fs_vol v;
    struct pack_check *r;
    uint32_t shown;
    uint64_t *seen; uint32_t nseen, capseen;    /* fichiers a plusieurs noms, deja lus */
    uint8_t *in, *out, *work;
};

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

__attribute__((format(printf, 2, 3))) static void say(struct ck *k, const char *f, ...)
{
    char t[1400];
    va_list a;
    const char *s = k->r->text ? k->r->text(f) : f;
    if (++k->shown == LINES + 1) s = k->r->text ? k->r->text("D'autres anomalies ne sont pas affichees.") : "D'autres anomalies ne sont pas affichees.";
    if (k->shown > LINES + 1 || !k->r->say) return;
    va_start(a, f);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    vsnprintf(t, sizeof(t), s, a);
#pragma GCC diagnostic pop
    va_end(a);
    k->r->say(k->r->say_ctx, t);
}

static char *utf8(const uint16_t *s, uint32_t n)
{
    char *o = malloc(3 * (size_t)n + 1), *p = o;
    uint32_t i;
    if (!o) return NULL;
    for (i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) {
            c = 0x10000 + ((c & 0x3ff) << 10) + (s[++i] & 0x3ffu);
            *p++ = (char)(0xf0 | c >> 18); *p++ = (char)(0x80 | (c >> 12 & 63)); *p++ = (char)(0x80 | (c >> 6 & 63)); *p++ = (char)(0x80 | (c & 63));
        } else if (c < 0x80) *p++ = c < 32 ? '?' : (char)c;
        else if (c < 0x800) { *p++ = (char)(0xc0 | c >> 6); *p++ = (char)(0x80 | (c & 63)); }
        else { *p++ = (char)(0xe0 | c >> 12); *p++ = (char)(0x80 | (c >> 6 & 63)); *p++ = (char)(0x80 | (c & 63)); }
    }
    *p = 0;
    return o;
}

/* ---- ce qui se lit encore ----------------------------------------------- */

/* Octets que rend le morceau qui commence a at et tient en len octets au plus ; -1 : illisible ; -2 : le disque refuse. */
static int64_t chunk_at(struct ck *k, const struct fs_pack *p, uint32_t method, uint64_t at, uint64_t len, uint32_t *used)
{
    int e;
    if (at >= p->packed || !len) return -1;
    if (len > p->packed - at) len = p->packed - at;
    if (len > 2 * PACK_CHUNK) len = 2 * PACK_CHUNK;
    e = fs_map_read(&k->v, &p->map, at, k->in, (uint32_t)len);
    return e ? -2 : pack_unfold(method, k->in, (uint32_t)len, k->out, PACK_CHUNK, k->work, used);
}

static int pairs(uint32_t method) { return method == 4 || method == 10; }

/* Nombre de morceaux que la table annonce, si elle tient debout ; sinon 0. */
static uint32_t table_count(struct ck *k, const struct fs_pack *p, uint32_t method, uint32_t *base)
{
    uint8_t h[8];
    uint32_t n;
    *base = 0;
    if (p->packed < 16 || fs_map_read(&k->v, &p->map, 0, h, 4)) return 0;
    if (!pairs(method)) {
        n = le32(h);
        return n < 8 || n % 4 || n > p->packed || n / 4 - 1 > MANY ? 0 : n / 4 - 1;
    }
    *base = be32(h);
    if (*base > p->packed - 8 || fs_map_read(&k->v, &p->map, *base, h, 8)) return 0;
    n = le32(h + 4);
    *base += 4;
    return n && n <= MANY && *base + 4 + 8ull * n <= p->packed ? n : 0;
}

/* Position annoncee du morceau n ; *len vaut 0 si elle est impossible. */
static uint64_t table_entry(struct ck *k, const struct fs_pack *p, uint32_t method, uint32_t base, uint32_t n, uint64_t *len)
{
    uint8_t h[8];
    uint64_t at = pairs(method) ? base + 4 + 8ull * n : 4ull * n;
    *len = 0;
    if (at + 8 > p->packed || fs_map_read(&k->v, &p->map, at, h, 8)) return 0;
    if (pairs(method)) { at = (uint64_t)base + le32(h); *len = le32(h + 4); }
    else { at = le32(h); *len = le32(h + 4) > at ? le32(h + 4) - at : 0; }
    if (at >= p->packed || *len > p->packed - at || *len > 2 * PACK_CHUNK) *len = 0;
    return at;
}

/* Sans en-tete, les premiers morceaux disent la methode. */
static uint32_t guess(struct ck *k, const struct fs_pack *p)
{
    static const uint32_t all[] = { 4, 8, 12, 14 };
    uint32_t m, j, n, base, used;
    for (m = 0; m < 4; m++) {
        n = table_count(k, p, all[m], &base);
        for (j = 0; j < n && j < 8; j++) {
            uint64_t len, at = table_entry(k, p, all[m], base, j, &len);
            int64_t got = len ? chunk_at(k, p, all[m], at, len, &used) : -1;
            if (got == PACK_CHUNK || (got > 0 && n == 1)) return all[m];
        }
    }
    return 0;
}

/* Cherche chaque morceau la ou la table le dit, sinon a la suite du precedent. Rend HFSP_OK et *good, le nombre de morceaux retrouves ;
 * *p se lit alors en entier, les morceaux perdus comme des zeros. HFSP_E_NOTFOUND : rien a en tirer. */
static int recover(struct ck *k, const struct fs_info *i, struct fs_pack *p, uint32_t *good)
{
    uint8_t *attr = malloc(PACK_INSIDE_MAX);
    const uint8_t *data;
    uint32_t len = 0, method = 0, base, count, n, used, room;
    uint64_t size = 0, next;
    int head, inside = 0, e;
    memset(p, 0, sizeof(*p));
    *good = 0;
    p->have = ~0u; p->loose = 1;
    if (!attr) return HFSP_E_NOMEM;
    e = fs_pack_attr(&k->v, i, attr, PACK_INSIDE_MAX, &len);
    if (e == HFSP_E_IO || e == HFSP_E_NOMEM) goto out;
    head = !e && !fs_pack_head(attr, len, &method, &size);
    e = head && !pack_known(method, &inside) ? HFSP_E_UNSUPPORTED : HFSP_OK;
    if (e) goto out;
    e = fs_rsrc_map(&k->v, i, &p->map, &p->packed, &data);
    p->mapped = !e;
    if (e == HFSP_E_IO || e == HFSP_E_NOMEM) goto out;
    e = HFSP_E_NOTFOUND;
    p->out = malloc(PACK_CHUNK);
    if (!p->out) { e = HFSP_E_NOMEM; goto out; }
    if (head && inside && len > PACK_HEAD) {
        int64_t got = pack_unfold(method, attr + PACK_HEAD, len - PACK_HEAD, p->out, PACK_CHUNK, k->work, &used);
        if (got <= 0) goto out;
        p->method = method; p->size = (uint64_t)got; p->chunks = 1; p->have = 0; *good = 1;     /* tout est deja dans out */
        p->inside = attr; p->inside_len = len; attr = NULL;
        e = HFSP_OK;
        goto out;
    }
    if (!p->mapped) goto out;
    if (!head || inside) { head = 0; method = guess(k, p); if (!method) goto out; }
    count = table_count(k, p, method, &base);
    n = head && size && size <= PACK_MAX ? (uint32_t)((size + PACK_CHUNK - 1) / PACK_CHUNK) : 0;
    if (!n) n = count;                          /* l'attribut manque */
    else if (count && count < n) {              /* lequel des deux ment ? le dernier morceau de la table le dit */
        uint64_t l, at = table_entry(k, p, method, base, count - 1, &l);
        int64_t got = l ? chunk_at(k, p, method, at, l, &used) : -1;
        if (got > 0 && got < PACK_CHUNK) { n = count; head = 0; }
    }
    if (!n) goto out;
    if (!count && pairs(method)) base = 0x104;  /* place que lui donne macOS */
    room = n;
    p->table = calloc(room, 8);
    if (!p->table) { e = HFSP_E_NOMEM; goto out; }
    p->method = method; p->chunks = n;
    p->size = head ? size : (uint64_t)n * PACK_CHUNK;
    next = pairs(method) ? base + 4 + 8ull * n : 4ull * n + 4;
    for (n = 0; n < p->chunks; n++) {
        uint32_t want = n + 1 < p->chunks || !head ? PACK_CHUNK : (uint32_t)(p->size - (uint64_t)n * PACK_CHUNK);
        int last = n + 1 == p->chunks, t;
        uint64_t l = 0, at = count ? table_entry(k, p, method, base, n, &l) : 0;
        for (t = 0; t < 2; t++) {
            int64_t got;
            if (t) { at = next; l = at ? 2 * PACK_CHUNK : 0; }
            got = l ? chunk_at(k, p, method, at, l, &used) : -1;
            if (got == -2) { e = HFSP_E_IO; goto out; }
            if (got != want && !(last && got > 0 && (!t || got < PACK_CHUNK || !head))) continue;
            if (last) p->size = (uint64_t)n * PACK_CHUNK + (uint64_t)got;
            put32(p->table + 8 * n, (uint32_t)at); put32(p->table + 8 * n + 4, t ? used : (uint32_t)l);
            next = t ? at + used : at + l;
            ++*good;
            break;
        }
        if (t == 2) next = 0;                   /* morceau perdu : le suivant ne se trouve plus que par la table */
    }
    e = *good ? HFSP_OK : HFSP_E_NOTFOUND;
out:
    free(attr);
    return e;
}

static void recovered_free(struct ck *k, struct fs_pack *p)
{
    if (p->mapped) fs_map_free(&k->v, &p->map);
    free(p->inside); free(p->table); free(p->out);
    memset(p, 0, sizeof(*p));
}

/* ---- un fichier --------------------------------------------------------- */

/* Tout le contenu se lit-il ? */
static int whole(struct ck *k, const struct fs_info *i)
{
    struct fs_pack *p;
    uint64_t at;
    int e = fs_pack_open(&k->v, i, &p);
    if (e) return e;
    for (at = 0; !e && at < i->size; at += PACK_CHUNK) e = fs_pack_read(&k->v, p, at, k->out, i->size - at < PACK_CHUNK ? (uint32_t)(i->size - at) : PACK_CHUNK);
    fs_pack_close(&k->v, p);
    return e;
}

/* Comme il etait : compresse, dans un format sain. Sans gain ou sans place, il reste ordinaire. */
static void again(struct ck *k, struct fs_info *i)
{
    struct fs_press *p;
    int e = fs_press_begin(&k->v, i, &p), done = 0;
    if (e) return;
    while (!e && !done) e = fs_press_step(&k->v, p, 64, &done);
    (void)fs_press_end(&k->v, p, e ? NULL : i);
}

static int one(struct ck *k, struct entry *f)
{
    struct fs_info *i = &f->i;
    struct fs_pack p;
    uint32_t good, n, len, method;
    uint8_t h[PACK_HEAD];
    uint64_t size;
    int e, lost = 0, inside;
    if (!i->compressed) {               /* un contenu compresse sans la marque : macOS et le driver montrent un fichier vide */
        e = fs_pack_attr(&k->v, i, h, sizeof(h), &len);
        if (e != HFSP_OK && e != HFSP_E_UNSUPPORTED) return e == HFSP_E_NOTFOUND || e == HFSP_E_CORRUPT ? HFSP_OK : e;
        e = recover(k, i, &p, &good);
        if (e == HFSP_E_UNSUPPORTED || e == HFSP_E_NOTFOUND || (!e && good != p.chunks)) { recovered_free(k, &p); return HFSP_OK; }
        if (!e) { k->r->found++; k->r->left++; say(k, "Fichier compresse \"%s\" : marque absente, il paraissait vide.", f->name); }
        goto fix;
    }
    k->r->files++;
    e = whole(k, i);
    if (e == HFSP_E_UNSUPPORTED) {      /* methode inconnue : rien a dire ; tailles differentes : a reparer */
        e = fs_pack_attr(&k->v, i, h, sizeof(h), &len) == HFSP_E_UNSUPPORTED ? HFSP_E_CORRUPT : fs_pack_head(h, len, &method, &size);
        if (!e && !pack_known(method, &inside)) return HFSP_OK;
        e = HFSP_E_CORRUPT;
    }
    if (e != HFSP_E_CORRUPT) return e;
    k->r->found++; k->r->left++;
    e = recover(k, i, &p, &good);
    if (e == HFSP_E_UNSUPPORTED) { k->r->found--; k->r->left--; recovered_free(k, &p); return HFSP_OK; }
    if (e == HFSP_E_NOTFOUND) {
        recovered_free(k, &p);
        if (!k->r->repair) { say(k, "Fichier compresse \"%s\" : contenu compresse illisible ou absent.", f->name); return HFSP_OK; }
        if (!fs_can_write(&k->v, i)) return HFSP_OK;
        e = fs_unflag(&k->v, i);
        if (e) return e;
        k->r->left--;
        if (i->size) say(k, "Fichier \"%s\" : note compresse a tort, marque retiree.", f->name);
        else say(k, "Fichier compresse \"%s\" : contenu perdu, le fichier est vide.", f->name);
        return HFSP_OK;
    }
    if (!e) for (n = 0; n < p.chunks; n++) if (p.table && !le32(p.table + 8 * n + 4)) lost++;
    if (!e && lost) say(k, "Fichier compresse \"%s\" : %d morceaux de 64 Ko illisibles sur %u.", f->name, lost, p.chunks);
    else if (!e) say(k, "Fichier compresse \"%s\" : description abimee, contenu entier retrouve.", f->name);
fix:
    if (!e && k->r->repair && fs_can_write(&k->v, i)) {
        for (n = 0; lost && n < p.chunks; n++) if (!le32(p.table + 8 * n + 4))
            say(k, "  \"%s\" : octets %llu et suivants (64 Ko) remplaces par des zeros.", f->name, (unsigned long long)n * PACK_CHUNK);
        e = fs_unpack_from(&k->v, i, &p);
        if (!e) { k->r->left--; again(k, i); }
        else if (e == HFSP_E_NOSPACE) { say(k, "Fichier \"%s\" : pas assez de place pour le reparer.", f->name); e = HFSP_OK; }
    }
    recovered_free(k, &p);
    return e;
}

/* ---- tout le volume ----------------------------------------------------- */

static int first_time(struct ck *k, const struct fs_info *i, int *yes)
{
    uint64_t id = (uint64_t)i->vol << 56 ^ i->id;
    uint32_t n;
    *yes = 1;
    if (i->links < 2) return HFSP_OK;
    for (n = 0; n < k->nseen; n++) if (k->seen[n] == id) { *yes = 0; return HFSP_OK; }
    if (k->nseen == k->capseen) {
        uint64_t *q = realloc(k->seen, (k->capseen ? k->capseen *= 2 : (k->capseen = 256)) * sizeof(*q));
        if (!q) return HFSP_E_NOMEM;
        k->seen = q;
    }
    k->seen[k->nseen++] = id;
    return HFSP_OK;
}

static int folder(struct ck *k, const struct fs_info *dir, uint32_t deep)
{
    struct entry *a = NULL;
    uint32_t n = 0, cap = 0, j;
    struct { struct fs_pos pos; uint16_t name[FS_NAME_MAX]; } *w = calloc(1, sizeof(*w));       /* pas sur la pile : un appel par niveau */
    struct fs_info i;
    uint16_t len;
    int e, yes;
    if (!w) return HFSP_E_NOMEM;
    while (!(e = fs_readdir(&k->v, dir, &w->pos, w->name, &len, &i))) {       /* la liste d'abord : reparer deplace les enregistrements */
        if (i.kind != HFSP_DIR && (i.kind != HFSP_FILE || (!i.compressed && i.size))) continue;
        if (n == cap) {
            struct entry *q = realloc(a, (cap = cap ? cap * 2 : 16) * sizeof(*a));
            if (!q) { e = HFSP_E_NOMEM; break; }
            a = q;
        }
        a[n].i = i;
        a[n].name = utf8(w->name, len);
        if (!a[n++].name) { e = HFSP_E_NOMEM; break; }
    }
    free(w);
    if (e == HFSP_E_END || e == HFSP_E_LOCKED || e == HFSP_E_UNSUPPORTED || e == HFSP_E_CORRUPT) e = HFSP_OK;  /* pas a nous d'en parler */
    for (j = 0; j < n; j++) {
        if (!e && a[j].i.kind == HFSP_DIR) { if (deep < DEEP) e = folder(k, &a[j].i, deep + 1); }
        else if (!e) { e = first_time(k, &a[j].i, &yes); if (!e && yes) e = one(k, &a[j]); }
        free(a[j].name);
    }
    free(a);
    return e;
}

int pack_check(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, struct pack_check *r)
{
    struct ck *k = calloc(1, sizeof(*k));
    uint32_t i, j;
    int e, e2;
    r->found = r->left = r->files = 0;
    if (!k) return HFSP_E_NOMEM;
    k->r = r;
    k->in = malloc(2 * PACK_CHUNK); k->out = malloc(PACK_CHUNK); k->work = malloc(pack_scratch());
    e = k->in && k->out && k->work ? fs_mount(&k->v, ops, ctx, part_size) : HFSP_E_NOMEM;
    if (e) goto out;
    for (j = 0; j < r->nkeys; j++) for (i = 1; i <= fs_volumes(&k->v); i++)
        if (!memcmp(fs_uuid(&k->v, i), r->keys[j].volume, 16)) (void)fs_set_key(&k->v, i, r->keys[j].key);
    if (r->repair) {
        e = fs_rw_begin(&k->v, r->sector, r->gmt, r->tz);
        if (e == HFSP_E_READONLY || e == HFSP_E_UNSUPPORTED) e = HFSP_OK;
    }
    if (!e && !(k->v.type == FS_HFSP && k->v.u.h.plain)) e = folder(k, &k->v.root, 0);
    if (r->repair) { e2 = fs_rw_end(&k->v); if (!e) e = e2; }
    fs_unmount(&k->v);
out:
    if (e) r->left = r->found ? r->found : r->left;
    free(k->in); free(k->out); free(k->work); free(k->seen);
    memset(k, 0, sizeof(*k));
    free(k);
    return e;
}
