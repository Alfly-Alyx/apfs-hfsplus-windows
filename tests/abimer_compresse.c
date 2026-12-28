// SPDX-License-Identifier: GPL-2.0-only
/*
 * Fichiers compresses abimes, puis repares (core/pack_check.c), avec coupures pendant la reparation.
 *   abimer_compresse IMAGE GRAINE [COUPURES]      IMAGE : volume APFS ou HFS+ vide ; resultats : IMAGE.abime, IMAGE.rep, et IMAGE.txt
 * (nom, taille et somme Adler-32 de chaque fichier attendu apres reparation, pour l'essai Windows ; -1 : inconnu d'avance).
 * Chaque fichier subit un degat different ; le contenu attendu ensuite est connu, morceaux perdus compris.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/apfs_int.h"
#include "../core/fs_int.h"
#include "../core/pack.h"
#include "../core/pack_check.h"
#include "../core/apfs_check.h"
#include "../core/hfsp_check.h"
const char *__asan_default_options(void); const char *__asan_default_options(void) { return "detect_leaks=0"; }
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } while (0)
static uint8_t *d; static uint64_t sz; static int logging;
struct wr { uint64_t o; uint32_t n; uint8_t *d; }; static struct wr *wl; static size_t nw, cw;
static void add(uint64_t o, const void *b, uint32_t n)
{ if (!logging) return; if (nw == cw) { cw = cw ? cw * 2 : 4096; wl = realloc(wl, cw * sizeof *wl); } wl[nw].o = o; wl[nw].n = n; wl[nw].d = n ? malloc(n) : 0; if (n) memcpy(wl[nw].d, b, n); nw++; }
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > sz || n > sz - o) return HFSP_E_IO; memcpy(b, d + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o % 512 || n % 512 || o > sz || n > sz - o) DIE("ecriture invalide"); memcpy(d + o, b, n); add(o, b, n); return 0; }
static int fl(void *c) { (void)c; add(0, 0, 0); return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, 0 };
static int mute; static void say(void *c, const char *l) { (void)c; if (!mute) printf("  %s\n", l); }
static uint64_t rs; static uint32_t rnd(uint32_t n) { rs = rs * 6364136223846793005ull + 1442695040888963407ull; return n ? (uint32_t)((rs >> 33) % n) : 0; }
static struct fs_vol v;

enum { SAIN, MORCEAU, TABLE, NOMBRE, ENTETE, ATTRIBUT, MARQUE, TAILLE, METHODE, PETIT_MORCEAU, PETIT_MARQUE, PETIT_TAILLE, PETIT_ATTRIBUT, FAUSSE_MARQUE, DERNIER, TOUT, INCONNUE, N };
static const char *nom[N] = { "sain", "morceau", "table", "nombre", "entete", "attribut", "marque", "taille", "methode", "petit-morceau", "petit-marque", "petit-taille",
                              "petit-attribut", "fausse-marque", "dernier", "tout", "inconnue" };
#define TOURS 3
static struct { uint8_t *b; uint64_t size; int lost; } want[TOURS * N];
static uint32_t name_of(int k, uint16_t *n) { char t[40]; uint32_t i, l = (uint32_t)snprintf(t, sizeof(t), "%s%d", nom[k % N], k / N); for (i = 0; i < l; i++) n[i] = (uint8_t)t[i]; return l; }
static int get(int k, struct fs_info *i) { uint16_t n[40]; uint32_t l = name_of(k, n); return fs_lookup(&v, &v.root, n, l, i, NULL, NULL); }

static void put_le(uint8_t *p, uint64_t x, int n) { while (n--) { *p++ = (uint8_t)x; x >>= 8; } }
static uint64_t get_le(const uint8_t *p, int n) { uint64_t x = 0; while (n--) x = x << 8 | p[n]; return x; }
/* Un noeud d'APFS a une somme de controle. */
static void sum(uint64_t at) { if (v.type == FS_APFS) { uint8_t *b = d + at / v.block_size * v.block_size; put_le(b, ap_checksum(b, v.block_size), 8); } }
/* Tous les en-tetes "fpmc" de ce contenu, reconnu a sa taille. */
static int heads(uint64_t size, uint32_t from, uint64_t *at)
{ uint64_t p; int n = 0; for (p = from; p + 16 < sz; p++) if (d[p] == 'f' && !memcmp(d + p, "fpmc", 4) && get_le(d + p + 8, 8) == size && n < 64) at[n++] = p; return n; }

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
/* HFS+ : l'enregistrement du fichier, partout ou il se trouve. */
static void flag_hfsp(uint32_t cnid, int on)
{
    uint64_t p; int n = 0;
    for (p = 0; p + 248 < sz; p += 2) if (!d[p] && d[p + 1] == 2 && be32(d + p + 4) == 0 && be32(d + p + 8) == cnid && (d[p + 42] & 0xf0) == 0x80) {
        if (on) d[p + 41] |= 0x20; else d[p + 41] &= (uint8_t)~0x20;
        n++;
    }
    if (!n) DIE("enregistrement introuvable");
}
static int do_flag(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, int on)
{
    struct ap_tree t = ap_cat(f); struct ap_key w = { id, 0, NULL, K_INODE }, k; struct ap_rec r; uint8_t val[AP_INO_MAX], key[8]; uint32_t n; int e;
    e = ap_last_le(c, &t, &w, &r, &k); if (e || k.id != id || k.type != K_INODE) return e ? e : -99;
    n = r.vlen; memcpy(val, r.v, n); memcpy(key, r.k, 8);
    put_le(val + 68, on ? get_le(val + 68, 4) | 0x20 : get_le(val + 68, 4) & ~0x20ull, 4);
    return ap_put(c, &t, key, 8, val, n);
}

static void make(void)
{
    int k; uint32_t j;
    for (k = 0; k < TOURS * N; k++) {
        int m = k % N, small = m >= PETIT_MORCEAU && m <= PETIT_ATTRIBUT, done = 0, e;
        struct fs_info i; uint16_t n[40]; uint32_t l = name_of(k, n); struct fs_press *p; struct fs_map map; uint64_t at;
        uint64_t size = small ? 300 + rnd(2000) : 65536ull * (2 + rnd(5)) + 1 + rnd(65000);
        uint8_t *b = malloc(size + 65536);
        for (j = 0; j < size; j++) b[j] = (uint8_t)(rnd(3) || !j ? 'a' + rnd(9) : b[j - 1]);
        if (!small && rnd(2)) for (j = 65536; j < 131072; j++) b[j] = (uint8_t)rnd(256);        /* un morceau garde tel quel */
        want[k].b = b; want[k].size = size;
        if ((e = fs_create(&v, &v.root, n, l, 0, &i)) || (e = fs_reserve(&v, &i, size)) || (e = fs_map_file(&v, &i, &map))) DIE("creer %d", e);
        for (at = 0; at < size; ) { uint64_t dd, run; if (fs_map_offset(&v, &map, at, &dd, &run)) DIE("carte"); if (run > size - at) run = size - at; memcpy(d + dd, b + at, run); at += run; }
        fs_map_free(&v, &map);
        if ((e = fs_set_size(&v, &i, size, 0))) DIE("taille %d", e);
        if (m == FAUSSE_MARQUE) continue;
        if ((e = fs_press_begin(&v, &i, &p))) DIE("compresser %d", e);
        while (!e && !done) e = fs_press_step(&v, p, 100, &done);
        if (e || (e = fs_press_end(&v, p, &i))) DIE("compresser %s : %d", nom[m], e);
        if (m == MORCEAU && rnd(2)) {       /* aussi dans un dossier, par un second nom */
            uint16_t x[8] = { 'l', (uint16_t)('0' + k / N) }; if ((e = fs_link(&v, &v.root, n, l, &v.root, x, 2))) DIE("lien %d", e);
        }
    }
}

/* Octet at de la branche de ressources. */
static uint8_t *rsrc(const struct fs_info *i, uint64_t at)
{
    struct fs_map m; uint64_t size, dd, run; const uint8_t *x; int e = fs_rsrc_map(&v, i, &m, &size, &x);
    if (e || fs_map_offset(&v, &m, at, &dd, &run)) DIE("ressources %d", e);
    fs_map_free(&v, &m); return d + dd;
}
static void lose(int k, uint32_t c)
{ uint64_t at = 65536ull * c, n = want[k].size - at < 65536 ? want[k].size - at : 65536; memset(want[k].b + at, 0, n); want[k].lost++; }

static int damage(void)
{
    int k, bad = 0, e;
    for (k = 0; k < TOURS * N; k++) {
        int m = k % N; struct fs_info i; uint64_t at[64]; int n, q; uint32_t chunks = (uint32_t)((want[k].size + 65535) / 65536), c, j;
        if ((e = get(k, &i))) DIE("retrouver %d", e);
        n = m == FAUSSE_MARQUE ? 0 : heads(want[k].size, 0, at);
        if (m != FAUSSE_MARQUE && m != ATTRIBUT && m != PETIT_ATTRIBUT && !n) DIE("en-tete introuvable");
        if (m != SAIN && m != INCONNUE) bad++;
        switch (m) {
        case MORCEAU: do c = rnd(chunks - 1); while (*rsrc(&i, be32(rsrc(&i, 0)) + 4 + (uint32_t)get_le(rsrc(&i, 0x108 + 8 * c), 4)) != 0x78);     /* tel quel : pas de somme */
             *rsrc(&i, be32(rsrc(&i, 0)) + 4 + (uint32_t)get_le(rsrc(&i, 0x108 + 8 * c), 4) + 9 + rnd(500)) ^= 0x55;
            lose(k, c); break;
        case TABLE: for (j = 0; j < 8 * chunks; j++) *rsrc(&i, 0x108 + j) = 0; break;
        case NOMBRE: put_le(rsrc(&i, 0x104), 1, 4); break;
        case ENTETE: for (j = 0; j < 16; j++) *rsrc(&i, j) = (uint8_t)rnd(256); break;
        case METHODE: for (q = 0; q < n; q++) { d[at[q] + 4] = 3; sum(at[q]); } break;
        case INCONNUE: if (!getenv("SANS_INCONNUE")) for (q = 0; q < n; q++) { d[at[q] + 4] = 5; sum(at[q]); } break;
        case TAILLE: case PETIT_TAILLE: for (q = 0; q < n; q++) { put_le(d + at[q] + 8, want[k].size + 17, 8); sum(at[q]); } break;
        case PETIT_MORCEAU: for (q = 0; q < n; q++) { d[at[q] + 40] ^= 0x18; d[at[q] + 60] ^= 0x81; sum(at[q]); } want[k].size = 0; break;
        case DERNIER: *rsrc(&i, be32(rsrc(&i, 0)) + 4 + (uint32_t)get_le(rsrc(&i, 0x108 + 8 * (chunks - 1)), 4) + 5) ^= 0xff; lose(k, chunks - 1); break;
        case TOUT: for (j = 0; j < i.size && j < 8000; j++) *rsrc(&i, j) = (uint8_t)rnd(256);
            want[k].lost = -1; break;           /* ce qui en reste depend du hasard : seulement plus d'erreur a la relecture */
        default: break;
        }
    }
    return bad;
}
/* Ces degats passent par le moteur, avant les autres. */
static void damage_first(void)
{
    int k, e;
    for (k = 0; k < TOURS * N; k++) {
        int m = k % N; struct fs_info i;
        if (m != ATTRIBUT && m != PETIT_ATTRIBUT && m != MARQUE && m != PETIT_MARQUE && m != FAUSSE_MARQUE) continue;
        if ((e = get(k, &i))) DIE("retrouver %d", e);
        if (m == ATTRIBUT || m == PETIT_ATTRIBUT) {
            e = v.type == FS_APFS ? apfs_mark(&v.u.a, &v.u.a.fs[0], i.id, "com.apple.decmpfs", 0) : hfsp_mark(&v.u.h, (uint32_t)i.parent, (uint32_t)i.id, "com.apple.decmpfs", 0);
            if (e) DIE("oter l'attribut %d", e);
            if (m == PETIT_ATTRIBUT) want[k].size = 0;
        } else if (v.type == FS_APFS) {
            AP_RUN(&v.u.a, e, do_flag(&v.u.a, &v.u.a.fs[0], i.id, m == FAUSSE_MARQUE)); if (e) DIE("marque %d", e);
        }
    }
}
static void damage_flags(void)
{
    int k; struct fs_info i;
    if (v.type == FS_HFSP) for (k = 0; k < TOURS * N; k++) if (k % N == MARQUE || k % N == PETIT_MARQUE || k % N == FAUSSE_MARQUE) { if (get(k, &i)) DIE("retrouver"); flag_hfsp((uint32_t)i.id, k % N == FAUSSE_MARQUE); }
}

static int trees(int repair)
{
    if (v.type == FS_APFS) { struct apfs_check r = { 0 }; r.sector = 512; r.now = 1800000000000000000ll; r.say = say; r.repair = repair; int e = apfs_check(&ops, 0, sz, &r); return e ? e : (int)r.left; }
    else { struct hfsp_check r = { 0 }; r.sector = 512; r.now_gmt = r.now_local = 3900000000u; r.say = say; r.repair = repair; int e = hfsp_check(&ops, 0, sz, &r); return e ? e : (int)r.left; }
}
static int packs(int repair, struct pack_check *r)
{ memset(r, 0, sizeof(*r)); r->repair = repair; r->sector = 512; r->gmt = 134435288000000000ull; r->say = say; return pack_check(&ops, 0, sz, r); }

static int verify(int show)
{
    int k, bad = 0, e;
    static uint8_t b[1 << 20];
    if ((e = fs_mount(&v, &ops, 0, sz))) { printf("remontage %d\n", e); return 1; }
    for (k = 0; k < TOURS * N; k++) {
        struct fs_info i; struct fs_pack *p; struct fs_map m; uint64_t at = 0; int m_ = k % N;
        if ((e = get(k, &i))) { bad++; if (show) printf("%s : absent %d\n", nom[m_], e); continue; }
        if (m_ == INCONNUE && !getenv("SANS_INCONNUE")) { if (fs_pack_open(&v, &i, &p) != HFSP_E_UNSUPPORTED) { bad++; if (show) printf("inconnue : changee\n"); } continue; }
        if (want[k].lost >= 0 && i.size != want[k].size) { bad++; if (show) printf("%s : taille %llu au lieu de %llu\n", nom[m_], (unsigned long long)i.size, (unsigned long long)want[k].size); continue; }
        if (i.size > sizeof(b)) { bad++; continue; }
        if (i.compressed) { e = fs_pack_open(&v, &i, &p); if (!e) { e = fs_pack_read(&v, p, 0, b, (uint32_t)i.size); fs_pack_close(&v, p); } }
        else { e = fs_map_file(&v, &i, &m); while (!e && at < i.size) { uint64_t dd, run; e = fs_map_offset(&v, &m, at, &dd, &run); if (run > i.size - at) run = i.size - at; if (!e) memcpy(b + at, d + dd, run); at += run; } if (!e) fs_map_free(&v, &m); }
        if (e || (want[k].lost >= 0 && memcmp(b, want[k].b, i.size))) { bad++; if (show) printf("%s : contenu faux (%d)\n", nom[m_], e); }
    }
    fs_unmount(&v);
    return bad;
}

int main(int a, char **g)
{
    FILE *f = fopen(g[1], "rb"); struct pack_check r; int e, bad, i, cuts = a > 3 ? atoi(g[3]) : 0, badc = 0; uint8_t *b0; char n[300]; size_t j;
    fseek(f, 0, SEEK_END); sz = (uint64_t)ftell(f); rewind(f); d = malloc(sz); b0 = malloc(sz); if (fread(d, 1, sz, f) != sz) return 9;
    fclose(f); rs = strtoull(g[2], 0, 10) * 7919 + 3;
    if ((e = fs_mount(&v, &ops, 0, sz)) || (e = fs_rw_begin(&v, 512, 134435288000000000ull, 0))) DIE("montage %d", e);
    make(); damage_first();
    if ((e = fs_rw_end(&v))) DIE("fermeture %d", e);
    fs_unmount(&v);
    if ((e = fs_mount(&v, &ops, 0, sz))) DIE("remontage %d", e);
    if ((e = trees(0))) printf("arbres sans degat : %d\n", e);
    bad = damage(); damage_flags(); fs_unmount(&v);
    memcpy(b0, d, sz);
    snprintf(n, sizeof(n), "%s.abime", g[1]); f = fopen(n, "wb"); fwrite(d, 1, sz, f); fclose(f);
    snprintf(n, sizeof(n), "%s.txt", g[1]); f = fopen(n, "wb");
    for (i = 0; i < TOURS * N; i++) {
        uint32_t x = 1, y = 0; uint64_t q;
        for (q = 0; q < want[i].size; q++) { x = (x + want[i].b[q]) % 65521; y = (y + x) % 65521; }
        fprintf(f, "%s%d %lld %u\n", nom[i % N], i / N, i % N == INCONNUE || want[i].lost < 0 ? -1ll : (long long)want[i].size, y << 16 | x);
    }
    fclose(f);
    if (v.type == FS_APFS) { printf("arbres : %d\n", trees(0)); logging = 1; mute = 1; if ((e = trees(1))) DIE("arbres %d", e); mute = 0; logging = 0; }
    else if ((e = trees(0))) DIE("arbres avant : %d", e);
    { uint8_t *b1 = malloc(sz); memcpy(b1, d, sz); mute = getenv("DIRE") == NULL;
    e = packs(0, &r); printf("controle : e=%d trouve %u sur %d, reste %u, %u lus\n", e, r.found, bad, r.left, r.files);
    if (e || (v.type == FS_HFSP && (int)r.found != bad) || memcmp(b1, d, sz)) return 1;
    free(b1); }
    logging = 1; mute = getenv("DIRE") == NULL;
    e = packs(1, &r); printf("reparation : e=%d trouve %u reste %u\n", e, r.found, r.left); logging = 0; mute = 0;
    if (e || r.left) return 1;
    snprintf(n, sizeof(n), "%s.rep", g[1]); f = fopen(n, "wb"); fwrite(d, 1, sz, f); fclose(f);
    if ((e = trees(0))) { printf("arbres apres : %d\n", e); return 1; }
    if ((e = verify(1))) return 1;
    e = packs(0, &r); if (e || r.found) { printf("second controle : e=%d trouve %u\n", e, r.found); return 1; }
    mute = 1;
    for (i = 0; i < cuts; i++) {
        size_t cut = rnd((uint32_t)nw), s = cut; uint32_t q;
        memcpy(d, b0, sz);
        while (s && wl[s - 1].n) s--;
        for (j = 0; j < s; j++) if (wl[j].n) memcpy(d + wl[j].o, wl[j].d, wl[j].n);
        for (; j <= cut; j++) for (q = 0; q < wl[j].n; q += 512) if (rnd(2)) memcpy(d + wl[j].o + q, wl[j].d + q, 512);
        if ((e = trees(1)) || (e = packs(1, &r)) || (e = (int)r.left) || (e = trees(0)) || (e = verify(1))) { badc++; printf("COUPURE %zu/%zu : %d\n", cut, nw, e); }
    }
    printf("%d coupures, %d mauvaises\n", cuts, badc);
    return badc != 0;
}
