// SPDX-License-Identifier: GPL-2.0-only
/* Bibliotheque pour VolFormat (github.com/Alfly-Alyx/VolFormat) : cree des volumes
 * APFS, HFS+ et HFS. L'interface de VolFormat n'a pas d'options : chaque variante
 * est un nom de la liste, le meme que dans enregistrer.cmd. */
#include <windows.h>
#include <ntsecapi.h>
#include <stdlib.h>
#include <string.h>
#include "volformat/volume.h"
#include "apfs/apfs_format.h"

#define CHUNK   (1024 * 1024)
#define JOURNAL 1
#define CASE    2

typedef struct { const VOLFMT_REQUEST *Request; VOLUME Volume; DWORD Error; BOOL Written; } JOB;

static int Fail(JOB *Job, DWORD rc) { Job->Error = rc; return HFSP_E_IO; }

static int JobWrite(void *Context, uint64_t Offset, const void *Data, uint32_t Length)
{
    JOB *Job = Context;
    DWORD rc;
    if (Offset + Length > Job->Volume.Size) return Fail(Job, ERROR_INVALID_PARAMETER);
    /* La duree depend surtout de l'effacement complet, deja compte jusqu'a 98. */
    if (!Job->Request->Progress(Job->Request->Context, Job->Request->Flags & VOLFMT_QUICK ? 50 : 99))
        return Fail(Job, ERROR_CANCELLED);
    Job->Written = TRUE;
    rc = VolumeWrite(&Job->Volume, Offset, Data, Length);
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
static const struct hfsp_ops ReadOps = { JobRead, JobAlloc, JobFree };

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
    return apfs_format(&WriteOps, Job, &o);
}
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
    if (Length && Formats[i].Make == MakeApfs &&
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
        rc = VolumeWrite(&Job->Volume, Done, Zeros, n);
    }
    free(Zeros);
    return rc;
}

DWORD WINAPI FormatVolume(const VOLFMT_REQUEST *Request)
{
    static JOB Job;                     /* VolFormat ne lance qu'un formatage a la fois */
    int i, e;
    DWORD rc = Precheck(Request, &i);
    if (rc) return rc;
    memset(&Job, 0, sizeof(Job));
    Job.Request = Request;
    rc = VolumeAcquire(Request, &Job.Volume);
    if (rc) return rc;

    if (Job.Volume.Size < Formats[i].MinSize) rc = ERROR_DISK_FULL;
    else if (Request->BlockSize && Request->BlockSize < Job.Volume.SectorSize) rc = ERROR_INVALID_PARAMETER;
    else if (Formats[i].Make == MakeHfs && Job.Volume.SectorSize != 512) rc = ERROR_OFFSET_ALIGNMENT_VIOLATION;
    else if (!(Request->Flags & VOLFMT_QUICK)) rc = Erase(&Job);
    if (rc == ERROR_SUCCESS) {
        e = Formats[i].Make(&Job, Formats[i].Options);
        if (!e) e = Formats[i].Check(&Job);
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
