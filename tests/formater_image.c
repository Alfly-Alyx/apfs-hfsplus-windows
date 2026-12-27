// SPDX-License-Identifier: GPL-2.0-only
/* Formate une image sous Linux : formater_image apfs|hfs+|hfs image secteur bloc options(jc-) [nom ASCII] [octets avant panne] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../format/apfs/apfs_format.h"
static FILE *f; static uint64_t size, left = ~0ull; static uint32_t sec;
static int wr(void *c, uint64_t o, const void *b, uint32_t n)
{
    (void)c;
    if (o % sec || n % sec || !n || o + n > size) { fprintf(stderr, "ecriture invalide %llu+%u\n", (unsigned long long)o, n); exit(3); }
    if (n > left) return HFSP_E_IO;
    left -= n;
    fseeko(f, (off_t)o, SEEK_SET); return fwrite(b, 1, n, f) == n ? 0 : HFSP_E_IO;
}
static int fl(void *c) { (void)c; return fflush(f) ? HFSP_E_IO : 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
int main(int a, char **v)
{
    struct hfsfmt_ops ops = { wr, fl, al, fr }; struct hfsfmt_opts o; uint16_t l[256]; int i, e;
    if (a < 6 || !(f = fopen(v[2], "r+b"))) return 2;
    fseeko(f, 0, SEEK_END); memset(&o, 0, sizeof(o));
    o.size = size = (uint64_t)ftello(f); o.sector = sec = (uint32_t)atoi(v[3]); o.block_size = (uint32_t)atoi(v[4]);
    o.journaled = strchr(v[5], 'j') != 0; o.case_sensitive = strchr(v[5], 'c') != 0;
    if (a > 6) { for (i = 0; v[6][i] && i < 255; i++) l[i] = (uint8_t)v[6][i]; o.label = l; o.label_len = (uint32_t)i; }  /* latin-1 */
    if (a > 7) left = strtoull(v[7], NULL, 10);
    o.now_gmt = o.now_local = 3881900000u; memcpy(o.uuid, "\1\2\3\4\5\6\7\10", 8);
    if (!strcmp(v[1], "apfs")) {
        struct apfsfmt_opts p; memset(&p, 0, sizeof(p));
        p.size = size; p.sector = sec; p.label = a > 6 ? v[6] : ""; p.case_sensitive = o.case_sensitive;
        p.now_ns = 1798360000000000000ull; memset(p.uuid[0], 0x5a, 16); memset(p.uuid[1], 0xa5, 16);
        e = apfs_format(&ops, NULL, &p);
    } else e = strcmp(v[1], "hfs") ? hfsp_format(&ops, NULL, &o) : hfs_format(&ops, NULL, &o);
    if (e) printf("refus %d\n", e);
    fclose(f); return e != 0;
}
