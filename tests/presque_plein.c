// SPDX-License-Identifier: GPL-2.0-only
/* Chiffrement d'un volume APFS existant presque plein : presque_plein IMAGE LIBRES
 * Remplit l'image, en memoire, jusqu'a ce qu'il reste LIBRES blocs, puis chiffre. Le manque de place doit etre une erreur propre : volume
 * sain, contenu exact, remontage possible, et la suite reprend une fois un fichier supprime. Ecrit le resultat dans IMAGE.fin. */
#include "../core/fs.h"
#include "../core/apfs_int.h"
#include "../core/apfs_newkey.h"
#include <stdio.h>
#include <stdlib.h>
#define DIE(...) do { printf(__VA_ARGS__); printf("\n"); exit(1); } while (0)
#define NF 4000
static uint8_t *disk; static uint64_t size; static struct fs_vol v; static int nf, gone;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o + n > size) return HFSP_E_IO; memcpy(b, disk + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o + n > size) return HFSP_E_IO; memcpy(disk + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, NULL };
static uint32_t name(int k, uint16_t *n) { char t[16]; uint32_t i, l = (uint32_t)snprintf(t, sizeof(t), "f%d", k); for (i = 0; i < l; i++) n[i] = (uint8_t)t[i]; return l; }
static uint32_t len_of(int k) { return 4096u * (1 + (uint32_t)(k * 37 % 60)); }
static void fill(int k, uint64_t at, uint8_t *b) { int i; for (i = 0; i < 512; i++) b[i] = (uint8_t)(i < 16 ? 0xC5 : (at / 512 * 7 + (uint64_t)k * 131 + (uint64_t)i * (uint64_t)(k + 3)) & 255); }
static void check(const char *when)
{
    int k; uint16_t n[16]; struct fs_info i; struct fs_map m; uint8_t s[512], w[512]; uint64_t at, d, run, u;
    for (k = gone; k < nf; k++) {
        if (fs_lookup(&v, &v.root, n, name(k, n), &i, NULL, NULL) || i.size != len_of(k) || fs_map_file(&v, &i, &m)) DIE("%s : fichier %d", when, k);
        for (at = 0; at < i.size; at += 512) {
            const struct xts_key *key;
            if (fs_map_offset(&v, &m, at, &d, &run) || rd(NULL, d, s, 512)) DIE("%s : carte %d", when, k);
            key = fs_map_key(&v, &m, at, &u); if (key) xts_decrypt(key, u, s, 512);
            fill(k, at, w); if (memcmp(s, w, 512)) DIE("%s : contenu %d a %llu", when, k, (unsigned long long)at);
        }
        fs_map_free(&v, &m);
    }
}
static long clear(void) { uint64_t o; long c = 0; int i; for (o = 0; o < size; o += 512) { for (i = 0; i < 16 && disk[o + i] == 0xC5; i++) {} c += i == 16; } return c; }
int main(int c, char **a)
{
    FILE *f; int e, done = 0, full = 0, tries = 0; uint16_t n[16]; struct apfs_seed g; char p[512]; long steps = 0;
    uint64_t keep = c > 2 ? strtoull(a[2], NULL, 10) : 0;
    if (c < 3 || !(f = fopen(a[1], "rb"))) return 2;
    fseek(f, 0, SEEK_END); size = (uint64_t)ftell(f); rewind(f); disk = malloc(size); if (fread(disk, 1, size, f) != size) return 2; fclose(f);
    if ((e = fs_mount(&v, &ops, NULL, size)) || (e = fs_rw_begin(&v, 512, 134435288000000000ull, 0))) DIE("montage %d", e);
    while (nf < NF && !full) {
        struct fs_info i; struct fs_map m; uint64_t at, d, run; uint8_t s[512];
        if (v.u.a.w->free < keep + len_of(nf) / 4096 + 8) break;
        if ((e = fs_create(&v, &v.root, n, name(nf, n), 0, &i))) { if (e != HFSP_E_NOSPACE) DIE("creer %d", e); break; }
        e = fs_reserve(&v, &i, len_of(nf)); if (!e) e = fs_set_size(&v, &i, len_of(nf), 1);
        if (e == HFSP_E_NOSPACE) { full = 1; if ((e = fs_remove(&v, &v.root, n, name(nf, n)))) DIE("retirer %d", e); break; }
        if (e || (e = fs_map_file(&v, &i, &m))) DIE("taille %d", e);
        for (at = 0; at < i.size; at += 512) { if (fs_map_offset(&v, &m, at, &d, &run)) DIE("carte"); fill(nf, at, s); wt(NULL, d, s, 512); }
        fs_map_free(&v, &m); nf++;
    }
    if ((e = fs_sync(&v))) DIE("valider %d", e);
    check("avant"); printf("%d fichiers, %llu blocs libres ; ", nf, (unsigned long long)v.u.a.w->free);
    memset(&g, 0x5a, sizeof(g)); ((uint8_t *)&g)[3] = 9;
    e = fs_convert_start(&v, 1, (const uint8_t *)"mdp", 3, &g);
    if (e == HFSP_E_NOSPACE) { check("refuse au depart"); if ((e = fs_rw_end(&v))) DIE("fin %d", e); fs_unmount(&v); printf("refuse au depart, faute de place, volume intact\n"); return 0; }
    if (e) DIE("depart %d", e);
    while (!done) {
        e = fs_convert_step(&v, 1, NULL, &done); steps++;
        if (!e) { if (steps > 1000000) DIE("sans fin"); continue; }
        if (e != HFSP_E_NOSPACE) DIE("etape %d", e);
        check("faute de place");
        if (++tries > 40 || gone >= nf) DIE("jamais assez de place");
        if ((e = fs_rw_end(&v))) DIE("fermer %d", e);           /* remonte, comme apres un debranchement */
        fs_unmount(&v);
        if ((e = fs_mount(&v, &ops, NULL, size)) || (e = fs_unlock(&v, 1, (const uint8_t *)"mdp", 3)) || (e = fs_rw_begin(&v, 512, 134435288000000000ull, 0))) DIE("remontage %d", e);
        check("remonte");
        e = fs_remove(&v, &v.root, n, name(gone, n)); if (e) DIE("supprimer faute de place %d", e);
        gone++; if ((e = fs_sync(&v))) DIE("valider %d", e);
    }
    check("fini"); if ((e = fs_rw_end(&v))) DIE("fin %d", e);
    fs_unmount(&v);
    if (clear()) DIE("reste en clair %ld", clear());
    snprintf(p, sizeof(p), "%s.fin", a[1]); if ((f = fopen(p, "wb"))) { fwrite(disk, 1, size, f); fclose(f); }
    printf("chiffre en %ld etapes, %d fichiers supprimes pour finir\n", steps, gone);
    return 0;
}
