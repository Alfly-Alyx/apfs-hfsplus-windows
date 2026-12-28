// SPDX-License-Identifier: GPL-2.0-only
/* Bibliotheque pour VolFormat (github.com/Alfly-Alyx/VolFormat) : cree des volumes
 * APFS, HFS+ et HFS. L'interface de VolFormat n'a pas d'options : chaque variante
 * est un nom de la liste, le meme que dans enregistrer.cmd.
 * Sert aussi a la commande format de Windows, pour un volume APFS a mot de passe (commande.c). */
#include <windows.h>
#include <winternl.h>
#include <ntsecapi.h>
#include <stdlib.h>
#include <string.h>
#include "volformat/volume.h"
#include "apfs/apfs_format.h"
#include "formater.h"
#include "../outils/bitlocker.h"
#include "../core/fs.h"
#ifdef MOT_DE_PASSE
#include "../core/apfs_newkey.h"
#endif

#define CHUNK   (1024 * 1024)
#define JOURNAL 1
#define CASE    2

typedef struct {
    const VOLFMT_REQUEST *Request; VOLUME Volume; DWORD Error; BOOL Written;
    const FORMAT_PASSWORD *Password;
    struct fs_zone Zones[BITLOCKER_ZONES]; DWORD ZoneCount;     /* zones que BitLocker garde pour lui */
    BOOL Hold; BYTE First[4096];        /* bloc 0 garde ici jusqu'a la fin : rien n'est reconnaissable avant */
} JOB;

static int Fail(JOB *Job, DWORD rc) { Job->Error = rc; return HFSP_E_IO; }

/* Hors des zones de BitLocker, ou une ecriture serait perdue. Des zeros peuvent y etre oublies : elles se lisent ainsi. */
static DWORD Put(JOB *Job, uint64_t Offset, const BYTE *Data, uint32_t Length)
{
    DWORD rc = ERROR_SUCCESS;
    while (Length && rc == ERROR_SUCCESS) {
        int Inside;
        uint32_t n = (uint32_t)zones_step(Job->Zones, Job->ZoneCount, Offset, Length, &Inside), i;
        for (i = 0; Inside && i < n; i++) if (Data[i]) return ERROR_NOT_SUPPORTED;
        if (!Inside) rc = VolumeWrite(&Job->Volume, Offset, Data, n);
        Offset += n; Data += n; Length -= n;
    }
    return rc;
}

static int JobWrite(void *Context, uint64_t Offset, const void *Data, uint32_t Length)
{
    JOB *Job = Context;
    DWORD rc;
    if (Offset + Length > Job->Volume.Size) return Fail(Job, ERROR_INVALID_PARAMETER);
    if (Job->Hold && !Offset && Length <= sizeof(Job->First)) { memcpy(Job->First, Data, Length); return 0; }
    /* La duree depend surtout de l'effacement complet, deja compte jusqu'a 98. */
    if (!Job->Request->Progress(Job->Request->Context, Job->Request->Flags & VOLFMT_QUICK ? 50 : 99))
        return Fail(Job, ERROR_CANCELLED);
    Job->Written = TRUE;
    rc = Put(Job, Offset, Data, Length);
    return rc ? Fail(Job, rc) : 0;
}
static int JobFlush(void *Context)
{
    JOB *Job = Context;
    DWORD rc = VolumeFlush(&Job->Volume);
    return rc ? Fail(Job, rc) : 0;
}
static int JobRead(void *Context, uint64_t Offset, void *Data, uint32_t Length)
{
    JOB *Job = Context;
    PUCHAR p = Data;
    if (Job->Hold && Offset + Length <= sizeof(Job->First)) { memcpy(Data, Job->First + Offset, Length); return 0; }
    while (Length) {
        uint64_t Start = Offset & ~(uint64_t)(Job->Volume.SectorSize - 1);
        DWORD Head = (DWORD)(Offset - Start), n = CHUNK - Head, All, Bytes;
        LARGE_INTEGER Pos;
        if (n > Length) n = Length;
        All = (Head + n + Job->Volume.SectorSize - 1) & ~(Job->Volume.SectorSize - 1);
        Pos.QuadPart = (LONGLONG)Start;
        if (Start + All > Job->Volume.Size || !SetFilePointerEx(Job->Volume.Handle, Pos, NULL, FILE_BEGIN) ||
            !ReadFile(Job->Volume.Handle, Job->Volume.Buffer, All, &Bytes, NULL) || Bytes != All)
            return Fail(Job, ERROR_READ_FAULT);
        memcpy(p, Job->Volume.Buffer + Head, n);
        p += n; Offset += n; Length -= n;
    }
    return 0;
}
static void *JobAlloc(void *Context, size_t n) { (void)Context; return malloc(n); }
static void JobFree(void *Context, void *p) { (void)Context; free(p); }
static const struct hfsfmt_ops WriteOps = { JobWrite, JobFlush, JobAlloc, JobFree };
static const struct hfsp_ops ReadOps = { JobRead, JobAlloc, JobFree, NULL, NULL, NULL };
static const struct hfsp_ops FullOps = { JobRead, JobAlloc, JobFree, JobWrite, JobFlush, NULL };

static ULONGLONG Now(BOOL Local)
{
    SYSTEMTIME s; FILETIME f; ULARGE_INTEGER u;
    if (Local) GetLocalTime(&s); else GetSystemTime(&s);
    SystemTimeToFileTime(&s, &f);
    u.LowPart = f.dwLowDateTime; u.HighPart = f.dwHighDateTime;
    return u.QuadPart;
}

static void HfsOptions(struct hfsfmt_opts *o, const JOB *Job, int Options)
{
    memset(o, 0, sizeof(*o));
    o->size = Job->Volume.Size / Job->Volume.SectorSize * Job->Volume.SectorSize;
    o->sector = Job->Volume.SectorSize;
    o->block_size = Job->Request->BlockSize;
    o->label = (const uint16_t *)Job->Request->Label;
    o->label_len = Job->Request->Label ? (uint32_t)wcslen(Job->Request->Label) : 0;
    o->journaled = (Options & JOURNAL) != 0;
    o->case_sensitive = (Options & CASE) != 0;
    o->now_gmt = (uint32_t)(Now(FALSE) / 10000000 - 9561628800ull);
    o->now_local = (uint32_t)(Now(TRUE) / 10000000 - 9561628800ull);
    RtlGenRandom(o->uuid, sizeof(o->uuid));
    o->avoid = Job->Zones; o->navoid = Job->ZoneCount;
}

/* Sous BitLocker : un fichier du nouveau volume prend les zones que le formateur a laissees de cote, puis tout est relu. Sans lui, le driver
 * n'ecrirait rien dans ce volume. */
static int Guard(JOB *Job)
{
    struct fs_vol *v = malloc(sizeof(*v));
    ULONGLONG Gmt = Now(FALSE), Local = Now(TRUE);
    int Step, e = v ? 0 : HFSP_E_NOMEM, End;
    for (Step = 0; Step < 2 && !e; Step++) {
        e = fs_mount(v, &FullOps, Job, Job->Volume.Size);
        if (e) break;
        if (Job->Password) e = fs_unlock(v, 1, Job->Password->Text, Job->Password->Length);
        if (!e && !Step) {
            e = fs_rw_begin(v, Job->Volume.SectorSize, Gmt, (int32_t)((LONGLONG)(Local - Gmt) / 10000000));
            if (!e) {
                e = fs_guard_make(v, Job->Zones, Job->ZoneCount);
                End = fs_rw_end(v);
                if (!e) e = End;
            }
        } else if (!e) e = fs_guard_check(v, Job->Zones, Job->ZoneCount);
        fs_unmount(v);
    }
    if (v) SecureZeroMemory(v, sizeof(*v));
    free(v);
    return e;
}

/* ---- une fonction de creation, une de relecture par format --------------- */

static int MakeHfsPlus(JOB *Job, int Options)
{
    struct hfsfmt_opts o; HfsOptions(&o, Job, Options); return hfsp_format(&WriteOps, Job, &o);
}
static int CheckHfsPlus(JOB *Job)
{
    struct hfsp_vol *v = malloc(sizeof(*v)); int e;
    if (!v) return HFSP_E_NOMEM;
    e = hfsp_mount(v, &ReadOps, Job, Job->Volume.Size);
    if (!e) hfsp_unmount(v);
    free(v);
    return e;
}
static int MakeHfs(JOB *Job, int Options)
{
    struct hfsfmt_opts o; HfsOptions(&o, Job, Options); return hfs_format(&WriteOps, Job, &o);
}
static int CheckHfs(JOB *Job)
{
    BYTE a[512], b[512];
    if (JobRead(Job, 1024, a, 512) || JobRead(Job, Job->Volume.Size - 1024, b, 512)) return HFSP_E_IO;
    return a[0] == 'B' && a[1] == 'D' && !memcmp(a, b, 512) ? 0 : HFSP_E_CORRUPT;
}
static int MakeApfs(JOB *Job, int Options)
{
    struct apfsfmt_opts o; char Label[1024] = "";
    if (Job->Request->Label && !WideCharToMultiByte(CP_UTF8, 0, Job->Request->Label, -1, Label, sizeof(Label), NULL, NULL))
        return HFSP_E_INVAL;
    memset(&o, 0, sizeof(o));
    o.size = Job->Volume.Size / Job->Volume.SectorSize * Job->Volume.SectorSize;
    o.sector = Job->Volume.SectorSize; o.label = Label;
    o.case_sensitive = (Options & CASE) != 0;
    o.now_ns = (Now(FALSE) - 116444736000000000ull) * 100;
    RtlGenRandom(o.uuid, sizeof(o.uuid));
    o.avoid = Job->Zones; o.navoid = Job->ZoneCount;
    return apfs_format(&WriteOps, Job, &o);
}
#ifdef MOT_DE_PASSE
/* Chiffre le volume vide qui vient d'etre cree, puis verifie que le mot de passe l'ouvre. */
static int MakeCrypt(JOB *Job, int Options)
{
    struct apfs_ct *c = malloc(sizeof(*c));
    struct apfs_seed Seed;
    int e;
    if (!c) return HFSP_E_NOMEM;
    Job->Hold = TRUE;
    e = MakeApfs(Job, Options);
    if (!e) e = apfs_mount(c, &FullOps, Job, Job->Volume.Size);
    if (!e) {
        if (!RtlGenRandom(&Seed, sizeof(Seed))) e = Fail(Job, ERROR_GEN_FAILURE);
        if (!e) e = apfs_rw_begin(c, Job->Volume.SectorSize, (int64_t)(Now(FALSE) - 116444736000000000ull) * 100);
        if (!e) e = apfs_encrypt_new(c, &c->fs[0], Job->Password->Text, Job->Password->Length, &Seed);
        if (!e) e = apfs_rw_end(c);
        SecureZeroMemory(&Seed, sizeof(Seed));
        apfs_unmount(c);
    }
    if (!e) {
        e = apfs_mount(c, &FullOps, Job, Job->Volume.Size);
        if (!e) {
            e = c->fs[0].err != HFSP_E_LOCKED ? HFSP_E_CORRUPT : apfs_unlock(c, &c->fs[0], Job->Password->Text, Job->Password->Length);
            apfs_unmount(c);
        }
    }
    free(c);
    if (!e && Job->ZoneCount) e = Guard(Job);
    Job->Hold = FALSE;
    if (!e) e = JobWrite(Job, 0, Job->First, sizeof(Job->First));
    return e ? e : JobFlush(Job);
}
static int CheckCrypt(JOB *Job)
{
    BYTE a[4096];
    return JobRead(Job, 0, a, sizeof(a)) ? HFSP_E_IO : memcmp(a, Job->First, sizeof(a)) ? HFSP_E_CORRUPT : 0;
}
#endif
static int CheckApfs(JOB *Job)
{
    static BYTE a[4096], b[4096]; uint64_t Base;
    if (JobRead(Job, 0, a, sizeof(a))) return HFSP_E_IO;
    memcpy(&Base, a + 0x70, 8);         /* zone des points de controle : la copie du superbloc y est deuxieme */
    if (memcmp(a + 32, "NXSB", 4) || Base > Job->Volume.Size / 4096 - 2) return HFSP_E_CORRUPT;
    if (JobRead(Job, (Base + 1) * 4096, b, sizeof(b))) return HFSP_E_IO;
    return memcmp(a, b, sizeof(a)) ? HFSP_E_CORRUPT : 0;
}

static const struct {
    PCWSTR Name; int Options; ULONG LabelMax, MinBlock, MaxBlock; ULONGLONG MinSize;
    int (*Make)(JOB *, int); int (*Check)(JOB *);
} Formats[] = {
    { L"APFS",                 0,              255, 4096, 4096,  1 << 20,    MakeApfs,    CheckApfs },
    { L"APFS case-sensitive",  CASE,           255, 4096, 4096,  1 << 20,    MakeApfs,    CheckApfs },
    { L"HFS+",                 0,              255, 512,  65536, 4 << 20,    MakeHfsPlus, CheckHfsPlus },
    { L"HFS+ journaled",       JOURNAL,        255, 512,  65536, 4 << 20,    MakeHfsPlus, CheckHfsPlus },
    { L"HFSX",                 CASE,           255, 512,  65536, 4 << 20,    MakeHfsPlus, CheckHfsPlus },
    { L"HFSX journaled",       CASE | JOURNAL, 255, 512,  65536, 4 << 20,    MakeHfsPlus, CheckHfsPlus },
#ifdef MOT_DE_PASSE
    { FORMAT_ENCRYPTED,        0,              255, 4096, 4096,  1 << 20,    MakeCrypt,   CheckCrypt },
#endif
    { L"HFS",                  0,              27,  512,  1 << 20, 800 << 10, MakeHfs,    CheckHfs },
};

/* Tout ce qui peut etre verifie avant de toucher au volume. */
static DWORD Precheck(const VOLFMT_REQUEST *Request, int *Index)
{
    uint16_t Disk[HFSP_NAME_MAX + 3]; uint32_t n; size_t Length; int i;
    ULONG b;
    if (!Request || Request->Size < sizeof(VOLFMT_REQUEST) || !Request->Volume || !Request->FileSystem || !Request->Progress)
        return ERROR_INVALID_PARAMETER;
    for (i = 0; i < (int)ARRAYSIZE(Formats) && _wcsicmp(Request->FileSystem, Formats[i].Name); i++) {}
    if (i == (int)ARRAYSIZE(Formats)) return ERROR_UNRECOGNIZED_VOLUME;
    *Index = i;
    b = Request->BlockSize;
    if (b && (b < Formats[i].MinBlock || b > Formats[i].MaxBlock || (b & (b - 1)))) return ERROR_INVALID_PARAMETER;
    Length = Request->Label ? wcslen(Request->Label) : 0;
    if (Length > Formats[i].LabelMax) return ERROR_LABEL_TOO_LONG;
    if (Length && Formats[i].Make == MakeHfs && hfs_check_label((const uint16_t *)Request->Label, (uint32_t)Length))
        return ERROR_INVALID_NAME;
    if (Length && Formats[i].Make == MakeHfsPlus &&
        hfsp_name_to_disk((const uint16_t *)Request->Label, (uint32_t)Length, Disk, &n)) return ERROR_LABEL_TOO_LONG;
    if (Length && Formats[i].LabelMax == 255 && Formats[i].Make != MakeHfsPlus &&
        WideCharToMultiByte(CP_UTF8, 0, Request->Label, -1, NULL, 0, NULL, NULL) > 256) return ERROR_LABEL_TOO_LONG;
    return ERROR_SUCCESS;
}

/* Effacement complet, demande quand "rapide" n'est pas coche. */
static DWORD Erase(JOB *Job)
{
    ULONGLONG Size = Job->Volume.Size / Job->Volume.SectorSize * Job->Volume.SectorSize, Done;
    void *Zeros = calloc(1, CHUNK);
    DWORD rc = Zeros ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
    ULONG n;
    for (Done = 0; rc == ERROR_SUCCESS && Done < Size; Done += n) {
        n = Size - Done < CHUNK ? (ULONG)(Size - Done) : CHUNK;
        if (!Job->Request->Progress(Job->Request->Context, (ULONG)(Done * 98 / Size))) { rc = ERROR_CANCELLED; break; }
        rc = Put(Job, Done, Zeros, n);
    }
    free(Zeros);
    return rc;
}

static BOOL IsBitLocker(PCWSTR Name, struct fs_zone Zones[BITLOCKER_ZONES], DWORD *Count)
{
    UNICODE_STRING Path; OBJECT_ATTRIBUTES Oa; IO_STATUS_BLOCK Iosb; HANDLE h; BOOL Found;
    *Count = 0;
    RtlInitUnicodeString(&Path, Name);
    InitializeObjectAttributes(&Oa, &Path, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NtOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &Oa, &Iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT) < 0) return FALSE;
    Found = BitLockerZones(h, Zones, Count);
    CloseHandle(h);
    return Found;
}

DWORD WINAPI FormatVolume(const VOLFMT_REQUEST *Request) { return FormatRun(Request, NULL); }

DWORD FormatRun(const VOLFMT_REQUEST *Request, const FORMAT_PASSWORD *Password)
{
    static JOB Job;                     /* VolFormat ne lance qu'un formatage a la fois */
    int i, e;
    DWORD rc = Precheck(Request, &i);
    if (rc) return rc;
#ifdef MOT_DE_PASSE
    if (Formats[i].Make == MakeCrypt && (!Password || !Password->Length)) return ERROR_INVALID_PASSWORD;
#endif
    memset(&Job, 0, sizeof(Job));
    if (IsBitLocker(Request->Volume, Job.Zones, &Job.ZoneCount) && !Job.ZoneCount) return FORMAT_E_BITLOCKER;  /* place de ses zones inconnue */
    Job.Request = Request;
    Job.Password = Password;
    rc = VolumeAcquire(Request, &Job.Volume);
    if (rc) return rc;

    if (Job.Volume.Size < Formats[i].MinSize) rc = ERROR_DISK_FULL;
    else if (Request->BlockSize && Request->BlockSize < Job.Volume.SectorSize) rc = ERROR_INVALID_PARAMETER;
    else if (Formats[i].Make == MakeHfs && Job.Volume.SectorSize != 512) rc = ERROR_OFFSET_ALIGNMENT_VIOLATION;
    else if (!(Request->Flags & VOLFMT_QUICK)) rc = Erase(&Job);
    if (rc == ERROR_SUCCESS) {
        e = Formats[i].Make(&Job, Formats[i].Options);
        if (!e) e = Formats[i].Check(&Job);
        if (!e && Job.ZoneCount && !Password) e = Guard(&Job);      /* avec mot de passe : deja fait, avant de rendre le volume reconnaissable */
        if (e) switch (e) {
        case HFSP_E_IO:          rc = Job.Error ? Job.Error : ERROR_WRITE_FAULT; break;
        case HFSP_E_NOMEM:       rc = ERROR_NOT_ENOUGH_MEMORY; break;
        case HFSP_E_INVAL:       rc = ERROR_INVALID_PARAMETER; break;
        case HFSP_E_UNSUPPORTED: rc = ERROR_NOT_SUPPORTED; break;
        default:                 rc = ERROR_CRC; break;       /* la relecture ne correspond pas */
        }
        /* ERROR_ACCESS_DENIED voudrait dire que rien n'a ete ecrit. */
        if (rc == ERROR_ACCESS_DENIED && Job.Written) rc = ERROR_WRITE_FAULT;
    }
    VolumeRelease(Request, &Job.Volume);
    if (rc == ERROR_SUCCESS) {
        VolumeSetType(Request->Volume, 0x07);   /* sinon Windows ne donne pas de lettre */
        Request->Progress(Request->Context, 100);
    }
    return rc;
}
