/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CORE_BITLOCKER_H
#define CORE_BITLOCKER_H
#include <stdint.h>
#include <string.h>

/* Premier secteur d'une partition, lu sur le disque physique : est-elle protegee par BitLocker ? Une fois deverrouille, le volume, lui,
 * montre son contenu. BitLocker y garde plusieurs zones de 64 Kio qui se lisent comme des zeros et ou une ecriture se perd sans erreur : nos
 * formats ne les evitent pas, donc rien n'y est ecrit. first : 512 octets. */
static inline int is_bitlocker(const uint8_t *first)
{
    static const uint8_t togo[16] = { 0x3b, 0xd6, 0x67, 0x49, 0x29, 0x2e, 0xd8, 0x4a, 0x83, 0x99, 0xf6, 0xa3, 0x39, 0xe3, 0xd0, 0x01 };
    return !memcmp(first + 3, "-FVE-FS-", 8) || (!memcmp(first + 3, "MSWIN4.1", 8) && !memcmp(first + 424, togo, 16));   /* le second : BitLocker To Go */
}

#endif
