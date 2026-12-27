/* SPDX-License-Identifier: GPL-2.0-only */
/* Verification et reparation d'un volume Windows. Partage entre apfshfs-disk et les DLL de chkdsk (chkdsk.c). */
#ifndef VERIFIER_H
#define VERIFIER_H
#include <windows.h>

enum { VERIFY_DONE, VERIFY_FOREIGN, VERIFY_BUSY, VERIFY_NOSPACE, VERIFY_FAILED };
typedef struct { DWORD Error; ULONG Found, Left, Files, Folders, Skipped; }      /* Skipped : volumes APFS non controles en entier */ VERIFY_RESULT;

enum { VERIFY_APFS = 1, VERIFY_HFSPLUS = 2, VERIFY_HFS = 4, VERIFY_ALL = 7 };

/* Device : \\.\X: ou \\?\Volume{...} sans barre finale. Say recoit des lignes en UTF-8.
 * Force : demonte un volume occupe, si Fix.
 * N'ecrit rien si Fix est faux, ni sur un volume dont le format n'est pas dans Kinds. */
int VerifyVolume(const wchar_t *Device, int Kinds, BOOL Fix, BOOL Force, void (*Say)(void *Context, const char *Line), void *Context, VERIFY_RESULT *Result);
#endif
