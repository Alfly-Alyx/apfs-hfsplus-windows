// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clones, fichiers a trous et liens physiques d'une image APFS faite ailleurs (linux-apfs-rw, macOS) :
 * ecrire, raccourcir, rassembler ou supprimer l'un ne doit rien changer aux autres.
 * clones IMAGE GRAINE OPERATIONS ; l'image est reecrite, a verifier ensuite par apfsck.
 * CONVERTIR=motdepasse : chiffre le volume en route ; les blocs communs a des clones doivent le rester.
 * INSTANTANES=n dans l'environnement : prend n instantanes en route et controle qu'aucun de leurs blocs ne change.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"
#include "../core/apfs_newkey.h"
#include "instantane.h"
static uint8_t *disk; static uint64_t size, rs;
static uint32_t rnd(uint32_t n) { rs = rs * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(rs >> 33) % n; }
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(b, disk + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(disk + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void ds(void *c, const struct hfsp_span *s, uint32_t n) { (void)c; for (; n--; s++) memset(disk + s->off, 0xa5, s->len); }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, ds };
static struct fs_vol v;
static uint8_t *photo[20]; static int nphoto;
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)

/* Noms ; les liens physiques partagent un contenu. */
static struct name { uint16_t n[64]; uint32_t len; struct fs_info dir; int body; int used; } nm[600]; static int nn;
static struct body { uint64_t id, size; uint8_t *d; int links; } bd[600]; static int nb;

static int look(int k, struct fs_info *i) { return fs_lookup(&v, &nm[k].dir, nm[k].n, nm[k].len, i, NULL, NULL); }
static uint8_t *content(const struct fs_info *i)
{
    struct fs_map m; uint64_t at = 0; uint8_t *b = calloc(1, i->size + 1); int e = fs_map_file(&v, i, &m);
    if (e) DIE("carte %d", e);
    while (at < i->size) { uint64_t d, run; if ((e = fs_map_offset(&v, &m, at, &d, &run))) DIE("carte %d", e);
        if (run > i->size - at) run = i->size - at;
        if (d != FS_HOLE) {
            uint64_t unit; const struct xts_key *key = fs_map_key(&v, &m, at, &unit); uint32_t whole = (uint32_t)((run + 511) & ~511ull); uint8_t *t = malloc(whole);
            rd(NULL, d, t, whole); if (key) xts_decrypt(key, unit, t, whole);
            memcpy(b + at, t, run); free(t);
        }
        at += run; }
    fs_map_free(&v, &m); return b;
}
static void scan(const struct fs_info *dir)
{
    struct fs_pos p; struct fs_info i; uint16_t n[HFSP_NAME_MAX], l; int e, b;
    memset(&p, 0, sizeof(p));
    while (!(e = fs_readdir(&v, dir, &p, n, &l, &i))) {
        if (i.link) continue;
        if (i.kind == HFSP_DIR) { scan(&i); continue; }
        for (b = 0; b < nb && bd[b].id != i.id; b++) {}
        if (b == nb) { bd[nb].id = i.id; bd[nb].size = i.size; bd[nb++].d = content(&i); }
        bd[b].links++;
        nm[nn].len = l; memcpy(nm[nn].n, n, 2 * l); nm[nn].dir = *dir; nm[nn].used = 1; nm[nn++].body = b;
    }
    if (e != HFSP_E_END) DIE("liste %d", e);
}
static void check(const char *when)
{
    int k; struct fs_info i; uint8_t *b;
    for (k = 0; k < nn; k++) {
        int e = look(k, &i);
        if (!nm[k].used) { if (e != HFSP_E_NOTFOUND) DIE("%s : nom %d encore la", when, k); continue; }
        if (e || i.id != bd[nm[k].body].id || i.size != bd[nm[k].body].size) DIE("%s : nom %d : %d", when, k, e);
        b = content(&i);
        if (memcmp(b, bd[nm[k].body].d, i.size)) DIE("%s : contenu du nom %d", when, k);
        free(b);
    }
}
int main(int c, char **a)
{
    FILE *f; int e, k; long n, i; long own = 0, kept = 0, moved = 0, cut = 0, gone = 0, steps = 0;
    const char *convertir = getenv("CONVERTIR"); uint64_t before = 0;
    if (c < 4 || !(f = fopen(a[1], "rb"))) return 2;
    fseek(f, 0, SEEK_END); size = (uint64_t)ftell(f); rewind(f); disk = malloc(size); if (fread(disk, 1, size, f) != size) return 2; fclose(f);
    rs = strtoull(a[2], NULL, 10) * 7919; n = atol(a[3]);
    if ((e = fs_mount(&v, &ops, NULL, size))) DIE("montage %d", e);
    scan(&v.root); check("avant"); printf("%d noms, %d contenus\n", nn, nb);
    if ((e = fs_rw_begin(&v, 512, 134435288000000000ull, 0))) { printf("lecture seule : %d\n", e); return 0; }
    for (i = 0; i < n; i++) {
        struct fs_info inf; struct body *b; uint32_t w = rnd(100);
        if (getenv("INSTANTANES") && !(i % (n / (atoi(getenv("INSTANTANES")) + 1) + 1)) && nphoto < 20) {
            char nom[20]; snprintf(nom, sizeof(nom), "photo%d", nphoto);
            e = instantane(&v.u.a, &v.u.a.fs[0], nom); if (e && e != HFSP_E_NOSPACE) DIE("instantane %d", e);
            if (!e) { photo[nphoto] = malloc(size); memcpy(photo[nphoto++], disk, size); }
        }
        if (convertir && i == n / 4) {
            struct apfs_seed g; uint8_t *q = (uint8_t *)&g; size_t z; for (z = 0; z < sizeof(g); z++) q[z] = (uint8_t)rnd(256);
            if ((e = apfs_convert_start(&v.u.a, &v.u.a.fs[0], (const uint8_t *)convertir, (uint32_t)strlen(convertir), &g))) DIE("depart du chiffrement %d", e);
            before = v.u.a.fs[0].s.used;
        }
        if (convertir && i >= n / 4 && v.u.a.fs[0].mixed && rnd(2)) { int done; e = apfs_convert_step(&v.u.a, &v.u.a.fs[0], NULL, &done); if (e && e != HFSP_E_NOSPACE) DIE("chiffrement %d", e); steps++; }
        k = (int)rnd((uint32_t)nn); if (!nm[k].used) continue;
        b = &bd[nm[k].body]; if ((e = look(k, &inf))) DIE("nom %d", e);
        if (w < 60 && b->size) {
            uint64_t from = rnd((uint32_t)b->size) & ~511ull, len = 512 * (1 + rnd(60)), at; struct fs_map m;
            if (from + len > inf.alloc) len = inf.alloc - from;
            e = fs_own(&v, &inf, from, from + len); if (e == HFSP_E_NOSPACE) continue; if (e) DIE("fs_own %d", e);
            if ((e = fs_map_file(&v, &inf, &m))) DIE("carte %d", e);
            for (at = from; at < from + len; at += 512) { uint64_t d, run; int q; uint8_t s[512];
                if ((e = fs_map_offset(&v, &m, at, &d, &run)) || d == FS_HOLE) DIE("trou apres fs_own : %d", e);
                for (q = 0; q < 512; q++) { s[q] = (uint8_t)rnd(256); if (at + (uint64_t)q < b->size) b->d[at + (uint64_t)q] = s[q]; }
                { uint64_t unit; const struct xts_key *key = fs_map_key(&v, &m, at, &unit); if (key) xts_encrypt(key, unit, s, 512); }
                wt(NULL, d, s, 512); }
            fs_map_free(&v, &m); own++;
        } else if (w < 85) {
            struct hfsp_gather g; memset(&g, 0, sizeof(g));
            while (!g.done && !(e = fs_gather(&v, &inf, &g))) {}
            if (e == HFSP_E_UNSUPPORTED) kept++; else if (!e) moved++; else if (e != HFSP_E_NOSPACE) DIE("rassembler %d", e);
        } else if (w < 92 && b->size > 100000) {
            uint64_t to = b->size - rnd(60000); e = fs_set_size(&v, &inf, to, 0); if (e) DIE("raccourcir %d", e); b->size = to; cut++;
        } else if (w > 97) {
            e = fs_remove(&v, &nm[k].dir, nm[k].n, nm[k].len); if (e) DIE("supprimer %d", e); nm[k].used = 0; b->links--; gone++;
        }
        if (!rnd(6) && (e = fs_sync(&v))) DIE("validation %d", e);
        if (!rnd(10)) check("pendant");
    }
    if (convertir) {
        int done = 0; long early = steps;
        while (!done) { if ((e = apfs_convert_step(&v.u.a, &v.u.a.fs[0], NULL, &done))) DIE("chiffrement %d", e); steps++; }
        printf("chiffre en %ld etapes, dont %ld entre les operations ; blocs du volume : %llu au depart, %llu a la fin\n", steps, early, (unsigned long long)before, (unsigned long long)v.u.a.fs[0].s.used);
    }
    check("fin"); if ((e = fs_rw_end(&v))) DIE("fermeture %d", e); fs_unmount(&v);
    if ((e = fs_mount(&v, &ops, NULL, size))) DIE("remontage %d", e);
    if (convertir && (e = fs_unlock(&v, 1, (const uint8_t *)convertir, (uint32_t)strlen(convertir)))) DIE("cle %d", e);
    for (k = 0; k < nn; k++) { nm[k].dir.root = 0; } check("apres"); fs_unmount(&v);
    if (nphoto) {
        long bad = 0, seen = 0; int q;
        for (q = 0; q < nphoto; q++) { bad += instantane_intact(photo[q], disk, size, &seen); free(photo[q]); }
        printf("%d instantanes, %ld blocs gardes, %ld changes\n", nphoto, seen, bad); if (bad) DIE("instantane modifie");
    }
    printf("%ld ecritures, %ld rassembles, %ld laisses en place (clones, trous), %ld raccourcis, %ld supprimes : OK\n", own, moved, kept, cut, gone);
    f = fopen(a[1], "r+b"); fwrite(disk, 1, size, f); fclose(f);
    return 0;
}
