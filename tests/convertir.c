// SPDX-License-Identifier: GPL-2.0-only
/* Chiffre le volume d'une image APFS qui a deja un contenu : convertir IMAGE MOTDEPASSE [ETAPES [GRAINE]]
 * VOLUME=n : ce volume du conteneur. ETAPES : s'arrete en route apres ce nombre ; relancer reprend. Rend 0 si c'est fini, 3 s'il en reste.
 * LONGS=1 : cree d'abord des fichiers aux noms les plus longs possibles, qui font les plus grandes cles du catalogue. */
#include "../core/apfs_int.h"
#include "../core/apfs_newkey.h"
#include <stdio.h>
#include <stdlib.h>
static FILE *f; static uint64_t size;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; return fseeko(f, (off_t)o, SEEK_SET) || fread(b, 1, n, f) != n ? HFSP_E_IO : 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; return fseeko(f, (off_t)o, SEEK_SET) || fwrite(b, 1, n, f) != n ? HFSP_E_IO : 0; }
static int fl(void *c) { (void)c; return fflush(f) ? HFSP_E_IO : 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, NULL };

int main(int n, char **a)
{
    static struct apfs_ct c; struct apfs_seed s; uint8_t *p = (uint8_t *)&s; uint32_t i, x = n > 4 ? (uint32_t)atoi(a[4]) : 1; int e, done = 0;
    struct apfs_fs *v; uint32_t vol = getenv("VOLUME") ? (uint32_t)atoi(getenv("VOLUME")) - 1 : 0;
    long left = n > 3 ? atol(a[3]) : -1, did = 0;
    if (n < 3 || !(f = fopen(a[1], "r+b"))) return 2;
    fseeko(f, 0, SEEK_END); size = (uint64_t)ftello(f);
    for (i = 0; i < sizeof(s); i++) { x = x * 1103515245 + 12345; p[i] = (uint8_t)(x >> 16); }
    e = apfs_mount(&c, &ops, NULL, size);
    v = &c.fs[vol];
    if (!e && v->err == HFSP_E_LOCKED) e = apfs_unlock(&c, v, (uint8_t *)a[2], (uint32_t)strlen(a[2]));
    if (!e) e = apfs_rw_begin(&c, 512, 1700000000000000000ll);
    if (!e && getenv("LONGS")) {
        uint16_t t[84]; struct apfs_info o;
        for (i = 0; i < 84; i++) t[i] = (uint16_t)(0x6f22 + i % 7);
        for (i = 0; i < 40 && !e; i++) { t[3] = (uint16_t)(0x6f22 + i); e = apfs_create(&c, v, APFS_ROOT_ID, t, 84, 0, &o); }
    }
    if (!e && !v->key) e = apfs_convert_start(&c, v, (uint8_t *)a[2], (uint32_t)strlen(a[2]), &s);
    while (!e && !done && left != did) { e = apfs_convert_step(&c, v, NULL, &done); did++; }
    if (!e) e = apfs_rw_end(&c);
    apfs_unmount(&c);
    if (fclose(f) && !e) e = HFSP_E_IO;
    printf("convertir %d : %ld etapes, %s\n", e, did, done ? "fini" : "en cours");
    return e ? 1 : done ? 0 : 3;
}
