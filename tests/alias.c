// SPDX-License-Identifier: GPL-2.0-only
/*
 * Alias du Finder : contenu fabrique ici, dans les deux formes, puis suivi par la facade.
 *   alias IMAGE [VOLUME]     VOLUME : sous-dossier d'un conteneur APFS a plusieurs volumes
 *   alias - signet|ancien    ecrit un contenu sur la sortie, a relire par un autre outil
 * A compiler avec -DESSAI_ALIAS : le moteur sait alors marquer un fichier comme alias.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/fs.h"
#include "../core/alias.h"

static FILE *img;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; return fseeko(img, (off_t)o, 0) || fread(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; return fseeko(img, (off_t)o, 0) || fwrite(b, 1, n, img) != n ? HFSP_E_IO : 0; }
static int fl(void *c) { (void)c; return fflush(img) ? HFSP_E_IO : 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, 0 };
static struct fs_vol v;
static struct fs_info top;
static uint64_t size;
static const char *in;          /* nom du volume dans le conteneur */
#define OK(x) do { int e_ = (x); if (e_) { fprintf(stderr, "ECHEC ligne %d : %d (%s)\n", __LINE__, e_, #x); exit(1); } } while (0)
#define YES(x) OK((x) ? 0 : 99)

static uint32_t W(uint16_t *o, const char *s) { uint32_t n = 0; while (*s) o[n++] = (uint8_t)*s++; return n; }
static struct fs_info look(const struct fs_info *d, const char *s)
{ struct fs_info i; uint16_t n[256], r[256], rl; OK(fs_lookup(&v, d, n, W(n, s), &i, r, &rl)); return i; }
static void mount(void)
{
    OK(fs_mount(&v, &ops, NULL, size)); OK(fs_rw_begin(&v, 512, 133500000000000000ull, 0));
    top = v.root; if (in) top = look(&top, in);
}
static struct fs_info mk(const struct fs_info *d, const char *s, int dir, const void *data, uint32_t len)
{
    struct fs_info i; uint16_t n[256]; static uint8_t b[16384];
    OK(fs_create(&v, d, n, W(n, s), dir, &i));
    if (len) {
        uint64_t at, run, k;
        struct fs_map m;
        memset(b, 0, sizeof(b)); memcpy(b, data, len);
        OK(fs_reserve(&v, &i, len)); OK(fs_map_file(&v, &i, &m));
        for (k = 0; k < len; k += v.block_size) { OK(fs_map_offset(&v, &m, k, &at, &run)); OK(wt(NULL, at, b + k, v.block_size)); }
        fs_map_free(&v, &m); OK(fs_set_size(&v, &i, len, 0));
    }
    return i;
}

/* ---- fabrication ---- */
static uint8_t o[8192]; static uint32_t on;
static void L(uint32_t x) { o[on++] = (uint8_t)x; o[on++] = (uint8_t)(x >> 8); o[on++] = (uint8_t)(x >> 16); o[on++] = (uint8_t)(x >> 24); }
static void B(uint64_t x, int n) { while (n--) o[on++] = (uint8_t)(x >> 8 * n); }
static void put(uint32_t at, uint32_t x) { uint32_t k = on; on = at; L(x); on = k; }
static uint32_t item(uint32_t base, uint32_t type, const void *d, uint32_t n)
{ uint32_t at = on - base; L(n); L(type); memcpy(o + on, d, n); on += n; while (on % 4) o[on++] = 0; return at; }

struct target { const char *mount, *path, *volume; uint64_t id, parent; const uint8_t *uuid; };

static void bookmark(const struct target *t, int finder)
{
    uint32_t base, names[32], ids[32], n = 0, k, key[8][2], keys = 0;
    char all[600], *p;
    memset(o, 0, sizeof(o)); on = 0;
    if (finder) { memcpy(o, "book\0\0\0\0mark\0\0\0\0", 16); on = 16; L(56); L(56); L(0); L(0x10040000); on = 56; }
    else { memcpy(o, "book", 4); on = 4; L(0); L(0x10040000); L(48); on = 48; }
    base = on; L(0);
    snprintf(all, sizeof(all), "%s/%s", t->mount, t->path);
    for (p = strtok(all, "/"); p; p = strtok(NULL, "/")) names[n++] = item(base, 0x101, p, (uint32_t)strlen(p));
    for (k = 0; k < n; k++) { uint64_t id = k + 1 == n ? t->id : k + 2 == n ? t->parent : 2; ids[k] = item(base, 0x304, &id, 8); }
    key[keys][0] = 0x1004; key[keys++][1] = item(base, 0x601, names, 4 * n);
    key[keys][0] = 0x1005; key[keys++][1] = item(base, 0x601, ids, 4 * n);
    key[keys][0] = 0x2002; key[keys++][1] = item(base, 0x101, *t->mount ? t->mount : "/", *t->mount ? (uint32_t)strlen(t->mount) : 1);
    key[keys][0] = 0x2010; key[keys++][1] = item(base, 0x101, t->volume, (uint32_t)strlen(t->volume));
    if (t->uuid) {
        char u[40]; const uint8_t *q = t->uuid;
        snprintf(u, sizeof(u), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7],
                 q[8], q[9], q[10], q[11], q[12], q[13], q[14], q[15]);
        key[keys][0] = 0x2011; key[keys++][1] = item(base, 0x101, u, 36);
    }
    put(base, on - base);
    L(12 + 12 * keys); L(0xfffffffe); L(1); L(0); L(keys);
    for (k = 0; k < keys; k++) { L(key[k][0]); L(key[k][1]); L(0); }
    if (finder) put(24, on - 56); else put(4, on);
}

/* Enregistrement ancien, version 2 ou 3 ; res : dans une branche de ressources complete. path nul : sans chemin. */
static void old(const struct target *t, int ver, int res, int path)
{
    const char *leaf = strrchr(t->path, '/'); uint32_t start, n;
    leaf = leaf ? leaf + 1 : t->path;
    memset(o, 0, sizeof(o)); on = 0;
    if (res) on = 256 + 4;
    start = on; B(0, 4); B(0, 2); B((uint32_t)ver, 2);
    if (ver == 2) {
        B(0, 2); o[on] = (uint8_t)strlen(t->volume); memcpy(o + on + 1, t->volume, strlen(t->volume)); on += 28;
        B(0xc0000000, 4); B(0x482b, 2); B(0, 2); B((uint32_t)t->parent, 4);
        o[on] = (uint8_t)strlen(leaf); memcpy(o + on + 1, leaf, strlen(leaf)); on += 64;
        B((uint32_t)t->id, 4); B(0xc0000000, 4); B(0, 8); B(0xffff, 2); B(0xffff, 2); B(0, 4); B(0, 2); on += 10;
        YES(on - start == 150);
    } else {
        B(0, 2); B(0xc0000000, 4); B(0, 4); B(0x482b0000, 4); B(0, 2); B((uint32_t)t->parent, 4); B((uint32_t)t->id, 4); B(0xc0000000, 4); B(0, 4);
        B(0, 4); on += 14;
        while (on - start < 58) o[on++] = 0;
        YES(on - start == 58);
    }
    B(0, 2); B(101, 2); memset(o + on, 'x', 101); on += 102;     /* longueur impaire, puis un octet de plus */
    if (path) { n = (uint32_t)strlen(t->path) + 1; B(18, 2); B(n, 2); o[on] = '/'; memcpy(o + on + 1, t->path, n - 1); on += n + (n & 1); }
    n = (uint32_t)strlen(t->mount);
    if (n) { B(19, 2); B(n, 2); memcpy(o + on, t->mount, n); on += n + (n & 1); }
    B(0xffff, 2); B(0, 2);
    n = on - start;
    on = start + 4; B(n, 2); on = start + n;
    if (res) {
        uint32_t map = on;
        on = 0; B(256, 4); B(map, 4); B(n + 4, 4); B(28 + 2 + 8 + 12, 4);
        on = 256; B(n, 4);
        on = map + 24; B(28, 2); B(28 + 22, 2); B(0, 2); memcpy(o + on, "alis", 4); on += 4; B(0, 2); B(10, 2);
        B(0, 2); B(0xffff, 2); B(0, 4); B(0, 4);
        YES(on == map + 50);
    }
}

static void make(const struct fs_info *d, const char *name, int res)
{
    struct fs_info i = mk(d, name, 0, o, on), a;
    OK(fs_set_info(&v, &i, 0x100 | (res ? 0x200 : 0)));
    a = look(d, name); YES(a.alias);
}
static void leads(const struct fs_info *d, const char *name, int dir, const char *to)
{
    struct fs_info i = look(d, name); uint16_t t[FS_LINK_MAX]; uint32_t n = 0, k; int form; char want[600];
    if (in && to) { snprintf(want, sizeof(want), "\\%s%s", in, strcmp(to, "\\") ? to : ""); to = want; }
    if (!to) { if (!i.alias || i.link || i.kind != HFSP_FILE) { fprintf(stderr, "%s : suivi a tort\n", name); exit(1); } return; }
    if (!i.link) { fprintf(stderr, "%s : non suivi\n", name); exit(1); }
    OK(fs_read_link(&v, &i, t, &n, &form));
    for (k = 0; k < n && k < strlen(to) && t[k] == (uint8_t)to[k]; k++) {}
    if (k != n || k != strlen(to) || form != FS_TO_HERE || i.link != (dir ? FS_LINK_DIR : FS_LINK_FILE)) {
        fprintf(stderr, "%s : '", name); for (k = 0; k < n; k++) fputc(t[k] < 128 ? t[k] : '?', stderr); fprintf(stderr, "' au lieu de '%s', nature %d\n", to, i.link); exit(1);
    }
}

int main(int c, char **a)
{
    static const uint8_t other[16] = { 1, 2, 3 };
    struct target t = { "/Volumes/X", "dossier/sous/cible.txt", "X", 40, 30, NULL };
    struct fs_info d, s, f, g, al1; uint16_t n[256], m[256]; char label[256]; uint32_t k, l; int apfs, two;
    if (c > 2 && !strcmp(a[1], "-")) {
        if (!strcmp(a[2], "signet")) bookmark(&t, 0); else old(&t, a[2][6] == '3' ? 3 : 2, 0, 1);
        return fwrite(o, 1, on, stdout) != on;
    }
    if (c < 2 || !(img = fopen(a[1], "r+b"))) return 2;
    in = c > 2 ? a[2] : NULL;
    setvbuf(img, NULL, _IONBF, 0); fseeko(img, 0, SEEK_END); size = (uint64_t)ftello(img);
    mount();
    apfs = v.type == FS_APFS;
    if (apfs) { t.uuid = v.u.a.fs[top.vol - 1].uuid; l = v.u.a.fs[top.vol - 1].label_len; for (k = 0; k < l; k++) label[k] = (char)v.u.a.fs[top.vol - 1].label[k]; }
    else { l = v.label_len; for (k = 0; k < l; k++) label[k] = (char)v.label[k]; }
    label[l] = 0; t.volume = label;
    char mnt[300]; snprintf(mnt, sizeof(mnt), "/Volumes/%s", label); t.mount = mnt;
    d = mk(&top, "alias", 1, NULL, 0);
    s = mk(&d, "Sous Dossier", 1, NULL, 0);
    f = mk(&s, "cible.txt", 0, "vu par un alias", 15);
    g = mk(&s, "bouge.txt", 0, "deplace", 7);
#define T(p, x, y) (t.path = p, t.id = (x).id, t.parent = (y).id)
    T("alias/Sous Dossier/cible.txt", f, s); bookmark(&t, 1); make(&d, "signet", 0);
    T("alias/Sous Dossier", s, d); bookmark(&t, 1); make(&d, "signet-dossier", 0);
    T("alias/SOUS dossier/CIBLE.txt", f, s); bookmark(&t, 1); make(&d, "casse", 0);
    T("alias/Sous Dossier/bouge.txt", g, s); bookmark(&t, 1); make(&d, "signet-bouge", 0);
    T("alias/Sous Dossier/cible.txt", f, s); t.mount = ""; bookmark(&t, 1); make(&d, "demarrage", 0); t.mount = mnt;
    T("pas/ici.txt", f, s); t.id = 999999; bookmark(&t, 1); make(&d, "perdu", 0);
    T("alias/Sous Dossier/cible.txt", f, s); t.volume = "Autre"; if (apfs) t.uuid = other; t.id = 77; bookmark(&t, 1); make(&d, "ailleurs", 0);
    /* volume renomme depuis : reconnu par le numero, le dossier et le nom */
    if (!apfs) { t.id = f.id; bookmark(&t, 1); make(&d, "renomme", 0); }
    t.volume = label; if (apfs) t.uuid = v.u.a.fs[top.vol - 1].uuid;
    memset(o, 0x5a, 200); on = 200; make(&d, "abime", 0);
    memcpy(o, "book\0\0\0\0mark", 12); make(&d, "abime2", 0);
    if (!apfs) for (two = 2; two <= 3; two++) {
        char nm[40];
        T("alias/Sous Dossier/cible.txt", f, s); old(&t, two, 1, 1); snprintf(nm, sizeof(nm), "ancien%d", two); make(&d, nm, 1);
        if (two == 2) { old(&t, two, 1, 0); make(&d, "ancien-numero", 1); }
        T("alias/Sous Dossier", s, d); old(&t, two, 1, 1); snprintf(nm, sizeof(nm), "ancien-dossier%d", two); make(&d, nm, 1);
    }
    OK(fs_rename(&v, &s, n, W(n, "bouge.txt"), &top, m, W(m, "Bouge ici.txt"), 0));
    OK(fs_rw_end(&v)); fs_unmount(&v); mount(); d = look(&top, "alias"); s = look(&d, "Sous Dossier");
#define CIBLE "\\alias\\Sous Dossier\\cible.txt"
    leads(&d, "signet", 0, CIBLE); leads(&d, "signet-dossier", 1, "\\alias\\Sous Dossier"); leads(&d, "demarrage", 0, CIBLE);
    if (!v.case_sensitive || apfs) leads(&d, "casse", 0, CIBLE);
    leads(&d, "signet-bouge", 0, "\\Bouge ici.txt");
    leads(&d, "perdu", 0, NULL); leads(&d, "ailleurs", 0, NULL); leads(&d, "abime", 0, NULL); leads(&d, "abime2", 0, NULL);
    if (!apfs) {
        leads(&d, "renomme", 0, CIBLE);
        leads(&d, "ancien2", 0, CIBLE); leads(&d, "ancien3", 0, CIBLE); leads(&d, "ancien-numero", 0, CIBLE);
        leads(&d, "ancien-dossier2", 1, "\\alias\\Sous Dossier"); leads(&d, "ancien-dossier3", 1, "\\alias\\Sous Dossier");
    }
    /* Jamais transforme en autre lien ni en fichier vide ; renomme et supprime comme un fichier. */
    { uint16_t w[32];
      for (two = 0; two < (apfs ? 1 : 2); two++) {
          const char *who = two ? "ancien2" : "signet";
          YES(fs_drop_link(&v, &d, n, W(n, who), 0, &al1) == HFSP_E_NOTEMPTY);
          YES(fs_make_link(&v, &d, n, W(n, who), 0, w, W(w, "x"), FS_TO_HERE, &al1) == HFSP_E_NOTEMPTY); } }
    OK(fs_rename(&v, &d, n, W(n, "signet-dossier"), &top, m, W(m, "Alias du dossier"), 0)); leads(&top, "Alias du dossier", 1, "\\alias\\Sous Dossier");
    OK(fs_remove(&v, &d, n, W(n, "casse"))); f = look(&s, "cible.txt"); YES(f.size == 15);
    if (in) {       /* lien absolu dans un conteneur a plusieurs volumes */
        uint16_t w[64]; char to[300]; uint32_t len = 0; int form; struct fs_info i;
        mk(&d, "absolu", 0, NULL, 0); snprintf(to, sizeof(to), "\\%s\\alias\\Sous Dossier\\cible.txt", in);
        { static uint16_t t2[1024];
          OK(fs_make_link(&v, &d, n, W(n, "absolu"), 0, w + 0, W(w, "\\Non\\a"), FS_TO_HERE, &i) == HFSP_E_UNSUPPORTED ? 0 : 1);
          OK(fs_make_link(&v, &d, n, W(n, "absolu"), 0, t2, W(t2, to), FS_TO_HERE, &i));
          OK(fs_read_link(&v, &i, t2, &len, &form)); YES(len == strlen(to) && t2[len - 1] == 't' && t2[1] == (uint8_t)in[0]); }
    }
    OK(fs_rw_end(&v)); fs_unmount(&v);
    puts("alias : OK");
    return 0;
}
