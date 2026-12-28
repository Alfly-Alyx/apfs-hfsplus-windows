// SPDX-License-Identifier: GPL-2.0-only
/*
 * etat IMAGE : ce que le driver dirait a Windows de ce volume (FSCTL_IS_VOLUME_DIRTY), sans rien ecrire dans l'image.
 * montage : code de fs_mount ; ouverture : damaged et unclean au montage ; usage : structures invalides vues en listant tout.
 * etat IMAGE TYPE : 0 a 3, type de la partition (enum part_type).
 * Code de retour : 0 sain, 1 a reparer, 2 illisible mais a reparer (broken), 3 pas a nous ou non pris en charge, 4 montage refuse car abime,
 * 5 monte, jamais annonce abime quoi qu'il arrive (hands_off).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"

static uint8_t *d; static uint64_t size;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(b, d + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(d + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, 0 };
static struct fs_vol v;
static int seen, files;

static void walk(const struct fs_info *dir, int depth)
{
    struct fs_pos pos;
    struct fs_info i;
    uint16_t name[FS_NAME_MAX], len;
    int e, n = 0;
    memset(&pos, 0, sizeof(pos));
    while (!(e = fs_readdir(&v, dir, &pos, name, &len, &i)) && n++ < 100000) {
        files++;
        if (i.kind == HFSP_DIR) { if (depth < 40) walk(&i, depth + 1); }
        else if (i.kind == HFSP_FILE && !i.compressed) {
            struct fs_map m;
            e = fs_map_file(&v, &i, &m);
            if (!e) fs_map_free(&v, &m);
            if (e == HFSP_E_CORRUPT) seen++;
        }
    }
    if (e == HFSP_E_CORRUPT) seen++;
}

int main(int c, char **a)
{
    FILE *f = c == 2 || c == 3 ? fopen(a[1], "rb") : NULL;
    int e, w = -99;
    if (!f) return 9;
    fseeko(f, 0, SEEK_END); size = (uint64_t)ftello(f); rewind(f);
    d = malloc(size);
    if (!d || fread(d, 1, size, f) != size) return 9;
    e = fs_mount_part(&v, &ops, NULL, size, c == 3 ? (enum part_type)atoi(a[2]) : PART_UNKNOWN);
    if (e) { printf("montage %d\n", e); return e == HFSP_E_CORRUPT ? 4 : 3; }
    w = fs_rw_begin(&v, 512, 133500000000000000ull, 0);
    walk(&v.root, 0);
    printf("montage 0, ecriture %d, abime %d, mal demonte %d, usage %d, %d elements%s\n", w, v.damaged, v.unclean, seen, files, v.hands_off ? ", rien a annoncer" : "");
    e = v.hands_off ? 5 : v.broken ? 2 : v.damaged || v.unclean || seen;
    fs_unmount(&v);
    return e;
}
