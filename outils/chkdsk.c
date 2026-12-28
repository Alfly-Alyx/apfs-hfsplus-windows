/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * uapfs.dll, uhfs+.dll et uhfs.dll : ChkdskEx pour un seul format chacune (FORMAT, voir build.sh), appelee par le
 * uraw.dll commun de VolFormat. Interface : sdk/volchk.h de VolFormat. Rien n'est ecrit sur un volume d'un autre format.
 *
 * *ExitStatus et retour : 0 TRUE sain ; 1 TRUE tout corrige ; 3 TRUE anomalies restantes ; 3 FALSE controle
 * impossible (GetLastError) ; 3 FALSE et ERROR_UNRECOGNIZED_VOLUME : pas ce format.
 */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include "verifier.h"
#include "textes.h"
#include "console.h"

typedef struct { UCHAR Major, Minor; ULONG Flags; } CHKDSK_OPTIONS;
#define CHKDSK_BADSECTORS 0x6       /* /r */
#define CHKDSK_DISMOUNT   0x100     /* /x */

static void Say(void *Context, const char *Line)
{
    wchar_t w[603];
    int n = MultiByteToWideChar(CP_UTF8, 0, Line, -1, w, 600);
    (void)Context;
    if (n) { wcscpy(w + n - 1, L"\r\n"); Print(w); }
}

BOOL WINAPI ChkdskEx(DSTRING *Volume, PVOID Message, BOOLEAN Fix, CHKDSK_OPTIONS *Options, PULONG ExitStatus)
{
    VERIFY_RESULT r;
    wchar_t Path[MAX_PATH + 32], t[300];
    int Status;
    (void)Message;
    *ExitStatus = 3;
    if (!Volume || !Volume->String || !DevicePath(Volume->String, Path, ARRAYSIZE(Path))) { SetLastError(ERROR_INVALID_NAME); return FALSE; }
    Status = VerifyVolume(Path, FORMAT, Fix != 0, Options && (Options->Flags & CHKDSK_DISMOUNT), Say, NULL, &r);
    switch (Status) {
    case VERIFY_FOREIGN:
        SetLastError(ERROR_UNRECOGNIZED_VOLUME);
        return FALSE;
    case VERIFY_BUSY:
        Print(T(L"Le volume est utilise par un programme : fermez ses fichiers puis recommencez. Rien n'a ete ecrit.\r\n", L"The volume is in use by a program: close its files and try again. Nothing was written.\r\n"));
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    case VERIFY_FAILED:
        _snwprintf(t, ARRAYSIZE(t), T(L"Controle impossible ou interrompu (erreur %lu).\r\n", L"Check impossible or interrupted (error %lu).\r\n"), r.Error);
        Print(t);
        SetLastError(r.Error ? r.Error : ERROR_GEN_FAILURE);
        return FALSE;
    case VERIFY_NOSPACE:
        Print(T(L"Pas assez d'espace libre pour tout corriger.\r\n", L"Not enough free space to fix everything.\r\n"));
        r.Left = r.Left ? r.Left : 1;
        break;
    }
    if (Fix && Options && (Options->Flags & CHKDSK_BADSECTORS)) Print(T(L"La recherche de secteurs defectueux n'est pas faite.\r\n", L"The search for bad sectors is not done.\r\n"));
    if (r.Skipped) { _snwprintf(t, ARRAYSIZE(t), T(L"Volumes non controles en entier : %lu.\r\n", L"Volumes not fully checked: %lu.\r\n"), r.Skipped); Print(t); }
    _snwprintf(t, ARRAYSIZE(t), T(L"%lu fichiers, %lu dossiers, %lu anomalies", L"%lu files, %lu folders, %lu errors"), r.Files, r.Folders, r.Found);
    Print(t);
    if (r.Found) { _snwprintf(t, ARRAYSIZE(t), Fix ? T(L", il en reste %lu", L", %lu remaining") : T(L" ; chkdsk /f les corrige", L"; chkdsk /f fixes them"), r.Left); Print(t); }
    Print(L".\r\n");
    *ExitStatus = !r.Found && Status == VERIFY_DONE ? 0 : Fix && !r.Left ? 1 : 3;
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}
