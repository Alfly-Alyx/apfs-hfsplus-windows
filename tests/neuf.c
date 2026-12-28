// SPDX-License-Identifier: GPL-2.0-only
/* Chiffre le volume vide d'une image APFS qui vient d'etre creee, comme le fait le formatage : neuf IMAGE MOTDEPASSE [GRAINE] */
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
    static struct apfs_ct c; struct apfs_seed s; uint8_t *p = (uint8_t *)&s; uint32_t i, x = n > 3 ? (uint32_t)atoi(a[3]) : 1; int e;
    if (n < 3 || !(f = fopen(a[1], "r+b"))) return 2;
    fseeko(f, 0, SEEK_END); size = (uint64_t)ftello(f);
    for (i = 0; i < sizeof(s); i++) { x = x * 1103515245 + 12345; p[i] = (uint8_t)(x >> 16); }
    e = apfs_mount(&c, &ops, NULL, size);
    if (!e) e = apfs_rw_begin(&c, 512, 1700000000000000000ll);
    if (!e) e = apfs_encrypt_new(&c, &c.fs[0], (uint8_t *)a[2], (uint32_t)strlen(a[2]), &s);
    if (!e) e = apfs_rw_end(&c);
    apfs_unmount(&c);
    if (fclose(f) && !e) e = HFSP_E_IO;
    printf("neuf %d\n", e);
    return e != 0;
}
