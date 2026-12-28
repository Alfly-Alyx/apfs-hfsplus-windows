// SPDX-License-Identifier: GPL-2.0-only
/*
 * sessions IMAGE (MDP=motdepasse pour un volume chiffre) : ferme puis rouvre l'ecriture sans remonter, comme un verrouillage suivi d'un deverrouillage du volume.
 * Chaque tour cree des fichiers, en supprime, et doit retrouver tous ceux du tour precedent.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"

static FILE *img;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; return fseeko(img, (off_t)o, 0) || fread(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; return fseeko(img, (off_t)o, 0) || fwrite(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static int fl(void *c) { (void)c; return fflush(img) ? HFSP_E_IO : 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, 0 };
static struct fs_vol v;
#define OK(x) do { int e_ = (x); if (e_) { fprintf(stderr, "ECHEC ligne %d : %d (%s), tour %d\n", __LINE__, e_, #x, turn); return 1; } } while (0)

static const uint16_t *name(int turn, int i)
{
    static uint16_t n[4];
    n[0] = 'f'; n[1] = (uint16_t)('a' + i % 26); n[2] = (uint16_t)('a' + turn % 26); n[3] = (uint16_t)('0' + i / 26);
    return n;
}

int main(int c, char **a)
{
    struct fs_info i;
    uint16_t real[256], len;
    int turn = -1, k;
    if (c != 2 || !(img = fopen(a[1], "r+b"))) return 2;
    setvbuf(img, NULL, _IONBF, 0);
    fseeko(img, 0, SEEK_END);
    OK(fs_mount(&v, &ops, NULL, (uint64_t)ftello(img)));
    if (getenv("MDP")) OK(fs_unlock(&v, 1, (const uint8_t *)getenv("MDP"), (uint32_t)strlen(getenv("MDP"))));
    for (turn = 0; turn < 60; turn++) {
        for (k = 0; turn && k < 30; k++) OK(fs_lookup(&v, &v.root, name(turn - 1, k), 4, &i, real, &len));   /* volume verrouille */
        OK(fs_rw_begin(&v, 512, 133500000000000000ull, 0));
        for (k = 0; k < 30; k++) {
            if (turn > 2) OK(fs_remove(&v, &v.root, name(turn - 3, k), 4));
            OK(fs_create(&v, &v.root, name(turn, k), 4, 0, &i));
            if (k % 7 == turn % 7) OK(fs_sync(&v));
        }
        OK(fs_rw_end(&v));
    }
    fs_unmount(&v);
    printf("sessions : OK\n");
    return 0;
}
