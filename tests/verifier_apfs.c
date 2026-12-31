// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verification et reparation APFS sur une image, et coupures pendant la reparation.
 *   verifier_apfs IMAGE [r [COUPURES [GRAINE]]]        meme emploi que verifier_image
 * ZONES (zones.h) : comme sous BitLocker ; sans le fichier qui prend ces zones, la reparation est refusee (code 4).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/apfs_check.h"
#include "zones.h"
const char *__asan_default_options(void); const char *__asan_default_options(void) { return "detect_leaks=0"; }
static const struct apfs_check_key *keys; static uint32_t nkeys;
static uint8_t *d; static uint64_t sz, wrote; static int rep;
struct wr { uint64_t o; uint32_t n; uint8_t *d; }; static struct wr *wl; static size_t nw, cw;
static void add(uint64_t o, const void *b, uint32_t n)
{ if (nw == cw) { cw = cw ? cw * 2 : 4096; wl = realloc(wl, cw * sizeof *wl); } wl[nw].o = o; wl[nw].n = n; wl[nw].d = n ? malloc(n) : 0; if (n) memcpy(wl[nw].d, b, n); nw++; }
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > sz || n > sz - o) return HFSP_E_IO; memcpy(b, d + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n)
{ (void)c; if (!rep || o % 512 || n % 512 || o > sz || n > sz - o) { printf("ECRITURE INVALIDE\n"); exit(3); } zones_hors(o, n, "reparation"); memcpy(d + o, b, n); add(o, b, n); wrote += n; return 0; }
static int fl(void *c) { (void)c; add(0, 0, 0); return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, 0 };
static void say(void *c, const char *l) { if (!c) printf("  %s\n", l); }
int main(int a, char **v)
{
    struct apfs_check r = { 0 };
    FILE *f = fopen(v[1], "rb");
    int e, i, k = a > 3 ? atoi(v[3]) : 0, badc = 0;
    uint8_t *b0; char n[300];
    fseek(f, 0, SEEK_END); sz = ftell(f); rewind(f); d = malloc(sz); b0 = malloc(sz);
    if (fread(d, 1, sz, f) != sz) return 9;
    fclose(f); memcpy(b0, d, sz);
    zones_lire();
    if (getenv("CLE")) {            /* CLE=mot de passe : le volume chiffre est controle et repare aussi */
        static struct apfs_check_key ring[100]; static struct apfs_ct c; uint32_t j;
        if (!apfs_mount(&c, &ops, 0, sz)) {
            for (j = 0; j < c.nfs; j++)
                if (!apfs_find_key(&c, &c.fs[j], (const uint8_t *)getenv("CLE"), (uint32_t)strlen(getenv("CLE")), ring[r.nkeys].key)) memcpy(ring[r.nkeys++].volume, c.fs[j].uuid, 16);
            apfs_unmount(&c);
        } else {
            struct apfs_ct *o = apfs_check_open(&ops, 0, sz);        /* trop abime pour etre monte : comme l'utilitaire */
            for (j = 0; o && j < o->nfs; j++)
                if (!apfs_find_key(o, &o->fs[j], (const uint8_t *)getenv("CLE"), (uint32_t)strlen(getenv("CLE")), ring[r.nkeys].key)) memcpy(ring[r.nkeys++].volume, o->fs[j].uuid, 16);
            apfs_check_close(o);
        }
        keys = ring; nkeys = r.nkeys; printf("  %u cles\n", nkeys);
        if (getenv("FAUSSE")) for (j = 0; j < nkeys; j++) ring[j].key[3] ^= 1;
    }
    r.keys = keys; r.nkeys = nkeys;
    rep = a > 2 && v[2][0] == 'r'; r.repair = rep; r.sector = 512; r.now = 1800000000000000000ll; r.say = say;
    if (nzone && rep && zones_tenues(&ops, sz, getenv("CLE"))) {        /* illisible avant : essai en memoire, comme l'utilitaire */
        r.say_ctx = d; e = apfs_check(&ops, 0, sz, &r);
        if (e || (e = zones_tenues(&ops, sz, getenv("CLE")))) { printf("refus, zones non tenues : %d\n", e); return 4; }
        printf("  essai en memoire\n"); memcpy(d, b0, sz); nw = 0; wrote = 0;
        memset(&r, 0, sizeof r); r.keys = keys; r.nkeys = nkeys; r.repair = 1; r.sector = 512; r.now = 1800000000000000000ll; r.say = say;
    }
    e = apfs_check(&ops, 0, sz, &r);
    printf("%s : e=%d trouve %u reste %u ; %u fichiers %u dossiers ; %llu ecrits\n", v[1], e, r.found, r.left, r.files, r.folders, (unsigned long long)wrote);
    if (nzone && rep && !e && (i = zones_tenues(&ops, sz, getenv("CLE")))) { printf("ZONES PERDUES %d\n", i); return 5; }
    if (rep) { snprintf(n, 300, "%s.rep", v[1]); f = fopen(n, "wb"); fwrite(d, 1, sz, f); fclose(f); }
    if (k && nw) {
        struct wr *L = wl; size_t N = nw, j; uint32_t F = r.files, D = r.folders;
        srand(a > 4 ? atoi(v[4]) : 1);
        for (i = 0; i < k; i++) {
            size_t cut = rand() % N, s = cut; uint32_t q;
            memcpy(d, b0, sz);
            while (s && L[s - 1].n) s--;
            for (j = 0; j < s; j++) if (L[j].n) memcpy(d + L[j].o, L[j].d, L[j].n);
            for (; j <= cut; j++) for (q = 0; q < L[j].n; q += 512) if (rand() & 1) memcpy(d + L[j].o + q, L[j].d + q, 512);
            wl = 0; nw = cw = 0;
            memset(&r, 0, sizeof r); r.keys = keys; r.nkeys = nkeys; r.repair = 1; r.sector = 512; r.now = 1800000000000000000ll; r.say = say; r.say_ctx = d;
            e = apfs_check(&ops, 0, sz, &r);
            if (!e && nzone) e = zones_tenues(&ops, sz, getenv("CLE"));
            if (e || r.left || r.files < F || r.folders < D) { badc++; printf("COUPURE %zu/%zu : e=%d reste %u fichiers %u/%u dossiers %u/%u\n", cut, N, e, r.left, r.files, F, r.folders, D); }
            for (j = 0; j < nw; j++) free(wl[j].d);
            free(wl);
        }
        printf("%d coupures, %d mauvaises\n", k, badc);
    }
    return e == HFSP_E_CORRUPT && !wrote ? 3 : e ? 2 : r.left ? 1 : 0;
}
