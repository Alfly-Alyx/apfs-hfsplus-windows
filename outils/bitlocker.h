/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BITLOCKER_H
#define BITLOCKER_H
#include <windows.h>
#include "../core/bitlocker.h"
/* Volume : ouvert, meme sans droit de lecture. Faux aussi quand Windows ne lui connait pas de disque, ou si ce disque ne peut pas etre lu. */
BOOL UnderBitLocker(HANDLE Volume);
/* De meme, et place de ses zones. Rend leur nombre ; 0 : elle n'est pas connue, rien ne doit etre ecrit. */
BOOL BitLockerZones(HANDLE Volume, struct fs_zone Zones[BITLOCKER_ZONES], DWORD *Count);
#endif
