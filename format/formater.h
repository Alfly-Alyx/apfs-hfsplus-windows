/* SPDX-License-Identifier: GPL-2.0-only */
/* Entree commune du formatage, pour VolFormat (FormatVolume) et pour la commande format de Windows (commande.c). */
#ifndef FORMATER_H
#define FORMATER_H
#include "volformat/volfmt.h"

/* APFS a mot de passe : seulement si MOT_DE_PASSE est defini, et jamais par VolFormat, dont l'interface n'a pas de mot de passe. */
#define FORMAT_ENCRYPTED L"APFS encrypted"
typedef struct { const BYTE *Text; DWORD Length; } FORMAT_PASSWORD;     /* UTF-8, sans zero final */

/* Volume protege par BitLocker : rien n'a ete ecrit. FVE_E_NOT_DECRYPTED, dont Windows a le texte : le lecteur doit d'abord etre dechiffre. */
#define FORMAT_E_BITLOCKER 0x80310039u

DWORD FormatRun(const VOLFMT_REQUEST *Request, const FORMAT_PASSWORD *Password);
#endif
