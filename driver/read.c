// SPDX-License-Identifier: GPL-2.0-only
/* Lecture des fichiers et du volume, verrous d'octets, entrees rapides. */
#include "hfspfs.h"

#define MAX_IO 0x100000u

/* Lit [Off, Off+Len) sans cache ; le tampon fait Room octets, la fin est mise a zero. */
static NTSTATUS ReadDirect(PHFSP_FCB Fcb, PIRP Irp, ULONGLONG Off, ULONG Len, ULONG Room)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    ULONG Mask = Vcb->Sector - 1, Done = 0;
    PUCHAR Va;
    /* Le programme qui a verrouille le volume relit ce qu'il vient d'ecrire. */
    BOOLEAN Locked = Fcb->Kind == FcbVolume &&
                     Vcb->LockFile == IoGetCurrentIrpStackLocation(Irp)->FileObject;
    NTSTATUS Status = Fcb->MapStale ? STATUS_INSUFFICIENT_RESOURCES : HfspMapUser(Irp, Room, IoWriteAccess, (PVOID *)&Va);
    if (!NT_SUCCESS(Status)) return Status;

    if (Fcb->Pack) {                    /* Paging tenu exclusif : le morceau decompresse est garde d'un appel a l'autre */
        int e;
        if (Vcb->Gone || Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
        e = fs_pack_read(&Vcb->V, Fcb->Pack, Off, Va, Len);
        if (e) return HfspStatus(e);
        Done = Len;
    }
    while (Done < Len) {
        uint64_t Disk = Off + Done, Run = Fcb->Kind == FcbVolume ? (uint64_t)Fcb->Header.FileSize.QuadPart - Disk : 0;
        const struct xts_key *Key;
        uint64_t Unit;
        ULONG n, Whole;
        if (Vcb->Gone || (Vcb->Dead && !Locked)) return STATUS_VOLUME_DISMOUNTED;
        if (Fcb->Kind == FcbFile) {
            int e = fs_map_offset(&Vcb->V, &Fcb->Map, Off + Done, &Disk, &Run);
            if (e) return HfspStatus(e);
            if (Disk == FS_HOLE) {
                n = (ULONG)min(Run, (uint64_t)(Len - Done));
                if (!n) return STATUS_FILE_CORRUPT_ERROR;
                RtlZeroMemory(Va + Done, n);
                Done += n;
                continue;
            }
            if (Disk >= Vcb->Size) return STATUS_FILE_CORRUPT_ERROR;
            Run = min(Run, Vcb->Size - Disk);
        }
        n = (ULONG)min(min(Run, (uint64_t)MAX_IO), (uint64_t)(Len - Done));
        if (!n) return STATUS_FILE_CORRUPT_ERROR;
        Whole = (n + Mask) & ~Mask;
        Key = Fcb->Kind == FcbFile ? fs_map_key(&Vcb->V, &Fcb->Map, Off + Done, &Unit) : NULL;
        if (Key)
            Status = HfspDiskOpen(Vcb, Key, Unit, Disk, Irp, Va + Done, Done, n, (ULONG)min(Run, (uint64_t)(Room - Done)));
        else if (!(Disk & Mask) && Whole <= Run && Whole <= Room - Done)
            Status = HfspDiskMdl(Vcb->Target, Disk, Irp->MdlAddress, Done, Whole, Locked, FALSE);
        else
            Status = HfspDiskRead(Vcb->Target, Vcb->Sector, Disk, Va + Done, n, Locked);
        if (!NT_SUCCESS(Status)) return Status;
        Done += n;
    }
    if (Room > Len) RtlZeroMemory(Va + Len, Room - Len);
    return STATUS_SUCCESS;
}

/* Octets deja ecrits dans [Off, Off+Len[ ; le reste se lit comme des zeros. Paging tenu. */
static ULONG Valid(PHFSP_FCB Fcb, LONGLONG Off, ULONG Len)
{
    LONGLONG n = Fcb->Header.ValidDataLength.QuadPart - Off;
    return Fcb->Kind != FcbFile ? Len : n <= 0 ? 0 : n < (LONGLONG)Len ? (ULONG)n : Len;
}

static VOID HoldPaging(PHFSP_FCB Fcb)
{
    if (!Fcb->Pack) {
        ExAcquireResourceSharedLite(&Fcb->Paging, TRUE);
        if (!Fcb->Pack) return;         /* compresse pendant l'attente : le prendre exclusif */
        ExReleaseResourceLite(&Fcb->Paging);
    }
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
}

/* Acces direct au-dela de la taille connue : la partition a peut-etre ete agrandie depuis le montage. */
static VOID Stretch(PHFSP_FCB Fcb, LONGLONG Off, ULONG Len)
{
    GET_LENGTH_INFORMATION n;
    if (Off <= Fcb->Header.FileSize.QuadPart && (LONGLONG)Len <= Fcb->Header.FileSize.QuadPart - Off) return;
    if (Fcb->Vcb->Gone || !NT_SUCCESS(HfspIoctl(Fcb->Vcb->Target, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &n, sizeof(n)))) return;
    if (n.Length.QuadPart > Fcb->Header.FileSize.QuadPart)
        Fcb->Header.FileSize = Fcb->Header.AllocationSize = Fcb->Header.ValidDataLength = n.Length;
}

NTSTATUS HfspRead(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_FCB Fcb = Fo ? Fo->FsContext : NULL;
    LARGE_INTEGER Off = Sp->Parameters.Read.ByteOffset;
    ULONG Room = Sp->Parameters.Read.Length, Len = Room;
    BOOLEAN Paging = (Irp->Flags & IRP_PAGING_IO) != 0;
    BOOLEAN Direct = (Irp->Flags & IRP_NOCACHE) != 0;
    NTSTATUS Status;

    if (!Fcb) return STATUS_INVALID_PARAMETER;
    if (Fcb->Kind == FcbDir) return STATUS_INVALID_DEVICE_REQUEST;
    if (Sp->MinorFunction & IRP_MN_COMPLETE) {
        CcMdlReadComplete(Fo, Irp->MdlAddress);
        Irp->MdlAddress = NULL;
        return STATUS_SUCCESS;
    }
    if (Fcb->Info.compressed && !Fcb->Pack && !NT_SUCCESS(Status = HfspOpenPack(Fcb))) return Status;
    if (Off.HighPart == -1 && Off.LowPart == FILE_USE_FILE_POINTER_POSITION) Off = Fo->CurrentByteOffset;
    Irp->IoStatus.Information = 0;
    if (!Len) return STATUS_SUCCESS;
    if (Off.QuadPart < 0) return STATUS_INVALID_PARAMETER;
    if (Fcb->Kind == FcbVolume) Direct = TRUE;
    if (Direct && !Paging && ((Off.LowPart | Len) & (Vcb->Sector - 1))) return STATUS_INVALID_PARAMETER;
    if (Fcb->Kind == FcbVolume) Stretch(Fcb, Off.QuadPart, Len);
    if (Off.QuadPart >= Fcb->Header.FileSize.QuadPart) return STATUS_END_OF_FILE;
    if ((LONGLONG)Len > Fcb->Header.FileSize.QuadPart - Off.QuadPart)
        Len = (ULONG)(Fcb->Header.FileSize.QuadPart - Off.QuadPart);

    if (Paging) {
        HfspFreshMap(Fcb);
        HoldPaging(Fcb);
        Status = ReadDirect(Fcb, Irp, (ULONGLONG)Off.QuadPart, Valid(Fcb, Off.QuadPart, Len), Room);
        ExReleaseResourceLite(&Fcb->Paging);
        if (NT_SUCCESS(Status)) Irp->IoStatus.Information = Len;
        return Status;
    }

    if (Direct) {                       /* une faute de page ici prendrait Paging : avant les verrous */
        PVOID Va;
        Status = HfspMapUser(Irp, Room, IoWriteAccess, &Va);
        if (!NT_SUCCESS(Status)) return Status;
    }
    ExAcquireResourceSharedLite(&Fcb->Main, TRUE);
    __try {
        if (Fcb->Kind == FcbFile && !FsRtlCheckLockForReadAccess(&Fcb->Locks, Irp)) {
            Status = STATUS_FILE_LOCK_CONFLICT;
        } else if (Direct) {
            if (Fcb->Kind == FcbFile && Fcb->Section.DataSectionObject) {
                IO_STATUS_BLOCK Iosb;   /* ce qui n'est encore que dans le cache */
                CcFlushCache(&Fcb->Section, &Off, Len, &Iosb);
            }
            HfspFreshMap(Fcb);
            HoldPaging(Fcb);
            Status = ReadDirect(Fcb, Irp, (ULONGLONG)Off.QuadPart, Valid(Fcb, Off.QuadPart, Len), Room);
            ExReleaseResourceLite(&Fcb->Paging);
            if (NT_SUCCESS(Status)) Irp->IoStatus.Information = Len;
        } else {
            Status = STATUS_SUCCESS;
            if (!Fo->PrivateCacheMap)
                CcInitializeCacheMap(Fo, (PCC_FILE_SIZES)&Fcb->Header.AllocationSize, FALSE, &Global.Cache, Fcb);
            if (Sp->MinorFunction & IRP_MN_MDL) {
                CcMdlRead(Fo, &Off, Len, &Irp->MdlAddress, &Irp->IoStatus);
                Status = Irp->IoStatus.Status;
            } else {
                PVOID Va;
                Status = HfspMapUser(Irp, Room, IoWriteAccess, &Va);
                if (NT_SUCCESS(Status)) {
                    if (!CcCopyRead(Fo, &Off, Len, TRUE, Va, &Irp->IoStatus)) Status = STATUS_UNEXPECTED_IO_ERROR;
                    else Status = Irp->IoStatus.Status;
                }
            }
        }
        if (NT_SUCCESS(Status) && (Fo->Flags & FO_SYNCHRONOUS_IO))
            Fo->CurrentByteOffset.QuadPart = Off.QuadPart + (LONGLONG)Irp->IoStatus.Information;
    } __finally {
        ExReleaseResourceLite(&Fcb->Main);
    }
    return Status;
}

/* Fichier : write.c. Volume : ecriture directe, reservee au programme qui l'a verrouille. */
NTSTATUS HfspWrite(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_FCB Fcb = Fo ? Fo->FsContext : NULL;
    LARGE_INTEGER Off = Sp->Parameters.Write.ByteOffset;
    ULONG Len = Sp->Parameters.Write.Length, Done = 0;
    PVOID Va;
    NTSTATUS Status;

    if (Fcb && Fcb->Kind == FcbFile) return HfspWriteFile(Vcb, Fcb, Irp, Sp);
    if (!Fcb || Fcb->Kind != FcbVolume || Vcb->LockFile != Fo) return STATUS_MEDIA_WRITE_PROTECTED;
    if (Off.HighPart == -1 && Off.LowPart == FILE_USE_FILE_POINTER_POSITION) Off = Fo->CurrentByteOffset;
    Irp->IoStatus.Information = 0;
    if (!Len) return STATUS_SUCCESS;
    if (Off.QuadPart >= 0) Stretch(Fcb, Off.QuadPart, Len);
    if (Off.QuadPart < 0 || ((Off.LowPart | Len) & (Vcb->Sector - 1)) ||
        Off.QuadPart > Fcb->Header.FileSize.QuadPart || (LONGLONG)Len > Fcb->Header.FileSize.QuadPart - Off.QuadPart)
        return STATUS_INVALID_PARAMETER;
    if (!Vcb->Dead) {                   /* le contenu connu devient faux : demonter d'abord */
        ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        HfspKill(Vcb, FALSE);
        ExReleaseResourceLite(&Vcb->Lock);
        ExReleaseResourceLite(&Global.Lock);
    }
    Status = HfspMapUser(Irp, Len, IoReadAccess, &Va);
    while (NT_SUCCESS(Status) && Done < Len) {
        ULONG n = min(Len - Done, MAX_IO);
        if (Vcb->Gone) return STATUS_VOLUME_DISMOUNTED;
        Status = HfspDiskMdl(Vcb->Target, (ULONGLONG)Off.QuadPart + Done, Irp->MdlAddress, Done, n, TRUE, TRUE);
        Done += n;
    }
    if (!NT_SUCCESS(Status)) return Status;
    Irp->IoStatus.Information = Len;
    if (Fo->Flags & FO_SYNCHRONOUS_IO) Fo->CurrentByteOffset.QuadPart = Off.QuadPart + Len;
    return STATUS_SUCCESS;
}

NTSTATUS HfspLock(PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx)
{
    PHFSP_FCB Fcb = Sp->FileObject->FsContext;
    if (!Fcb || Fcb->Kind != FcbFile) return STATUS_INVALID_PARAMETER;
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    Ctx->Result = FsRtlProcessFileLock(&Fcb->Locks, Irp, NULL);     /* termine ou garde l'IRP */
    HfspFastIo(Fcb);
    ExReleaseResourceLite(&Fcb->Main);
    return HFSP_OWNED;
}

static BOOLEAN NTAPI FastCheck(PFILE_OBJECT Fo, PLARGE_INTEGER Off, ULONG Len, BOOLEAN Wait, ULONG Key,
                               BOOLEAN Read, PIO_STATUS_BLOCK Iosb, PDEVICE_OBJECT Dev)
{
    PHFSP_FCB Fcb = Fo->FsContext;
    LARGE_INTEGER n;
    UNREFERENCED_PARAMETER(Wait);
    UNREFERENCED_PARAMETER(Iosb);
    UNREFERENCED_PARAMETER(Dev);
    if (!Read || !Fcb || Fcb->Kind != FcbFile || Fcb->Info.compressed || Fcb->Vcb->Dead) return FALSE;
    n.QuadPart = Len;
    return FsRtlFastCheckLockForRead(&Fcb->Locks, Off, &n, Key, Fo, PsGetCurrentProcess());
}

static BOOLEAN NTAPI CacheAcquire(PVOID Context, BOOLEAN Wait)
{
    PHFSP_FCB Fcb = Context;
    if (!ExAcquireResourceSharedLite(&Fcb->Main, Wait)) return FALSE;
    IoSetTopLevelIrp((PIRP)FSRTL_CACHE_TOP_LEVEL_IRP);
    return TRUE;
}

static VOID NTAPI CacheRelease(PVOID Context)
{
    PHFSP_FCB Fcb = Context;
    IoSetTopLevelIrp(NULL);
    ExReleaseResourceLite(&Fcb->Main);
}

/* Projection d'un fichier en memoire. Une page modifiee partira sans passer par HfspWriteFile : les
 * blocs doivent donc etre prets avant que la projection en ecriture existe. */
static NTSTATUS NTAPI SectionAcquire(PFS_FILTER_CALLBACK_DATA Data, PVOID *Context)
{
    PHFSP_FCB Fcb = Data->FileObject->FsContext;
    ULONG Protect = Data->Parameters.AcquireForSectionSynchronization.PageProtection & 0xff;
    NTSTATUS Status;
    UNREFERENCED_PARAMETER(Context);
    if (!Fcb) return STATUS_INVALID_PARAMETER;
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    if (Data->Parameters.AcquireForSectionSynchronization.SyncType != SyncTypeCreateSection)
        return STATUS_FSFILTER_OP_COMPLETED_SUCCESSFULLY;
    if (Fcb->Kind == FcbFile && Fcb->Info.kind == HFSP_FILE && !Fcb->Deleted && fs_can_write(&Fcb->Vcb->V, &Fcb->Info) &&
        (Protect == PAGE_READWRITE || Protect == PAGE_EXECUTE_READWRITE)) {
        Status = HfspPlain(Fcb);
        if (NT_SUCCESS(Status) && Fcb->Info.split) Status = HfspOwn(Fcb, 0, Fcb->Info.alloc);
        if (!NT_SUCCESS(Status)) { ExReleaseResourceLite(&Fcb->Main); return Status; }
    }
    return Fcb->Share.Writers ? STATUS_FILE_LOCKED_WITH_WRITERS : STATUS_FILE_LOCKED_WITH_ONLY_READERS;
}

static VOID NTAPI SectionRelease(PFILE_OBJECT Fo)
{
    ExReleaseResourceLite(&((PHFSP_FCB)Fo->FsContext)->Main);
}

NTSTATUS HfspInitFastIo(PDRIVER_OBJECT Driver)
{
    FS_FILTER_CALLBACKS Calls;
    RtlZeroMemory(&Calls, sizeof(Calls));
    Calls.SizeOfFsFilterCallbacks = sizeof(Calls);
    Calls.PreAcquireForSectionSynchronization = SectionAcquire;
    Global.FastIo.ReleaseFileForNtCreateSection = SectionRelease;
    Global.FastIo.SizeOfFastIoDispatch = sizeof(FAST_IO_DISPATCH);
    Global.FastIo.FastIoCheckIfPossible = FastCheck;
    Global.FastIo.FastIoRead = FsRtlCopyRead;
    Global.Cache.AcquireForLazyWrite = CacheAcquire;
    Global.Cache.ReleaseFromLazyWrite = CacheRelease;
    Global.Cache.AcquireForReadAhead = CacheAcquire;
    Global.Cache.ReleaseFromReadAhead = CacheRelease;
    return FsRtlRegisterFileSystemFilterCallbacks(Driver, &Calls);
}
