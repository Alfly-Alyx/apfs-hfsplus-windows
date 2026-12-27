// SPDX-License-Identifier: GPL-2.0-only
/*
 * Fichiers compresses par macOS : compresse IMAGE DOSSIER, le dossier venant de tests/compresser.py. Les range dans
 * "compresse" (APFS et HFS+), remonte, relit tout, puis abime des contenus en memoire : jamais plus qu'une erreur.
 * Puis en fait des fichiers ordinaires, avec des debranchements ; GARDER=1 : les laisse compresses, pour le disque d'essai.
 * A compiler avec -DESSAI_ALIAS.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"
#include "../core/pack.h"

int apfs_essai_attr(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, const uint8_t *data, uint32_t len,
                    uint64_t dir, const uint16_t *donor, uint32_t dlen, uint64_t real);
int hfsp_essai_attr(struct hfsp_vol *v, uint32_t cnid, const char *name, const uint8_t *data, uint32_t len);

static FILE *img; static uint64_t size;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; return fseeko(img, (off_t)o, 0) || fread(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static long left = -1;     /* ecritures avant le debranchement ; negatif : jamais */
static int cut(void) { if (left > 0) left--; return !left; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; return cut() || fseeko(img, (off_t)o, 0) || fwrite(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static int fl(void *c) { (void)c; return !left || fflush(img) ? HFSP_E_IO : 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, 0 };
static struct fs_vol v;
#define OK(x) do { int e_ = (x); if (e_) { fprintf(stderr, "ECHEC ligne %d : %d (%s) %s\n", __LINE__, e_, #x, now); exit(1); } } while (0)
#define YES(x) OK((x) ? 0 : 99)
static const char *now = "";

static uint32_t W(uint16_t *o, const char *s) { uint32_t n = 0; while (*s) o[n++] = (uint8_t)*s++; return n; }
static struct fs_info look(const struct fs_info *d, const char *s)
{ struct fs_info i; uint16_t n[256], r[256], rl; OK(fs_lookup(&v, d, n, W(n, s), &i, r, &rl)); return i; }
static void mount(void) { OK(fs_mount(&v, &ops, NULL, size)); OK(fs_rw_begin(&v, 512, 133500000000000000ull, 0)); }
static uint8_t *load(const char *dir, const char *name, const char *ext, uint32_t *n)
{
    char p[600]; FILE *f; uint8_t *b;
    snprintf(p, sizeof(p), "%s/%s%s", dir, name, ext); *n = 0;
    if (!(f = fopen(p, "rb"))) return NULL;
    fseek(f, 0, SEEK_END); *n = (uint32_t)ftell(f); rewind(f);
    b = malloc(*n + 1); if (fread(b, 1, *n, f) != *n) exit(2);
    fclose(f); return b;
}
static struct fs_info mk(const struct fs_info *d, const char *s, int dir, const uint8_t *data, uint32_t len)
{
    struct fs_info i; uint16_t n[256]; struct fs_map m; uint64_t at, run, k, bs = v.block_size; uint8_t *b;
    OK(fs_create(&v, d, n, W(n, s), dir, &i));
    if (!len) return i;
    b = calloc(1, bs);
    OK(fs_reserve(&v, &i, len)); OK(fs_map_file(&v, &i, &m));
    for (k = 0; k < len; k += bs) { memset(b, 0, bs); memcpy(b, data + k, len - k < bs ? len - k : bs); OK(fs_map_offset(&v, &m, k, &at, &run)); OK(wt(NULL, at, b, (uint32_t)bs)); }
    fs_map_free(&v, &m); free(b); OK(fs_set_size(&v, &i, len, 0));
    return i;
}

/* Contenu attendu, que le fichier soit encore compresse ou non. */
static void same(struct fs_info *i, const uint8_t *cl, uint32_t n)
{
    uint8_t *b = malloc(n + 1); uint64_t at = 0, disk, run;
    YES(i->size == n);
    if (i->compressed) { struct fs_pack *p; OK(fs_pack_open(&v, i, &p)); OK(fs_pack_read(&v, p, 0, b, n)); fs_pack_close(&v, p); }
    else if (n) {
        struct fs_map m; OK(fs_map_file(&v, i, &m));
        while (at < n) { OK(fs_map_offset(&v, &m, at, &disk, &run)); if (run > n - at) run = n - at; OK(rd(NULL, disk, b + at, (uint32_t)run)); at += run; }
        fs_map_free(&v, &m);
    }
    YES(!memcmp(b, cl, n)); free(b);
}

int main(int c, char **a)
{
    char line[300], hash[80], name[200]; struct fs_info d, i, j; uint32_t len, an, rn, cn, k; unsigned long long sz; uint16_t w[256]; FILE *l; int files = 0, turn;
    static uint8_t out[65536 + 64];
    if (c != 3 || !(img = fopen(a[1], "r+b"))) return 2;
    setvbuf(img, NULL, _IONBF, 0); fseeko(img, 0, SEEK_END); size = (uint64_t)ftello(img);
    snprintf(line, sizeof(line), "%s/sommes.txt", a[2]); l = fopen(line, "r"); if (!l) return 2;
    mount(); d = mk(&v.root, "compresse", 1, NULL, 0);
    { uint8_t *t = load(a[2], "sommes.txt", "", &len); mk(&d, "sommes.txt", 0, t, len); free(t); }
    while (fscanf(l, "%79s %llu %199s", hash, &sz, name) == 3) {
        uint8_t *at = load(a[2], name, ".attr", &an), *rs = load(a[2], name, ".rsrc", &rn);
        now = name;
        if (v.type == FS_APFS) {
            struct apfs_fs *f = &v.u.a.fs[d.vol - 1];
            i = mk(&d, name, 0, NULL, 0);
            if (rs) { mk(&d, "donneur", 0, rs, rn); OK(apfs_essai_attr(&v.u.a, f, i.id, "com.apple.ResourceFork", NULL, 0, d.id, w, W(w, "donneur"), 0)); }
            OK(apfs_essai_attr(&v.u.a, f, i.id, "com.apple.decmpfs", at, an, 0, NULL, 0, sz));
        } else {
            i = mk(&d, name, 0, rs, rn);
            OK(hfsp_essai_attr(&v.u.h, (uint32_t)i.id, "com.apple.decmpfs", at, an));
            OK(fs_set_info(&v, &i, rs ? 0x600 : 0x400));
        }
        free(at); free(rs);
    }
    for (turn = 0; turn < 2; turn++) {          /* tout de suite, puis apres un nouveau montage en lecture seule */
        if (turn) { OK(fs_rw_end(&v)); fs_unmount(&v); OK(fs_mount(&v, &ops, NULL, size)); d = look(&v.root, "compresse"); }
        rewind(l);
        while (fscanf(l, "%79s %llu %199s", hash, &sz, name) == 3) {
            uint8_t *cl = load(a[2], name, ".clair", &cn), *b = malloc(cn + 1); struct fs_pack *p;
            now = name; j = look(&d, name);
            YES(j.compressed && j.size == sz && cn == sz);
            OK(fs_pack_open(&v, &j, &p));
            OK(fs_pack_read(&v, p, 0, b, cn)); YES(!memcmp(b, cl, cn));
            for (k = 0; k < 60 && cn; k++) { uint32_t o = (uint32_t)rand() % cn, n = (uint32_t)rand() % (cn - o < 9000 ? cn - o : 9000); OK(fs_pack_read(&v, p, o, b, n)); YES(!memcmp(b, cl + o, n)); }
            YES(fs_pack_read(&v, p, cn, b, 1) == HFSP_E_INVAL);
            fs_pack_close(&v, p); free(cl); free(b); files += !turn;
        }
    }
    {   /* contenus abimes */
        void *s = malloc(pack_scratch()); uint32_t bad = 0, all = 0;
        rewind(l);
        while (fscanf(l, "%79s %llu %199s", hash, &sz, name) == 3) {
            uint8_t *at = load(a[2], name, ".attr", &an), *t; uint32_t m = (uint32_t)atoi(name);
            if (!(m & 1) || an < 18 || !sz) { free(at); continue; }
            for (k = 0; k < 4000; k++) {
                uint32_t q, n = an - 16, x = 1 + (uint32_t)rand() % 4;
                if (!(k % 5)) n = 1 + (uint32_t)rand() % n;
                t = malloc(n); memcpy(t, at + 16, n);       /* taille exacte : un debordement se voit */
                while (x--) { q = (uint32_t)rand() % n; t[q] = (uint8_t)rand(); }
                all++; bad += pack_chunk(m, t, n, out, (uint32_t)sz, s) != 0;
                free(t);
            }
            free(at);
        }
        printf("%u contenus abimes essayes, %u refuses\n", all, bad); free(s);
    }
    if (!getenv("GARDER")) {   /* fichiers rendus ordinaires, avec un debranchement de plus en plus tard, puis sans */
        int turns = 0, cuts = 0, kept = 0;
        rewind(l);
        while (fscanf(l, "%79s %llu %199s", hash, &sz, name) == 3) {
            uint8_t *cl = load(a[2], name, ".clair", &cn); long at = 1; int e;
            now = name;
            for (;;) {
                uint64_t was;
                fs_unmount(&v); mount(); d = look(&v.root, "compresse"); j = look(&d, name);
                same(&j, cl, cn);
                if (!j.compressed) { kept++; break; }
                was = j.modify; left = at; at += 1 + at / 3;
                e = fs_unpack(&v, &j);
                if (!e) { YES(!j.compressed && j.modify == was); left += left > 0; same(&j, cl, cn); e = fs_rw_end(&v); }
                turns++; cuts += e != 0; left = -1;
                if (e && getenv("COUPE") && cuts == atoi(getenv("COUPE"))) return 0;   /* pour controler le disque tel quel */
                if (!e) { fs_unmount(&v); mount(); d = look(&v.root, "compresse"); j = look(&d, name); same(&j, cl, cn); YES(!j.compressed && j.modify == was); break; }
            }
            if (cn) { YES(!fs_set_size(&v, &j, cn / 2, 0)); same(&j, cl, cn / 2); }
            free(cl);
        }
        printf("rendus ordinaires : %d essais, %d coupes, %d deja faits apres une coupure\n", turns, cuts, kept);
        OK(fs_rw_end(&v));
    }
    fclose(l); OK(fs_rw_begin(&v, 512, 133500000000000000ull, 0));
    now = "suppression"; d = look(&v.root, "compresse"); OK(fs_remove(&v, &d, w, W(w, "3-page"))); OK(fs_remove(&v, &d, w, W(w, "4-melange")));
    OK(fs_rename(&v, &d, w, W(w, "3-petit"), &d, w + 100, W(w + 100, "Petit."), 0)); OK(fs_rename(&v, &d, w, W(w, "Petit."), &d, w + 100, W(w + 100, "3-petit"), 0));
    OK(fs_rw_end(&v)); fs_unmount(&v);
    printf("compresse : %d fichiers OK\n", files);
    return 0;
}
