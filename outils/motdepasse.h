/* SPDX-License-Identifier: GPL-2.0-only */
/* Demande un mot de passe avec la fenetre de Windows. Il n'est ni enregistre ni ecrit dans un journal. */
#ifndef MOTDEPASSE_H
#define MOTDEPASSE_H
#include <windows.h>
#define PASSWORD_BYTES 1024u        /* UTF-8, comme le driver */
typedef struct { BYTE Text[PASSWORD_BYTES]; DWORD Length; } PASSWORD;

/* Name : ce qu'on ouvre, montre a la place du nom d'utilisateur. Error : erreur Windows de l'essai precedent, 0 la premiere fois.
 * Rend ERROR_SUCCESS, ERROR_CANCELLED si la personne renonce, ou une autre erreur. A effacer avec SecureZeroMemory. */
DWORD AskPassword(HWND Parent, PCWSTR Title, PCWSTR Text, PCWSTR Name, DWORD Error, PASSWORD *Out);
/* Nouveau mot de passe : deux saisies identiques et non vides. Memes codes. */
DWORD NewPassword(HWND Parent, PCWSTR Title, PCWSTR Name, PASSWORD *Out);
#endif
