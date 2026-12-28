// SPDX-License-Identifier: GPL-2.0-only
/*
 * Acces au volume pour core/hfsp_check.c et core/apfs_check.c. L'ordre compte : reconnaitre en lecture seule, verrouiller,
 * demonter (sinon le pilote pourrait ecrire ce qu'il garde en memoire par-dessus la reparation), reparer.
 */
#include <windows.h>
#include <winioctl.h>
#include "verifier.h"
#include "bitlocker.h"
#include "textes.h"
#include "../core/hfsp_check.h"
#include "../core/apfs_check.h"
#include "../core/recognize.h"
#include "../core/cs.h"
#include "../driver/demandes.h"

#define BUFFER (256u * 1024)

typedef struct {
    HANDLE Handle;
    ULONGLONG Size, At;         /* At : place de ce que contient Buffer */
    DWORD Sector, Have, Error;
    BOOL Write;
    BYTE *Buffer;
} DISK;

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
    return HFSP_OK;
}

static int Write(void *Context, uint64_t Off, const void *In, uint32_t Len)
{
    DISK *d = Context;
    const BYTE *p = In;
    if (!d->Write || Off % d->Sector || Len % d->Sector || Off > d->Size || Len > d->Size - Off) return HFSP_E_READONLY;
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

static int Flush(void *Context) { DISK *d = Context; return FlushFileBuffers(d->Handle) ? HFSP_OK : Failed(d); }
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

/* Volume HFS+ sous CoreStorage. Un volume que le driver ne saurait pas ecrire n'est pas repare non plus. */
static int CheckInside(DISK *d, const KEYRING *Ring, DWORD Keys, struct hfsp_check *r)
{
    struct cs_vol *c = Alloc(d, sizeof(*c));
    DWORD i;
    int e;
    if (!c) return HFSP_E_NOMEM;
    e = cs_open(c, &Ops, d, d->Size);
    if (!e) {
        for (i = 0; c->shut == HFSP_E_LOCKED && i < Keys; i++) if (!memcmp(Ring->Key[i].Volume, c->uuid, 16)) (void)cs_set_key(c, Ring->Key[i].Key);
        e = c->shut ? c->shut : r->repair && !c->writable ? HFSP_E_UNSUPPORTED : hfsp_check(&cs_ops, c, c->size, r);
        cs_close(c);
    }
    Free(d, c);
    return e;
}

int VerifyVolume(const wchar_t *Device, int Kinds, BOOL Fix, BOOL Force, void (*Say)(void *, const char *), void *Context, VERIFY_RESULT *Result)
{
    DISK d = { 0 };
    GET_LENGTH_INFORMATION Length;
    DISK_GEOMETRY Geometry;
    struct hfsp_check r = { 0 };
    FILETIME Now, Local;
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
    if (Fix && UnderBitLocker(d.Handle)) {
        Say(Context, Translate("Ce volume est protege par BitLocker, qui y reserve des zones que ce format n'evite pas : rien n'y est ecrit."));
        d.Error = ERROR_NOT_SUPPORTED;
        goto out;
    }
    d.Have = 0;
    if (Kind == VERIFY_APFS || Storage) {
        Ring = VirtualAlloc(NULL, sizeof(*Ring), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!Ring) { d.Error = GetLastError(); goto out; }
        (void)VirtualLock(Ring, sizeof(*Ring));             /* hors du fichier d'echange */
        Keys = TakeKeys(d.Handle, Ring);
    }
    if (!Lock(d.Handle)) {
        if (Fix && Force && DeviceIoControl(d.Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &n, NULL)) {
            /* Les fichiers ouverts sont perdus, le volume est remonte a l'ouverture suivante. */
            CloseHandle(d.Handle);
            d.Handle = Open(Device, Fix);
            if (d.Handle == INVALID_HANDLE_VALUE) { d.Error = GetLastError(); goto out; }
            if (!Lock(d.Handle)) { Status = VERIFY_BUSY; goto out; }
        } else if (Fix || !wcsstr(Device, L"ShadowCopy")) {     /* une copie instantanee ne change pas : inutile de la verrouiller */
            Status = VERIFY_BUSY;
            goto out;
        }
    }
    if (Fix && !DeviceIoControl(d.Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &n, NULL)) {
        d.Error = GetLastError();
        Status = VERIFY_FAILED;
        goto unlock;
    }
    d.Write = Fix;
    GetSystemTimeAsFileTime(&Now);
    FileTimeToLocalFileTime(&Now, &Local);
    if (Kind == VERIFY_APFS) {
        struct apfs_check a = { 0 };
        a.repair = Fix; a.sector = d.Sector;
        a.keys = (const struct apfs_check_key *)Ring->Key; a.nkeys = Keys;
        a.now = (int64_t)((((ULONGLONG)Now.dwHighDateTime << 32 | Now.dwLowDateTime) - 116444736000000000ull) * 100);
        a.say = Say; a.say_ctx = Context; a.text = Translate;
        e = apfs_check(&Ops, &d, d.Size, &a);
        Result->Found = a.found; Result->Left = a.left; Result->Files = a.files; Result->Folders = a.folders; Result->Skipped = a.skipped;
    } else {
        r.repair = Fix; r.sector = d.Sector;
        r.now_gmt = Since1904(&Now); r.now_local = Since1904(&Local);
        r.say = Say; r.say_ctx = Context; r.text = Translate;
        e = Storage ? CheckInside(&d, Ring, Keys, &r) : hfsp_check(&Ops, &d, d.Size, &r);
        Result->Found = r.found; Result->Left = r.left; Result->Files = r.files; Result->Folders = r.folders;
    }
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
