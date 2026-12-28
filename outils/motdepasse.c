/* SPDX-License-Identifier: GPL-2.0-only */
#include "motdepasse.h"
#include <wincred.h>
#include <objbase.h>

#ifndef CRED_PACK_GENERIC_CREDENTIALS
#define CRED_PACK_GENERIC_CREDENTIALS 0x4
#endif

DWORD AskPassword(HWND Parent, PCWSTR Title, PCWSTR Text, PCWSTR Name, DWORD Error, PASSWORD *Out)
{
    CREDUI_INFOW Info = { sizeof(Info), Parent, Text, Title, NULL };
    BYTE In[1024];
    WCHAR User[CREDUI_MAX_USERNAME_LENGTH + 1], Secret[CREDUI_MAX_PASSWORD_LENGTH + 1];
    DWORD Users = ARRAYSIZE(User), Secrets = ARRAYSIZE(Secret), Size = sizeof(In), rc;
    ULONG Package = 0, Length = 0;
    void *Answer = NULL;
    int n;
    Out->Length = 0;
    /* Sans cela, la fenetre demanderait aussi un nom d'utilisateur, qui n'a pas de sens ici. */
    if (!CredPackAuthenticationBufferW(CRED_PACK_GENERIC_CREDENTIALS, (PWSTR)Name, (PWSTR)L"", In, &Size)) Size = 0;
    rc = CredUIPromptForWindowsCredentialsW(&Info, Error, &Package, Size ? In : NULL, Size, &Answer, &Length, NULL, CREDUIWIN_GENERIC);
    if (rc) return rc;
    rc = CredUnPackAuthenticationBufferW(CRED_PACK_GENERIC_CREDENTIALS, Answer, Length, User, &Users, NULL, NULL, Secret, &Secrets) ? ERROR_SUCCESS : GetLastError();
    SecureZeroMemory(Answer, Length);
    CoTaskMemFree(Answer);
    if (!rc) {
        n = WideCharToMultiByte(CP_UTF8, 0, Secret, -1, (char *)Out->Text, sizeof(Out->Text), NULL, NULL);
        if (n > 0) Out->Length = (DWORD)n - 1; else rc = GetLastError();
    }
    SecureZeroMemory(Secret, sizeof(Secret));
    return rc;
}
