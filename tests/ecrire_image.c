// SPDX-License-Identifier: GPL-2.0-only
/*
 * Ecriture HFS, HFS+ et APFS : operations au hasard comparees a un modele, et coupures.
 *   ecrire_image IMAGE GRAINE OPERATIONS COUPURES [fermer=1]
 * Le disque est simule en memoire. Chaque ecriture est notee entre deux flush ;
 * une coupure rejoue le debut, puis un sous-ensemble au hasard des secteurs
 * ecrits depuis le dernier flush. Le volume remonte doit alors montrer
 * exactement l'etat d'une validation, celle d'avant ou celle en cours.
 * ZONES : zones.h, sur une image de formater_image faite avec les memes.
 * MDP=motdepasse : deverrouille d'abord le volume VOLUME (image d'essai).
 * CONVERTIR=motdepasse : volume APFS en clair, chiffre pendant les operations ; apres chaque coupure, le chiffrement est repris jusqu'au
 * bout. A la fin, aucun morceau de ce qui etait en clair ne doit rester sur le disque.
 * L'image est reecrite a la fin ; IMAGE.coupN pour les coupures (fsck a part).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"
#include "../core/apfs_newkey.h"

#include "instantane.h"
#include "zones.h"
static uint8_t *photo[20]; static int nphoto;
static uint32_t numero = 1;        /* VOLUME=n : volume du conteneur APFS ou ecrire */
static uint8_t *disk, *base0; static uint64_t size; static uint32_t sec = 512;
struct wr { uint64_t off; uint32_t len; uint8_t *d; };     /* len 0 : flush */
static struct wr *wl; static size_t nw, capw; static int logging = 1;
static long fail_after = -1, nflush;

static int rd(void *c, uint64_t o, void *b, uint32_t n)
{ (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(b, disk + o, n); return 0; }
static void addw(uint64_t o, const void *b, uint32_t n)
{
    if (!logging) return;
    if (nw == capw) { capw = capw ? capw * 2 : 1024; wl = realloc(wl, capw * sizeof(*wl)); }
    wl[nw].off = o; wl[nw].len = n; wl[nw].d = NULL;
    if (n) { wl[nw].d = malloc(n); memcpy(wl[nw].d, b, n); }
    nw++;
}
static int wt(void *c, uint64_t o, const void *b, uint32_t n)
{
    (void)c;
    if (o % sec || n % sec || !n || o > size || n > size - o) { fprintf(stderr, "ecriture invalide %llu+%u\n", (unsigned long long)o, n); exit(3); }
    zones_hors(o, n, "ecriture");
    if (fail_after >= 0 && !fail_after--) { fail_after = 0; return HFSP_E_IO; }
    memcpy(disk + o, b, n); addw(o, b, n); return 0;
}
static int fl(void *c) { (void)c; nflush++; addw(0, NULL, 0); return 0; }
static long nomem = -1;                                   /* une allocation refusee, au hasard */
static void *al(void *c, size_t n) { (void)c; if (nomem >= 0 && !nomem--) return NULL; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
/* TRIM : le contenu devient n'importe quoi, et chaque secteur peut l'avoir perdu ou non a la coupure. */
static uint64_t ntrim;
static void ds(void *c, const struct hfsp_span *s, uint32_t n)
{
    for (; n--; s++) {
        uint8_t *g;
        if (s->off % sec || s->len % sec || !s->len || s->off > size || s->len > size - s->off) { fprintf(stderr, "TRIM invalide\n"); exit(3); }
        zones_hors(s->off, s->len, "TRIM");
        g = malloc(s->len); memset(g, 0xa5, s->len);
        memcpy(disk + s->off, g, s->len); addw(s->off, g, (uint32_t)s->len);
        ntrim += s->len; free(g);
    }
    (void)c;
}
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, ds };

static uint64_t rs;
static uint32_t rnd(uint32_t n) { rs = rs * 6364136223846793005ull + 1442695040888963407ull; return n ? (uint32_t)((rs >> 33) % n) : 0; }

/* ---- modele : tableau d'objets ---- */
struct obj { int used, dir, parent, mark; uint64_t cnid; uint16_t name[64]; int len; uint32_t seed; uint64_t size; };
#define MAXO 6000
static struct obj m[MAXO]; static int nobj, plain, presser;      /* PRESSER=1 : compresse et decompresse aussi des fichiers */
static long npress, nunpress, nogain, npfull, ndropped, nmarks;
static struct fs_vol vol;

static int conv(int steps);
static uint8_t pat(uint32_t seed, uint64_t i) { return (uint8_t)(presser && (seed & 3) ? 'a' + ((seed >> 3 ^ (uint32_t)(i / 13)) * 2654435761u >> 27 & 11) + i % 3 :
                                                                  presser ? (uint32_t)((i * 0x9E3779B97F4A7C15ull + seed) * 0xD6E8FEB86659FD93ull >> 56) : ((seed * 2654435761u + (uint32_t)(i / 7) * 40503u) >> 11 ^ i)); }
static uint16_t up(uint16_t c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int same(const uint16_t *a, int al_, const uint16_t *b, int bl)
{ int i; if (al_ != bl) return 0; for (i = 0; i < al_; i++) if (vol.case_sensitive ? a[i] != b[i] : up(a[i]) != up(b[i])) return 0; return 1; }
static int find(int parent, const uint16_t *n, int l)
{ int i; for (i = 1; i < nobj; i++) if (m[i].used && m[i].parent == parent && same(m[i].name, m[i].len, n, l)) return i; return -1; }
static int pick(int dir)
{ int t, i; for (t = 0; t < 200; t++) { i = (int)rnd((uint32_t)nobj); if (m[i].used && (dir < 0 || m[i].dir == dir)) return i; } return 0; }
static int mkname(uint16_t *o)
{
    static const uint16_t ex[] = { 0xe9, 0xe8, 0xfc, 0xe7, 0xf1, 'Z', '-', '_', ' ', '~' };
    int n = 1 + (int)rnd(rnd(4) ? 12 : plain ? 31 : 60), i;
    for (i = 0; i < n; i++) o[i] = rnd(12) ? (uint16_t)((rnd(2) ? 'a' : 'A') + rnd(26)) : ex[rnd(10)];
    if (o[n - 1] == ' ') o[n - 1] = 'x';
    return n;
}
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } while (0)

/* Dossier ou fichier du modele, comme le pilote le designe. */
static struct fs_info at_(uint64_t id, int parent)
{ struct fs_info i; memset(&i, 0, sizeof(i)); i.id = id; i.vol = vol.type == FS_APFS ? numero : 0; if (parent >= 0) i.parent = m[parent].cnid; return i; }
static struct fs_info *D(uint64_t id) { static struct fs_info t[4]; static int k; k = (k + 1) & 3; t[k] = at_(id, -1); return &t[k]; }

static int mount_(void)
{
    const char *mdp = getenv("MDP");
    int e = fs_mount(&vol, &ops, NULL, size);
    if (!mdp && (mdp = getenv("CONVERTIR")) && !e && !fs_locked(&vol, numero)) mdp = NULL;
    if (!e && mdp) e = fs_unlock(&vol, numero, (const uint8_t *)mdp, (uint32_t)strlen(mdp));
    if (!e && nzone && (e = fs_guard_check(&vol, zone, nzone))) DIE("zones de BitLocker decouvertes : %d", e);
    return e;
}
/* Chiffrement d'un volume existant. trace : empreintes des blocs de 512 octets des fichiers en clair au depart, supprimes compris. */
static uint64_t *trace; static size_t ntrace, ctrace; static long nstep;
static uint64_t mark_of(const uint8_t *b) { uint64_t h = 14695981039346656037ull; int i, z = 0; for (i = 0; i < 512; i++) { h = (h ^ b[i]) * 1099511628211ull; z |= b[i]; } return z ? h | 1 : 0; }
static int by(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void keep_trace(const uint8_t *b)
{ uint64_t h = mark_of(b); if (!h) return; if (ntrace == ctrace) { ctrace = ctrace ? ctrace * 2 : 4096; trace = realloc(trace, ctrace * 8); } trace[ntrace++] = h; }
static long left_clear(void)
{ long n = 0; uint64_t o; for (o = 0; o < size; o += 512) { uint64_t h = mark_of(disk + o); if (h && bsearch(&h, trace, ntrace, 8, by)) n++; } return n; }
static int conv(int steps)
{
    int e = 0, done = 0;
    while (!e && !done && steps--) { e = apfs_convert_step(&vol.u.a, &vol.u.a.fs[numero - 1], NULL, &done); nstep++; }
    return e ? e : done;
}

/* Le fichier qui tient les zones ne se laisse ni changer, ni remplacer, ni oublier. */
static void tenir(void)
{
    static const uint16_t g[] = { '.','b','i','t','l','o','c','k','e','r','-','r','e','s','e','r','v','e' }, x[] = { 'x', 'q' };
    struct hfsp_gather h; struct fs_info i, o; uint64_t t; memset(&h, 0, sizeof(h));
    if (fs_lookup(&vol, D(2), g, 18, &i, NULL, NULL) || !i.locked || !i.invisible || fs_can_write(&vol, &i)) DIE("fichier des zones mal protege");
    if (fs_create(&vol, D(2), x, 2, 0, &o)) DIE("tenir : creation");
#define NON(q) if ((q) != HFSP_E_READONLY) DIE("permis : %s", #q)
    NON(fs_remove(&vol, D(2), g, 18)); NON(fs_rename(&vol, D(2), g, 18, D(2), x, 1, 1)); NON(fs_rename(&vol, D(2), x, 2, D(2), g, 18, 1));
    NON(fs_link(&vol, D(2), g, 18, D(2), x, 1)); NON(fs_set_size(&vol, &i, 0, 0)); NON(fs_reserve(&vol, &i, i.alloc + 1)); NON(fs_gather(&vol, &i, &h));
    NON(fs_own(&vol, &i, 0, i.size)); NON(fs_set_info(&vol, &i, HFSP_SET_LOCKED)); NON(fs_make_link(&vol, D(2), g, 18, 0, x, 1, FS_TO_HERE, &o));
    if (fs_remove(&vol, D(2), x, 2) || fs_trim(&vol, &t) || fs_guard_check(&vol, zone, nzone)) DIE("tenir : fin");
}
/* Donnees d'un fichier : n octets a off, lus en d. b doit pouvoir contenir la fin du dernier secteur. */
static void rdd(struct fs_vol *v, const struct fs_map *map, uint64_t off, uint64_t d, void *b, uint32_t n)
{
    uint64_t unit; const struct xts_key *key = fs_map_key(v, map, off, &unit);
    if (key) n = (n + 511) & ~511u;
    rd(NULL, d, b, n);
    if (key) xts_decrypt(key, unit, b, n);
}

static int write_range(struct fs_info *i, uint32_t seed, uint64_t from, uint64_t to)
{
    struct fs_map map; uint8_t b[8192]; int e = fs_map_file(&vol, i, &map);
    if (e) return e;
    from -= from % sec;
    while (from < to) {
        uint64_t d, run; uint32_t n = sizeof(b), k;
        e = fs_map_offset(&vol, &map, from, &d, &run); if (e) break;
        if (n > run) n = (uint32_t)run;
        if (n > to - from) n = (uint32_t)(to - from + sec - 1) / sec * sec;
        for (k = 0; k < n; k++) b[k] = pat(seed, from + k);
        { uint64_t unit; const struct xts_key *key = fs_map_key(&vol, &map, from, &unit); if (key) xts_encrypt(key, unit, b, n); }
        e = wt(NULL, d, b, n); if (e) break;
        from += n;
    }
    fs_map_free(&vol, &map); return e;
}
static int get(int i, struct fs_info *o)
{ return fs_lookup(&vol, D(m[m[i].parent].cnid), m[i].name, (uint32_t)m[i].len, o, NULL, NULL); }

/* Rassemble un fichier, parfois sans aller au bout. */
static long ngather, nmoved, nfull;
static int gather(void)
{
    struct hfsp_gather g; struct fs_info inf; int i = pick(0), e, k;
    if (!i) return 0;
    memset(&g, 0, sizeof(g)); if ((e = get(i, &inf)) == HFSP_E_NOMEM) return e; else if (e) DIE("introuvable %d", e);
    if (inf.compressed) return 0;
    if (rnd(2)) g.target = rnd((uint32_t)(size / vol.block_size));
    for (k = 0; !g.done && rnd(12); k++) {
        e = fs_gather(&vol, &inf, &g);
        if (e == HFSP_E_NOSPACE) { nfull++; return 0; }
        if (e == HFSP_E_UNSUPPORTED && nphoto && !k) return 0;
        if (e) return e;
        if (rnd(20) == 0 && (e = fs_sync(&vol))) return e;
    }
    ngather++; if (g.extents > 1) nmoved++;
    {                                           /* inf doit suivre : le pilote relit la carte par lui */
        struct fs_map map; uint64_t off = 0; uint8_t b[4096]; uint32_t q;
        if ((e = fs_map_file(&vol, &inf, &map))) return e;
        while (off < m[i].size) {
            uint64_t d, run; uint32_t n = sizeof(b);
            if ((e = fs_map_offset(&vol, &map, off, &d, &run))) DIE("carte apres rassemblement %d", e);
            if (n > run) n = (uint32_t)run;
            if (n > m[i].size - off) n = (uint32_t)(m[i].size - off);
            rdd(&vol, &map, off, d, b, n);
            for (q = 0; q < n; q++) if (b[q] != pat(m[i].seed, off + q)) DIE("carte perimee apres rassemblement");
            off += n;
        }
        fs_map_free(&vol, &map);
    }
    if (g.done) {
        memset(&g, 0, sizeof(g)); e = fs_gather(&vol, &inf, &g);
        if (e) return e;
        if (!g.done || g.extents > 1) DIE("fichier encore en %u morceaux", g.extents);
    }
    return 0;
}

/* Trois fichiers agrandis tour a tour : des milliers de morceaux. */
static void crumble(int turns)
{
    int f[3], k, t; struct fs_info inf; int e;
    for (k = 0; k < 3; k++) {
        uint16_t n[2] = { 'f', (uint16_t)('0' + k) };
        if ((e = fs_create(&vol, D(m[0].cnid), n, 2, 0, &inf))) DIE("morceaux : creation %d", e);
        f[k] = nobj; m[nobj].used = 1; m[nobj].dir = 0; m[nobj].parent = 0; m[nobj].cnid = inf.id; m[nobj].len = 2; memcpy(m[nobj].name, n, 4);
        m[nobj].size = 0; m[nobj].seed = 77 + (uint32_t)k; nobj++;
    }
    for (t = 0; t < turns; t++) for (k = 0; k < 3; k++) {
        uint64_t ns = m[f[k]].size + vol.block_size;
        if ((e = get(f[k], &inf)) || (e = fs_reserve(&vol, &inf, ns)) || (e = write_range(&inf, m[f[k]].seed, m[f[k]].size, ns)) ||
            (e = fs_set_size(&vol, &inf, ns, 0))) DIE("morceaux : %d", e);
        m[f[k]].size = ns;
    }
    if ((e = fs_sync(&vol))) DIE("morceaux : validation %d", e);
}
static void reunite(void)
{
    int k, e;
    for (k = 1; k < 4; k += 2) {
        struct hfsp_gather g; int steps = 0; struct fs_info inf; if ((e = get(k, &inf))) DIE("introuvable %d", e);
        memset(&g, 0, sizeof(g));
        while (!g.done) { e = fs_gather(&vol, &inf, &g); if (e) DIE("rassembler : %d", e); steps++; }
        printf("%u morceaux rassembles en %d etapes\n", g.extents, steps);
    }
}

static int press(void)
{
    /* Fichiers en milliers de morceaux : compresser, retablir, supprimer. Trop pour une seule operation. */
    static const struct { char f, w; } suite[] = { { 3, 'x' }, { 1, 'c' }, { 1, 'd' }, { 1, 'c' }, { 2, 'c' }, { 1, 'x' }, { 2, 'd' }, { 2, 'n' }, { 2, 'r' } };
    static size_t turn; static int neuf; int forced = getenv("MORCEAUX") && turn < sizeof(suite) / sizeof(suite[0]);
    struct fs_info inf; struct fs_press *p; int e, done = 0, i = forced ? suite[turn].f : pick(rnd(8) ? 0 : 1);
    if (forced) {
        char w = suite[turn++].w;
        if ((e = get(i, &inf))) DIE("morceaux : introuvable %d", e);
        if (w == 'x') { e = fs_remove(&vol, D(2), m[i].name, 2); if (!e) m[i].used = 0; return e; }
        if (w == 'n') {                         /* un petit fichier, qui prendra la place de f2 */
            uint16_t n[2] = { 'z', 'z' };
            if ((e = fs_create(&vol, D(2), n, 2, 0, &inf))) return e;
            neuf = nobj++; m[neuf] = m[i]; m[neuf].cnid = inf.id; m[neuf].size = 0; m[neuf].mark = 0; memcpy(m[neuf].name, n, 4);
            return 0;
        }
        if (w == 'r') {
            if ((e = fs_rename(&vol, D(2), m[neuf].name, 2, D(2), m[i].name, 2, 1))) return e;
            memcpy(m[neuf].name, m[i].name, 4); m[i].used = 0; return 0;
        }
        if (inf.compressed != (w == 'd')) DIE("morceaux : etape %zu, compresse %d", turn, inf.compressed);
        if (w == 'c') goto go;
    }
    if (!i) {                                   /* la racine */
        inf = vol.root;
        if ((e = fs_mark(&vol, &inf, m[0].mark ^ 1))) return e;
        m[0].mark ^= 1;
        return vol.root.marked == m[0].mark ? 0 : HFSP_E_CORRUPT;
    }
    if ((e = get(i, &inf)) == HFSP_E_NOMEM) return e; else if (e) DIE("compresser : introuvable %d", e);
    if (!forced && (m[i].dir || !rnd(5))) {
        int on = (int)rnd(m[i].dir ? 2 : 3);
        if ((e = fs_mark(&vol, &inf, on))) return e;
        m[i].mark = on;
        nmarks++; return 0;
    }
    if (inf.compressed) { e = fs_unpack(&vol, &inf); if (!e && inf.compressed) DIE("encore compresse"); nunpress += !e; if (e == HFSP_E_NOSPACE) npfull++; return e; }
go:
    e = fs_press_begin(&vol, &inf, &p);
    if (e == FS_NO_GAIN) { nogain++; return 0; }
    if (e) return e;
    while (!e && !done) {
        e = fs_press_step(&vol, p, forced ? 60 : 1 + rnd(3), &done);
        if (!e && !rnd(6)) e = fs_sync(&vol);
        if (!e && !forced && !rnd(15)) { if (fs_press_end(&vol, p, NULL) != FS_NO_GAIN) DIE("abandon"); ndropped++; return 0; }
    }
    if (e) (void)fs_press_end(&vol, p, NULL); else e = fs_press_end(&vol, p, &inf);
    if (e == FS_NO_GAIN) { nogain++; return 0; }
    if (e == HFSP_E_NOSPACE) npfull++;
    if (e) return e;
    if (!inf.compressed || inf.size != m[i].size || inf.alloc >= ((m[i].size + vol.block_size - 1) / vol.block_size) * vol.block_size) DIE("compression sans effet : %llu, %llu", (unsigned long long)inf.size, (unsigned long long)inf.alloc);
    npress++;
    return 0;
}
/* Comme le driver : un fichier compresse redevient ordinaire avant d'etre change. */
static int plain_first(struct fs_info *i) { return i->compressed ? fs_unpack(&vol, i) : 0; }

static int op(void)
{
    uint32_t w = rnd(100); int e = 0, d, i, l, t; uint16_t n[64]; struct fs_info inf;
    static long nop; if (presser && ((getenv("MORCEAUX") && nop++ < 9) || !rnd(3))) return press();
    static int on = -1; if (on < 0) on = getenv("GATHER") != NULL;
    if (on && !rnd(4)) return gather();
    if (w < 40 && nobj < MAXO) {
        d = pick(1); l = mkname(n);
        e = fs_create(&vol, D(m[d].cnid), n, (uint32_t)l, w < 8, &inf);
        t = find(d, n, l);
        if (e == HFSP_E_NOMEM || (e == HFSP_E_NOSPACE && nphoto)) return e;
        if (t >= 0) { if (e != HFSP_E_EXIST) DIE("creation d'un nom present : %d", e); return 0; }
        if (e) return e;
        i = nobj++; m[i].used = 1; m[i].dir = w < 8; m[i].parent = d; m[i].cnid = inf.id; m[i].len = l; memcpy(m[i].name, n, sizeof(n));
        m[i].size = 0; m[i].seed = rnd(0x7fffffff); m[i].mark = 0;
        if (inf.kind != (w < 8 ? HFSP_DIR : HFSP_FILE)) DIE("genre");
    } else if (w < 60) {                        /* agrandir et ecrire */
        i = pick(0); if (!i) return 0;
        if ((e = get(i, &inf)) == HFSP_E_NOMEM) return e; else if (e) DIE("introuvable %d", e);
        if ((e = plain_first(&inf))) return e;
        { uint64_t ns = m[i].size + 1 + rnd(rnd(5) ? 9000 : 300000);
          e = fs_reserve(&vol, &inf, ns); if (e) return e;
          if (inf.split && (e = fs_own(&vol, &inf, m[i].size & ~511ull, inf.alloc))) return e;
          e = write_range(&inf, m[i].seed, m[i].size, ns); if (e) return e;
          e = fs_set_size(&vol, &inf, ns, (int)rnd(2));
          if (e) return e;
          m[i].size = ns; }
    } else if (w < 66) {                        /* raccourcir */
        i = pick(0); if (!i || !m[i].size) return 0;
        { uint64_t ns = rnd(3) ? rnd((uint32_t)m[i].size) : 0;
          if ((e = get(i, &inf)) == HFSP_E_NOMEM) return e; else if (e) DIE("introuvable %d", e);
          if ((e = plain_first(&inf))) return e;
          inf = at_(m[i].cnid, m[i].parent); e = fs_set_size(&vol, &inf, ns, 0); if (e) return e;
          m[i].size = ns; }
    } else if (w < 84) {                        /* supprimer */
        int c, kids = 0; i = pick(rnd(6) ? 0 : 1); if (!i) return 0;
        for (c = 1; c < nobj; c++) if (m[c].used && m[c].parent == i) kids++;
        e = fs_remove(&vol, D(m[m[i].parent].cnid), m[i].name, (uint32_t)m[i].len);
        if (e == HFSP_E_NOMEM || (e == HFSP_E_NOSPACE && nphoto)) return e;
        if (kids) { if (e != HFSP_E_NOTEMPTY) DIE("dossier plein supprime : %d", e); return 0; }
        if (e) return e;
        m[i].used = 0;
    } else if (w < 96) {                        /* renommer ou deplacer */
        int rep = (int)rnd(2), in = 0, c, kids = 0;
        i = pick(rnd(4) ? 0 : 1); if (!i) return 0;
        d = rnd(2) ? pick(1) : m[i].parent; l = mkname(n);
        if (!rnd(4)) { t = pick(-1); if (t) { d = m[t].parent; l = m[t].len; memcpy(n, m[t].name, sizeof(n)); } }
        for (c = d; c; c = m[c].parent) if (c == i) in = 1;
        t = find(d, n, l);
        e = fs_rename(&vol, D(m[m[i].parent].cnid), m[i].name, (uint32_t)m[i].len, D(m[d].cnid), n, (uint32_t)l, rep);
        if (e == HFSP_E_NOMEM || (e == HFSP_E_NOSPACE && nphoto)) return e;
        if (in) { if (e != HFSP_E_INVAL) DIE("dossier mis dans lui-meme : %d", e); return 0; }
        if (t >= 0 && t != i) {
            for (c = 1; c < nobj; c++) if (m[c].used && m[c].parent == t) kids++;
            if (!rep || m[t].dir != m[i].dir) { if (e != HFSP_E_EXIST) DIE("remplacement refuse attendu : %d", e); return 0; }
            if (kids) { if (e != HFSP_E_NOTEMPTY) DIE("remplacement d'un dossier plein : %d", e); return 0; }
            if (e) return e;
            m[t].used = 0;
        } else if (e) return e;
        m[i].parent = d; m[i].len = l; memcpy(m[i].name, n, sizeof(n));
    } else {
        i = pick(-1); if (!i) return 0;
        inf = at_(m[i].cnid, m[i].parent); inf.create = 125616288000000000ull; inf.modify = 126616288000000000ull; inf.locked = 0; inf.invisible = (uint8_t)rnd(2);
        e = fs_set_info(&vol, &inf, HFSP_SET_CREATE | HFSP_SET_MODIFY | HFSP_SET_HIDDEN);
    }
    return e;
}

/* Compare le volume v au modele : rend le nombre d'ecarts. partial : fichiers plus courts qu'attendu,
 * permis pour un seul (raccourcir ou supprimer un fichier tres morcele prend plusieurs validations). */
static int partial;
static int compare(struct fs_vol *v, const struct obj *o, int n, int say)
{
    int i, bad = 0, seen = 0, want = 0; partial = 0; uint8_t *b = malloc(65536);
    for (i = 1; i < n; i++) want += o[i].used;
    for (i = 0; i < n; i++) {
        struct fs_pos p; struct fs_info inf; uint16_t nm[HFSP_NAME_MAX], l; int e;
        if (!o[i].used) continue;
        if (o[i].dir) {
            memset(&p, 0, sizeof(p));
            while (!(e = fs_readdir(v, D(o[i].cnid), &p, nm, &l, &inf))) {
                if (i == 0 && l >= 8 && nm[0] == '.' && (nm[1] == 'j' || (nzone && nm[1] == 'b' && l == 18))) continue;
                seen++;
            }
            if (e != HFSP_E_END) { bad++; if (say) fprintf(stderr, "liste %d\n", e); }
        }
        if (!i && presser && nomem < 0 && (v->root.marked != o[0].mark || fs_marked(v, &v->root) != o[0].mark)) { bad++; if (say) fprintf(stderr, "marque de la racine\n"); }
        if (!i) continue;
        e = fs_lookup(v, D(o[o[i].parent].cnid), o[i].name, (uint32_t)o[i].len, &inf, nm, &l);
        if (e || inf.id != o[i].cnid || (inf.kind == HFSP_DIR) != o[i].dir || l != o[i].len || memcmp(nm, o[i].name, 2 * l) ||
            (!o[i].dir && inf.size > o[i].size)) { bad++; if (say) fprintf(stderr, "objet %d : %d\n", i, e); continue; }
        if (presser && nomem < 0 && (fs_marked(v, &inf) != o[i].mark || (!inf.compressed && inf.marked != o[i].mark))) { bad++; if (say) fprintf(stderr, "marque %d\n", i); }
        if (!o[i].dir) {
            struct fs_map map; uint64_t off = 0;
            if (inf.size != o[i].size) { partial++; if (say) fprintf(stderr, "taille %d : %llu au lieu de %llu\n", i, (unsigned long long)inf.size, (unsigned long long)o[i].size); }
            if (inf.compressed) {
                struct fs_pack *q; uint32_t k, c;
                if ((e = fs_pack_open(v, &inf, &q))) { bad++; if (say) fprintf(stderr, "compresse %d : %d\n", i, e); continue; }
                for (; off < inf.size; off += c) {
                    c = inf.size - off < 65536 ? (uint32_t)(inf.size - off) : 65536;
                    if ((e = fs_pack_read(v, q, off, b, c))) { bad++; if (say) fprintf(stderr, "compresse %d a %llu : %d\n", i, (unsigned long long)off, e); break; }
                    for (k = 0; k < c && b[k] == pat(o[i].seed, off + k); k++) {}
                    if (k < c) { bad++; if (say) fprintf(stderr, "contenu compresse %d a %llu\n", i, (unsigned long long)off + k); break; }
                }
                fs_pack_close(v, q); continue;
            }
            if ((e = fs_map_file(v, &inf, &map))) { bad++; continue; }
            while (off < inf.size) {
                uint64_t d, run; uint32_t k, c;
                if (fs_map_offset(v, &map, off, &d, &run)) { bad++; break; }
                c = run < 65536 ? (uint32_t)run : 65536; if (c > inf.size - off) c = (uint32_t)(inf.size - off);
                if (d == FS_HOLE) memset(b, 0, c); else rdd(v, &map, off, d, b, c);
                for (k = 0; k < c && b[k] == pat(o[i].seed, off + k); k++) {}
                if (k < c) { bad++; if (say) fprintf(stderr, "contenu %d a %llu\n", i, (unsigned long long)off + k); break; }
                off += c;
            }
            fs_map_free(v, &map);
        }
    }
    if (seen != want) { bad++; if (say) fprintf(stderr, "%d elements, %d attendus\n", seen, want); }
    free(b); return bad + (say ? partial : 0);
}

/* Ce qu'une coupure a laisse de cote est-il rendu des la premiere ecriture ? */
static int freed(void)
{
    static const uint16_t n[] = { 'q', 1, 'q' };
    struct fs_info i; const uint8_t *d; uint64_t s, st; uint8_t b[8]; uint32_t l;
    int e = fs_create(&vol, D(2), n, 3, 0, &i), k;
    if (!e) e = fs_remove(&vol, D(2), n, 3);
    if (e == HFSP_E_NOSPACE) return 1;
    if (e) return 0;
    if (vol.type != FS_APFS) return plain || hfsp_xattr(&vol.u.h, 2, "apfshfs.freeing", b, 8, &l) == HFSP_E_NOTFOUND;
    for (k = 0; k < 10; k++) {
        char t[] = "apfshfs.freeing.0"; t[16] = (char)('0' + k);
        if (apfs_xattr(&vol.u.a, &vol.u.a.fs[numero - 1], 2, t, &d, &s, &st) != HFSP_E_NOTFOUND) return 0;
    }
    return 1;
}

struct snap { size_t at; struct obj *o; int n; };      /* at : ecriture a partir de laquelle cet etat est acquis */
static struct snap *sn; static int nsn;
static struct obj *prev; static int nprev;
static void snap_of(const struct obj *o, int n)
{ sn = realloc(sn, (size_t)(nsn + 1) * sizeof(*sn)); sn[nsn].at = nw; sn[nsn].n = n; sn[nsn].o = malloc(sizeof(m[0]) * (size_t)n);
  memcpy(sn[nsn].o, o, sizeof(m[0]) * (size_t)n); nsn++; }
static void snap(void) { snap_of(m, nobj); }

static int erased, refused;
static int empty(uint64_t dir)
{
    struct fs_pos p; struct fs_info i; uint16_t n[HFSP_NAME_MAX], l; int e, skip = 0, k;
    for (;;) {
        memset(&p, 0, sizeof(p));
        for (k = 0, e = 0; k <= skip && !e; k++) e = fs_readdir(&vol, D(dir), &p, n, &l, &i);
        if (e == HFSP_E_END) return 0;
        if (e) return e;
        if (dir == 2 && l > 7 && n[0] == '.' && n[1] == 'j') { skip++; continue; }
        if (i.kind == HFSP_DIR && (e = empty(i.id))) return e;
        e = fs_remove(&vol, D(dir), n, l);
        if (e == HFSP_E_UNSUPPORTED || (e == HFSP_E_NOTEMPTY && refused)) { refused++; skip++; } else if (e) { fprintf(stderr, "suppression %llu : %d\n", (unsigned long long)i.id, e); return e; } else erased++;
    }
}

int main(int c, char **v)
{
    FILE *f; long ops_n, cuts, i; int e, fs = 0, oom = 0, close_ = 1; char p[300];
    if (c < 5 || !(f = fopen(v[1], "rb"))) return 2;
    fseeko(f, 0, SEEK_END); size = (uint64_t)ftello(f); rewind(f);
    disk = malloc(size); base0 = malloc(size); if (fread(disk, 1, size, f) != size) return 2; fclose(f); memcpy(base0, disk, size);
    rs = strtoull(v[2], NULL, 10) * 77777 + 5; ops_n = atol(v[3]); cuts = atol(v[4]); if (c > 5) close_ = atoi(v[5]);
    if (getenv("SECTEUR")) sec = (uint32_t)atoi(getenv("SECTEUR"));
    if (getenv("VOLUME")) numero = (uint32_t)atoi(getenv("VOLUME"));
    zones_lire(); presser = getenv("PRESSER") != NULL;
    if ((e = mount_())) DIE("montage %d", e);
    if ((e = fs_rw_begin(&vol, sec, 134435288000000000ull, 3600))) DIE("ouverture en ecriture %d", e);
    if (nzone) tenir();
    if (ops_n == 1) {                           /* un seul parcours, en supprimant ce qui est rendu ; et le nom du volume */
        static const uint16_t l[] = { 'N', 'o', 'u', 'v', 0xe9 };
        struct fs_pos p; struct fs_info i; uint16_t nm[HFSP_NAME_MAX], ln; int k = 0, d = 0;
        memset(&p, 0, sizeof(p));
        while (!(e = fs_readdir(&vol, D(2), &p, nm, &ln, &i))) { k++; if (i.kind == HFSP_FILE && !(nm[0] == '.' && nm[1] == 'j')) { if (fs_remove(&vol, D(2), nm, ln)) DIE("suppression"); d++; } }
        printf("parcours : %d, %d rendus, %d supprimes, nom %d, fermeture ", e, k, d, fs_set_label(&vol, l, 5));
        printf("%d\n", fs_rw_end(&vol)); fs_unmount(&vol);
        f = fopen(v[1], "r+b"); fwrite(disk, 1, size, f); fclose(f);
        return 0;
    }
    if (!ops_n) {                               /* tout supprimer */
        e = empty(HFSP_ROOT_CNID);
        if (!e) e = fs_rw_end(&vol);
        fs_unmount(&vol);
        printf("vidage : %d, %d elements supprimes, %d refuses\n", e, erased, refused);
        f = fopen(v[1], "r+b"); fwrite(disk, 1, size, f); fclose(f);
        return e != 0;
    }
    plain = vol.type == FS_HFSP && vol.u.h.plain; nobj = 1; m[0].used = 1; m[0].dir = 1; m[0].cnid = 2; m[0].mark = vol.root.marked;
    if (getenv("MORCEAUX")) { logging = 0; crumble(atoi(getenv("MORCEAUX"))); memcpy(base0, disk, size); }
    logging = cuts > 0; snap();
    if (getenv("MORCEAUX") && !presser) reunite();
    for (i = 0; i < ops_n; i++) {
        long before = nflush;
        if (getenv("CONVERTIR") && i == ops_n / 4) {
            struct apfs_seed g; uint8_t *q = (uint8_t *)&g; size_t k; const char *mdp = getenv("CONVERTIR"); int o;
            for (k = 0; k < sizeof(g); k++) q[k] = (uint8_t)rnd(256);
            if ((e = fs_sync(&vol))) DIE("validation %d", e);
            for (o = 1; o < nobj; o++) if (!m[o].dir) { uint64_t at, z; uint8_t b[512];
                for (at = 0; at + 512 <= m[o].size; at += 512) { for (z = 0; z < 512; z++) b[z] = pat(m[o].seed, at + z); keep_trace(b); } }
            qsort(trace, ntrace, 8, by);
            if (cuts) snap();
            if ((e = apfs_convert_start(&vol.u.a, &vol.u.a.fs[numero - 1], (const uint8_t *)mdp, (uint32_t)strlen(mdp), &g))) DIE("depart du chiffrement %d", e);
            if (cuts) snap();
            before = nflush;
        }
        if (getenv("CONVERTIR") && i > ops_n / 4 && vol.u.a.fs[numero - 1].mixed && rnd(2)) {
            e = conv(1 + (int)rnd(3));
            if (e < 0 && e != HFSP_E_NOSPACE) DIE("chiffrement %d", e);
            if (cuts && nflush != before) snap();
            before = nflush;
        }
        if (getenv("INSTANTANES") && i && !(i % (ops_n / (atoi(getenv("INSTANTANES")) + 1) + 1))) {
            char nom[20]; snprintf(nom, sizeof(nom), "photo%d", nphoto);
            e = instantane(&vol.u.a, &vol.u.a.fs[0], nom);
            if (e && e != HFSP_E_NOSPACE) DIE("instantane %d", e);
            if (!e && nphoto < 20) { photo[nphoto] = malloc(size); memcpy(photo[nphoto++], disk, size); }
            if (cuts) snap();
            before = nflush;
        }
        if (cuts) { if (!prev) prev = malloc(sizeof(m)); memcpy(prev, m, sizeof(m[0]) * (size_t)nobj); nprev = nobj; }
        if (getenv("MEMOIRE") && !rnd(3)) {
            nomem = rnd(12); e = op(); nomem = -1;
            if (e == HFSP_E_NOMEM) {            /* raccourcir en plusieurs etapes a pu commencer */
                int q; struct fs_info t;
                for (q = 1; q < nobj; q++) if (m[q].used && !m[q].dir && !get(q, &t) && t.size < m[q].size) m[q].size = t.size;
                oom++; continue;
            }
        } else e = op();
        if (e == HFSP_E_NOSPACE) fs++; else if (e) DIE("operation %ld : %d", i, e);
        if (cuts && !rnd(25)) { e = fs_sync(&vol); if (e) DIE("validation %d", e); }
        /* validation faite pendant l'operation : celui d'avant l'operation, celui d'apres, ou les deux */
        if (cuts && nflush != before) { snap_of(prev, nprev); snap(); if (fs_is_dirty(&vol)) sn[nsn - 1].at = SIZE_MAX; }     /* SIZE_MAX : peut-etre acquis */
        if (!rnd((uint32_t)(ops_n / 4 + 1)) && (e = compare(&vol, m, nobj, 1))) DIE("%d ecarts apres %ld operations", e, i);
    }
    if (oom) printf("%d operations annulees faute de memoire\n", oom);
    if ((e = compare(&vol, m, nobj, 1))) DIE("%d ecarts en fin", e);
    if (presser) printf("%ld compressions, %ld decompressions, %ld sans gain, %ld abandonnees, %ld faute de place, %ld marques\n", npress, nunpress, nogain, ndropped, npfull, nmarks);
    if (getenv("CONVERTIR")) {
        long early = nstep; int done = conv(1 << 24);
        if (done != 1) DIE("fin du chiffrement %d", done);
        if ((e = compare(&vol, m, nobj, 1))) DIE("%d ecarts apres chiffrement", e);
        printf("chiffre en %ld etapes, dont %ld entre les operations ; reste en clair : %ld\n", nstep, early, left_clear());
        if (left_clear()) DIE("reste en clair");
        if ((e = fs_sync(&vol))) DIE("validation %d", e);
        if (cuts) snap();
    }
    if (ngather) printf("%ld rassemblements, %ld utiles, %ld faute de place\n", ngather, nmoved, nfull);
    if (getenv("TRIM")) {
        uint64_t all, was = ntrim;
        if ((e = fs_trim(&vol, &all))) DIE("TRIM complet %d", e);
        printf("TRIM : %llu octets au fil des validations, puis %llu en une fois (libre : %llu)\n", (unsigned long long)was,
               (unsigned long long)all, (unsigned long long)vol.free_blocks * vol.block_size);
    }
    if (close_ && (e = fs_rw_end(&vol))) DIE("fermeture %d", e);
    if (cuts) snap();
    fs_unmount(&vol);
    if (mount_() || (close_ && (vol.unclean || vol.damaged)) || (close_ && compare(&vol, m, nobj, 1))) DIE("relecture");
    fs_unmount(&vol);
    for (i = 0, e = 0; i < nobj; i++) e += m[i].used;
    printf("%ld operations, %d elements, %d refus faute de place, %zu ecritures, %d validations\n", ops_n, e, fs, nw, nsn);
    f = fopen(v[1], "r+b"); fwrite(disk, 1, size, f); fclose(f);

    if (nphoto) {
        long seen = 0, bad = 0; int q;
        for (q = 0; q < nphoto; q++) { bad += instantane_intact(photo[q], disk, size, &seen); free(photo[q]); }
        printf("%d instantanes, %ld blocs gardes, %ld changes\n", nphoto, seen, bad);
        if (bad) DIE("instantane modifie");
    }
    /* coupures */
    logging = 0;
    { int bad = 0, resumed = 0, good = 0; long k; uint8_t *full = disk; disk = malloc(size);
      for (k = 0; k < cuts; k++) {
        size_t at = rnd((uint32_t)nw + 1), fl_ = at, j; int s, ok = 0; uint32_t mode = rnd(3);
        while (fl_ && wl[fl_ - 1].len) fl_--;
        memcpy(disk, base0, size);
        for (j = 0; j < fl_; j++) if (wl[j].len) memcpy(disk + wl[j].off, wl[j].d, wl[j].len);
        for (; j < at; j++) { uint32_t x; for (x = 0; x < wl[j].len; x += sec) if (mode == 0 || (mode == 1 ? rnd(2) : rnd(10) < 1)) memcpy(disk + wl[j].off + x, wl[j].d + x, sec); }
        for (s = nsn - 1; s > 0 && sn[s].at > at; s--) {}
        if (getenv("BRUT") && k < 12) { snprintf(p, sizeof(p), "%s.brut%ld", v[1], k); f = fopen(p, "wb"); fwrite(disk, 1, size, f); fclose(f); }
        e = mount_();
        if (e || vol.unclean || vol.damaged) { bad++; fprintf(stderr, "coupure %ld a %zu : montage %d, mal ferme %d, abime %d\n", k, at, e, vol.unclean, vol.damaged); if (!e) fs_unmount(&vol); continue; }
        /* Lecture seule d'abord : journal relu en memoire ; puis en ecriture. */
        { int r; for (r = 0; r < 2; r++) {
            int q, w = -1;
            if (r && (e = fs_rw_begin(&vol, sec, 134435288000000000ull, 3600))) { fprintf(stderr, "reprise %d\n", e); ok = 0; break; }
            if (r && presser && !freed()) { fprintf(stderr, "des blocs attendent encore\n"); ok = 0; break; }
            for (q = s; q < nsn && q <= s + 3; q++) if (!compare(&vol, sn[q].o, sn[q].n, 0) && partial <= 1) { w = q; break; }
            ok = w >= 0; good = w; if (!ok) break; } }
        if (!ok) { bad++; fprintf(stderr, "coupure %ld a %zu/%zu (validation %d) : etat inattendu\n", k, at, nw, s); for (int q = s; q < nsn && q <= s + 3; q++) { fprintf(stderr, "etat %d, acquis a %zu :\n", q, sn[q].at); compare(&vol, sn[q].o, sn[q].n, 1); } }
        if (ok && vol.type == FS_APFS && vol.u.a.fs[numero - 1].mixed) {
            e = conv(1 << 24); resumed++;
            if (e != 1 || compare(&vol, sn[good].o, sn[good].n, 0) || partial > 1 || left_clear()) { bad++; fprintf(stderr, "coupure %ld a %zu : reprise du chiffrement %d, reste en clair %ld\n", k, at, e, left_clear()); compare(&vol, sn[good].o, sn[good].n, 1); }
        }
        if ((e = fs_rw_end(&vol))) { bad++; fprintf(stderr, "fermeture %d\n", e); }
        fs_unmount(&vol);
        if (k < 12) { snprintf(p, sizeof(p), "%s.coup%ld", v[1], k); f = fopen(p, "wb"); fwrite(disk, 1, size, f); fclose(f); }
        if (bad > 5) break;
      }
      if (cuts) printf("%ld coupures, %d mauvaises\n", k, bad);
      if (resumed) printf("chiffrement repris %d fois\n", resumed);
      free(full); if (bad) return 1; }
    return 0;
}
