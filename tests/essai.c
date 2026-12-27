// SPDX-License-Identifier: GPL-2.0-only
/* Essais du pilote sous Windows : essai LETTRE: manifeste.txt [demonter]
 * Compare tout le volume au manifeste, verifie les refus d'ecriture et le demontage. */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { WCHAR *path; char kind; DWORD crc; ULONGLONG size; int seen; } ENTRY;
static ENTRY *E; static int nE, bad, seen;
static WCHAR vol[8];
static DWORD T[256];
static DWORD crc(DWORD c, const BYTE *p, DWORD n) { while (n--) c = T[(c ^ *p++) & 255] ^ c >> 8; return c; }

static void say(const char *f, ...)
{
    va_list a; va_start(a, f); vprintf(f, a); va_end(a); printf("\n"); fflush(stdout);
}
static const char *U(const WCHAR *w)
{
    static char b[2][8192]; static int k; k ^= 1;
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, b[k], 8192, NULL, NULL)) return "?";
    return b[k];
}
static void check(int ok, const char *what, DWORD err)
{
    if (ok) say("  OK    %s", what); else { bad++; say("  ECHEC %s (erreur %lu)", what, err); }
}
static int cmp(const void *a, const void *b) { return wcscmp(((const ENTRY *)a)->path, ((const ENTRY *)b)->path); }

static void load(const char *f)
{
    static char l[8192]; FILE *h = fopen(f, "rb"); int cap = 4096;
    if (!h) { say("manifeste illisible"); exit(2); }
    E = malloc(cap * sizeof(*E));
    while (fgets(l, sizeof(l), h)) {
        char *p; ENTRY *e; int n; char c[32], s[32];
        l[strcspn(l, "\r\n")] = 0;
        if (nE == cap) E = realloc(E, (cap *= 2) * sizeof(*E));
        e = &E[nE++]; e->seen = 0; e->kind = l[0];
        sscanf(l + 2, "%31s %31s", c, s);
        e->crc = strtoul(c, NULL, 16); e->size = _strtoui64(s, NULL, 10);
        p = strchr(strchr(l + 2, ' ') + 1, ' ') + 1;
        n = MultiByteToWideChar(CP_UTF8, 0, p, -1, NULL, 0);
        e->path = malloc(n * sizeof(WCHAR));
        MultiByteToWideChar(CP_UTF8, 0, p, -1, e->path, n);
    }
    fclose(h);
    qsort(E, nE, sizeof(*E), cmp);
}

/* mode 0 : cache ; 1 : sans cache ; 2 : projection en memoire ; 3 : petites lectures decalees */
static DWORD sum(const WCHAR *full, int mode, ULONGLONG size, DWORD *err)
{
    HANDLE h = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           mode == 1 ? FILE_FLAG_NO_BUFFERING : 0, NULL);
    DWORD c = ~0u, n, step = mode == 3 ? 7777 : 1 << 16; ULONGLONG t = 0;
    static __thread BYTE *b;
    *err = 0;
    if (h == INVALID_HANDLE_VALUE) { *err = GetLastError(); return 0; }
    if (!b) b = VirtualAlloc(NULL, 1 << 16, MEM_COMMIT, PAGE_READWRITE);
    if (mode == 2 && size) {
        HANDLE m = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
        BYTE *v = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
        if (!v) *err = GetLastError(); else { c = crc(c, v, (DWORD)size); t = size; UnmapViewOfFile(v); }
        if (m) CloseHandle(m);
    } else {
        for (;;) {
            if (!ReadFile(h, b, step, &n, NULL)) { if (GetLastError() != ERROR_HANDLE_EOF) *err = GetLastError(); break; }
            if (!n) break;
            c = crc(c, b, n); t += n;
        }
    }
    CloseHandle(h);
    if (!*err && t != size) *err = 0xffffffff;
    return ~c;
}

static void walk(const WCHAR *rel, int depth)
{
    WCHAR *p = malloc(32768 * sizeof(WCHAR)); WIN32_FIND_DATAW d; HANDLE h;
    swprintf(p, 32768, L"\\\\?\\%ls%ls\\*", vol, rel);
    h = FindFirstFileExW(p, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) { bad++; say("  ECHEC liste %s (erreur %lu)", U(rel), GetLastError()); free(p); return; }
    do {
        ENTRY k, *e; int i;
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
        k.path = malloc((wcslen(rel) + wcslen(d.cFileName) + 2) * sizeof(WCHAR));
        wcscpy(k.path, rel); wcscat(k.path, L"\\"); wcscat(k.path, d.cFileName);
        for (i = 0; k.path[i]; i++) if (k.path[i] == L'\\') k.path[i] = L'/';
        e = bsearch(&k, E, nE, sizeof(*E), cmp);
        if (!e) { bad++; say("  ECHEC en trop : %s", U(k.path)); }
        else if (e->seen++) { bad++; say("  ECHEC en double : %s", U(k.path)); }
        else {
            int dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0; WCHAR *full = p;
            seen++;
            for (i = 0; k.path[i]; i++) if (k.path[i] == L'/') k.path[i] = L'\\';
            if (dir != (e->kind == 'd')) { bad++; say("  ECHEC type : %s", U(k.path)); }
            else if (dir) { if (depth < 60) walk(k.path, depth + 1); }
            else {
                ULONGLONG s = (ULONGLONG)d.nFileSizeHigh << 32 | d.nFileSizeLow; int m, modes = seen % 16 && s < 100000 ? 1 : 4;
                if (s != e->size) { bad++; say("  ECHEC taille : %s", U(k.path)); }
                swprintf(full, 32768, L"\\\\?\\%ls%ls", vol, k.path);
                for (m = 0; m < modes; m++) {
                    DWORD er, c = sum(full, m, e->size, &er);
                    if (er || c != e->crc) { bad++; say("  ECHEC lecture mode %d : %s (erreur %lu, %08lx au lieu de %08lx)", m, U(k.path), er, c, e->crc); }
                }
            }
        }
        free(k.path);
    } while (FindNextFileW(h, &d));
    if (GetLastError() != ERROR_NO_MORE_FILES) { bad++; say("  ECHEC suite de %s (erreur %lu)", U(rel), GetLastError()); }
    FindClose(h); free(p);
}

static LONG tbad;
static DWORD WINAPI worker(void *a)
{
    unsigned r = (unsigned)(UINT_PTR)a * 7919 + 1; int k; WCHAR p[1024];
    for (k = 0; k < 300; k++) {
        ENTRY *e; DWORD er, c;
        r = r * 1103515245 + 12345; e = &E[(r >> 8) % nE];
        if (e->kind == 'd' || wcslen(e->path) > 900) continue;
        swprintf(p, 1024, L"\\\\?\\%ls%ls", vol, e->path);
        for (WCHAR *q = p; *q; q++) if (*q == L'/') *q = L'\\';
        c = sum(p, (r >> 4) & 3, e->size, &er);
        if (er || c != e->crc) InterlockedIncrement(&tbad);
    }
    return 0;
}

int main(int ac, char **av)
{
    WCHAR p[64], q[64], label[64] = L"", fs[32] = L""; DWORD fl = 0, ser, n, i, j; HANDLE h, th[8]; ULARGE_INTEGER fr, to;
    ENTRY *f = NULL; WCHAR big[1200];
    if (ac < 3) return 2;
    SetConsoleOutputCP(CP_UTF8);
    for (i = 0; i < 256; i++) { DWORD c = i; for (j = 0; j < 8; j++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); T[i] = c; }
    swprintf(vol, 8, L"%c:", av[1][0]);
    load(av[2]);

    swprintf(p, 64, L"%ls\\", vol);
    check(GetVolumeInformationW(p, label, 64, &ser, &n, &fl, fs, 32), "informations du volume", GetLastError());
    { char u[256]; WideCharToMultiByte(CP_UTF8, 0, label, -1, u, 256, NULL, NULL); say("  volume \"%s\", systeme %s, drapeaux %08lx", u, U(fs), fl); }
    check(!wcscmp(fs, L"HFS+"), "monte par ce pilote", 0);
    if (wcscmp(fs, L"HFS+")) return 1;
    check(GetDiskFreeSpaceExW(p, &fr, &to, NULL) && to.QuadPart > 50000000 && fr.QuadPart < to.QuadPart, "taille du volume", GetLastError());

    walk(L"", 0);
    check(seen == nE, "tous les elements du manifeste sont presents", 0);
    say("  %d elements sur %d, %d erreurs jusqu'ici", seen, nE, bad);

    for (i = 0; i < 8; i++) th[i] = CreateThread(NULL, 0, worker, (void *)(UINT_PTR)(i + 1), 0, NULL);
    WaitForMultipleObjects(8, th, TRUE, INFINITE);
    check(!tbad, "8 lecteurs en parallele, 4 modes de lecture", tbad);

    swprintf(p, 64, L"%ls\\nouveau.txt", vol);
    h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL); check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_WRITE_PROTECT, "creation refusee", GetLastError());
    swprintf(q, 64, L"%ls\\dossier-neuf", vol);
    check(!CreateDirectoryW(q, NULL) && GetLastError() == ERROR_WRITE_PROTECT, "creation de dossier refusee", GetLastError());
    h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL); check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND, "fichier absent signale", GetLastError());
    swprintf(p, 64, L"%ls\\absent\\x", vol);
    h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL); check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND, "chemin absent signale", GetLastError());
    for (i = 0; i < (DWORD)nE; i++) if (E[i].kind == 'f' && E[i].size > 1000000 && (!f || E[i].size > f->size)) f = &E[i];
    if (f) {
        WCHAR real[1200]; OVERLAPPED o = {0}, o2 = {0}; HANDLE h2;
        swprintf(big, 1200, L"%ls%ls", vol, f->path); for (WCHAR *w = big; *w; w++) if (*w == L'/') *w = L'\\';
        check(!DeleteFileW(big), "suppression refusee", 0);
        check(!MoveFileW(big, q), "renommage refuse", 0);
        check(!SetFileAttributesW(big, FILE_ATTRIBUTE_HIDDEN), "changement d'attributs refuse", 0);
        h = CreateFileW(big, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        h2 = CreateFileW(big, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        check(h != INVALID_HANDLE_VALUE && h2 != INVALID_HANDLE_VALUE, "deux ouvertures partagees", GetLastError());
        n = GetFinalPathNameByHandleW(h, real, 1200, 0); check(n && n < 1200, "chemin final", GetLastError());
        check(LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 100, 0, &o), "verrou d'octets", GetLastError());
        check(!ReadFile(h2, q, 10, &n, &o2) && GetLastError() == ERROR_LOCK_VIOLATION, "lecture verrouillee refusee", GetLastError());
        CloseHandle(h);
        check(ReadFile(h2, q, 10, &n, &o2) && n == 10, "lecture apres liberation", GetLastError());
        CloseHandle(h2);
    }

    if (ac > 3) {               /* verrouillage puis demontage, avec un fichier encore ouvert ensuite */
        HANDLE keep = CreateFileW(big, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL), nt; BOOL ok = FALSE; WCHAR d[16];
        swprintf(p, 64, L"\\\\.\\%ls", vol); swprintf(d, 16, L"%ls\\", vol);
        nt = FindFirstChangeNotificationW(d, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME);
        check(nt != INVALID_HANDLE_VALUE, "surveillance de dossier", GetLastError());
        h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        check(h != INVALID_HANDLE_VALUE, "ouverture du volume", GetLastError());
        check(!DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &n, NULL), "verrouillage refuse si un fichier est ouvert", 0);
        FindCloseChangeNotification(nt);
        check(DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &n, NULL), "demontage force", GetLastError());
        { DWORD er; BYTE b[16]; SetFilePointer(keep, 4096 * 700, NULL, FILE_BEGIN); er = ReadFile(keep, b, 16, &n, NULL) ? 0 : GetLastError(); check(er != 0, "ancien fichier inutilisable apres demontage", er); }
        CloseHandle(h); CloseHandle(keep);
        { DWORD er; Sleep(300); (void)sum(big, 0, f->size, &er); check(!er, "remontage automatique et relecture", er); }
        h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        for (i = 0; i < 20 && !ok; i++) { ok = DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &n, NULL); if (!ok) Sleep(250); }
        check(ok, "verrouillage du volume libre", GetLastError());
        check(DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &n, NULL), "demontage normal", GetLastError());
        CloseHandle(h);
        { DWORD er; Sleep(300); (void)sum(big, 0, f->size, &er); check(!er, "second remontage", er); }
    }
    say("RESULTAT %s : %d erreur(s)", av[1], bad);
    return bad != 0;
}
