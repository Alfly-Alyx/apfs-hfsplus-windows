/* SPDX-License-Identifier: GPL-2.0-only */
/* Zones de BitLocker imitees : ZONES="debut+longueur,...", en octets. Tout ce qui y est ecrit arrete l'essai. */
#include "../core/fs.h"
static struct fs_zone zone[BITLOCKER_ZONES]; static uint32_t nzone;
static void zones_lire(void)
{
    const char *s = getenv("ZONES"); char *e;
    while (s && *s && nzone < BITLOCKER_ZONES) { zone[nzone].off = strtoull(s, &e, 0); zone[nzone].len = strtoull(e + 1, &e, 0); nzone++; s = *e ? e + 1 : e; }
}
static void zones_hors(uint64_t off, uint64_t len, const char *quoi)
{ if (zones_touch(zone, nzone, off, len)) { fprintf(stderr, "%s dans une zone de BitLocker : %llu+%llu\n", quoi, (unsigned long long)off, (unsigned long long)len); exit(3); } }
/* Le volume a-t-il le fichier qui prend ces zones ? Memes conditions que l'utilitaire et le driver. */
static inline int zones_tenues(const struct hfsp_ops *io, uint64_t size, const char *mdp)
{
    static struct fs_vol v; int e = fs_mount(&v, io, NULL, size);
    if (e) return e;
    if (mdp) e = fs_unlock(&v, 1, (const uint8_t *)mdp, (uint32_t)strlen(mdp));
    if (!e) e = fs_guard_check(&v, zone, nzone);
    fs_unmount(&v); return e;
}
