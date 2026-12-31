// SPDX-License-Identifier: GPL-2.0-only
/*
 * Acces au volume pour core/hfsp_check.c et core/apfs_check.c. L'ordre compte : reconnaitre en lecture seule, verrouiller,
 * demonter (sinon le pilote pourrait ecrire ce qu'il garde en memoire par-dessus la reparation), reparer.
 */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include "verifier.h"
#include "bitlocker.h"
#include "motdepasse.h"
#include "textes.h"
#include "../core/hfsp_check.h"
#include "../core/apfs_check.h"
#include "../core/pack_check.h"
#include "../core/recognize.h"
#include "../core/cs.h"
#include "../core/fs.h"
#include "../driver/demandes.h"

#define BUFFER (256u * 1024)

typedef struct {
    HANDLE Handle;
    ULONGLONG Size, At;         /* At : place de ce que contient Buffer */
    DWORD Sector, Have, Error;
    BOOL Write, Trial;          /* Trial : essai, les secteurs ecrits restent en memoire */
    BYTE *Buffer;
    struct kept **Kept;         /* table de hachage de KEPT entrees, pendant un essai */
    DWORD KeptBytes;
    struct fs_zone Zones[BITLOCKER_ZONES];      /* jamais rien n'y est ecrit */
    DWORD ZoneCount;
} DISK;

#define KEPT (1u << 16)
#define KEPT_MAX (512u << 20)
struct kept { struct kept *Next; ULONGLONG At; BYTE Data[]; };

static struct kept **Find(DISK *d, ULONGLONG At)
{
    struct kept **k = &d->Kept[At / d->Sector % KEPT];
    while (*k && (*k)->At != At) k = &(*k)->Next;
    return k;
}

/* Recopie par-dessus une lecture ce qu'un essai a ecrit. */
static void Overlay(DISK *d, ULONGLONG Off, BYTE *p, DWORD Len)
{
    while (Len) {
        DWORD Skip = (DWORD)(Off % d->Sector), n = d->Sector - Skip;
        struct kept *k = *Find(d, Off - Skip);
        if (n > Len) n = Len;
        if (k) CopyMemory(p, k->Data + Skip, n);
        p += n; Off += n; Len -= n;
    }
}

static int Keep(DISK *d, ULONGLONG Off, const BYTE *p, DWORD Len)
{
    for (; Len; Off += d->Sector, p += d->Sector, Len -= d->Sector) {
        struct kept **k = Find(d, Off);
        if (!*k) {
            if (d->KeptBytes > KEPT_MAX || !(*k = HeapAlloc(GetProcessHeap(), 0, sizeof(**k) + d->Sector))) return HFSP_E_NOMEM;
            (*k)->Next = NULL; (*k)->At = Off;
            d->KeptBytes += d->Sector;
        }
        CopyMemory((*k)->Data, p, d->Sector);
    }
    return HFSP_OK;
}

static BOOL StartTrial(DISK *d)
{
    d->Kept = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, KEPT * sizeof(*d->Kept));
    d->Trial = d->Kept != NULL;
    return d->Trial;
}

static void EndTrial(DISK *d)
{
    DWORD i;
    for (i = 0; d->Kept && i < KEPT; i++)
        while (d->Kept[i]) { struct kept *k = d->Kept[i]; d->Kept[i] = k->Next; HeapFree(GetProcessHeap(), 0, k); }
    if (d->Kept) HeapFree(GetProcessHeap(), 0, d->Kept);
    d->Kept = NULL; d->KeptBytes = 0; d->Trial = FALSE;
}

static BOOL Seek(DISK *d, ULONGLONG At)
{
    LARGE_INTEGER p;
    p.QuadPart = (LONGLONG)At;
    return SetFilePointerEx(d->Handle, p, NULL, FILE_BEGIN);
}
static int Failed(DISK *d) { d->Error = GetLastError(); return HFSP_E_IO; }

static int Read(void *Context, uint64_t Off, void *Out, uint32_t Len)
{
    DISK *d = Context;
    BYTE *p = Out;
    const uint64_t First = Off;
    const uint32_t Whole = Len;
    if (Off > d->Size || Len > d->Size - Off) return HFSP_E_IO;
    while (Len) {
        DWORD n;
        if (Off < d->At || Off >= d->At + d->Have) {
            ULONGLONG At = Off - Off % d->Sector;
            n = d->Size - At < BUFFER ? (DWORD)(d->Size - At) : Len < 4096 ? 32768 : BUFFER;
            d->Have = 0;
            if (!Seek(d, At) || !ReadFile(d->Handle, d->Buffer, n, &n, NULL)) return Failed(d);
            d->At = At; d->Have = n;
            if (n <= Off - At) { d->Error = ERROR_HANDLE_EOF; return HFSP_E_IO; }
        }
        n = (DWORD)(d->At + d->Have - Off);
        if (n > Len) n = Len;
        CopyMemory(p, d->Buffer + (Off - d->At), n);
        p += n; Off += n; Len -= n;
    }
    if (d->Trial) Overlay(d, First, Out, Whole);
    return HFSP_OK;
}

static int Write(void *Context, uint64_t Off, const void *In, uint32_t Len)
{
    DISK *d = Context;
    const BYTE *p = In;
    if ((!d->Write && !d->Trial) || Off % d->Sector || Len % d->Sector || Off > d->Size || Len > d->Size - Off) return HFSP_E_READONLY;
    if (zones_touch(d->Zones, d->ZoneCount, Off, Len)) { d->Error = ERROR_NOT_SUPPORTED; return HFSP_E_IO; }
    if (d->Trial) return Keep(d, Off, p, Len);
    d->Have = 0;
    while (Len) {
        DWORD n = Len < BUFFER ? Len : BUFFER, Done;
        CopyMemory(d->Buffer, p, n);        /* tampon aligne sur une page */
        if (!Seek(d, Off) || !WriteFile(d->Handle, d->Buffer, n, &Done, NULL)) return Failed(d);
        if (Done != n) { d->Error = ERROR_WRITE_FAULT; return HFSP_E_IO; }
        p += n; Off += n; Len -= n;
    }
    return HFSP_OK;
}

static int Flush(void *Context) { DISK *d = Context; return d->Trial || FlushFileBuffers(d->Handle) ? HFSP_OK : Failed(d); }
static void *Alloc(void *Context, size_t n) { (void)Context; return HeapAlloc(GetProcessHeap(), 0, n); }
static void Free(void *Context, void *p) { (void)Context; HeapFree(GetProcessHeap(), 0, p); }
static const struct hfsp_ops Ops = { Read, Alloc, Free, Write, Flush, NULL };

/* Meme decision que le montage, partition comprise (core/recognize.h). */
static int Recognize(DISK *d, BOOL *Storage)
{
    PARTITION_INFORMATION_EX p;
    enum part_type Type = PART_UNKNOWN;
    DWORD n;
    int Kind;
    if (DeviceIoControl(d->Handle, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0, &p, sizeof(p), &n, NULL))
        Type = p.PartitionStyle == PARTITION_STYLE_GPT ? part_type_gpt((const uint8_t *)&p.Gpt.PartitionType) :
               p.PartitionStyle == PARTITION_STYLE_MBR ? part_type_mbr(p.Mbr.PartitionType) : PART_UNKNOWN;
    if (Type == PART_FOREIGN || recognize(&Ops, d, d->Size, &Kind)) return 0;
    *Storage = is_storage(Type, Kind);
    if (*Storage) return VERIFY_HFSPLUS;
    return Kind == KIND_APFS ? VERIFY_APFS : Kind == KIND_HFS ? VERIFY_HFS : Kind == KIND_NONE || Kind == KIND_CS ? 0 : VERIFY_HFSPLUS;
}

static uint32_t Since1904(const FILETIME *f)
{ return (uint32_t)((((ULONGLONG)f->dwHighDateTime << 32 | f->dwLowDateTime) / 10000000) - 9561628800ull); }

static HANDLE Open(const wchar_t *Device, BOOL Fix)
{
    DWORD n;
    HANDLE h = CreateFileW(Device, Fix ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_NO_BUFFERING, NULL);
    if (h != INVALID_HANDLE_VALUE) (void)DeviceIoControl(h, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0, NULL, 0, &n, NULL);
    return h;
}

static BOOL Lock(HANDLE h)
{
    DWORD n;
    int i;
    for (i = 0; !DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &n, NULL); i++) {
        if (i == 10) return FALSE;
        Sleep(200);
    }
    return TRUE;
}

static BOOL ReadOnly(HANDLE h)
{
    DWORD Flags;
    return GetVolumeInformationByHandleW(h, NULL, 0, NULL, NULL, &Flags, NULL, 0) && (Flags & FILE_READ_ONLY_VOLUME);
}

/* Un volume chiffre et deverrouille : ses cles, pour le lire directement puis le rouvrir ensuite. Elles ne quittent pas la memoire. */
#define KEYS 100
typedef struct { HFSP_UNLOCK Head; HFSP_KEY Key[KEYS]; } KEYRING;
typedef char SameKey[sizeof(HFSP_KEY) == sizeof(struct apfs_check_key) ? 1 : -1];

static BOOL Privilege(void)
{
    TOKEN_PRIVILEGES p = { 1, { { { 0, 0 }, SE_PRIVILEGE_ENABLED } } };
    HANDLE t;
    BOOL Ok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &t)) return FALSE;
    Ok = LookupPrivilegeValueW(NULL, L"SeManageVolumePrivilege", &p.Privileges[0].Luid) &&
         AdjustTokenPrivileges(t, FALSE, &p, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(t);
    return Ok;
}

static DWORD TakeKeys(HANDLE h, KEYRING *Ring)
{
    DWORD n = 0;
    if (!Privilege() || !DeviceIoControl(h, FSCTL_HFSP_KEYS, NULL, 0, Ring->Key, sizeof(Ring->Key), &n, NULL)) return 0;
    return n / sizeof(HFSP_KEY);
}

static void GiveBack(const wchar_t *Device, KEYRING *Ring, DWORD Count)
{
    HANDLE h = CreateFileW(Device, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD n;
    if (h == INVALID_HANDLE_VALUE) return;
    ZeroMemory(&Ring->Head, sizeof(Ring->Head));
    Ring->Head.Kind = HFSP_RAW_KEYS;
    Ring->Head.Size = Count * sizeof(HFSP_KEY);
    (void)DeviceIoControl(h, FSCTL_HFSP_UNLOCK, Ring, sizeof(Ring->Head) + Ring->Head.Size, NULL, 0, &n, NULL);
    CloseHandle(h);
}

/* Volume chiffre trop abime pour etre monte, donc pour etre deverrouille : le mot de passe est demande ici. Sans personne devant
 * l'ecran, rien n'est demande et le volume reste verrouille. */
static DWORD AskKeys(DISK *d, const wchar_t *Device, KEYRING *Ring)
{
    struct apfs_ct *c;
    WCHAR Name[80];
    PASSWORD p;
    DWORD Session = 0, Keys = 0, Error = 0, i;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &Session) || !Session) return 0;
    c = apfs_check_open(&Ops, d, d->Size);
    if (!c) return 0;
    _snwprintf(Name, ARRAYSIZE(Name), Device[5] == L':' ? L"%ls (%.2ls)" : L"%ls", T(L"Volume chiffré", L"Encrypted volume"), Device + 4);
    Name[ARRAYSIZE(Name) - 1] = 0;
    while (!Keys && !AskPassword(GetConsoleWindow(), T(L"Réparer un volume chiffré", L"Repair an encrypted volume"),
                                 T(L"Ce volume est trop abîmé pour être déverrouillé normalement. Saisissez son mot de passe, ou sa clé de secours, pour le vérifier.",
                                   L"This volume is too damaged to be unlocked the usual way. Enter its password, or its recovery key, to check it."), Name, Error, &p)) {
        for (i = 0; i < c->nfs && Keys < KEYS; i++)
            if (p.Length && !apfs_find_key(c, &c->fs[i], p.Text, p.Length, Ring->Key[Keys].Key)) CopyMemory(Ring->Key[Keys++].Volume, c->fs[i].uuid, 16);
        SecureZeroMemory(&p, sizeof(p));
        Error = ERROR_LOGON_FAILURE;
    }
    apfs_check_close(c);
    return Keys;
}

/* Les arbres sont sains : contenu des fichiers compresses. */
static int Packed(const struct hfsp_ops *Access, void *a, uint64_t Size, const KEYRING *Ring, DWORD Keys, DWORD Sector, BOOL Fix, void (*Say)(void *, const char *),
                  void *Context, VERIFY_RESULT *Result)
{
    struct pack_check p = { 0 };
    FILETIME Now, Local;
    int e;
    GetSystemTimeAsFileTime(&Now);
    FileTimeToLocalFileTime(&Now, &Local);
    p.repair = Fix; p.sector = Sector;
    p.gmt = (ULONGLONG)Now.dwHighDateTime << 32 | Now.dwLowDateTime;
    p.tz = (int32_t)((LONGLONG)(((ULONGLONG)Local.dwHighDateTime << 32 | Local.dwLowDateTime) - p.gmt) / 10000000);
    p.say = Say; p.say_ctx = Context; p.text = Translate;
    p.keys = Ring ? (const struct apfs_check_key *)Ring->Key : NULL; p.nkeys = Keys;
    e = pack_check(Access, a, Size, &p);
    Result->Found += p.found; Result->Left += p.left;
    return e;
}

/* Volume HFS+ sous CoreStorage. Un volume que le driver ne saurait pas ecrire n'est pas repare non plus. */
static int CheckInside(DISK *d, const KEYRING *Ring, DWORD Keys, struct hfsp_check *r, VERIFY_RESULT *Result)
{
    struct cs_vol *c = Alloc(d, sizeof(*c));
    DWORD i;
    int e;
    if (!c) return HFSP_E_NOMEM;
    e = cs_open(c, &Ops, d, d->Size);
    if (!e) {
        for (i = 0; c->shut == HFSP_E_LOCKED && i < Keys; i++) if (!memcmp(Ring->Key[i].Volume, c->uuid, 16)) (void)cs_set_key(c, Ring->Key[i].Key);
        e = c->shut ? c->shut : r->repair && !c->writable ? HFSP_E_UNSUPPORTED : hfsp_check(&cs_ops, c, c->size, r);
        if (!e && !r->left && !d->Trial) e = Packed(&cs_ops, c, c->size, Ring, 0, d->Sector, r->repair != 0, r->say, r->say_ctx, Result);
        cs_close(c);
    }
    Free(d, c);
    return e;
}

/* Sous BitLocker : un fichier du volume tient-il ses zones ? Sinon, rien n'y est ecrit. */
static BOOL Guarded(DISK *d, const KEYRING *Ring, DWORD Keys)
{
    struct fs_vol *v = d->ZoneCount ? Alloc(d, sizeof(*v)) : NULL;
    BOOL Ok = FALSE;
    DWORD i;
    uint32_t k;
    if (!v) return FALSE;
    if (!fs_mount(v, &Ops, d, d->Size)) {
        for (i = 0; i < Keys; i++) for (k = 1; k <= fs_volumes(v); k++)
            if (!memcmp(fs_uuid(v, k), Ring->Key[i].Volume, 16)) (void)fs_set_key(v, k, Ring->Key[i].Key);
        Ok = !fs_guard_check(v, d->Zones, d->ZoneCount);
        fs_unmount(v);
    }
    SecureZeroMemory(v, sizeof(*v));
    Free(d, v);
    return Ok;
}

static void Quiet(void *Context, const char *Line) { (void)Context; (void)Line; }

/* Controle, ou repare si Fix : pour de vrai, ou en memoire pendant un essai. */
static int Examine(DISK *d, int Kind, BOOL Storage, BOOL Fix, const KEYRING *Ring, DWORD Keys, void (*Say)(void *, const char *), void *Context, VERIFY_RESULT *Result)
{
    FILETIME Now, Local;
    VERIFY_RESULT Inside = { 0 };
    int e;
    GetSystemTimeAsFileTime(&Now);
    FileTimeToLocalFileTime(&Now, &Local);
    if (Kind == VERIFY_APFS) {
        struct apfs_check a = { 0 };
        a.repair = Fix; a.sector = d->Sector;
        a.keys = (const struct apfs_check_key *)Ring->Key; a.nkeys = Keys;
        a.now = (int64_t)((((ULONGLONG)Now.dwHighDateTime << 32 | Now.dwLowDateTime) - 116444736000000000ull) * 100);
        a.say = Say; a.say_ctx = Context; a.text = Translate;
        e = apfs_check(&Ops, d, d->Size, &a);
        Result->Found = a.found; Result->Left = a.left; Result->Files = a.files; Result->Folders = a.folders; Result->Skipped = a.skipped;
    } else {
        struct hfsp_check r = { 0 };
        r.repair = Fix; r.sector = d->Sector;
        r.now_gmt = Since1904(&Now); r.now_local = Since1904(&Local);
        r.say = Say; r.say_ctx = Context; r.text = Translate;
        e = Storage ? CheckInside(d, Ring, Keys, &r, &Inside) : hfsp_check(&Ops, d, d->Size, &r);
        Result->Found = r.found; Result->Left = r.left; Result->Files = r.files; Result->Folders = r.folders;
    }
    if (Storage) { Result->Found += Inside.Found; Result->Left += Inside.Left; }
    else if (!e && !Result->Left && !d->Trial && Kind != VERIFY_HFS) e = Packed(&Ops, d, d->Size, Ring, Keys, d->Sector, Fix, Say, Context, Result);
    return e;
}

/* Sous BitLocker, volume ou ce fichier n'est pas lisible : peut-etre parce qu'il est abime. La reparation est d'abord essayee en memoire ;
 * elle n'est faite que si le fichier est retrouve ensuite. */
static BOOL Recovers(DISK *d, int Kind, BOOL Storage, const KEYRING *Ring, DWORD Keys)
{
    VERIFY_RESULT Ignored = { 0 };
    BOOL Ok = StartTrial(d) && !Examine(d, Kind, Storage, TRUE, Ring, Keys, Quiet, NULL, &Ignored) && Guarded(d, Ring, Keys);
    EndTrial(d);
    return Ok;
}

int VerifyVolume(const wchar_t *Device, int Kinds, BOOL Fix, BOOL Force, void (*Say)(void *, const char *), void *Context, VERIFY_RESULT *Result)
{
    DISK d = { 0 };
    GET_LENGTH_INFORMATION Length;
    DISK_GEOMETRY Geometry;
    KEYRING *Ring = NULL;
    DWORD n, Keys = 0;
    BOOL Storage = FALSE;
    int Status = VERIFY_FAILED, Kind, e;
    ZeroMemory(Result, sizeof(*Result));
    d.Handle = Open(Device, Fix);
    if (d.Handle == INVALID_HANDLE_VALUE) {
        Result->Error = GetLastError();
        return Result->Error == ERROR_SHARING_VIOLATION ? VERIFY_BUSY : VERIFY_FAILED;
    }
    d.Buffer = VirtualAlloc(NULL, BUFFER, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!DeviceIoControl(d.Handle, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &Geometry, sizeof(Geometry), &n, NULL)) {
        if (Fix) { d.Error = GetLastError(); goto out; }
        Geometry.BytesPerSector = 4096;             /* copie instantanee : lectures alignees au plus large */
    }
    if (!d.Buffer || !DeviceIoControl(d.Handle, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &Length, sizeof(Length), &n, NULL)) {
        d.Error = GetLastError();
        goto out;
    }
    d.Size = (ULONGLONG)Length.Length.QuadPart;
    d.Sector = Geometry.BytesPerSector;
    Kind = Recognize(&d, &Storage);
    if (d.Error) goto out;
    if (!(Kind & Kinds)) { Status = VERIFY_FOREIGN; goto out; }
    d.Have = 0;
    if (Kind == VERIFY_APFS || Storage) {
        Ring = VirtualAlloc(NULL, sizeof(*Ring), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!Ring) { d.Error = GetLastError(); goto out; }
        (void)VirtualLock(Ring, sizeof(*Ring));             /* hors du fichier d'echange */
        Keys = TakeKeys(d.Handle, Ring);
        if (!Keys && Kind == VERIFY_APFS) Keys = AskKeys(&d, Device, Ring);
        d.Error = 0;
    }
    if (!Lock(d.Handle)) {
        if (Fix && Force && DeviceIoControl(d.Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &n, NULL)) {
            /* Les fichiers ouverts sont perdus, le volume est remonte a l'ouverture suivante. */
            CloseHandle(d.Handle);
            d.Handle = Open(Device, Fix);
            if (d.Handle == INVALID_HANDLE_VALUE) { d.Error = GetLastError(); goto out; }
            if (!Lock(d.Handle)) { Status = VERIFY_BUSY; goto out; }
        } else if (Fix || (!wcsstr(Device, L"ShadowCopy") && !ReadOnly(d.Handle))) {     /* ce qui ne change pas se lit sans verrou */
            Status = VERIFY_BUSY;
            goto out;
        }
    }
    if (Fix && !DeviceIoControl(d.Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &n, NULL)) {
        d.Error = GetLastError();
        Status = VERIFY_FAILED;
        goto unlock;
    }
    if (Fix && BitLockerZones(d.Handle, d.Zones, &d.ZoneCount) && !Guarded(&d, Ring, Keys) && !Recovers(&d, Kind, Storage, Ring, Keys)) {
        Say(Context, Translate("Ce volume est protege par BitLocker, qui y reserve des zones que ce volume n'evite pas : rien n'y est ecrit."));
        d.Error = ERROR_NOT_SUPPORTED;
        goto unlock;
    }
    d.Error = 0; d.Have = 0;
    d.Write = Fix;
    e = Examine(&d, Kind, Storage, Fix, Ring, Keys, Say, Context, Result);
    Status = !e ? VERIFY_DONE : e == HFSP_E_NOTHFS ? VERIFY_FOREIGN : e == HFSP_E_NOSPACE ? VERIFY_NOSPACE : VERIFY_FAILED;
    if (Status == VERIFY_FAILED && !d.Error)
        d.Error = e == HFSP_E_NOMEM ? ERROR_NOT_ENOUGH_MEMORY : e == HFSP_E_UNSUPPORTED ? ERROR_NOT_SUPPORTED : e == HFSP_E_LOCKED ? ERROR_FILE_ENCRYPTED : ERROR_DISK_CORRUPT;
unlock:
    (void)DeviceIoControl(d.Handle, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &n, NULL);
out:
    Result->Error = d.Error;
    if (d.Buffer) VirtualFree(d.Buffer, 0, MEM_RELEASE);
    if (d.Handle != INVALID_HANDLE_VALUE) CloseHandle(d.Handle);
    if (Fix && Keys) GiveBack(Device, Ring, Keys);
    if (Ring) { SecureZeroMemory(Ring, sizeof(*Ring)); VirtualFree(Ring, 0, MEM_RELEASE); }
    return Status;
}
