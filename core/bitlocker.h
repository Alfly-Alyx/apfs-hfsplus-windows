/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CORE_BITLOCKER_H
#define CORE_BITLOCKER_H
#include <stdint.h>
#include <string.h>

struct fs_zone { uint64_t off, len; };      /* octets, depuis le debut du volume */

/* Une fois deverrouille par BitLocker, un volume montre son contenu, sauf les zones que BitLocker garde pour lui : trois de 64 Kio et la
 * copie du debut du volume. Elles se lisent comme des zeros, et une ecriture s'y perd. Un volume cree sous BitLocker les donne a un fichier
 * protege (fs_guard_make) ; sans ce fichier, rien n'est ecrit. */
#define BITLOCKER_ZONES 4
#define BITLOCKER_AREA  65536u
#define BITLOCKER_COPY  (64ull << 20)       /* copie du debut : 8 Kio, plus de 5 Mo pour BitLocker To Go ; jamais vue plus grande */

static inline uint64_t bl_le(const uint8_t *p, uint32_t n) { uint64_t v = 0; while (n--) v = v << 8 | p[n]; return v; }

/* Premier secteur d'une partition, lu sur le disque physique : est-elle protegee par BitLocker ? Rend l'octet ou sont notees les places des
 * trois zones, 0 si elle ne l'est pas. first : 512 octets. */
static inline uint32_t is_bitlocker(const uint8_t *first)
{
    static const uint8_t togo[16] = { 0x3b, 0xd6, 0x67, 0x49, 0x29, 0x2e, 0xd8, 0x4a, 0x83, 0x99, 0xf6, 0xa3, 0x39, 0xe3, 0xd0, 0x01 };
    if (!memcmp(first + 3, "-FVE-FS-", 8)) return 176;
    return !memcmp(first + 3, "MSWIN4.1", 8) && !memcmp(first + 424, togo, 16) ? 440 : 0;       /* BitLocker To Go */
}

/* Place des trois zones ; faux si elle n'est pas connue. */
static inline int bitlocker_where(const uint8_t *first, uint64_t size, uint64_t where[3])
{
    uint32_t i, at = is_bitlocker(first);
    if (!at) return 0;
    for (i = 0; i < 3; i++) {
        where[i] = bl_le(first + at + 8 * i, 8);
        if (!where[i] || where[i] % 4096 || where[i] >= size || size - where[i] < BITLOCKER_AREA) return 0;
    }
    return 1;
}

/* Les zones a eviter. meta : debut des trois zones, lu sur le disque physique. Faux si l'une n'est pas celle attendue, ou si le volume n'est
 * pas chiffre en entier : BitLocker peut alors deplacer des donnees. */
static inline int bitlocker_zones(const uint64_t where[3], const uint8_t *const meta[3], uint64_t size, struct fs_zone zone[BITLOCKER_ZONES])
{
    const uint8_t *m = meta[0];
    int i, j;
    for (i = 0; i < 3; i++) {
        const uint8_t *b = meta[i];
        if (memcmp(b, "-FVE-FS-", 8) || bl_le(b + 10, 2) != 2 || bl_le(b + 12, 2) != 4 || bl_le(b + 14, 2) != 4) return 0;
        for (j = 0; j < 3; j++) if (bl_le(b + 32 + 8 * j, 8) != where[j]) return 0;
        if (memcmp(b + 56, m + 56, 8) || memcmp(b + 28, m + 28, 4)) return 0;
        zone[i].off = where[i]; zone[i].len = BITLOCKER_AREA;
    }
    zone[3].off = bl_le(m + 56, 8); zone[3].len = bl_le(m + 28, 4) * 512;
    return zone[3].off && zone[3].off % 512 == 0 && zone[3].len && zone[3].len <= BITLOCKER_COPY && zone[3].off < size && zone[3].len <= size - zone[3].off;
}

static inline int zones_touch(const struct fs_zone *z, uint32_t n, uint64_t off, uint64_t len)
{
    for (; n--; z++) if (off < z->off + z->len && z->off < off + len) return 1;
    return 0;
}

/* Decoupe [off, off + len[ : octets jusqu'au prochain bord d'une zone. *in : ils sont dans une zone. */
static inline uint64_t zones_step(const struct fs_zone *z, uint32_t n, uint64_t off, uint64_t len, int *in)
{
    *in = 0;
    for (; n--; z++) {
        if (off >= z->off && off < z->off + z->len) { *in = 1; if (z->off + z->len - off < len) len = z->off + z->len - off; }
        else if (z->off > off && z->off - off < len) len = z->off - off;
    }
    return len;
}

/* Blocs touches par les zones, tries et reunis ; base : place du bloc 0. Rend leur nombre, 0 si une zone n'est pas dans les blocs. */
static inline uint32_t zones_blocks(const struct fs_zone *z, uint32_t n, uint64_t base, uint32_t bs, uint64_t total, struct fs_zone out[BITLOCKER_ZONES])
{
    uint32_t i, j, k = 0;
    if (n > BITLOCKER_ZONES) return 0;
    for (i = 0; i < n; i++) {
        struct fs_zone r;
        if (z[i].off < base) return 0;
        r.off = (z[i].off - base) / bs;
        r.len = (z[i].off - base + z[i].len + bs - 1) / bs - r.off;
        if (r.off >= total || r.len > total - r.off) return 0;
        for (j = i; j && out[j - 1].off > r.off; j--) out[j] = out[j - 1];
        out[j] = r;
    }
    for (i = 1; i < n; i++) {
        if (out[i].off > out[k].off + out[k].len) out[++k] = out[i];
        else if (out[i].off + out[i].len > out[k].off + out[k].len) out[k].len = out[i].off + out[i].len - out[k].off;
    }
    return n ? k + 1 : 0;
}

#endif
