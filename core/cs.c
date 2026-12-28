// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lecture des metadonnees de CoreStorage. Format non publie : voir cryptsetup (lib/fvault2) et atlas-corestorage, cites dans NOTICE.txt.
 *
 * En-tete de 512 octets ; quatre copies d'un bloc en clair, chacune nommant la derniere transaction qu'elle connait ; puis un journal
 * chiffre par une cle ecrite dans l'en-tete, en deux exemplaires, fait de blocs de 8 Kio. Un objet y est recrit a chaque
 * changement : compte sa version la plus recente, sans depasser la derniere transaction fermee.
 */
#include "cs.h"
#include "apfs_int.h"
#include <string.h>

#define UNIT        8192u
#define AREA_MAX    (512ull << 20)
#define QUIET       128u                /* blocs vides de suite apres la transaction cherchee : fin du journal */
#define FULL_MAX    (1ull << 40)        /* jamais essaye au-dela : lecture seule */
#define ROUNDS_MAX  20000000u
#define COPIES_MAX  8u
#define OBJECTS     64u
#define CHUNK       0x10000u

enum { B_HEAD = 0x10, B_COMMIT = 0x11, B_CONTEXT = 0x19, B_INFO = 0x1a, B_VOLUMES = 0x105, B_SEGMENTS = 0x305, B_AREAS = 0x405, B_BOOT = 0x505 };

/* ---- blocs ------------------------------------------------------------ */

static uint32_t crc32c(const uint8_t *p, uint32_t n)        /* sans l'inversion finale */
{
    static const uint32_t t[16] = {
        0x00000000, 0x105ec76f, 0x20bd8ede, 0x30e349b1, 0x417b1dbc, 0x5125dad3, 0x61c69362, 0x7198540d,
        0x82f63b78, 0x92a8fc17, 0xa24bb5a6, 0xb21572c9, 0xc38d26c4, 0xd3d3e1ab, 0xe330a81a, 0xf36e6f75 };
    uint32_t c = ~0u;
    while (n--) { c ^= *p++; c = c >> 4 ^ t[c & 15]; c = c >> 4 ^ t[c & 15]; }
    return c;
}

int cs_head_ok(const uint8_t *h)
{
    uint32_t bs = le32(h + 96), meta = le32(h + 100);
    return le32(h + 4) == ~0u && le16(h + 8) == 1 && le16(h + 10) == B_HEAD && !memcmp(h + 88, "CS", 2) && le32(h + 90) == 1 &&
           bs >= 512 && bs <= 1u << 20 && !(bs & (bs - 1)) && meta >= UNIT && meta <= 256u << 20 && !(meta % UNIT) &&
           crc32c(h + 8, 504) == le32(h);
}

static int block_ok(const uint8_t *b)
{
    uint32_t n = le32(b + 48);
    return le32(b + 4) == ~0u && le16(b + 8) == 1 && n >= 64 && n <= UNIT && crc32c(b + 8, n - 8) == le32(b);
}

struct object { uint64_t tx, oid; uint32_t unit; uint16_t type; uint8_t wiped; };
struct work {
    struct xts_key key;             /* du journal */
    uint64_t area, units;           /* octets ; blocs de 8 Kio */
    uint32_t n;
    struct object o[OBJECTS];
    uint8_t head[512], b[UNIT], info[UNIT], run[CHUNK];
};

static int part_read(const struct cs_vol *c, uint64_t off, void *b, uint32_t n)
{ return off > c->part_size || n > c->part_size - off ? HFSP_E_CORRUPT : c->ops->read(c->ctx, off, b, n); }

static int wanted(uint32_t t)
{ return t == B_CONTEXT || t == B_INFO || t == B_VOLUMES || t == B_SEGMENTS || t == B_AREAS || t == B_BOOT; }

/* Releve les objets de l'exemplaire du journal place en w->area. HFSP_E_CORRUPT : la transaction tx n'y est pas fermee. */
static int scan(const struct cs_vol *c, struct work *w, uint64_t tx)
{
    uint64_t i;
    uint32_t k, j, quiet = 0;
    int closed = 0, e;
    w->n = 0;
    for (i = 0; i < w->units && !(closed && quiet >= QUIET); i += CHUNK / UNIT) {
        uint32_t n = w->units - i < CHUNK / UNIT ? (uint32_t)(w->units - i) : CHUNK / UNIT;
        e = part_read(c, w->area + i * UNIT, w->run, n * UNIT);
        if (e) return e;
        for (k = 0; k < n; k++) {
            uint8_t *b = w->run + k * UNIT;
            struct object o;
            for (j = 0; j < UNIT && !b[j]; j++) {}
            if (j == UNIT) { quiet++; continue; }
            quiet = 0;
            /* Une position par bloc de 8 Kio, et non par secteur. */
            xts_decrypt_unit(&w->key, i + k, b, UNIT);
            o.wiped = !memcmp(b, "LVFwiped", 8);
            if (!o.wiped && !block_ok(b)) continue;
            o.type = (uint16_t)le16(b + 10); o.tx = le64(b + 16); o.oid = le64(b + 24); o.unit = (uint32_t)(i + k);
            if (o.type == B_COMMIT && o.tx == tx) closed = 1;
            if (!wanted(o.type) || o.tx > tx || !o.oid) continue;
            for (j = 0; j < w->n && (w->o[j].type != o.type || w->o[j].oid != o.oid); j++) {}
            if (j == OBJECTS) return HFSP_E_UNSUPPORTED;
            if (j == w->n) w->n++; else if (w->o[j].tx > o.tx) continue;
            w->o[j] = o;
        }
    }
    return closed ? HFSP_OK : HFSP_E_CORRUPT;
}

/* oid nul : le plus recent de ce type. */
static const struct object *find(const struct work *w, uint32_t type, uint64_t oid)
{
    const struct object *best = NULL;
    uint32_t i;
    for (i = 0; i < w->n; i++)
        if (w->o[i].type == type && (!oid || w->o[i].oid == oid) && (!best || w->o[i].tx > best->tx)) best = &w->o[i];
    return best;
}

static int load(const struct cs_vol *c, struct work *w, const struct object *o, uint8_t *b)
{
    int e;
    if (!o) return HFSP_E_CORRUPT;
    if (o->wiped) return HFSP_E_UNSUPPORTED;            /* disque de demarrage : la cle est ailleurs */
    e = part_read(c, w->area + (uint64_t)o->unit * UNIT, b, UNIT);
    if (e) return e;
    xts_decrypt_unit(&w->key, o->unit, b, UNIT);
    return block_ok(b) && le16(b + 10) == o->type ? HFSP_OK : HFSP_E_CORRUPT;
}

/* ---- listes de proprietes, en XML --------------------------------------- */

struct text { const uint8_t *p; uint32_t n; };

static uint32_t find_str(struct text x, uint32_t from, const char *s, uint32_t n)
{
    uint32_t i;
    for (i = from; n <= x.n && i <= x.n - n; i++) if (x.p[i] == (uint8_t)s[0] && !memcmp(x.p + i, s, n)) return i;
    return x.n;
}

/* Contenu de l'element qui commence en at ; une reference (IDREF) est suivie une fois. */
static int element(struct text x, uint32_t at, struct text *out, int deep)
{
    uint32_t end, i, n;
    char id[24];
    while (at < x.n && (x.p[at] == ' ' || (x.p[at] >= 9 && x.p[at] <= 13))) at++;
    if (at >= x.n || x.p[at] != '<') return HFSP_E_CORRUPT;
    end = find_str(x, at, ">", 1);
    if (end == x.n) return HFSP_E_CORRUPT;
    if (end - at > 10 && !memcmp(x.p + at, "<reference", 10)) {
        struct text tag = { x.p, end };
        i = find_str(tag, at, "IDREF=\"", 7) + 7;
        memcpy(id, " ID=\"", 5);
        for (n = 5; i < end && x.p[i] != '"' && n < sizeof(id) - 1; i++) id[n++] = (char)x.p[i];
        if (deep || i >= end || n == 5) return HFSP_E_CORRUPT;
        id[n++] = '"';
        i = find_str(x, 0, id, n);
        if (i == x.n) return HFSP_E_CORRUPT;
        while (i && x.p[i] != '<') i--;
        return element(x, i, out, 1);
    }
    out->p = x.p + end + 1; out->n = 0;
    if (x.p[end - 1] == '/') return HFSP_OK;
    i = find_str(x, end, "<", 1);
    if (i == x.n) return HFSP_E_CORRUPT;
    out->n = i - end - 1;
    return HFSP_OK;
}

/* Valeur suivante de cette cle, ou qu'elle soit. HFSP_E_NOTFOUND : plus aucune. */
static int next_value(struct text x, uint32_t *at, const char *key, struct text *out)
{
    uint32_t n = (uint32_t)strlen(key);
    while ((*at = find_str(x, *at, "<key>", 5)) < x.n) {
        *at += 5;
        if (x.n - *at > n + 6 && !memcmp(x.p + *at, key, n) && !memcmp(x.p + *at + n, "</key>", 6)) {
            *at += n + 6;
            return element(x, *at, out, 0);
        }
    }
    return HFSP_E_NOTFOUND;
}
static int value(struct text x, const char *key, struct text *out) { uint32_t at = 0; return next_value(x, &at, key, out); }
static int is(struct text t, const char *s) { return t.n == strlen(s) && !memcmp(t.p, s, t.n); }

static int hex(uint8_t c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

static int number(struct text t, uint64_t *v)
{
    uint32_t i = 0, base = 10;
    if (t.n > 2 && t.p[0] == '0' && (t.p[1] | 32) == 'x') { base = 16; i = 2; }
    if (i == t.n) return HFSP_E_CORRUPT;
    for (*v = 0; i < t.n; i++) {
        int d = hex(t.p[i]);
        if (d < 0 || d >= (int)base || *v > (~0ull - 15) / base) return HFSP_E_CORRUPT;
        *v = *v * base + (uint32_t)d;
    }
    return HFSP_OK;
}

static int uuid(struct text t, uint8_t out[16])
{
    uint32_t i, n = 0;
    for (i = 0; i < t.n; i++) {
        int d = hex(t.p[i]);
        if (t.p[i] == '-') continue;
        if (d < 0 || n == 32) return HFSP_E_CORRUPT;
        out[n / 2] = (uint8_t)(n & 1 ? out[n / 2] | d : d << 4);
        n++;
    }
    return n == 32 ? HFSP_OK : HFSP_E_CORRUPT;
}

/* Rend le nombre d'octets, sans en ecrire plus de max. */
static uint32_t base64(struct text t, uint8_t *out, uint32_t max)
{
    uint32_t i, bits = 0, n = 0, acc = 0;
    for (i = 0; i < t.n; i++) {
        uint8_t c = t.p[i];
        uint32_t d = c >= 'A' && c <= 'Z' ? (uint32_t)c - 'A' : c >= 'a' && c <= 'z' ? (uint32_t)c - 'a' + 26 : c >= '0' && c <= '9' ? (uint32_t)c - '0' + 52 :
                     c == '+' ? 62 : c == '/' ? 63 : 64;
        if (d == 64) continue;
        acc = acc << 6 | d; bits += 6;
        if (bits >= 8) { bits -= 8; if (n < max) out[n] = (uint8_t)(acc >> bits); n++; }
    }
    return n;
}

static void set_label(struct cs_vol *c, struct text t)
{
    static const struct { const char *s; uint8_t n, c; } sign[] = { { "&amp;", 5, '&' }, { "&lt;", 4, '<' }, { "&gt;", 4, '>' }, { "&quot;", 6, '"' }, { "&apos;", 6, '\'' } };
    uint8_t b[3 * HFSP_NAME_MAX];
    uint32_t i, k, n = 0;
    for (i = 0; i < t.n && n < sizeof(b); ) {
        for (k = 0; k < 5 && (t.p[i] != '&' || sign[k].n > t.n - i || memcmp(t.p + i, sign[k].s, sign[k].n)); k++) {}
        b[n++] = k < 5 ? sign[k].c : t.p[i];
        i += k < 5 ? sign[k].n : 1u;
    }
    if (ap_to_utf16(b, n, HFSP_NAME_MAX, c->label, &c->label_len)) c->label_len = 0;
}

static int list_in(const uint8_t *b, uint32_t at, struct text *x)
{
    uint32_t off = le32(b + at), n = le32(b + at + 4);
    if (off < 64 || off > UNIT || n > UNIT - off) return HFSP_E_CORRUPT;
    x->p = b + off; x->n = n;
    return HFSP_OK;
}

/* ---- le volume logique ------------------------------------------------- */

static int read_segments(struct cs_vol *c, const uint8_t *b)
{
    uint32_t i, n = le32(b + 64);
    uint64_t end = 0, bs = c->block_size;
    if (!n) return HFSP_E_CORRUPT;
    if (n > CS_SEGMENTS) return HFSP_E_UNSUPPORTED;
    for (i = 0; i < n; i++) {
        const uint8_t *q = b + 72 + 40 * i;
        struct cs_segment *s = &c->seg[i];
        uint64_t at = le64(q + 8), len = le32(q + 16), phys = le64(q + 32);
        if (phys >> 48) return HFSP_E_UNSUPPORTED;      /* sur un autre disque */
        if (!len || at > (1ull << 48) || phys > c->part_size / bs || len > c->part_size / bs - phys || at * bs < end) return HFSP_E_CORRUPT;
        s->at = at * bs; s->len = len * bs; s->phys = phys * bs;
        end = s->at + s->len;
    }
    c->nseg = n;
    return c->seg[0].at ? HFSP_E_CORRUPT : HFSP_OK;
}

/* Ecrire est permis si la carte couvre tout le volume, et si la table des zones de la partition donne exactement ces blocs a ce volume. */
static int may_write(const struct cs_vol *c, const uint8_t *b, uint64_t owner)
{
    uint32_t i, k, n = le32(b + 64);
    uint64_t end = 0, bs = c->block_size;
    if (c->size > FULL_MAX || n > (UNIT - 72) / 48) return 0;
    for (i = 0; i < c->nseg; i++) {
        const struct cs_segment *s = &c->seg[i];
        uint64_t left = s->len;
        if (s->at != end) return 0;
        end += s->len;
        for (k = 0; k < i; k++) if (s->phys < c->seg[k].phys + c->seg[k].len && c->seg[k].phys < s->phys + s->len) return 0;
        for (k = 0; k < n; k++) {
            const uint8_t *q = b + 72 + 48 * k;
            uint64_t from = le64(q), len = le64(q + 8), a, z;
            if (from > c->part_size / bs || len > c->part_size / bs - from) return 0;
            from *= bs; len *= bs;
            a = from > s->phys ? from : s->phys;
            z = from + len < s->phys + s->len ? from + len : s->phys + s->len;
            if (a >= z) continue;
            if (le64(q + 16) != owner || z - a > left) return 0;
            left -= z - a;
        }
        if (left) return 0;
    }
    return end >= c->size;
}

static int read_context(struct cs_vol *c, const uint8_t *b)
{
    struct text x, t;
    uint32_t at = 0;
    uint8_t s[172];
    int e;
    /* Comprime, ou reparti sur plusieurs blocs : aucun exemple. */
    if (le32(b + 104) != le32(b + 108) || le32(b + 104) != le32(b + 116)) return HFSP_E_UNSUPPORTED;
    e = list_in(b, 112, &x);
    if (e) return e;
    e = value(x, "ConversionStatus", &t);
    if (e != HFSP_E_NOTFOUND && (e || (!is(t, "Complete") && !is(t, "NoConversion")))) return HFSP_E_UNSUPPORTED;
    while (!(e = next_value(x, &at, "BlockAlgorithm", &t))) {
        if (is(t, "AES-XTS")) c->encrypted = 1; else if (!is(t, "None")) return HFSP_E_UNSUPPORTED;
    }
    if (e != HFSP_E_NOTFOUND) return e;
    for (at = 0; !(e = next_value(x, &at, "KEKWrappedVolumeKeyStruct", &t)); ) {
        if (base64(t, s, sizeof(s)) < 32) continue;
        if (le32(s) != 2 || le32(s + 4) != 24 || c->nkeys == CS_KEYS) return HFSP_E_UNSUPPORTED;
        memcpy(c->wrapped[c->nkeys++], s + 8, 24);
    }
    if (e != HFSP_E_NOTFOUND) return e;
    for (at = 0; !(e = next_value(x, &at, "PassphraseWrappedKEKStruct", &t)); ) {
        struct cs_user *u = &c->users[c->nusers];
        if (base64(t, s, sizeof(s)) < sizeof(s) || le32(s) != 3 || le32(s + 4) != 16 || le32(s + 24) != 16 || le32(s + 28) != 24) continue;
        if (c->nusers == CS_USERS) break;
        memcpy(u->salt, s + 8, 16); memcpy(u->kek, s + 32, 24);
        u->rounds = le32(s + 168);
        if (u->rounds && u->rounds <= ROUNDS_MAX) c->nusers++;
    }
    if (e && e != HFSP_E_NOTFOUND) return e;
    return c->encrypted && (!c->nusers || !c->nkeys) ? HFSP_E_UNSUPPORTED : HFSP_OK;
}

/* Le contenu est-il deja en clair ? Un volume dechiffre apres coup garde ses cles. */
static int is_plain(const struct cs_vol *c, uint8_t *b, int *yes)
{
    uint64_t phys, run;
    int e = cs_map(c, 1024, &phys, &run);
    *yes = 0;
    if (e || phys == CS_HOLE || run < 512) return e;
    e = part_read(c, phys, b, 512);
    *yes = !e && (!memcmp(b, "H+\0\4", 4) || !memcmp(b, "HX\0\5", 4));
    return e;
}

static int read_volume(struct cs_vol *c, struct work *w)
{
    struct text x, t;
    const struct object *o;
    uint64_t oid, segs;
    uint32_t i;
    int e = load(c, w, find(w, B_VOLUMES, 0), w->b), plain;
    if (e) return e;
    if (le32(w->b + 64) != 1) return HFSP_E_UNSUPPORTED;            /* aucun volume, ou plusieurs */
    oid = le64(w->b + 72);
    for (o = NULL, i = 0; i < w->n; i++) {
        if (w->o[i].type != B_INFO || (o && o->tx > w->o[i].tx)) continue;
        e = load(c, w, &w->o[i], w->b);
        if (e) return e;
        if (le64(w->b + 64) != oid) continue;
        o = &w->o[i];
        memcpy(w->info, w->b, UNIT);
    }
    if (!o) return HFSP_E_CORRUPT;
    segs = le64(w->info + 72);
    e = list_in(w->info, 128, &x);
    if (!e) e = value(x, "com.apple.corestorage.lv.familyUUID", &t);
    if (!e) e = uuid(t, c->family);
    if (!e) e = value(x, "com.apple.corestorage.lv.uuid", &t);
    if (!e) e = uuid(t, c->uuid);
    if (!e) e = value(x, "com.apple.corestorage.lv.size", &t);
    if (!e) e = number(t, &c->size);
    if (e || !c->size || c->size > 1ull << 60) return HFSP_E_CORRUPT;
    if (!value(x, "com.apple.corestorage.lv.name", &t)) set_label(c, t);
    if (le64(w->info + 112) || find(w, B_BOOT, segs)) return HFSP_E_UNSUPPORTED;        /* disque de demarrage */
    e = load(c, w, find(w, B_SEGMENTS, segs), w->b);
    if (!e) e = read_segments(c, w->b);
    if (!e) e = load(c, w, find(w, B_CONTEXT, oid), w->b);
    if (!e) e = read_context(c, w->b);
    if (!e && c->encrypted) { e = is_plain(c, w->run, &plain); if (!e && plain) c->encrypted = 0; }
    if (e) return e;
    o = find(w, B_AREAS, 0);
    if (o) { e = load(c, w, o, w->b); if (!e) c->writable = (uint8_t)may_write(c, w->b, oid); }
    return e == HFSP_E_CORRUPT ? HFSP_OK : e;
}

/* La copie en clair placee en at : ou est le journal, et combien de disques a le groupe. */
static int read_copy(const struct cs_vol *c, struct work *w, uint64_t at, uint32_t meta, uint64_t area[2])
{
    struct text x, t;
    uint32_t off = le32(w->b + 220), list = le32(w->b + 224), n = le32(w->b + 228), i, disks = 0;
    uint64_t blocks, bs = c->block_size;
    uint8_t d[64];
    int e;
    if (off < UNIT || off > meta - sizeof(d)) return HFSP_E_CORRUPT;
    e = part_read(c, at + off, d, sizeof(d));
    if (e) return e;
    blocks = le64(d + 8);
    if (!blocks || blocks > AREA_MAX / bs || blocks * bs % UNIT) return HFSP_E_CORRUPT;
    w->units = blocks * bs / UNIT;
    for (i = 0; i < 2; i++) {
        uint64_t b = le64(d + 32 + 8 * i);
        if (b >> 48) return HFSP_E_UNSUPPORTED;         /* sur un autre disque */
        area[i] = b > c->part_size / bs || blocks > c->part_size / bs - b ? 0 : b * bs;
    }
    if (!list || !n) return HFSP_OK;
    if (list < UNIT || list > meta || n > meta - list || n > CHUNK) return HFSP_E_UNSUPPORTED;
    e = part_read(c, at + list, w->run, n);
    if (e) return e;
    x.p = w->run; x.n = n; i = 0;
    if (next_value(x, &i, "com.apple.corestorage.lvg.physicalVolumes", &t)) return HFSP_OK;
    x.n = find_str(x, i, "</array>", 8);
    while ((i = find_str(x, i, "<string", 7)) < x.n) { i++; disks++; }
    return disks > 1 ? HFSP_E_UNSUPPORTED : HFSP_OK;    /* Fusion Drive */
}

static int read_all(struct cs_vol *c, struct work *w)
{
    uint64_t at[COPIES_MAX], tx[COPIES_MAX], area[2];
    uint32_t i, k, n = le16(w->head + 94), have = 0;
    uint8_t key[32];
    int e, last = HFSP_E_CORRUPT;
    memcpy(c->group, w->head + 320, 16);
    c->block_size = le32(w->head + 96);
    if (!n || n > COPIES_MAX || le32(w->head + 48) != 512 || le32(w->head + 168) != 16 || le32(w->head + 172) != 2) return HFSP_E_UNSUPPORTED;
    for (i = 0; i < n; i++) {           /* de la plus recente a la plus ancienne */
        uint64_t b = le64(w->head + 104 + 8 * i), t;
        if (b > c->part_size / c->block_size) continue;
        b *= c->block_size;
        e = part_read(c, b, w->b, UNIT);
        if (e == HFSP_E_NOMEM) return e;
        if (e || !block_ok(w->b) || le16(w->b + 10) != B_COMMIT) continue;
        t = le64(w->b + 16);
        for (k = have++; k && tx[k - 1] < t; k--) { tx[k] = tx[k - 1]; at[k] = at[k - 1]; }
        tx[k] = t; at[k] = b;
    }
    memcpy(key, w->head + 176, 16); memcpy(key + 16, w->head + 304, 16);
    xts_init(&w->key, key);
    crypt_wipe(key, sizeof(key));
    for (i = 0; i < have; i++) {
        e = part_read(c, at[i], w->b, UNIT);
        if (!e) e = read_copy(c, w, at[i], le32(w->head + 100), area);
        for (k = 0; !e && k < 2; k++) {
            if (!area[k]) continue;
            w->area = area[k];
            last = scan(c, w, tx[i]);
            if (!last) { c->stamp = tx[i]; return read_volume(c, w); }
            if (last != HFSP_E_CORRUPT) return last;
        }
        if (e && e != HFSP_E_CORRUPT) return e;
    }
    return last;
}

int cs_open(struct cs_vol *c, const struct hfsp_ops *ops, void *ctx, uint64_t part_size)
{
    struct work *w;
    int e;
    memset(c, 0, sizeof(*c));
    if (part_size < 1u << 20) return HFSP_E_NOTHFS;
    c->ops = ops; c->ctx = ctx; c->part_size = part_size;
    w = ops->alloc(ctx, sizeof(*w));
    if (!w) return HFSP_E_NOMEM;
    e = ops->read(ctx, 0, w->head, 512);
    if (!e && !cs_head_ok(w->head)) {
        e = ops->read(ctx, part_size - 512, w->head, 512);          /* sa copie : les 512 derniers octets */
        if (!e && !cs_head_ok(w->head)) e = HFSP_E_NOTHFS;
    }
    if (!e) {
        memcpy(c->uuid, w->head + 304, 16);             /* a defaut de celui du volume logique */
        c->size = part_size;
        e = read_all(c, w);
        if (e == HFSP_E_CORRUPT || e == HFSP_E_NOTFOUND) e = HFSP_E_UNSUPPORTED;        /* rien ici ne sait le reparer */
        if (e == HFSP_E_UNSUPPORTED) { c->shut = HFSP_E_UNSUPPORTED; c->writable = 0; e = HFSP_OK; }
        else if (!e && c->encrypted) c->shut = HFSP_E_LOCKED;
    }
    crypt_wipe(w, sizeof(*w));
    ops->free(ctx, w);
    return e;
}

void cs_close(struct cs_vol *c)
{
    if (c->key) { crypt_wipe(c->key, sizeof(*c->key)); c->ops->free(c->ctx, c->key); }
    if (c->buf) c->ops->free(c->ctx, c->buf);
    c->key = NULL; c->buf = NULL;
}

void cs_lock(struct cs_vol *c) { cs_close(c); if (c->encrypted) c->shut = HFSP_E_LOCKED; }

/* ---- cles --------------------------------------------------------------- */

/* La cle de position se deduit de l'autre : cela verifie une cle recue. */
static void whole_key(const struct cs_vol *c, const uint8_t master[16], uint8_t key[32])
{
    struct sha256 s;
    uint8_t h[32];
    sha256_begin(&s); sha256_add(&s, master, 16); sha256_add(&s, c->family, 16); sha256_end(&s, h);
    memmove(key, master, 16); memcpy(key + 16, h, 16);
    crypt_wipe(&s, sizeof(s)); crypt_wipe(h, sizeof(h));
}

static int try_pass(const struct cs_vol *c, const uint8_t *pass, uint32_t len, uint8_t key[32])
{
    struct aes_key a;
    uint8_t h[32], kek[16], master[16];
    uint32_t i, k;
    int e = HFSP_E_PASSWORD;
    for (i = 0; e && i < c->nusers; i++) {
        pbkdf2_sha256(pass, len, c->users[i].salt, 16, c->users[i].rounds, h);
        aes_init(&a, h, 128);
        if (key_unwrap(&a, c->users[i].kek, kek, 16)) continue;
        aes_init(&a, kek, 128);
        for (k = 0; e && k < c->nkeys; k++) if (!key_unwrap(&a, c->wrapped[k], master, 16)) { whole_key(c, master, key); e = HFSP_OK; }
    }
    crypt_wipe(&a, sizeof(a)); crypt_wipe(h, sizeof(h)); crypt_wipe(kek, sizeof(kek)); crypt_wipe(master, sizeof(master));
    return e;
}

int cs_find_key(const struct cs_vol *c, const uint8_t *pass, uint32_t len, uint8_t key[32])
{
    uint8_t b[29];
    uint32_t i, n = 0;
    int e;
    if (c->shut != HFSP_E_LOCKED) return c->shut ? c->shut : HFSP_E_INVAL;
    e = try_pass(c, pass, len, key);
    if (e != HFSP_E_PASSWORD || len < 24 || len > 29) return e;
    for (i = 0; i < len; i++) {         /* cle de secours : AAAA-BBBB-CCCC-DDDD-EEEE-FFFF */
        uint8_t k = pass[i];
        if (k == '-') continue;
        if (k >= 'a' && k <= 'z') k = (uint8_t)(k - 32);
        if (n == 29 || !((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9'))) break;
        b[n++] = k;
        if (n % 5 == 4 && n < 29) b[n++] = '-';
    }
    if (i == len && n == 29 && (len != 29 || memcmp(b, pass, 29))) e = try_pass(c, b, 29, key);
    crypt_wipe(b, sizeof(b));
    return e;
}

int cs_set_key(struct cs_vol *c, const uint8_t key[32])
{
    uint8_t k[32];
    int ok;
    if (c->shut != HFSP_E_LOCKED) return c->shut ? c->shut : HFSP_E_INVAL;
    whole_key(c, key, k);
    ok = crypt_same(k, key, 32);
    crypt_wipe(k, sizeof(k));
    if (!ok) return HFSP_E_PASSWORD;
    c->key = c->ops->alloc(c->ctx, sizeof(*c->key));
    c->buf = c->ops->alloc(c->ctx, CHUNK);
    if (!c->key || !c->buf) { cs_close(c); return HFSP_E_NOMEM; }
    xts_init(c->key, key);
    c->shut = 0;
    return HFSP_OK;
}

/* ---- le volume logique vu comme une partition -------------------------- */

int cs_map(const struct cs_vol *c, uint64_t off, uint64_t *phys, uint64_t *run)
{
    uint32_t lo = 0, hi = c->nseg;
    if (off >= c->size) return HFSP_E_IO;
    while (lo < hi) {                   /* premier morceau qui finit apres off */
        uint32_t m = (lo + hi) / 2;
        if (c->seg[m].at + c->seg[m].len <= off) lo = m + 1; else hi = m;
    }
    *phys = CS_HOLE;
    if (lo == c->nseg) *run = c->size - off;
    else if (off < c->seg[lo].at) *run = c->seg[lo].at - off;
    else { *phys = c->seg[lo].phys + (off - c->seg[lo].at); *run = c->seg[lo].at + c->seg[lo].len - off; }
    if (*run > c->size - off) *run = c->size - off;
    return HFSP_OK;
}

static int lv_read(void *ctx, uint64_t off, void *buf, uint32_t len)
{
    const struct cs_vol *c = ctx;
    uint8_t *p = buf, s[XTS_SECTOR];
    if (c->shut) return c->shut;
    if (off > c->size || len > c->size - off) return HFSP_E_IO;
    while (len) {
        uint64_t phys, run;
        uint32_t n, skip = (uint32_t)(off % XTS_SECTOR);
        int e = cs_map(c, off, &phys, &run);
        if (e) return e;
        n = run < len ? (uint32_t)run : len;
        if (phys == CS_HOLE) memset(p, 0, n);
        else if (!c->key) e = c->ops->read(c->ctx, phys, p, n);
        else if (!skip && n >= XTS_SECTOR) {
            n &= ~(XTS_SECTOR - 1);
            e = c->ops->read(c->ctx, phys, p, n);
            if (!e) xts_decrypt(c->key, off / XTS_SECTOR, p, n);
        } else {
            if (n > XTS_SECTOR - skip) n = XTS_SECTOR - skip;
            e = c->ops->read(c->ctx, phys - skip, s, XTS_SECTOR);
            if (!e) { xts_decrypt(c->key, off / XTS_SECTOR, s, XTS_SECTOR); memcpy(p, s + skip, n); }
        }
        if (e) return e;
        p += n; off += n; len -= n;
    }
    return HFSP_OK;
}

static int lv_write(void *ctx, uint64_t off, const void *buf, uint32_t len)
{
    struct cs_vol *c = ctx;
    const uint8_t *p = buf;
    if (c->shut) return c->shut;
    if (!c->writable) return HFSP_E_READONLY;
    if (off % XTS_SECTOR || len % XTS_SECTOR || off > c->size || len > c->size - off) return HFSP_E_IO;
    while (len) {
        uint64_t phys, run;
        uint32_t n;
        int e = cs_map(c, off, &phys, &run);
        if (e) return e;
        if (phys == CS_HOLE) return HFSP_E_READONLY;
        n = run < len ? (uint32_t)run : len;
        if (!c->key) e = c->ops->write(c->ctx, phys, p, n);
        else {
            if (n > CHUNK) n = CHUNK;
            memcpy(c->buf, p, n);
            xts_encrypt(c->key, off / XTS_SECTOR, c->buf, n);
            e = c->ops->write(c->ctx, phys, c->buf, n);
        }
        if (e) return e;
        p += n; off += n; len -= n;
    }
    return HFSP_OK;
}

static int lv_flush(void *ctx) { const struct cs_vol *c = ctx; return c->ops->flush(c->ctx); }
static void *lv_alloc(void *ctx, size_t n) { const struct cs_vol *c = ctx; return c->ops->alloc(c->ctx, n); }
static void lv_free(void *ctx, void *p) { const struct cs_vol *c = ctx; c->ops->free(c->ctx, p); }

static void lv_discard(void *ctx, const struct hfsp_span *s, uint32_t n)
{
    const struct cs_vol *c = ctx;
    struct hfsp_span out[HFSP_SPANS];
    uint32_t i, k = 0;
    if (!c->ops->discard || c->shut || !c->writable) return;
    for (i = 0; i < n; i++) {
        uint64_t off = s[i].off, len = s[i].len;
        while (len) {
            uint64_t phys, run;
            if (cs_map(c, off, &phys, &run)) return;
            if (run > len) run = len;
            if (phys != CS_HOLE) { out[k].off = phys; out[k++].len = run; }
            if (k == HFSP_SPANS) { c->ops->discard(c->ctx, out, k); k = 0; }
            off += run; len -= run;
        }
    }
    if (k) c->ops->discard(c->ctx, out, k);
}

const struct hfsp_ops cs_ops = { lv_read, lv_alloc, lv_free, lv_write, lv_flush, lv_discard };
