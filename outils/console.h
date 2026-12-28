/* SPDX-License-Identifier: GPL-2.0-only */
/* Texte vers la console d'une commande de Windows, ou vers le fichier qui la remplace. */
#ifndef CONSOLE_H
#define CONSOLE_H
#include <windows.h>
typedef struct { PVOID Table, Reserved; PWSTR String; } DSTRING;    /* objet de ulib.dll : ne lire que String */
void Print(PCWSTR Text);
/* Chemin NT recu de chkdsk ou de format, rendu lisible par CreateFile. */
BOOL DevicePath(PCWSTR Name, PWSTR Path, size_t Max);
#endif
