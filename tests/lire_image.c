// SPDX-License-Identifier: GPL-2.0-only
/* Lit une image HFS, HFS+ ou APFS entiere avec le moteur du pilote et ecrit un inventaire :
 *   d - - chemin   |   f CRC TAILLE chemin   |   l CRC TAILLE chemin
 * Le CRC est celui de gzip et de la commande crc32. -s : une ligne "SHA-256  ./chemin" par fichier, comme shasum. -p MOTDEPASSE :
 * deverrouille d'abord les volumes chiffres qu'il ouvre (images d'essai seulement). Avec -z N GRAINE : abime les metadonnees N fois et verifie
 * que le moteur refuse proprement (a compiler avec -fsanitize=address,undefined). */
#define _FILE_OFFSET_BITS 64
#include "../core/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *img; static uint8_t *mem; static uint64_t img_size; static int quiet, sha; static unsigned errors, items;
static int rd(void *c, uint64_t off, void *b, uint32_t n)
{ (void)c; if (off + n < off || off + n > img_size) return HFSP_E_IO;
  if (mem) { memcpy(b, mem + off, n); return 0; }
  return fseeko(img, (off_t)off, SEEK_SET) || fread(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr };

static uint32_t T[256];
static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{ while (n--) c = (c >> 8) ^ T[(c ^ *p++) & 255]; return c; }

static size_t utf8(const uint16_t *s, uint32_t n, char *o)
{
    char *b = o; uint32_t i;
    for (i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xf000 && c < 0xf080) { c -= 0xf000; if (c == '/') c = ':'; }  /* comme Linux */
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n) c = 0x10000 + ((c - 0xd800) << 10) + (s[++i] - 0xdc00u);
        if (c < 0x80) *o++ = (char)c;
        else if (c < 0x800) { *o++ = (char)(0xc0 | c >> 6); *o++ = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { *o++ = (char)(0xe0 | c >> 12); *o++ = (char)(0x80 | (c >> 6 & 63)); *o++ = (char)(0x80 | (c & 63)); }
        else { *o++ = (char)(0xf0 | c >> 18); *o++ = (char)(0x80 | (c >> 12 & 63)); *o++ = (char)(0x80 | (c >> 6 & 63)); *o++ = (char)(0x80 | (c & 63)); }
    }
    *o = 0; return (size_t)(o - b);
}
static void bad(const char *path, const char *what, int e)
{ errors++; if (!quiet) fprintf(stderr, "ERREUR %s : %s (%d)\n", path, what, e); }

static void file(struct fs_vol *v, const struct fs_info *i, const char *path)
{
    static uint8_t buf[1 << 16];
    struct fs_map m; uint64_t off = 0, unit; uint32_t c = ~0u; int e; struct sha256 h; const struct xts_key *key;
    sha256_begin(&h);
    if (sha && i->compressed) {
        struct fs_pack *p;
        if ((e = fs_pack_open(v, i, &p)) != 0) { bad(path, "compresse", e); return; }
        for (; off < i->size; off += sizeof(buf)) {
            uint32_t n = i->size - off < sizeof(buf) ? (uint32_t)(i->size - off) : (uint32_t)sizeof(buf);
            if ((e = fs_pack_read(v, p, off, buf, n)) != 0) { bad(path, "decompression", e); break; }
            sha256_add(&h, buf, n);
        }
        fs_pack_close(v, p); off = i->size;
    }
    e = fs_map_file(v, i, &m);
    if (e) { bad(path, "plages", e); return; }
    while (off < i->size) {
        uint64_t d, r, left = i->size - off;
        e = fs_map_offset(v, &m, off, &d, &r);
        if (e) { bad(path, "offset", e); break; }
        if (r > left) r = left;
        if (quiet && d == FS_HOLE) { off += r; continue; }
        if (r > sizeof(buf)) r = sizeof(buf);
        if (d == FS_HOLE) memset(buf, 0, r);
        else if ((e = rd(NULL, d, buf, (uint32_t)r)) != 0) { bad(path, "lecture", e); break; }
        /* Entree du tampon : off est multiple de sa taille, donc du secteur ; la fin du fichier ne l'est pas. */
        if (d != FS_HOLE && (key = fs_map_key(v, &m, off, &unit)) != NULL) {
            uint32_t all = ((uint32_t)r + 511) & ~511u;
            if ((e = rd(NULL, d, buf, all)) != 0) { bad(path, "lecture", e); break; }
            xts_decrypt(key, unit, buf, all);
        }
        c = crc(c, buf, r); if (sha) sha256_add(&h, buf, r);
        off += r;
        if (quiet && off > 1 << 20) break;
    }
    if (sha && i->kind == HFSP_FILE) {
        uint8_t x[32]; int k;
        sha256_end(&h, x);
        for (k = 0; k < 32; k++) printf("%02x", x[k]);
        printf("  .%s\n", path);
    } else if (!quiet && !sha) printf("%c %08x %llu %s\n", i->kind == HFSP_SYMLINK ? 'l' : 'f', ~c, (unsigned long long)i->size, path);
    fs_map_free(v, &m);
}

static void walk(struct fs_vol *v, const struct fs_info *dir, const char *path, int depth)
{
    struct fs_pos p = {0}; uint16_t name[FS_NAME_MAX], nl, rn[FS_NAME_MAX], rl; struct fs_info i, j; int e;
    if (depth > 64) { bad(path, "trop profond", 0); return; }
    while ((e = fs_readdir(v, dir, &p, name, &nl, &i)) == 0) {
        char u[FS_NAME_MAX * 4 + 1]; char *full; size_t n = utf8(name, nl, u);
        if (++items > 200000) { bad(path, "boucle", 0); return; }
        full = malloc(strlen(path) + n + 2); sprintf(full, "%s/%s", path, u);
        /* Le nom affiche doit permettre de rouvrir le meme objet. */
        e = fs_lookup(v, dir, name, nl, &j, rn, &rl);
        if (e) bad(full, "recherche par nom", e);
        else if (j.id != i.id || j.vol != i.vol || rl != nl || memcmp(rn, name, nl * 2)) bad(full, "recherche differente", 0);
        if (i.kind == HFSP_DIR) { if (!quiet && !sha) printf("d - - %s\n", full); walk(v, &i, full, depth + 1); }
        else file(v, &i, full);
        free(full);
    }
    if (e != HFSP_E_END) bad(path, "liste", e);
}

static uint32_t rnd_s;
static uint32_t rnd(void) { rnd_s ^= rnd_s << 13; rnd_s ^= rnd_s >> 17; rnd_s ^= rnd_s << 5; return rnd_s; }

/* Somme de controle APFS : verifie, ou refait. Un bloc de zeros est rejete. */
static int sum(uint8_t *b, uint32_t n, int fix)
{
    uint64_t s1 = 0, s2 = 0, c[1]; uint32_t i, w, c1, c2;
    for (i = 8; i < n; i += 4) { memcpy(&w, b + i, 4); s1 += w; s2 += s1; }
    if (!s1) return 0;
    s1 %= 0xffffffff; s2 %= 0xffffffff;
    c1 = (uint32_t)(0xffffffff - (s1 + s2) % 0xffffffff); c2 = (uint32_t)(0xffffffff - (s1 + c1) % 0xffffffff);
    c[0] = (uint64_t)c2 << 32 | c1;
    if (fix) memcpy(b, c, 8);
    return !memcmp(b, c, 8);
}

static int abimer(uint32_t n)
{
    struct fs_vol v; struct { uint64_t o; uint8_t b; } undo[8]; uint32_t bs, apfs;
    static struct { uint64_t o, l; } z[4096]; uint32_t nz = 0, k, r, monte = 0;
    mem = malloc(img_size);
    if (!mem || fseeko(img, 0, SEEK_SET) || fread(mem, 1, img_size, img) != img_size) return 2;
    if (fs_mount(&v, &ops, NULL, img_size)) return 1;
    bs = v.block_size; apfs = v.type == FS_APFS;
    if (apfs) {                             /* blocs dont la somme de controle est juste */
        uint64_t o;
        for (o = 0; o + bs <= img_size && nz < 4096; o += bs) if (sum(mem + o, bs, 0)) { z[nz].o = o; z[nz++].l = bs; }
    } else {
    z[nz].o = v.u.h.base + 1024; z[nz++].l = 512; z[nz].o = v.u.h.base + 1024 + 192; z[nz++].l = 160;
    for (k = 0; k < 2; k++) {               /* noeuds utilises des deux arbres */
        struct hfsp_btree *t = k ? &v.u.h.cat : &v.u.h.ext; uint32_t i;
        for (i = 0; i < t->map.nruns && nz < 60; i++) {
            z[nz].o = v.u.h.base + (uint64_t)t->map.runs[i].disk_block * v.block_size;
            z[nz].l = (uint64_t)t->map.runs[i].count * v.block_size;
            if (z[nz].l > 300000) z[nz].l = 300000;
            nz++;
        }
    }
    }
    fs_unmount(&v); quiet = 1;
    while (n--) {
        uint32_t c = 1 + rnd() % 8;
        for (r = 0; r < c; r++) {
            uint32_t w = rnd() % nz; uint64_t o = z[w].o + rnd() % z[w].l;
            undo[r].o = o; undo[r].b = mem[o]; mem[o] = rnd() & 1 ? (uint8_t)rnd() : (uint8_t)(mem[o] ^ 1 << (rnd() & 7));
        }
        /* Avec une somme refaite, l'erreur atteint l'analyse ; une fois sur quatre elle reste fausse. */
        if (apfs) for (k = 0; k < c; k++) if (n & 3) sum(mem + undo[k].o / bs * bs, bs, 1);
        items = 0;
        if (!fs_mount(&v, &ops, NULL, img_size)) { monte++; walk(&v, &v.root, "", 0); fs_unmount(&v); }
        while (r--) mem[undo[r].o] = undo[r].b;
        if (apfs) for (k = 0; k < c; k++) sum(mem + undo[k].o / bs * bs, bs, 1);
    }
    printf("images abimees : %u montees, %u anomalies signalees, aucun plantage\n", monte, errors);
    return 0;
}

int main(int ac, char **av)
{
    struct fs_vol v; int e, i, j, a = 1; uint32_t nz = 0, k; char l[1100]; const char *pass = NULL;
    if (ac > 4 && !strcmp(av[1], "-z")) { nz = (uint32_t)atoi(av[2]); rnd_s = (uint32_t)atoi(av[3]) | 1; a = 4; }
    for (; ac > a + 1; a++) {
        if (!strcmp(av[a], "-s")) sha = 1; else if (!strcmp(av[a], "-p")) pass = av[++a]; else break;
    }
    if (ac <= a || !(img = fopen(av[a], "rb"))) { fprintf(stderr, "usage : lire_image [-z N GRAINE] [-s] [-p MOTDEPASSE] image\n"); return 2; }
    for (i = 0; i < 256; i++) { uint32_t c = (uint32_t)i; for (j = 0; j < 8; j++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); T[i] = c; }
    fseeko(img, 0, SEEK_END); img_size = (uint64_t)ftello(img);
    if (nz) return abimer(nz);
    e = fs_mount(&v, &ops, NULL, img_size);
    if (e) { fprintf(stderr, "montage refuse (%d)\n", e); return 1; }
    for (k = 0; k < fs_volumes(&v); k++) if (fs_locked(&v, k + 1)) {
        uint8_t hint[256]; uint32_t n;
        if (v.type == FS_APFS && !apfs_hint(&v.u.a, &v.u.a.fs[k], hint, sizeof(hint), &n)) fprintf(stderr, "volume %u, indice : %.*s\n", k + 1, (int)n, hint);
        e = pass ? fs_unlock(&v, k + 1, (const uint8_t *)pass, (uint32_t)strlen(pass)) : HFSP_E_LOCKED;
        fprintf(stderr, "volume %u : %s (%d)\n", k + 1, e == HFSP_E_PASSWORD ? "mauvais mot de passe" : e ? "verrouille" : "deverrouille", e);
    }
    utf8(v.label, v.label_len, l);
    for (i = 0; v.fsname[i]; i++) putc(v.fsname[i], stderr);
    fprintf(stderr, " \"%s\" bloc %u, libre %llu/%llu, casse=%d, a_verifier=%d\n", l, v.block_size,
            (unsigned long long)v.free_blocks, (unsigned long long)v.total_blocks, v.case_sensitive, v.unclean);
    walk(&v, &v.root, "", 0);
    fs_unmount(&v); fclose(img);
    return errors != 0;
}
