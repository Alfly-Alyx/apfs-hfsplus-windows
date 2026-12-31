// SPDX-License-Identifier: GPL-2.0-only
/*
 * Entretien des volumes APFS, HFS+ et HFS : apfshfs-disk X: [/A | /D | /L | /C | /F] [/V]
 * Sans option : TRIM sur un SSD, defragmentation sur un disque a plateaux, comme "defrag /O".
 * /C verifie le volume, /F le repare. Autres lettres : celles de la commande defrag de Windows.
 * /ENCRYPT chiffre un volume APFS qui a deja un contenu, ou montre ou en est ce chiffrement.
 * Codes de retour, a ne pas changer (d'autres programmes s'y fient) :
 *   0 fait, ou rien a faire ; 1 fait : anomalies toutes corrigees, ou quelques fichiers en erreur ;
 *   2 pas un volume APFS, HFS+ ou HFS, rien n'a ete ecrit ; 3 pas fait, ou pas fini ;
 *   4 une optimisation est deja en cours sur ce disque ; 87 options invalides.
 */
#define COBJMACROS
#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <taskschd.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "../driver/demandes.h"
#include "motdepasse.h"
#include "verifier.h"
#include "textes.h"

static struct { unsigned long long Files, Split, Runs, Moved, Kept, NoRoom, Failed, Bytes, Small; } Sum;
static BOOL Verbose, CountOnly, SmallOnly;      /* SmallOnly : laisser les fichiers dont tous les morceaux sont grands */

static int Fail(const wchar_t *What, DWORD Code)
{
    wchar_t *Text = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, Code, 0,
                   (LPWSTR)&Text, 0, NULL);
    fwprintf(stderr, L"%ls : %ls (%lu)\n", What, Text ? Text : T(L"erreur", L"error"), Code);
    LocalFree(Text);
    return 1;
}

static BOOL Privilege(const wchar_t *Name)
{
    TOKEN_PRIVILEGES p = { 1, { { { 0, 0 }, SE_PRIVILEGE_ENABLED } } };
    HANDLE h;
    BOOL Ok = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &h)) return FALSE;
    if (LookupPrivilegeValueW(NULL, Name, &p.Privileges[0].Luid))
        Ok = AdjustTokenPrivileges(h, FALSE, &p, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(h);
    return Ok;
}

static BOOL Ask(HANDLE h, HFSP_GATHER *g)
{
    DWORD n;
    return DeviceIoControl(h, FSCTL_HFSP_GATHER, g, sizeof(*g), g, sizeof(*g), &n, NULL);
}

/* Attr : FILE_READ_ATTRIBUTES suffit, donc aucun conflit avec un programme qui a ouvert le fichier. */
static void OneFile(const wchar_t *Path)
{
    HFSP_GATHER g = { 0, 0, 0, HFSP_COUNT };
    HANDLE h = CreateFileW(Path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    DWORD rc = 0;
    ULONG Runs;
    if (h == INVALID_HANDLE_VALUE) { Sum.Failed++; Fail(Path, GetLastError()); return; }
    Sum.Files++;
    if (!Ask(h, &g)) { Sum.Failed++; Fail(Path, GetLastError()); CloseHandle(h); return; }
    Runs = g.Extents;
    Sum.Runs += Runs;
    Sum.Bytes += g.Target;
    Sum.Small += g.At;
    if (Runs > 1 && (!SmallOnly || g.At)) {
        Sum.Split++;
        if (!CountOnly) {
            ZeroMemory(&g, sizeof(g));
            while (!g.Done) if (!Ask(h, &g)) { rc = GetLastError(); break; }
            if (!rc) Sum.Moved++;
            else if (rc == ERROR_DISK_FULL) Sum.NoRoom++;
            else if (rc == ERROR_NOT_SUPPORTED) Sum.Kept++;
            else { Sum.Failed++; Fail(Path, rc); }
        }
        if (Verbose) wprintf(T(L"  %6lu morceaux%ls  %ls\n", L"  %6lu fragments%ls  %ls\n"), Runs, CountOnly ? L"" : !rc ? T(L", rassembles", L", gathered") : T(L", laisses", L", left"), Path + 4);
    }
    CloseHandle(h);
}

/* Dossier non parcouru. Un volume verrouille, a cote d'autres volumes du meme disque, n'est pas un echec. */
static void Unlisted(const wchar_t *Path, DWORD e)
{
    if (e == ERROR_FILE_ENCRYPTED) wprintf(T(L"  verrouille : %ls\n", L"  locked: %ls\n"), Path + 4);
    else { Sum.Failed++; Fail(Path, e); }
}

/* Les liens symboliques et les jonctions ne sont pas suivis. */
static void Folder(const wchar_t *Path)
{
    WIN32_FIND_DATAW d;
    size_t n = wcslen(Path);
    wchar_t *Sub = malloc((n + MAX_PATH + 3) * sizeof(wchar_t));
    HANDLE f;
    if (!Sub) { Sum.Failed++; return; }
    swprintf(Sub, n + MAX_PATH + 3, L"%ls\\*", Path);
    f = FindFirstFileW(Sub, &d);
    if (f == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) Unlisted(Path, GetLastError());
        free(Sub);
        return;
    }
    do {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..") || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        swprintf(Sub, n + MAX_PATH + 3, L"%ls\\%ls", Path, d.cFileName);
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) Folder(Sub);
        else OneFile(Sub);
    } while (FindNextFileW(f, &d));
    if (GetLastError() != ERROR_NO_MORE_FILES) Unlisted(Path, GetLastError());
    FindClose(f);
    free(Sub);
}

static void Say(void *Context, const char *Line)
{
    wchar_t w[600];
    (void)Context;
    if (MultiByteToWideChar(CP_UTF8, 0, Line, -1, w, 600)) wprintf(L"  %ls\n", w);
}

static int Verify(const wchar_t *Name, const wchar_t *Volume, BOOL Fix)
{
    VERIFY_RESULT r;
    switch (VerifyVolume(Volume, VERIFY_ALL, Fix, FALSE, Say, NULL, &r)) {
    case VERIFY_FOREIGN:
        fwprintf(stderr, T(L"%ls n'est pas un volume APFS, HFS+ ou HFS. Rien n'a ete ecrit.\n", L"%ls is not an APFS, HFS+ or HFS volume. Nothing was written.\n"), Name);
        return 2;
    case VERIFY_BUSY:
        fwprintf(stderr, T(L"%ls est utilise par un programme : fermez ses fichiers puis recommencez.\n", L"%ls is in use by a program: close its files and try again.\n"), Name);
        return 3;
    case VERIFY_NOSPACE:
        fwprintf(stderr, T(L"%lu anomalies, pas assez d'espace libre pour toutes les corriger.\n", L"%lu errors, not enough free space to fix them all.\n"), r.Found);
        return 3;
    case VERIFY_FAILED:
        return Fail(Name, r.Error), 3;
    }
    if (r.Skipped) wprintf(T(L"Volumes non controles en entier : %lu.\n", L"Volumes not fully checked: %lu.\n"), r.Skipped);
    wprintf(T(L"%lu fichiers, %lu dossiers. ", L"%lu files, %lu folders. "), r.Files, r.Folders);
    if (!r.Found) wprintf(T(L"Aucune anomalie.\n", L"No errors.\n"));
    else if (!Fix) wprintf(T(L"%lu anomalies. /F les corrige.\n", L"%lu errors. /F fixes them.\n"), r.Found);
    else if (!r.Left) wprintf(T(L"%lu anomalies corrigees.\n", L"%lu errors fixed.\n"), r.Found);
    else wprintf(T(L"%lu anomalies, il en reste %lu.\n", L"%lu errors, %lu remaining.\n"), r.Found, r.Left);
    return !r.Found ? 0 : r.Left ? 3 : 1;
}

/* ---- optimisation automatique : les regles de Windows pour NTFS ------------
 * Disque a plateaux : analyse a chaque passage, defragmentation a partir de 10 %, morceaux de 64 Mo ou plus ignores.
 * SSD : TRIM une fois par mois, jamais de deplacement (Windows n'en fait que pour les cliches instantanes, qu'aucun
 * de nos volumes n'a). Autre disque : rien. */
#define THRESHOLD 10
#define MONTH     (28ull * 24 * 3600 * 10000000)
#define STATE     L"SOFTWARE\\ApfsHfs\\Optimisation"

static ULONGLONG Now(void)
{
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    return (ULONGLONG)t.dwHighDateTime << 32 | t.dwLowDateTime;
}

static BOOL TrimmedThisMonth(const wchar_t *Volume)
{
    ULONGLONG t = 0, Today = Now();
    DWORD n = sizeof(t);
    return !RegGetValueW(HKEY_LOCAL_MACHINE, STATE, Volume, RRF_RT_REG_QWORD, NULL, &t, &n) && t <= Today && Today - t < MONTH;
}

static BSTR Block(BSTR Xml, const wchar_t *Open, const wchar_t *Close, size_t *Len)
{
    wchar_t *a = Xml ? wcsstr(Xml, Open) : NULL, *b = a ? wcsstr(a, Close) : NULL;
    if (b) *Len = (size_t)(b - a) + wcslen(Close);
    return b ? a : NULL;
}

/* L'utilisateur regle "Optimiser les lecteurs" : notre tache suit celle de Windows. Rend FALSE si elle est desactivee. */
static BOOL FollowWindows(void)
{
    ITaskService *s = NULL;
    ITaskFolder *f = NULL, *g = NULL;
    IRegisteredTask *t = NULL, *u = NULL, *x = NULL;
    BSTR Theirs = NULL, Ours = NULL, d1 = SysAllocString(L"\\Microsoft\\Windows\\Defrag"), n1 = SysAllocString(L"ScheduledDefrag"),
         d2 = SysAllocString(L"\\APFS-HFS+"), n2 = SysAllocString(L"Optimisation");
    VARIANT v;
    VARIANT_BOOL On = VARIANT_TRUE;
    size_t a, b;
    wchar_t *p, *q;
    VariantInit(&v);
    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return TRUE;
    if (SUCCEEDED(CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, (void **)&s)) &&
        SUCCEEDED(ITaskService_Connect(s, v, v, v, v)) && SUCCEEDED(ITaskService_GetFolder(s, d1, &f)) &&
        SUCCEEDED(ITaskFolder_GetTask(f, n1, &t))) {
        IRegisteredTask_get_Enabled(t, &On);
        /* Meme frequence. Prise en compte au passage suivant. */
        if (On && SUCCEEDED(IRegisteredTask_get_Xml(t, &Theirs)) && SUCCEEDED(ITaskService_GetFolder(s, d2, &g)) &&
            SUCCEEDED(ITaskFolder_GetTask(g, n2, &u)) && SUCCEEDED(IRegisteredTask_get_Xml(u, &Ours)) &&
            (p = Block(Theirs, L"<MaintenanceSettings>", L"</MaintenanceSettings>", &a)) != NULL &&
            (q = Block(Ours, L"<MaintenanceSettings>", L"</MaintenanceSettings>", &b)) != NULL && (a != b || wmemcmp(p, q, a))) {
            size_t Head = (size_t)(q - Ours), Tail = wcslen(q + b);
            BSTR New = SysAllocStringLen(NULL, (UINT)(Head + a + Tail));
            if (New) {
                wmemcpy(New, Ours, Head); wmemcpy(New + Head, p, a); wmemcpy(New + Head + a, q + b, Tail);
                if (SUCCEEDED(ITaskFolder_RegisterTask(g, n2, New, TASK_UPDATE, v, v, TASK_LOGON_NONE, v, &x)))
                    wprintf(T(L"Frequence reprise de Windows.\n", L"Frequency taken from Windows.\n"));
                SysFreeString(New);
            }
        }
    }
    if (x) IRegisteredTask_Release(x);
    if (u) IRegisteredTask_Release(u);
    if (t) IRegisteredTask_Release(t);
    if (g) ITaskFolder_Release(g);
    if (f) ITaskFolder_Release(f);
    if (s) ITaskService_Release(s);
    SysFreeString(Theirs); SysFreeString(Ours); SysFreeString(d1); SysFreeString(n1); SysFreeString(d2); SysFreeString(n2);
    CoUninitialize();
    return On != VARIANT_FALSE;
}

static int Stop(const wchar_t *What, DWORD Code) { Fail(What, Code); return 3; }

/* Mode 0 : selon le disque. Volume : \\.\X: ou \\?\Volume{...}, Root : \\?\X: ou le meme. Auto : seul, sans utilisateur. */
static int Run(const wchar_t *Name, const wchar_t *Volume, const wchar_t *Root, wchar_t Mode, BOOL Auto)
{
    DWORD Disk = 0, n, rc;
    HANDLE h = CreateFileW(Volume, Mode == L'A' ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return Auto ? 0 : Stop(Name, GetLastError());
    if (!DeviceIoControl(h, FSCTL_HFSP_DISK, NULL, 0, &Disk, sizeof(Disk), &n, NULL)) {
        CloseHandle(h);
        if (Auto) return 0;
        fwprintf(stderr, T(L"%ls n'est pas un volume APFS, HFS+ ou HFS.\n", L"%ls is not an APFS, HFS+ or HFS volume.\n"), Name);
        return 2;
    }
#ifdef HFSP_ESSAI
    if (_wgetenv(L"APFSHFS_PLATEAUX")) Disk = HFSP_HDD;
#endif
    if (!Mode) Mode = Disk & HFSP_SSD ? L'L' : Disk & HFSP_HDD ? L'D' : 0;
    if (Auto) wprintf(L"%ls\n", Name);
    if (!Mode) {
        wprintf(T(L"Le disque n'annonce ni TRIM, ni plateaux : rien a faire. /D force la defragmentation.\n", L"The disk reports neither TRIM nor spinning platters: nothing to do. /D forces defragmentation.\n"));
        CloseHandle(h);
        return 0;
    }
    if (Mode == L'L') {
        HFSP_TRIM_RESULT r;
        ULONGLONG t = Now();
        BOOL Ok;
        if (Auto && TrimmedThisMonth(Name)) {
            wprintf(T(L"TRIM deja fait depuis moins d'un mois.\n", L"TRIM already done less than a month ago.\n"));
            CloseHandle(h);
            return 0;
        }
        Ok = DeviceIoControl(h, FSCTL_HFSP_TRIM, NULL, 0, &r, sizeof(r), &n, NULL);
        rc = GetLastError();
        CloseHandle(h);
        if (!Ok && Auto && rc == ERROR_WRITE_PROTECT) return 0;     /* lecture seule, ou abime : rien a faire */
        if (!Ok) return Stop(L"TRIM", rc);
        if (Auto) RegSetKeyValueW(HKEY_LOCAL_MACHINE, STATE, Name, REG_QWORD, &t, sizeof(t));
        wprintf(T(L"TRIM : %llu Mo libres signales au disque.\n", L"TRIM: %llu MB of free space reported to the disk.\n"), r.Bytes >> 20);
        return 0;
    }
    if (Mode != L'A' && GetVolumeInformationByHandleW(h, NULL, 0, NULL, NULL, &n, NULL, 0) && (n & FILE_READ_ONLY_VOLUME)) {
        CloseHandle(h);
        return Auto ? 0 : Stop(L"Defragmentation", ERROR_WRITE_PROTECT);
    }
    CloseHandle(h);
    if (!Privilege(L"SeManageVolumePrivilege")) return Stop(T(L"Droits d'administrateur necessaires", L"Administrator rights required"), ERROR_PRIVILEGE_NOT_HELD);
    CountOnly = Mode == L'A' || Auto;
    SmallOnly = Auto;
    ZeroMemory(&Sum, sizeof(Sum));
    Folder(Root);
    if (Auto) {
        unsigned Percent = Sum.Bytes ? (unsigned)(Sum.Small * 100 / Sum.Bytes) : 0;
        wprintf(T(L"Fragmentation : %u %%.\n", L"Fragmentation: %u %%.\n"), Percent);
        if (Percent < THRESHOLD) return Sum.Failed ? 1 : 0;
        CountOnly = FALSE;
        ZeroMemory(&Sum, sizeof(Sum));
        Folder(Root);
    }
    wprintf(T(L"%llu fichiers, %llu en plusieurs morceaux, %.2f morceaux par fichier.\n", L"%llu files, %llu fragmented, %.2f fragments per file.\n"), Sum.Files, Sum.Split,
            Sum.Files ? (double)Sum.Runs / (double)Sum.Files : 0.0);
    if (!CountOnly) wprintf(T(L"%llu rassembles, %llu laisses en place, %llu faute de place d'un seul tenant.\n", L"%llu gathered, %llu left in place, %llu without enough contiguous space.\n"), Sum.Moved, Sum.Kept, Sum.NoRoom);
    if (Sum.Failed) wprintf(T(L"%llu erreurs.\n", L"%llu errors.\n"), Sum.Failed);
    return Sum.Failed ? 1 : 0;
}

static int Lower(const void *a, const void *b)
{ DWORD x = *(const DWORD *)a, y = *(const DWORD *)b; return x < y ? -1 : x > y; }

#define NO_DISK 0xffffffffu

/* Une seule optimisation a la fois par disque physique, tous volumes et tous lancements confondus. Le nom du verrou et
 * l'ordre croissant sont communs aux pilotes qui travaillent avec VolFormat ; le defrag de Windows ne le connait pas. */
static int Optimize(const wchar_t *Name, const wchar_t *Volume, const wchar_t *Root, wchar_t Mode, BOOL Auto)
{
    union { VOLUME_DISK_EXTENTS v; BYTE b[FIELD_OFFSET(VOLUME_DISK_EXTENTS, Extents) + 32 * sizeof(DISK_EXTENT)]; } x;
    DWORD Disk[32], n, i, Count = 0, rc = 0;
    HANDLE h, Lock[32];
    BOOL Busy = FALSE;
    int r = 0;
    if (Mode == L'A') return Run(Name, Volume, Root, Mode, Auto);
    h = CreateFileW(Volume, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return Auto ? 0 : Stop(Name, GetLastError());
    if (!DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &x, sizeof(x), &n, NULL)) rc = GetLastError();
    CloseHandle(h);
    if (rc == ERROR_INVALID_FUNCTION || rc == ERROR_NOT_SUPPORTED) {    /* volume sans disque connu, comme un conteneur de VeraCrypt : un verrou pour tous */
        rc = 0;
        x.v.NumberOfDiskExtents = 1;
        x.v.Extents[0].DiskNumber = NO_DISK;
    }
    if (rc) return Auto ? 0 : Stop(Name, rc);
    for (i = 0; i < x.v.NumberOfDiskExtents; i++) Disk[i] = x.v.Extents[i].DiskNumber;
    qsort(Disk, x.v.NumberOfDiskExtents, sizeof(*Disk), Lower);
    for (i = 0; i < x.v.NumberOfDiskExtents && !Busy && !rc; i++) {
        wchar_t Text[64];
        if (i && Disk[i] == Disk[i - 1]) continue;
        if (Disk[i] == NO_DISK) wcscpy(Text, L"Global\\VolFormatOptimize-NoDisk");
        else swprintf(Text, 64, L"Global\\VolFormatOptimize-Disk%lu", (unsigned long)Disk[i]);
        h = CreateMutexW(NULL, FALSE, Text);
        if (!h) { rc = GetLastError(); Busy = rc == ERROR_ACCESS_DENIED; break; }
        n = WaitForSingleObject(h, 0);
        if (n == WAIT_OBJECT_0 || n == WAIT_ABANDONED) { Lock[Count++] = h; continue; }
        if (n == WAIT_TIMEOUT) Busy = TRUE; else rc = GetLastError();
        CloseHandle(h);
    }
    if (Busy) {
        fwprintf(stderr, T(L"%ls : une optimisation est deja en cours sur ce disque.\n", L"%ls: an optimization is already running on this disk.\n"), Name);
        r = Auto ? 0 : 4;
    } else if (rc) r = Stop(Name, rc);
    else {
#ifdef HFSP_ESSAI
        if (_wgetenv(L"APFSHFS_PAUSE")) Sleep(4000);
#endif
        r = Run(Name, Volume, Root, Mode, Auto);
    }
    while (Count) { ReleaseMutex(Lock[--Count]); CloseHandle(Lock[Count]); }
    return r;
}

/* Tous nos volumes, pour la tache planifiee. Peut etre arrete a tout moment : chaque morceau deplace est deja valide. */
static int Automatic(void)
{
    wchar_t Name[MAX_PATH];
    HANDLE f = FindFirstVolumeW(Name, MAX_PATH);
    int Worst = 0;
    if (f == INVALID_HANDLE_VALUE) return Fail(L"Volumes", GetLastError());
    if (!FollowWindows()) {
        wprintf(T(L"L'optimisation planifiee de Windows est desactivee : rien a faire.\n", L"The scheduled optimization of Windows is disabled: nothing to do.\n"));
        FindVolumeClose(f);
        return 0;
    }
    do {
        size_t n = wcslen(Name);
        int r;
        if (n && Name[n - 1] == L'\\') Name[n - 1] = 0;
        r = Optimize(Name, Name, Name, 0, TRUE);
        if (r > Worst) Worst = r;
    } while (FindNextVolumeW(f, Name, MAX_PATH));
    FindVolumeClose(f);
    return Worst;
}

/* ---- chiffrer un volume APFS qui a deja un contenu ----------------------- */

static BOOL Encrypting(const wchar_t *Root, HFSP_PROGRESS *p)
{
    wchar_t Path[MAX_PATH + 24];
    DWORD n, rc = 0;
    HANDLE h;
    swprintf(Path, ARRAYSIZE(Path), L"%ls\\", Root);
    h = CreateFileW(Path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (!DeviceIoControl(h, FSCTL_HFSP_ENCRYPTING, NULL, 0, p, sizeof(*p), &n, NULL)) rc = GetLastError();
    CloseHandle(h);
    SetLastError(rc);
    return !rc;
}

static DWORD StartEncrypting(const wchar_t *Volume, DWORD Which, const PASSWORD *Secret)
{
    struct { HFSP_ENCRYPT Head; BYTE Text[PASSWORD_BYTES]; } Ask;
    DWORD n, rc = 0;
    HANDLE h;
    ZeroMemory(&Ask, sizeof(Ask));
    if (BCryptGenRandom(NULL, Ask.Head.Seed, sizeof(Ask.Head.Seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG)) return ERROR_GEN_FAILURE;
    Ask.Head.Volume = Which;
    Ask.Head.Size = Secret->Length;
    CopyMemory(Ask.Text, Secret->Text, Secret->Length);
    (void)Privilege(L"SeManageVolumePrivilege");
    h = CreateFileW(Volume, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) rc = GetLastError();
    else {
        if (!DeviceIoControl(h, FSCTL_HFSP_ENCRYPT, &Ask, sizeof(Ask.Head) + Secret->Length, NULL, 0, &n, NULL)) rc = GetLastError();
        CloseHandle(h);
    }
    SecureZeroMemory(&Ask, sizeof(Ask));
    return rc;
}

/* Volumes en clair d'un disque qui en a plusieurs : chacun est un dossier de la racine. Un seul est chiffre a la fois. Rend son numero, 0 : aucun choisi. */
static DWORD Choose(const wchar_t *Name, const wchar_t *Root, const wchar_t *Folder, BOOL Screen, wchar_t *Chosen)
{
    WIN32_FIND_DATAW d;
    wchar_t Path[MAX_PATH + 16], Names[100][MAX_PATH], Line[16];
    DWORD Which[100], n = 0, i;
    HFSP_PROGRESS p;
    HANDLE f;
    swprintf(Path, ARRAYSIZE(Path), L"%ls\\*", Root);
    f = FindFirstFileW(Path, &d);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        swprintf(Path, ARRAYSIZE(Path), L"%ls\\%ls", Root, d.cFileName);
        if (n == ARRAYSIZE(Which) || d.cFileName[0] == L'.' || !Encrypting(Path, &p) || !p.Here || p.Coded) continue;
        wcscpy(Names[n], d.cFileName); Which[n++] = p.Here;
    } while (FindNextFileW(f, &d));
    FindClose(f);
    for (i = 0; Folder && i < n; i++) if (!_wcsicmp(Folder, Names[i])) { wcscpy(Chosen, Names[i]); return Which[i]; }
    if (!n) { wprintf(T(L"%ls : aucun volume a chiffrer, ils le sont tous.\n", L"%ls: no volume to encrypt, they all are already.\n"), Name); return 0; }
    wprintf(T(L"%ls contient plusieurs volumes. Volumes non chiffres :\n", L"%ls contains several volumes. Volumes not encrypted:\n"), Name);
    for (i = 0; i < n; i++) wprintf(L"  %u. %ls\n", (unsigned)i + 1, Names[i]);
    if (!Screen || Folder) { wprintf(T(L"Indiquez lequel : apfshfs-disk %ls\\Nom /ENCRYPT\n", L"Say which one: apfshfs-disk %ls\\Name /ENCRYPT\n"), Name); return 0; }
    wprintf(T(L"Numero du volume a chiffrer (Entree seule : aucun) : ", L"Number of the volume to encrypt (Enter alone: none): "));
    fflush(stdout);
    if (!fgetws(Line, ARRAYSIZE(Line), stdin)) return 0;
    i = wcstoul(Line, NULL, 10);
    if (!i || i > n) return 0;
    wcscpy(Chosen, Names[i - 1]);
    return Which[i - 1];
}

/* Le chiffrement se fait dans le driver : fermer cette fenetre n'arrete rien. */
static int Encrypt(const wchar_t *Name, const wchar_t *Volume, const wchar_t *Root, const wchar_t *Folder)
{
    HFSP_PROGRESS p;
    PASSWORD Secret;
    wchar_t Title[80], Chosen[MAX_PATH] = L"", Shown[MAX_PATH + 8];
    DWORD rc, Mode, Which = 0;
    BOOL Screen = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &Mode);
    if (!Encrypting(Root, &p)) {
        rc = GetLastError();
        if (rc == ERROR_FILE_ENCRYPTED) { fwprintf(stderr, T(L"%ls est verrouille : deverrouillez-le d'abord.\n", L"%ls is locked: unlock it first.\n"), Name); return 3; }
        if (rc != ERROR_INVALID_FUNCTION && rc != ERROR_INVALID_PARAMETER && rc != ERROR_NOT_SUPPORTED) return Stop(Name, rc);
        p.Volumes = 0;
    }
    if (!p.Volumes) { fwprintf(stderr, T(L"%ls n'est pas un volume APFS. Rien n'a ete ecrit.\n", L"%ls is not an APFS volume. Nothing was written.\n"), Name); return 2; }
    if (!p.Volume) {
        if (p.Volumes == 1 && Folder) { fwprintf(stderr, T(L"%ls ne contient qu'un volume : apfshfs-disk %ls /ENCRYPT\n", L"%ls contains only one volume: apfshfs-disk %ls /ENCRYPT\n"), Name, Name); return 87; }
        if (p.Volumes > 1 && !(Which = Choose(Name, Root, Folder, Screen, Chosen))) return 3;
        swprintf(Shown, ARRAYSIZE(Shown), Which ? L"%ls\\%ls" : L"%ls", Name, Chosen);
        wprintf(T(L"Le volume %ls va etre chiffre avec un mot de passe. Il reste utilisable pendant ce temps.\n"
                  L"Avant la fin, aucun Mac ne peut ouvrir ce volume. Le disque peut etre ejecte : le chiffrement reprendra ici, une fois le volume deverrouille.\n",
                  L"The volume %ls will be encrypted with a password. It stays usable meanwhile.\n"
                  L"Until this is finished, no Mac can open this volume. The disk can be ejected: encryption resumes here, once the volume is unlocked.\n"), Shown);
        fflush(stdout);
        swprintf(Title, 80, T(L"Chiffrer %ls", L"Encrypt %ls"), Name);
        rc = NewPassword(GetConsoleWindow(), Title, Which ? Chosen : Name, &Secret);
        if (!rc) rc = StartEncrypting(Volume, Which, &Secret);
        SecureZeroMemory(&Secret, sizeof(Secret));
        if (rc == ERROR_CANCELLED) { wprintf(T(L"Annule. Rien n'a ete ecrit.\n", L"Cancelled. Nothing was written.\n")); return 3; }
        if (rc == ERROR_NOT_SUPPORTED) {
            fwprintf(stderr, T(L"%ls ne peut pas etre chiffre ici : il a des instantanes, ou le trousseau du disque est plein. Rien n'a ete ecrit.\n",
                               L"%ls can't be encrypted here: it has snapshots, or the key list of the disk is full. Nothing was written.\n"), Shown);
            return 3;
        }
        if (rc) return Stop(Name, rc);
        wprintf(T(L"Le mot de passe protege maintenant le volume. Vous pouvez fermer cette fenetre : le chiffrement continue.\n",
                  L"The password now protects the volume. You can close this window: encryption goes on.\n"));
    }
    for (;;) {
        if (!Encrypting(Root, &p)) return Stop(Name, GetLastError());
        if (!p.Volume) break;
        if (p.Total) wprintf(p.Error == (LONG)0xC000007F ? T(L"\r%ls : %3u %%, attend de l'espace libre  ", L"\r%ls: %3u %%, waiting for free space  ") :
                             p.Phase ? T(L"\r%ls : %3u %%  ", L"\r%ls: %3u %%  ") : L"\r%ls : %3u %%  ",
                             p.Phase ? T(L"Effacement des anciennes donnees de l'espace libre", L"Erasing old data in the free space") : T(L"Chiffrement", L"Encryption"), (unsigned)(p.Done * 100 / p.Total));
        if (!Screen) { wprintf(L"\n"); return 0; }     /* dans un fichier : ou en est-on, sans attendre */
        fflush(stdout);
        Sleep(1000);
    }
    wprintf(T(L"\nLe volume est chiffre en entier.\n", L"\nThe whole volume is encrypted.\n"));
    return 0;
}

int wmain(int c, wchar_t **v)
{
    wchar_t Volume[] = L"\\\\.\\X:", Root[] = L"\\\\?\\X:", Mode = 0;
    int i;
    SetErrorMode(SEM_FAILCRITICALERRORS);                           /* lecteur vide : pas de fenetre */
    if (c == 2 && !_wcsicmp(v[1], L"/AUTO")) return Automatic();
    if (c == 3 && iswalpha(v[1][0]) && v[1][1] == L':' && (!v[1][2] || v[1][2] == L'\\') && !_wcsicmp(v[2], L"/ENCRYPT")) {
        DWORD Alone;
        wchar_t *Folder = v[1][2] && v[1][3] ? v[1] + 3 : NULL;
        v[1][2] = 0;
        Volume[4] = Root[4] = v[1][0];
        i = Encrypt(v[1], Volume, Root, Folder);
        /* Lance par le clic droit : laisser lire avant que la fenetre se ferme. */
        if (GetConsoleProcessList(&Alone, 1) == 1) { wprintf(T(L"Appuyez sur Entree pour fermer.\n", L"Press Enter to close.\n")); (void)getwchar(); }
        return i;
    }
    if (c < 2 || !iswalpha(v[1][0]) || v[1][1] != L':' || (v[1][2] && wcscmp(v[1] + 2, L"\\"))) goto usage;
    for (i = 2; i < c; i++) {
        wchar_t o = (v[i][0] == L'/' || v[i][0] == L'-') && !v[i][2] ? (wchar_t)towupper(v[i][1]) : 0;
        if (o == L'V') Verbose = TRUE;
        else if (o == L'U' || o == L'H' || o == L'O') continue;     /* acceptees comme par defrag, sans effet ici */
        else if ((o == L'A' || o == L'D' || o == L'L' || o == L'C' || o == L'F') && !Mode) Mode = o;
        else goto usage;
    }
    Volume[4] = Root[4] = v[1][0];
    if (Mode == L'C' || Mode == L'F') return Verify(v[1], Volume, Mode == L'F');
    return Optimize(v[1], Volume, Root, Mode, FALSE);
usage:
    fwprintf(stderr, T(L"apfshfs-disk X: [/A | /D | /L | /C | /F] [/V]\n  /A analyse, /D defragmente, /L signale l'espace libre (TRIM)\n"
                     L"  /C verifie sans rien ecrire, /F repare\n"
                     L"  sans option : TRIM sur un SSD, defragmentation sur un disque a plateaux\n"
                     L"apfshfs-disk X: /ENCRYPT : chiffre avec un mot de passe un volume APFS qui a deja un contenu, ou montre ou en est ce chiffrement\n"
                     L"  X:\\Nom : un des volumes d'un disque qui en a plusieurs\n"
                     L"apfshfs-disk /AUTO : tous les volumes APFS, HFS+ et HFS, selon les regles et les reglages de l'optimisation planifiee de Windows\n",
                     L"apfshfs-disk X: [/A | /D | /L | /C | /F] [/V]\n  /A analyses, /D defragments, /L reports the free space (TRIM)\n"
                     L"  /C checks without writing anything, /F repairs\n"
                     L"  no option: TRIM on an SSD, defragmentation on a hard disk\n"
                     L"apfshfs-disk X: /ENCRYPT: encrypts an APFS volume that already has contents with a password, or shows the progress\n"
                     L"  X:\\Name: one of the volumes of a disk that has several\n"
                     L"apfshfs-disk /AUTO: all APFS, HFS+ and HFS volumes, with the rules and settings of the scheduled optimization of Windows\n"));
    return 87;
}
