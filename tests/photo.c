// SPDX-License-Identifier: GPL-2.0-only
/* photo IMAGE NOM : prend un instantane du premier volume. photo -v AVANT APRES : rien de garde n'a change ? */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "instantane.h"
static uint64_t size;
static uint8_t *load(const char *p)
{
    FILE *f = fopen(p, "rb"); uint8_t *d;
    if (!f) exit(2);
    fseek(f, 0, SEEK_END); size = (uint64_t)ftell(f); rewind(f); d = malloc(size);
    if (fread(d, 1, size, f) != size) exit(2);
    fclose(f); return d;
}
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { memcpy((uint8_t *)c + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static const struct hfsp_ops ops = { inst_rd, inst_al, inst_fr, wt, fl, NULL };
int main(int c, char **v)
{
    struct apfs_ct a; int e; uint8_t *d; FILE *f;
    if (c == 4) {
        long seen = 0, bad; uint8_t *was = load(v[2]); d = load(v[3]);
        bad = instantane_intact(was, d, size, &seen);
        printf("%ld blocs gardes, %ld changes\n", seen, bad);
        free(was); free(d);
        return bad != 0;
    }
    if (c != 3) return 2;
    d = load(v[1]);
    e = apfs_mount(&a, &ops, d, size);
    if (!e) e = apfs_rw_begin(&a, 512, 1800000000000000000ll);
    if (!e) e = instantane(&a, &a.fs[0], v[2]);
    if (!e) e = apfs_rw_end(&a);
    apfs_unmount(&a);
    printf("instantane : %d\n", e);
    if (e) return 1;
    f = fopen(v[1], "r+b"); fwrite(d, 1, size, f); fclose(f); free(d);
    return 0;
}
