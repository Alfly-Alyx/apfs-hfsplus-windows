/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BITLOCKER_H
#define BITLOCKER_H
#include <windows.h>
/* Volume : ouvert, meme sans droit de lecture. Faux aussi quand Windows ne lui connait pas de disque, ou si ce disque ne peut pas etre lu. */
BOOL UnderBitLocker(HANDLE Volume);
#endif
