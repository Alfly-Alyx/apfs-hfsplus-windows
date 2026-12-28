/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * uapfscrypt.dll : cree un volume APFS a mot de passe avec la commande de Windows, format X: /fs:APFSCRYPT.
 *
 * Windows charge "U" + le nom demande + ".dll" depuis System32 et appelle FormatEx ; il a deja demande lui-meme la
 * confirmation. Interface non documentee par Microsoft : la structure ci-dessous est celle qu'on observe.
 * Le mot de passe est saisi deux fois dans la fenetre de Windows ; il ne passe jamais par la ligne de commande.
 */
#include <windows.h>
#include <stdio.h>
#include "formater.h"
#include "../outils/bitlocker.h"
#include "../outils/console.h"
#include "../outils/motdepasse.h"
#include "../outils/textes.h"

typedef struct { USHORT Reserved[2]; ULONG Flags; DSTRING *Label; } FORMAT_OPTIONS;
#define OPTION_QUICK    0x1         /* /q */
#define OPTION_DISMOUNT 0x4         /* /x */

static BOOL CALLBACK Progress(PVOID Context, ULONG Percent)
{
    ULONG *Last = Context;
    WCHAR t[80];
    DWORD Mode;
    if (Percent == *Last || !GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &Mode)) return TRUE;
    *Last = Percent;
    _snwprintf(t, ARRAYSIZE(t), T(L"\r%lu %% effectués.", L"\r%lu percent completed."), Percent);
    Print(t);
    return TRUE;
}

/* Deux saisies identiques. Rend ERROR_CANCELLED si la personne renonce. */
static DWORD NewPassword(PCWSTR Name, PASSWORD *Out)
{
    PCWSTR Title = T(L"Nouveau volume APFS chiffré", L"New encrypted APFS volume");
    PASSWORD Again;
    DWORD rc, Error = 0;
    BOOL Same = FALSE;
    while (!Same) {
        rc = AskPassword(GetConsoleWindow(), Title, Error ? T(L"Les deux saisies étaient différentes ou vides. Choisissez le mot de passe du volume.", L"The two entries were different or empty. Choose the password of the volume.") :
            T(L"Choisissez le mot de passe du volume. S'il est perdu, le contenu l'est aussi.", L"Choose the password of the volume. If it is lost, so are the contents."), Name, 0, Out);
        if (rc) return rc;
        Error = 1;
        if (!Out->Length) continue;
        rc = AskPassword(GetConsoleWindow(), Title, T(L"Saisissez une seconde fois le même mot de passe.", L"Enter the same password a second time."), Name, 0, &Again);
        Same = !rc && Again.Length == Out->Length && !memcmp(Again.Text, Out->Text, Again.Length);
        SecureZeroMemory(&Again, sizeof(Again));
        if (rc) return rc;
    }
    return ERROR_SUCCESS;
}

/* Ce que la fenetre montre : la lettre du lecteur plutot que \\?\Volume{...}. Vrai si le volume est protege par BitLocker
 * et que la place de ses zones n'est pas connue. */
static BOOL Look(PCWSTR Volume, PWSTR Name, DWORD Max)
{
    WCHAR Path[MAX_PATH], Root[] = L"A:\\", Same[60];
    struct fs_zone Zones[BITLOCKER_ZONES];
    DWORD Count;
    BOOL Locked = FALSE;
    size_t n;
    HANDLE h;
    Name[0] = 0;
    if (!DevicePath(Volume, Path, ARRAYSIZE(Path))) return FALSE;
    h = CreateFileW(Path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) { Locked = BitLockerZones(h, Zones, &Count) && !Count; CloseHandle(h); }
    n = wcslen(Path);
    _snwprintf(Name, Max, L"%ls", wcsncmp(Path, L"\\\\?\\", 4) ? Path : Path + 4);
    Name[Max - 1] = 0;
    for (; Root[0] <= L'Z'; Root[0]++)
        if (GetVolumeNameForVolumeMountPointW(Root, Same, ARRAYSIZE(Same)) && !_wcsnicmp(Same, Path, n) && !wcscmp(Same + n, L"\\")) {
            _snwprintf(Name, Max, L"%lc:", Root[0]);
            break;
        }
    return Locked;
}

static void Explain(DWORD rc)
{
    WCHAR t[600], w[400];
    switch (rc) {
    case ERROR_CANCELLED:      Print(T(L"Annulé. Rien n'a été écrit.\r\n", L"Cancelled. Nothing was written.\r\n")); return;
    case ERROR_ACCESS_DENIED:  Print(T(L"Le volume est utilisé par un programme, ou la commande n'est pas lancée en administrateur. Rien n'a été écrit.\r\nPour le démonter de force : /X.\r\n",
                                       L"The volume is in use by a program, or the command is not run as administrator. Nothing was written.\r\nTo force it to dismount: /X.\r\n")); return;
    case ERROR_DISK_FULL:      Print(T(L"Le volume est trop petit.\r\n", L"The volume is too small.\r\n")); return;
    case ERROR_NOT_SUPPORTED:  Print(T(L"Le volume est trop grand.\r\n", L"The volume is too large.\r\n")); return;
    case ERROR_LABEL_TOO_LONG: Print(T(L"Le nom de volume est trop long.\r\n", L"The volume label is too long.\r\n")); return;
    case ERROR_INVALID_PARAMETER: Print(T(L"Taille d'unité d'allocation impossible : APFS utilise 4096.\r\n", L"Impossible allocation unit size: APFS uses 4096.\r\n")); return;
    case FORMAT_E_BITLOCKER:   Print(T(L"Ce volume est protégé par BitLocker. Désactivez d'abord BitLocker sur ce volume. Rien n'a été écrit.\r\n",
                                       L"This volume is protected by BitLocker. Turn off BitLocker on it first. Nothing was written.\r\n")); return;
    }
    if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, rc, 0, w, ARRAYSIZE(w), NULL)) w[0] = 0;
    _snwprintf(t, ARRAYSIZE(t), T(L"Le formatage a échoué (erreur %lu). %ls\r\n", L"The format failed (error %lu). %ls\r\n"), rc, w);
    t[ARRAYSIZE(t) - 1] = 0;
    Print(t);
}

BOOL WINAPI FormatEx(DSTRING *Volume, PVOID Message, FORMAT_OPTIONS *Options, ULONG Unknown)
{
    WCHAR Path[MAX_PATH], Name[MAX_PATH];
    ULONG Last = ~0u;
    PASSWORD p;
    FORMAT_PASSWORD Secret = { p.Text, 0 };
    VOLFMT_REQUEST r = { sizeof(r), 0, Path, FORMAT_ENCRYPTED, L"", 0, Progress, &Last };
    size_t n = Volume && Volume->String ? wcslen(Volume->String) : 0;
    DWORD rc;
    (void)Message; (void)Unknown;           /* APFS n'a qu'une taille de bloc, 4096 */
    if (!n || n >= ARRAYSIZE(Path)) { SetLastError(ERROR_INVALID_NAME); return FALSE; }
    wcscpy(Path, Volume->String);
    if (Path[n - 1] == L'\\') Path[n - 1] = 0;
    if (Options) {
        if (Options->Flags & OPTION_QUICK) r.Flags |= VOLFMT_QUICK;
        if (Options->Flags & OPTION_DISMOUNT) r.Flags |= VOLFMT_FORCE;
        if (Options->Label && Options->Label->String) r.Label = Options->Label->String;
    }
    rc = Look(Path, Name, ARRAYSIZE(Name)) ? (DWORD)FORMAT_E_BITLOCKER : NewPassword(Name, &p);
    if (!rc) {
        Secret.Length = p.Length;
        rc = FormatRun(&r, &Secret);
        if (Last != ~0u) Print(L"\r\n");
    }
    SecureZeroMemory(&p, sizeof(p));
    if (rc) Explain(rc);
    else Print(T(L"Volume APFS chiffré créé.\r\n", L"Encrypted APFS volume created.\r\n"));
    SetLastError(rc);
    return !rc;
}
