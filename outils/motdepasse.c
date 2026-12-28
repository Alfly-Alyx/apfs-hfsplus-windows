/* SPDX-License-Identifier: GPL-2.0-only */
#include "motdepasse.h"
#include "textes.h"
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

DWORD NewPassword(HWND Parent, PCWSTR Title, PCWSTR Name, PASSWORD *Out)
{
    PASSWORD Again;
    DWORD rc, Error = 0;
    BOOL Same = FALSE;
    while (!Same) {
        rc = AskPassword(Parent, Title, Error ? T(L"Les deux saisies étaient différentes ou vides. Choisissez le mot de passe du volume.", L"The two entries were different or empty. Choose the password of the volume.") :
            T(L"Choisissez le mot de passe du volume. S'il est perdu, le contenu l'est aussi.", L"Choose the password of the volume. If it is lost, so are the contents."), Name, 0, Out);
        if (rc) return rc;
        Error = 1;
        if (!Out->Length) continue;
        rc = AskPassword(Parent, Title, T(L"Saisissez une seconde fois le même mot de passe.", L"Enter the same password a second time."), Name, 0, &Again);
        Same = !rc && Again.Length == Out->Length && !memcmp(Again.Text, Out->Text, Again.Length);
        SecureZeroMemory(&Again, sizeof(Again));
        if (rc) { SecureZeroMemory(Out, sizeof(*Out)); return rc; }
    }
    return ERROR_SUCCESS;
}
