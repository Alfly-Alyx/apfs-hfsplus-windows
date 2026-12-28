/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * apfshfs-menu.dll : « Deverrouiller », « Verrouiller » et « Chiffrer » dans le clic droit d'un lecteur, dans l'Explorateur.
 *
 * « Chiffrer » n'apparait que sur un volume APFS sans chiffrement, et lance apfshfs-disk en administrateur. Les autres n'apparaissent
 * que sur un volume chiffre que ce driver sait ouvrir. Le mot de passe est demande par la fenetre de
 * Windows et donne au driver, qui seul s'en sert (driver/demandes.h). Il n'est jamais enregistre. Pas besoin d'etre administrateur.
 * L'attente se fait dans un fil a part : l'Explorateur continue pendant ce temps.
 */
#define COBJMACROS
#include <windows.h>
#include <winioctl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdio.h>
#include "../driver/demandes.h"
#include "motdepasse.h"
#include "textes.h"

/* {5D1C0F6B-8A3E-4C57-9B1D-2E7F4A6C9035}, aussi dans setup/apfshfs.nsi */
static const CLSID MenuClass = { 0x5d1c0f6b, 0x8a3e, 0x4c57, { 0x9b, 0x1d, 0x2e, 0x7f, 0x4a, 0x6c, 0x90, 0x35 } };
static HINSTANCE Module;
static LONG Objects;                /* objets, verrous de fabrique et fils en route : la DLL reste chargee */

enum { UNLOCK, LOCK, ENCRYPT, PROGRESS, VERBS };
static const char *const Verbs[VERBS] = { "apfshfs.unlock", "apfshfs.lock", "apfshfs.encrypt", "apfshfs.encrypting" };

/* ---- le driver ---------------------------------------------------------- */

static HANDLE OpenRoot(WCHAR Letter, DWORD Access)
{
    WCHAR Root[] = L"?:\\";
    Root[0] = Letter;
    return CreateFileW(Root, Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

/* May : ENCRYPT, PROGRESS ou VERBS (ni l'un ni l'autre). */
static BOOL IsOurs(WCHAR Letter, HFSP_STATE *State, int *May)
{
    WCHAR Root[] = L"?:\\", Fs[16];
    HANDLE h;
    DWORD n, Flags;
    HFSP_PROGRESS p;
    BOOL Ok;
    UINT Type;
    Root[0] = Letter;
    Type = GetDriveTypeW(Root);
    if (Type != DRIVE_FIXED && Type != DRIVE_REMOVABLE) return FALSE;
    /* Une demande propre a ce driver ne doit pas partir vers un autre. */
    if (!GetVolumeInformationW(Root, NULL, 0, NULL, NULL, &Flags, Fs, ARRAYSIZE(Fs)) || (wcscmp(Fs, L"APFS") && wcscmp(Fs, L"HFS+"))) return FALSE;
    h = OpenRoot(Letter, FILE_READ_ATTRIBUTES);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    Ok = DeviceIoControl(h, FSCTL_HFSP_STATE, NULL, 0, State, sizeof(*State), &n, NULL) && n == sizeof(*State);
    *May = VERBS;
    if (Ok && !State->Locked && DeviceIoControl(h, FSCTL_HFSP_ENCRYPTING, NULL, 0, &p, sizeof(p), &n, NULL) && n == sizeof(p)) {
        if (p.Volume) *May = PROGRESS;
        else if (p.Volumes == 1 && !State->Unlocked && !(Flags & FILE_READ_ONLY_VOLUME)) *May = ENCRYPT;
    }
    CloseHandle(h);
    return Ok;
}

static DWORD Unlock(WCHAR Letter, const PASSWORD *p)
{
    struct { HFSP_UNLOCK Head; BYTE Text[PASSWORD_BYTES]; } Ask;
    HANDLE h = OpenRoot(Letter, FILE_READ_ATTRIBUTES);
    DWORD n, rc = ERROR_SUCCESS;
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    memset(&Ask, 0, sizeof(Ask));
    Ask.Head.Kind = HFSP_PASSWORD;
    Ask.Head.Size = p->Length;
    memcpy(Ask.Text, p->Text, p->Length);
    if (!DeviceIoControl(h, FSCTL_HFSP_UNLOCK, &Ask, sizeof(Ask.Head) + p->Length, NULL, 0, &n, NULL)) rc = GetLastError();
    SecureZeroMemory(&Ask, sizeof(Ask));
    CloseHandle(h);
    return rc;
}

static DWORD Lock(WCHAR Letter)
{
    HANDLE h = OpenRoot(Letter, FILE_READ_ATTRIBUTES);
    DWORD n, rc = ERROR_SUCCESS;
    int i;
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    for (i = 0; i < 10; i++) {      /* l'Explorateur ou l'antivirus peuvent garder un dossier ouvert un court instant */
        rc = DeviceIoControl(h, FSCTL_HFSP_LOCK, NULL, 0, NULL, 0, &n, NULL) ? ERROR_SUCCESS : GetLastError();
        if (rc != ERROR_ACCESS_DENIED) break;
        Sleep(300);
    }
    CloseHandle(h);
    return rc;
}

/* ---- ce que la personne voit -------------------------------------------- */

typedef struct { WCHAR Letter; int Verb; HWND Window; } WORK;

static void Refresh(WCHAR Letter)
{
    WCHAR Root[] = L"?:\\";
    Root[0] = Letter;
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, Root, NULL);
    SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, Root, NULL);
}

static void Failed(const WORK *w, PCWSTR Title, DWORD rc)
{
    WCHAR t[700], s[400];
    PCWSTR Text = t;
    if (rc == ERROR_NOT_SUPPORTED) Text = T(L"Ce volume ne peut pas être ouvert par un mot de passe : sa clé est dans la puce du Mac, ou il utilise une fonction non prise en charge.",
                                            L"This volume can't be opened with a password: its key is in the chip of the Mac, or it uses a feature that is not supported.");
    else if (rc == ERROR_ACCESS_DENIED) Text = T(L"Des fichiers ou des dossiers de ce lecteur sont encore ouverts. Fermez-les, puis recommencez.",
                                                 L"Files or folders of this drive are still open. Close them, then try again.");
    else {
        if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, rc, 0, s, ARRAYSIZE(s), NULL)) s[0] = 0;
        _snwprintf(t, ARRAYSIZE(t), T(L"Erreur %lu. %ls", L"Error %lu. %ls"), rc, s);
        t[ARRAYSIZE(t) - 1] = 0;
    }
    MessageBoxW(w->Window, Text, Title, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

/* apfshfs-disk X: /ENCRYPT, a cote de cette DLL. Lancer demande d'etre administrateur, regarder non. */
static void Encrypt(const WORK *w)
{
    WCHAR Path[MAX_PATH], Line[20], Title[80];
    SHELLEXECUTEINFOW x;
    PWSTR Name;
    DWORD n = GetModuleFileNameW(Module, Path, ARRAYSIZE(Path)), rc = ERROR_FILE_NOT_FOUND;
    _snwprintf(Title, ARRAYSIZE(Title), T(L"Chiffrer %lc:", L"Encrypt %lc:"), w->Letter);
    if (n && n < ARRAYSIZE(Path) && (Name = wcsrchr(Path, L'\\')) != NULL && Name + 18 < Path + ARRAYSIZE(Path)) {
        wcscpy(Name + 1, L"apfshfs-disk.exe");
        _snwprintf(Line, ARRAYSIZE(Line), L"%lc: /ENCRYPT", w->Letter);
        ZeroMemory(&x, sizeof(x));
        x.cbSize = sizeof(x); x.hwnd = w->Window; x.lpVerb = w->Verb == ENCRYPT ? L"runas" : L"open"; x.lpFile = Path; x.lpParameters = Line; x.nShow = SW_SHOWNORMAL;
        x.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        rc = ShellExecuteExW(&x) ? ERROR_SUCCESS : GetLastError();
    }
    if (rc && rc != ERROR_CANCELLED) Failed(w, Title, rc);
}

static void Run(const WORK *w)
{
    WCHAR Title[80], Root[] = L"?:\\", Label[256], Name[270];
    PASSWORD p;
    DWORD rc, Error = 0;
    if (w->Verb == ENCRYPT || w->Verb == PROGRESS) { Encrypt(w); return; }
    if (w->Verb == LOCK) {
        _snwprintf(Title, ARRAYSIZE(Title), T(L"Verrouiller %lc:", L"Lock %lc:"), w->Letter);
        rc = Lock(w->Letter);
        if (rc) Failed(w, Title, rc);
        Refresh(w->Letter);
        return;
    }
    Root[0] = w->Letter;
    if (!GetVolumeInformationW(Root, Label, ARRAYSIZE(Label), NULL, NULL, NULL, NULL, 0) || !Label[0]) wcscpy(Label, T(L"Volume chiffré", L"Encrypted volume"));
    _snwprintf(Name, ARRAYSIZE(Name), L"%ls (%lc:)", Label, w->Letter);
    _snwprintf(Title, ARRAYSIZE(Title), T(L"Déverrouiller %lc:", L"Unlock %lc:"), w->Letter);
    for (;;) {
        rc = AskPassword(w->Window, Title, T(L"Saisissez le mot de passe de ce volume, ou sa clé de secours.", L"Enter the password of this volume, or its recovery key."), Name, Error, &p);
        if (!rc) rc = p.Length ? Unlock(w->Letter, &p) : ERROR_INVALID_PASSWORD;
        SecureZeroMemory(&p, sizeof(p));
        if (rc != ERROR_INVALID_PASSWORD) break;
        Error = ERROR_LOGON_FAILURE;        /* le texte de Windows pour ERROR_INVALID_PASSWORD parle de mot de passe reseau */
    }
    if (!rc) Refresh(w->Letter);
    else if (rc != ERROR_CANCELLED) Failed(w, Title, rc);
}

static DWORD WINAPI Thread(void *Context)
{
    WORK w = *(WORK *)Context;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    free(Context);
    Run(&w);
    if (SUCCEEDED(hr)) CoUninitialize();
    InterlockedDecrement(&Objects);
    FreeLibraryAndExitThread(Module, 0);
}

/* ---- l'objet demande par l'Explorateur ---------------------------------- */

typedef struct { IShellExtInit Init; IContextMenu Menu; LONG Refs; WCHAR Letter; int Shown[VERBS], Count; } HANDLER;
static HANDLER *FromInit(IShellExtInit *p) { return CONTAINING_RECORD(p, HANDLER, Init); }
static HANDLER *FromMenu(IContextMenu *p) { return CONTAINING_RECORD(p, HANDLER, Menu); }

static HRESULT Query(HANDLER *h, REFIID Iid, void **Out)
{
    if (IsEqualIID(Iid, &IID_IUnknown) || IsEqualIID(Iid, &IID_IShellExtInit)) *Out = &h->Init;
    else if (IsEqualIID(Iid, &IID_IContextMenu)) *Out = &h->Menu;
    else { *Out = NULL; return E_NOINTERFACE; }
    InterlockedIncrement(&h->Refs);
    return S_OK;
}
static ULONG Release(HANDLER *h)
{
    LONG n = InterlockedDecrement(&h->Refs);
    if (!n) { free(h); InterlockedDecrement(&Objects); }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE InitQuery(IShellExtInit *p, REFIID Iid, void **Out) { return Query(FromInit(p), Iid, Out); }
static ULONG STDMETHODCALLTYPE InitAddRef(IShellExtInit *p) { return (ULONG)InterlockedIncrement(&FromInit(p)->Refs); }
static ULONG STDMETHODCALLTYPE InitRelease(IShellExtInit *p) { return Release(FromInit(p)); }
static HRESULT STDMETHODCALLTYPE Initialize(IShellExtInit *p, PCIDLIST_ABSOLUTE Folder, IDataObject *Data, HKEY Key)
{
    HANDLER *h = FromInit(p);
    IShellItemArray *a;
    IShellItem *i;
    PWSTR Path;
    DWORD n;
    (void)Folder; (void)Key;
    h->Letter = 0;
    if (!Data || FAILED(SHCreateShellItemArrayFromDataObject(Data, &IID_IShellItemArray, (void **)&a))) return E_INVALIDARG;
    if (SUCCEEDED(IShellItemArray_GetCount(a, &n)) && n == 1 && SUCCEEDED(IShellItemArray_GetItemAt(a, 0, &i))) {
        if (SUCCEEDED(IShellItem_GetDisplayName(i, SIGDN_FILESYSPATH, &Path))) {
            if (wcslen(Path) == 3 && Path[1] == L':') h->Letter = Path[0];
            CoTaskMemFree(Path);
        }
        IShellItem_Release(i);
    }
    IShellItemArray_Release(a);
    return h->Letter ? S_OK : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE MenuQuery(IContextMenu *p, REFIID Iid, void **Out) { return Query(FromMenu(p), Iid, Out); }
static ULONG STDMETHODCALLTYPE MenuAddRef(IContextMenu *p) { return (ULONG)InterlockedIncrement(&FromMenu(p)->Refs); }
static ULONG STDMETHODCALLTYPE MenuRelease(IContextMenu *p) { return Release(FromMenu(p)); }
static HRESULT STDMETHODCALLTYPE QueryMenu(IContextMenu *p, HMENU Menu, UINT At, UINT First, UINT Last, UINT Flags)
{
    HANDLER *h = FromMenu(p);
    HFSP_STATE State;
    int May;
    h->Count = 0;
    if ((Flags & (CMF_DEFAULTONLY | CMF_VERBSONLY)) || Last < First + VERBS || !IsOurs(h->Letter, &State, &May)) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
    if (State.Locked && InsertMenuW(Menu, At, MF_BYPOSITION | MF_STRING, First, T(L"Déverrouiller...", L"Unlock..."))) { h->Shown[h->Count++] = UNLOCK; At++; }
    if (State.Unlocked && InsertMenuW(Menu, At, MF_BYPOSITION | MF_STRING, First + (UINT)h->Count, T(L"Verrouiller", L"Lock"))) { h->Shown[h->Count++] = LOCK; At++; }
    if (May != VERBS && InsertMenuW(Menu, At, MF_BYPOSITION | MF_STRING, First + (UINT)h->Count, May == ENCRYPT ? T(L"Chiffrer...", L"Encrypt...") : T(L"Chiffrement en cours...", L"Encryption in progress...")))
        h->Shown[h->Count++] = May;
    return MAKE_HRESULT(SEVERITY_SUCCESS, 0, h->Count);
}
static HRESULT STDMETHODCALLTYPE Invoke(IContextMenu *p, CMINVOKECOMMANDINFO *c)
{
    HANDLER *h = FromMenu(p);
    WORK *w;
    HMODULE Same;
    HANDLE t;
    int Verb = -1, i;
    if (IS_INTRESOURCE(c->lpVerb)) { if (LOWORD(c->lpVerb) < h->Count) Verb = h->Shown[LOWORD(c->lpVerb)]; }
    else for (i = 0; i < VERBS; i++) if (!lstrcmpiA(c->lpVerb, Verbs[i])) Verb = i;
    if (Verb < 0) return E_FAIL;
    w = malloc(sizeof(*w));
    if (!w) return E_OUTOFMEMORY;
    w->Letter = h->Letter; w->Verb = Verb; w->Window = c->hwnd;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (PCWSTR)&MenuClass, &Same)) { free(w); return E_FAIL; }
    InterlockedIncrement(&Objects);
    t = CreateThread(NULL, 0, Thread, w, 0, NULL);
    if (!t) { InterlockedDecrement(&Objects); FreeLibrary(Same); free(w); return E_FAIL; }
    CloseHandle(t);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE CommandString(IContextMenu *p, UINT_PTR Id, UINT Type, UINT *Reserved, CHAR *Name, UINT Max)
{
    HANDLER *h = FromMenu(p);
    (void)Reserved;
    if (Id >= (UINT_PTR)h->Count) return E_INVALIDARG;
    if (Type == GCS_VERBW) return MultiByteToWideChar(CP_ACP, 0, Verbs[h->Shown[Id]], -1, (PWSTR)Name, (int)Max) ? S_OK : E_FAIL;
    if (Type == GCS_VERBA) { lstrcpynA(Name, Verbs[h->Shown[Id]], (int)Max); return S_OK; }
    return E_NOTIMPL;
}

static const IShellExtInitVtbl InitTable = { InitQuery, InitAddRef, InitRelease, Initialize };
static const IContextMenuVtbl MenuTable = { MenuQuery, MenuAddRef, MenuRelease, QueryMenu, Invoke, CommandString };

/* ---- fabrique ------------------------------------------------------------ */

static HRESULT STDMETHODCALLTYPE FactoryQuery(IClassFactory *p, REFIID Iid, void **Out)
{
    *Out = IsEqualIID(Iid, &IID_IUnknown) || IsEqualIID(Iid, &IID_IClassFactory) ? p : NULL;
    return *Out ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE FactoryRef(IClassFactory *p) { (void)p; return 1; }      /* un seul objet, dans la DLL */
static HRESULT STDMETHODCALLTYPE Create(IClassFactory *p, IUnknown *Outer, REFIID Iid, void **Out)
{
    HANDLER *h;
    HRESULT hr;
    (void)p;
    *Out = NULL;
    if (Outer) return CLASS_E_NOAGGREGATION;
    h = calloc(1, sizeof(*h));
    if (!h) return E_OUTOFMEMORY;
    InterlockedIncrement(&Objects);
    h->Init.lpVtbl = (IShellExtInitVtbl *)&InitTable; h->Menu.lpVtbl = (IContextMenuVtbl *)&MenuTable; h->Refs = 1;
    hr = Query(h, Iid, Out);
    Release(h);
    return hr;
}
static HRESULT STDMETHODCALLTYPE LockServer(IClassFactory *p, BOOL On) { (void)p; InterlockedAdd(&Objects, On ? 1 : -1); return S_OK; }
static const IClassFactoryVtbl FactoryTable = { FactoryQuery, FactoryRef, FactoryRef, Create, LockServer };
static IClassFactory Factory = { (IClassFactoryVtbl *)&FactoryTable };

HRESULT WINAPI DllGetClassObject(REFCLSID Class, REFIID Iid, void **Out)
{
    *Out = NULL;
    return IsEqualCLSID(Class, &MenuClass) ? IClassFactory_QueryInterface(&Factory, Iid, Out) : CLASS_E_CLASSNOTAVAILABLE;
}
HRESULT WINAPI DllCanUnloadNow(void) { return Objects ? S_FALSE : S_OK; }
BOOL WINAPI DllMain(HINSTANCE Instance, DWORD Reason, void *Reserved)
{
    (void)Reserved;
    if (Reason == DLL_PROCESS_ATTACH) { Module = Instance; DisableThreadLibraryCalls(Instance); }
    return TRUE;
}
