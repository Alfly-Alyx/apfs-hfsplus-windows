// SPDX-License-Identifier: GPL-2.0-only
/*
 * Alias du Finder. Deux formes : un signet ("book") dans les donnees du fichier, depuis macOS 10.6 ; avant, un
 * enregistrement dans une ressource "alis". Formats non documentes par leur auteur : seul ce qui est bien connu est
 * lu, chaque longueur est controlee, et un contenu douteux laisse l'alias tel qu'un fichier ordinaire.
 */
#include <string.h>
#include "alias.h"

static uint32_t l32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t b16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t b32(const uint8_t *p) { return b16(p) << 16 | b16(p + 2); }

/* ---- signet --------------------------------------------------------------- */

struct book { const uint8_t *d; uint32_t len; };        /* depuis la table des matieres : origine des positions */

static const uint8_t *item(const struct book *k, uint32_t at, uint32_t *type, uint32_t *n)
{
    if (at > k->len || k->len - at < 8) return NULL;
    *n = l32(k->d + at); *type = l32(k->d + at + 4);
    return *n > k->len - at - 8 ? NULL : k->d + at + 8;
}

static const uint8_t *entry(const struct book *k, uint32_t key, uint32_t *type, uint32_t *n)
{
    uint32_t toc = l32(k->d), turn, i;
    for (turn = 0; toc && turn < 8; turn++) {
        uint32_t cnt;
        if (toc > k->len || k->len - toc < 20 || l32(k->d + toc + 4) != 0xfffffffe) return NULL;
        cnt = l32(k->d + toc + 16);
        if (cnt > (k->len - toc - 20) / 12) return NULL;
        for (i = 0; i < cnt; i++) if (l32(k->d + toc + 20 + 12 * i) == key) return item(k, l32(k->d + toc + 24 + 12 * i), type, n);
        toc = l32(k->d + toc + 12);
    }
    return NULL;
}

static int hex(uint8_t c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

int alias_bookmark(const uint8_t *b, uint32_t len, struct alias *a)
{
    struct book k;
    const uint8_t *names, *ids, *p, *vol;
    uint32_t type, n, cnt, i, skip = 0, vn = 0, at, base;
    memset(a, 0, sizeof(*a));
    if (len < 64 || memcmp(b, "book", 4)) return -1;
    base = !memcmp(b + 4, "\0\0\0\0mark", 8) ? l32(b + 16) : l32(b + 12);     /* fichier du Finder, ou signet seul */
    if (base < 16 || base > len - 4) return -1;
    k.d = b + base; k.len = len - base;
    names = entry(&k, 0x1004, &type, &n);
    if (!names || (type & ~0xffu) != 0x600 || !n || n % 4) return -1;
    cnt = n / 4;
    /* Chemin du volume : ses noms commencent celui de la cible, qui part de la racine du systeme. */
    vol = entry(&k, 0x2002, &type, &vn);
    if (vol && (type & ~0xffu) == 0x100) {
        for (at = 0; at < vn && skip < cnt; ) {
            uint32_t from;
            while (at < vn && vol[at] == '/') at++;
            for (from = at; at < vn && vol[at] != '/'; at++) {}
            if (at == from) break;
            p = item(&k, l32(names + 4 * skip), &type, &n);
            if (!p || n != at - from || memcmp(p, vol + from, n)) { skip = 0; break; }
            skip++;
        }
    }
    for (i = skip; i < cnt; i++) {
        p = item(&k, l32(names + 4 * i), &type, &n);
        if (!p || (type & ~0xffu) != 0x100 || !n || n + 1 > sizeof(a->path) - a->len || memchr(p, '/', n) || memchr(p, 0, n)) return -1;
        if (a->len) a->path[a->len++] = '/';
        memcpy(a->path + a->len, p, n); a->len += n;
        if (i + 1 == cnt && n <= sizeof(a->last)) { memcpy(a->last, p, n); a->last_len = n; }
    }
    ids = entry(&k, 0x1005, &type, &n);
    if (ids && (type & ~0xffu) == 0x600 && n == 4 * cnt) for (i = 0; i < 2 && i < cnt - skip; i++) {
        uint64_t id;
        p = item(&k, l32(ids + 4 * (cnt - 1 - i)), &type, &n);
        if (!p || (type & ~0xffu) != 0x300 || (n != 4 && n != 8)) break;
        id = l32(p) | (n == 8 ? (uint64_t)l32(p + 4) << 32 : 0);
        if (i) a->parent = id; else a->id = id;
    }
    p = entry(&k, 0x2010, &type, &n);
    if (p && (type & ~0xffu) == 0x100 && n <= sizeof(a->volume)) { memcpy(a->volume, p, n); a->volume_len = n; }
    p = entry(&k, 0x2011, &type, &n);
    if (p && (type & ~0xffu) == 0x100 && n == 36) {
        for (i = at = 0; at < n && i < 32; at++) {
            int h = hex(p[at]);
            if (h < 0) continue;
            a->uuid[i / 2] = (uint8_t)(a->uuid[i / 2] << 4 | h); i++;
        }
        a->has_uuid = i == 32;
    }
    return a->len || a->id ? 0 : -1;
}

/* ---- enregistrement ancien -------------------------------------------------- */

int alias_record(const uint8_t *b, uint32_t len, struct alias *a)
{
    uint32_t size, ver, at, i;
    memset(a, 0, sizeof(*a));
    if (len < 58) return -1;
    size = b16(b + 4); ver = b16(b + 6);
    if (size > len || size < 58) return -1;
    len = size;
    if (ver == 2) {
        if (len < 150) return -1;
        /* Noms anciens en MacRoman : gardes s'ils n'ont que des lettres simples. */
        if (b[10] < 28) { for (i = 0; i < b[10] && b[11 + i] < 0x80; i++) a->volume[i] = b[11 + i]; if (i == b[10]) a->volume_len = i; }
        a->parent = b32(b + 46);
        if (b[50] < 64) { for (i = 0; i < b[50] && b[51 + i] < 0x80; i++) a->last[i] = b[51 + i]; if (i == b[50]) a->last_len = i; }
        a->id = b32(b + 114);
        at = 150;
    } else if (ver == 3) { a->parent = b32(b + 24); a->id = b32(b + 28); at = 58; }
    else return -1;
    if ((uint32_t)a->id == ~0u) a->id = 0;
    while (len - at >= 4 && b16(b + at) != 0xffff) {
        uint32_t tag = b16(b + at), n = b16(b + at + 2);
        const uint8_t *p = b + at + 4;
        if (n > len - at - 4) return -1;
        if (tag == 18) {                                    /* chemin UTF-8 dans le volume */
            while (n && *p == '/') { p++; n--; }
            while (n && (!p[n - 1] || p[n - 1] == '/')) n--;
            if (n > sizeof(a->path) || memchr(p, 0, n)) return -1;
            memcpy(a->path, p, n); a->len = n;
            for (i = n; i && p[i - 1] != '/'; i--) {}
            if (n - i <= sizeof(a->last)) { memcpy(a->last, p + i, n - i); a->last_len = n - i; }
        }
        n = b16(b + at + 2);
        at += 4 + n + (n & 1);
        if (at > len) break;
    }
    return a->len || a->id ? 0 : -1;
}

/* ---- branche de ressources ---------------------------------------------------- */

int alias_map(const uint8_t h[16], uint64_t size, uint32_t *data, uint32_t *map, uint32_t *map_len)
{
    *data = b32(h); *map = b32(h + 4); *map_len = b32(h + 12);
    return *data >= 16 && *map >= 16 && *map_len >= 30 && (uint64_t)*map + *map_len <= size && *data < size ? 0 : -1;
}

int alias_find(const uint8_t *m, uint32_t len, uint32_t *at)
{
    uint32_t types, n, i;
    if (len < 30) return -1;
    types = b16(m + 24);
    if (types > len - 2) return -1;
    n = (b16(m + types) + 1) & 0xffff;
    if (n > (len - types - 2) / 8) return -1;
    for (i = 0; i < n; i++) {
        const uint8_t *t = m + types + 2 + 8 * i;
        uint32_t refs = types + b16(t + 6);
        if (memcmp(t, "alis", 4)) continue;
        if (refs > len || len - refs < 12) return -1;
        *at = b32(m + refs + 4) & 0xffffff;
        return 0;
    }
    return -1;
}
