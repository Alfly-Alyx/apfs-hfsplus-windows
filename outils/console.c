/* SPDX-License-Identifier: GPL-2.0-only */
#include "console.h"
#include <stdio.h>
#include <wchar.h>

void Print(PCWSTR Text)
{
    HANDLE Out = GetStdHandle(STD_OUTPUT_HANDLE);
    char Bytes[2400];
    DWORD n;
    int Length;
    if (!Out || Out == INVALID_HANDLE_VALUE) return;
    if (GetConsoleMode(Out, &n)) { WriteConsoleW(Out, Text, (DWORD)wcslen(Text), &n, NULL); return; }
    Length = WideCharToMultiByte(GetConsoleOutputCP(), 0, Text, -1, Bytes, sizeof(Bytes), NULL, NULL);
    if (!Length) Length = WideCharToMultiByte(CP_OEMCP, 0, Text, -1, Bytes, sizeof(Bytes), NULL, NULL);    /* sans console */
    if (Length > 1) WriteFile(Out, Bytes, (DWORD)Length - 1, &n, NULL);
}

BOOL DevicePath(PCWSTR Name, PWSTR Path, size_t Max)
{
    size_t n;
    int e;
    if (!wcsncmp(Name, L"\\??\\", 4)) e = _snwprintf(Path, Max, L"\\\\?\\%ls", Name + 4);
    else if (!_wcsnicmp(Name, L"\\Device\\", 8)) e = _snwprintf(Path, Max, L"\\\\?\\GLOBALROOT%ls", Name);
    else e = _snwprintf(Path, Max, L"%ls", Name);
    if (e <= 0 || (size_t)e >= Max) return FALSE;
    n = wcslen(Path);
    if (Path[n - 1] == L'\\') Path[n - 1] = 0;      /* le volume, pas son dossier racine */
    return TRUE;
}
