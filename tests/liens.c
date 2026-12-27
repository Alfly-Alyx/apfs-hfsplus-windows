// SPDX-License-Identifier: GPL-2.0-only
/*
 * Liens symboliques HFS+ et APFS par la facade : creation, cible, nature, retrait, suppression.
 *   liens IMAGE        l'image garde quelques fichiers et liens connus, relus par l'essai Windows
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
#define OK(x) do { int e_ = (x); if (e_) { fprintf(stderr, "ECHEC ligne %d : %d (%s)\n", __LINE__, e_, #x); exit(1); } } while (0)
#define YES(x) OK((x) ? 0 : 99)

static uint32_t W(uint16_t *o, const char *s) { uint32_t n = 0; while (*s) o[n++] = (uint8_t)*s++; return n; }
static struct fs_info look(const struct fs_info *d, const char *s)
{ struct fs_info i; uint16_t n[256], r[256], rl; OK(fs_lookup(&v, d, n, W(n, s), &i, r, &rl)); return i; }
static struct fs_info mk(const struct fs_info *d, const char *s, int dir, const char *text)
{
    struct fs_info i; uint16_t n[256]; uint8_t b[4096];
    OK(fs_create(&v, d, n, W(n, s), dir, &i));
    if (text) {
        struct fs_map m; uint64_t at, run;
        memset(b, 0, sizeof(b)); strcpy((char *)b, text);
        OK(fs_reserve(&v, &i, strlen(text)));
        OK(fs_map_file(&v, &i, &m)); OK(fs_map_offset(&v, &m, 0, &at, &run)); fs_map_free(&v, &m);
        OK(wt(NULL, at, b, 4096)); OK(fs_set_size(&v, &i, strlen(text), 0));
    }
    return i;
}
static struct fs_info ln(const struct fs_info *d, const char *s, int dir, const char *to, int form)
{
    struct fs_info i; uint16_t n[256], t[2048];
    mk(d, s, dir, NULL);
    OK(fs_make_link(&v, d, n, W(n, s), dir, t, W(t, to), form, &i));
    return i;
}
static void is(const struct fs_info *d, const char *s, int link, const char *to, int form)
{
    struct fs_info i = look(d, s); uint16_t t[FS_LINK_MAX], w[2048]; uint32_t n, k; int f;
    YES(i.kind == HFSP_SYMLINK && i.link == link && !i.size);
    OK(fs_read_link(&v, &i, t, &n, &f));
    k = W(w, to);
    if (n != k || memcmp(t, w, 2 * n) || f != form) {
        uint32_t j; fprintf(stderr, "%s : forme %d, cible ", s, f); for (j = 0; j < n; j++) fputc(t[j], stderr); fputc('\n', stderr); exit(1);
    }
}
static void mount(uint64_t size) { OK(fs_mount(&v, &ops, NULL, size)); OK(fs_rw_begin(&v, 512, 134500000000000000ull, 3600)); }

int main(int c, char **a)
{
    struct fs_info r, d, i; uint16_t n[256]; char big[1100]; uint64_t size;
    if (c < 2 || !(img = fopen(a[1], "r+b"))) return 2;
    setvbuf(img, NULL, _IONBF, 0);
    fseeko(img, 0, SEEK_END); size = (uint64_t)ftello(img);
    mount(size); r = v.root;
    d = mk(&r, "dossier", 1, NULL);
    mk(&d, "fichier.txt", 0, "contenu du fichier");
    mk(&r, "racine.txt", 0, "a la racine");
    ln(&r, "vers-fichier", 0, "dossier\\fichier.txt", FS_TO_HERE);
    ln(&r, "vers-dossier", 1, "dossier", FS_TO_HERE);
    ln(&d, "remonte", 0, "..\\racine.txt", FS_TO_HERE);
    ln(&d, "absolu", 1, "\\dossier", FS_TO_HERE);
    ln(&r, "chaine", 1, "dossier\\absolu\\absolu", FS_TO_HERE);
    ln(&r, "perdu", 0, "nulle\\part", FS_TO_HERE);
    ln(&r, "perdu-dossier", 1, "nulle\\part", FS_TO_HERE);
    ln(&r, "boucle", 0, "boucle", FS_TO_HERE);
    ln(&r, "jonction", 1, "\\??\\C:\\Windows", FS_TO_JUNCTION);
    ln(&r, "ailleurs", 0, "\\??\\C:\\Windows\\win.ini", FS_TO_LINK);
    OK(fs_rw_end(&v)); fs_unmount(&v); mount(size); r = v.root; d = look(&r, "dossier");
    is(&r, "vers-fichier", FS_LINK_FILE, "dossier\\fichier.txt", FS_TO_HERE);
    is(&r, "vers-dossier", FS_LINK_DIR, "dossier", FS_TO_HERE);
    is(&d, "remonte", FS_LINK_FILE, "..\\racine.txt", FS_TO_HERE);
    is(&d, "absolu", FS_LINK_DIR, "\\dossier", FS_TO_HERE);
    is(&r, "chaine", FS_LINK_DIR, "dossier\\absolu\\absolu", FS_TO_HERE);
    is(&r, "perdu", FS_LINK_FILE, "nulle\\part", FS_TO_HERE);
    is(&r, "perdu-dossier", FS_LINK_DIR, "nulle\\part\\", FS_TO_HERE);
    is(&r, "boucle", FS_LINK_FILE, "boucle", FS_TO_HERE);
    is(&r, "jonction", FS_LINK_DIR, "\\??\\C:\\Windows\\", FS_TO_JUNCTION);
    is(&r, "ailleurs", FS_LINK_FILE, "\\??\\C:\\Windows\\win.ini", FS_TO_LINK);
    /* Refus : contenu, cible trop longue. */
    { uint16_t t[2048]; YES(fs_make_link(&v, &r, n, W(n, "racine.txt"), 0, t, W(t, "x"), FS_TO_HERE, &i) == HFSP_E_NOTEMPTY);
      YES(fs_make_link(&v, &r, n, W(n, "dossier"), 1, t, W(t, "x"), FS_TO_HERE, &i) == HFSP_E_NOTEMPTY);
      memset(big, 'a', sizeof(big)); for (c = 50; c < 1099; c += 50) big[c] = '\\'; big[1099] = 0;
      mk(&r, "long", 0, NULL);
      YES(fs_make_link(&v, &r, n, W(n, "long"), 0, t, W(t, big), FS_TO_HERE, &i) == HFSP_E_UNSUPPORTED);
      big[1000] = 0; OK(fs_make_link(&v, &r, n, W(n, "long"), 0, t, W(t, big), FS_TO_HERE, &i)); is(&r, "long", FS_LINK_FILE, big, FS_TO_HERE); }
    /* Retirer un lien rend un element vide ; supprimer un lien laisse sa cible. */
    OK(fs_drop_link(&v, &r, n, W(n, "perdu-dossier"), 1, &i)); YES(i.kind == HFSP_DIR);
    OK(fs_drop_link(&v, &r, n, W(n, "perdu"), 0, &i)); YES(i.kind == HFSP_FILE);
    OK(fs_remove(&v, &r, n, W(n, "chaine"))); OK(fs_remove(&v, &r, n, W(n, "long")));
    OK(fs_rename(&v, &r, n, W(n, "boucle"), &d, n, W(n, "boucle"), 0)); is(&d, "boucle", FS_LINK_FILE, "boucle", FS_TO_HERE);
    i = look(&d, "fichier.txt"); YES(i.size == 18);
    /* Liens physiques : meme fichier sous plusieurs noms, chaque nom supprimable. */
    { uint16_t m[256]; struct fs_info x, y; const char *who[] = { "racine.txt", "un", "deux", "trois" }; uint32_t k;
      x = look(&r, "racine.txt");
      OK(fs_link(&v, &r, n, W(n, "racine.txt"), &r, m, W(m, "un")));
      OK(fs_link(&v, &r, n, W(n, "un"), &d, m, W(m, "deux")));
      OK(fs_link(&v, &d, n, W(n, "deux"), &r, m, W(m, "trois")));
      YES(fs_link(&v, &r, n, W(n, "un"), &r, m, W(m, "trois")) == HFSP_E_EXIST);
      YES(fs_link(&v, &r, n, W(n, "dossier"), &r, m, W(m, "non")) == HFSP_E_UNSUPPORTED);
      for (k = 0; k < 4; k++) { y = look(k == 2 ? &d : &r, who[k]); YES(y.id == x.id && y.links == 4 && y.size == 11); }
      OK(fs_rw_end(&v)); fs_unmount(&v); mount(size); r = v.root; d = look(&r, "dossier");
      OK(fs_rename(&v, &d, n, W(n, "deux"), &r, m, W(m, "Deux !"), 0));
      OK(fs_remove(&v, &r, n, W(n, "un")));
      mk(&d, "quatre", 0, "x"); OK(fs_link(&v, &d, n, W(n, "quatre"), &d, m, W(m, "cinq")));
      OK(fs_remove(&v, &d, n, W(n, "quatre"))); OK(fs_remove(&v, &d, n, W(n, "cinq")));
      OK(fs_remove(&v, &r, n, W(n, "racine.txt"))); y = look(&r, "trois"); YES(y.links == 2 && y.id == x.id);
      mk(&d, "physique-1", 0, "partage"); OK(fs_link(&v, &d, n, W(n, "physique-1"), &r, m, W(m, "physique-2")));
      OK(fs_link(&v, &r, n, W(n, "trois"), &r, m, W(m, "racine.txt"))); }
    OK(fs_rw_end(&v)); fs_unmount(&v);
    puts("liens : OK");
    return 0;
}
