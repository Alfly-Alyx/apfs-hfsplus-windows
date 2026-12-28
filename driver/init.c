// SPDX-License-Identifier: GPL-2.0-only
/* Entree du pilote et aiguillage des requetes. */
#include "hfspfs.h"

#ifndef RTL_QUERY_REGISTRY_TYPECHECK
#define RTL_QUERY_REGISTRY_TYPECHECK       0x00000100
#define RTL_QUERY_REGISTRY_TYPECHECK_SHIFT 24
#endif

HFSP_GLOBAL Global;

PVOID HfspAlloc(SIZE_T n) { return ExAllocatePoolWithTag(NonPagedPoolNx, n, HFSP_TAG); }
VOID HfspFree(PVOID p) { ExFreePoolWithTag(p, HFSP_TAG); }

NTSTATUS HfspStatus(int e)
{
    switch (e) {
    case HFSP_OK:            return STATUS_SUCCESS;
    case HFSP_E_NOMEM:       return STATUS_INSUFFICIENT_RESOURCES;
    case HFSP_E_NOTFOUND:    return STATUS_OBJECT_NAME_NOT_FOUND;
    case HFSP_E_CORRUPT:     return STATUS_FILE_CORRUPT_ERROR;
    case HFSP_E_UNSUPPORTED: return STATUS_NOT_SUPPORTED;
    case HFSP_E_NOTHFS:      return STATUS_UNRECOGNIZED_VOLUME;
    case HFSP_E_INVAL:       return STATUS_INVALID_PARAMETER;
    case HFSP_E_NOSPACE:     return STATUS_DISK_FULL;
    case HFSP_E_EXIST:       return STATUS_OBJECT_NAME_COLLISION;
    case HFSP_E_NOTEMPTY:    return STATUS_DIRECTORY_NOT_EMPTY;
    case HFSP_E_READONLY:    return STATUS_MEDIA_WRITE_PROTECTED;
    case HFSP_E_END:         return STATUS_NO_MORE_FILES;
    case HFSP_E_LOCKED:      return STATUS_FILE_ENCRYPTED;
    case HFSP_E_PASSWORD:    return STATUS_WRONG_PASSWORD;
    default:                 return STATUS_IO_DEVICE_ERROR;
    }
}

static NTSTATUS HfspDeviceControl(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx)
{
    PHFSP_FCB Fcb = Sp->FileObject ? Sp->FileObject->FsContext : NULL;
    if (!Fcb || Fcb->Kind != FcbVolume) return STATUS_INVALID_PARAMETER;
    if (Vcb->Gone || (Vcb->Dead && Vcb->LockFile != Sp->FileObject)) return STATUS_VOLUME_DISMOUNTED;
    /* Le disque repond ; l'IRP ne nous appartient plus. */
    IoSkipCurrentIrpStackLocation(Irp);
    Ctx->Result = IoCallDriver(Vcb->Target, Irp);
    return HFSP_OWNED;
}

/* Fichier ou volume : donnees, taille, puis validation. Apres un formatage, seul le cache du disque
 * est a vider. */
static NTSTATUS HfspFlush(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx)
{
    PHFSP_FCB Fcb = Sp->FileObject ? Sp->FileObject->FsContext : NULL;
    if (!Fcb) return STATUS_SUCCESS;
    /* Rien ne partira plus : le dire au programme qui a ecrit. */
    if (Fcb->Kind == FcbFile && Sp->FileObject->WriteAccess && (Vcb->Gone || Vcb->Dead)) return STATUS_VOLUME_DISMOUNTED;
    if (Vcb->Gone) return STATUS_SUCCESS;
    if (Vcb->LockFile != Sp->FileObject) {
        NTSTATUS Status;
        int e;
        if (Vcb->Dead || !Vcb->V.writable) return STATUS_SUCCESS;
        if (Fcb->Kind != FcbFile) {
            ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
            Status = HfspFlushVolume(Vcb, TRUE);
            ExReleaseResourceLite(&Vcb->Lock);
            return Status;
        }
        Status = HfspFlushFile(Fcb);
        if (!NT_SUCCESS(Status)) return Status;
        HfspMetaEnter(Vcb);
        e = fs_sync(&Vcb->V);
        HfspMetaLeave(Vcb);
        return HfspStatus(e);
    }
    if (Fcb->Kind != FcbVolume) return STATUS_SUCCESS;
    IoSkipCurrentIrpStackLocation(Irp);
    Ctx->Result = IoCallDriver(Vcb->Target, Irp);
    return HFSP_OWNED;
}

static NTSTATUS HfspHandle(PDEVICE_OBJECT Dev, PIRP Irp, HFSP_CTX *Ctx)
{
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    PHFSP_VCB Vcb = Dev->DeviceExtension;

    if (Sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL) return HfspFsControl(Dev, Irp, Sp);
    if (Dev == Global.FsDevice) {
        switch (Sp->MajorFunction) {
        case IRP_MJ_CREATE: Irp->IoStatus.Information = FILE_OPENED; return STATUS_SUCCESS;
        case IRP_MJ_CLEANUP:
        case IRP_MJ_CLOSE: return STATUS_SUCCESS;
        case IRP_MJ_SHUTDOWN: HfspShutdown(); return STATUS_SUCCESS;
        default: return STATUS_INVALID_DEVICE_REQUEST;
        }
    }
    if (Sp->MajorFunction == IRP_MJ_PNP) return HfspPnp(Dev, Irp, Sp, Ctx);
    if (Vcb->Magic != VCB_MAGIC) return STATUS_VOLUME_DISMOUNTED;

    switch (Sp->MajorFunction) {
    case IRP_MJ_CREATE:                   return HfspCreate(Vcb, Irp, Sp);
    case IRP_MJ_CLEANUP:                  return HfspCleanup(Vcb, Irp, Sp);
    case IRP_MJ_READ:                     return HfspRead(Vcb, Irp, Sp);
    case IRP_MJ_QUERY_INFORMATION:        return HfspQueryInfo(Vcb, Irp, Sp);
    case IRP_MJ_SET_INFORMATION:          return HfspSetInfo(Vcb, Irp, Sp);
    case IRP_MJ_QUERY_VOLUME_INFORMATION: return HfspQueryVolume(Vcb, Irp, Sp);
    case IRP_MJ_DIRECTORY_CONTROL:        return HfspDirectory(Vcb, Irp, Sp, Ctx);
    case IRP_MJ_LOCK_CONTROL:             return HfspLock(Irp, Sp, Ctx);
    case IRP_MJ_DEVICE_CONTROL:           return HfspDeviceControl(Vcb, Irp, Sp, Ctx);
    case IRP_MJ_WRITE:                    return HfspWrite(Vcb, Irp, Sp);
    case IRP_MJ_FLUSH_BUFFERS:            return HfspFlush(Vcb, Irp, Sp, Ctx);
    case IRP_MJ_SHUTDOWN:                 return STATUS_SUCCESS;
    case IRP_MJ_SET_VOLUME_INFORMATION:   return HfspSetVolume(Vcb, Irp, Sp);
    default:                              return STATUS_INVALID_DEVICE_REQUEST;
    }
}

/* Seules les erreurs d'E/S attendues sont rattrapees ; un vrai bogue doit rester visible. */
static LONG HfspFilter(NTSTATUS Code)
{
    return FsRtlIsNtstatusExpected(Code) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

/* Previent Windows, une fois par montage, que ce volume est a reparer. Au debut d'une demande sans danger, hors de tout verrou :
 * l'evenement demande un fichier ouvert, qui n'existe pas encore au montage. L'Explorateur en envoie aussitot. */
static VOID HfspTellDamage(PDEVICE_OBJECT Dev, PIO_STACK_LOCATION Sp)
{
    PHFSP_VCB Vcb = Dev->DeviceExtension;
    if (Dev == Global.FsDevice || !Sp->FileObject || Vcb->Magic != VCB_MAGIC || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    if (Sp->MajorFunction != IRP_MJ_QUERY_VOLUME_INFORMATION && Sp->MajorFunction != IRP_MJ_DIRECTORY_CONTROL) return;
    if (!HfspNeedsRepair(Vcb) || Vcb->Dead || Vcb->LockFile || Vcb->WriteProtected || InterlockedExchange(&Vcb->Told, 1)) return;
    FsRtlNotifyVolumeEvent(Sp->FileObject, FSRTL_VOLUME_NEEDS_CHKDSK);
}

/* Une structure invalide, rencontree par n'importe quelle demande : le volume est a reparer. Le contenu d'un fichier compresse par
 * macOS n'en fait pas partie : la reparation ne le verifie pas, et la question reviendrait sans fin. */
static VOID HfspNoteDamage(PDEVICE_OBJECT Dev, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PHFSP_VCB Vcb = Dev->DeviceExtension;
    PHFSP_FCB Fcb;
    if (Dev == Global.FsDevice || Sp->MajorFunction == IRP_MJ_PNP || Vcb->Magic != VCB_MAGIC) return;
    if (Sp->MajorFunction == IRP_MJ_CREATE) {
        if (Irp->IoStatus.Information == HFSP_CONTENT) return;
    } else {
        Fcb = Sp->FileObject ? Sp->FileObject->FsContext : NULL;
        if (Fcb && Fcb->Kind == FcbFile && Fcb->Info.compressed) return;
    }
    if (!InterlockedExchange(&Vcb->Damaged, 1)) DbgPrint("apfshfsd : volume abime, a reparer\n");
}

/* Journal des erreurs du noyau : absent des en-tetes de mingw-w64. */
typedef struct {
    UCHAR MajorFunctionCode, RetryCount;
    USHORT DumpDataSize, NumberOfStrings, StringOffset, EventCategory;
    NTSTATUS ErrorCode;
    ULONG UniqueErrorValue;
    NTSTATUS FinalStatus;
    ULONG SequenceNumber, IoControlCode;
    LARGE_INTEGER DeviceOffset;
    ULONG DumpData[1];
} LOG_PACKET;
C_ASSERT(sizeof(LOG_PACKET) == 48);
NTKERNELAPI PVOID NTAPI IoAllocateErrorLogEntry(PVOID IoObject, UCHAR EntrySize);
NTKERNELAPI VOID NTAPI IoWriteErrorLogEntry(PVOID ElEntry);
#define LOG_CORRUPT ((NTSTATUS)0xC0040037)      /* IO_FILE_SYSTEM_CORRUPT_WITH_NAME : evenement 55 du journal Systeme */

/* Evenement 55, avec \Device\HarddiskVolumeN : une fois par montage, des que FSCTL_IS_VOLUME_DIRTY repond 1. La tache planifiee de
 * VolFormat pose alors la question de la reparation. Un disque protege en ecriture ne peut pas etre repare : rien. */
VOID HfspLogDamage(PHFSP_VCB Vcb)
{
    POBJECT_NAME_INFORMATION Name;
    LOG_PACKET *Entry = NULL;
    ULONG Size;
    if (!HfspNeedsRepair(Vcb) || Vcb->Dead || Vcb->LockFile || Vcb->WriteProtected || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    if (InterlockedExchange(&Vcb->Logged, 1)) return;
    Name = HfspAlloc(512);
    if (Name && NT_SUCCESS(ObQueryNameString(Vcb->Real, Name, 512, &Size))) {
        Size = sizeof(*Entry) + Name->Name.Length + sizeof(WCHAR);
        if (Size <= MAXUCHAR) Entry = IoAllocateErrorLogEntry(Global.FsDevice->DriverObject, (UCHAR)Size);
        if (Entry) {
            RtlZeroMemory(Entry, Size);
            Entry->ErrorCode = LOG_CORRUPT;
            Entry->FinalStatus = STATUS_DISK_CORRUPT_ERROR;
            Entry->NumberOfStrings = 1;
            Entry->StringOffset = sizeof(*Entry);
            RtlCopyMemory(Entry + 1, Name->Name.Buffer, Name->Name.Length);
            IoWriteErrorLogEntry(Entry);
        }
    }
    if (Name) HfspFree(Name);
}

static NTSTATUS NTAPI HfspDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    NTSTATUS Status;
    HFSP_CTX Ctx = { STATUS_SUCCESS };
    BOOLEAN Top = FALSE;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);

    FsRtlEnterFileSystem();
    if (!IoGetTopLevelIrp()) { IoSetTopLevelIrp(Irp); Top = TRUE; }

    if (Sp->MajorFunction == IRP_MJ_CLOSE && Dev != Global.FsDevice) {
        HfspClose(Sp);              /* peut detruire Dev : ne plus y toucher ensuite */
        Status = STATUS_SUCCESS;
    } else {
        if (Top) HfspTellDamage(Dev, Sp);
        __try {
            Status = HfspHandle(Dev, Irp, &Ctx);
        } __except (HfspFilter(GetExceptionCode())) {
            Status = GetExceptionCode();
        }
    }
    if (Status == HFSP_OWNED) {
        Status = Ctx.Result;
    } else {
        if (Status == STATUS_FILE_CORRUPT_ERROR) HfspNoteDamage(Dev, Irp, Sp);
        /* Avant de rendre la demande : son fichier ouvert garde le volume en memoire. */
        if (Top && Dev != Global.FsDevice && Sp->FileObject && Sp->MajorFunction != IRP_MJ_PNP && !(Irp->Flags & IRP_PAGING_IO) &&
            ((PHFSP_VCB)Dev->DeviceExtension)->Magic == VCB_MAGIC) HfspLogDamage(Dev->DeviceExtension);
        if (NT_ERROR(Status)) Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, NT_SUCCESS(Status) ? IO_DISK_INCREMENT : IO_NO_INCREMENT);
    }
    if (Top) IoSetTopLevelIrp(NULL);
    FsRtlExitFileSystem();
    return Status;
}

/* Valeur DWORD non nulle ? Missing : reponse sans memoire. */
static BOOLEAN Setting(PCUNICODE_STRING Key, PCWSTR Sub, PCWSTR Name, BOOLEAN Missing)
{
    RTL_QUERY_REGISTRY_TABLE t[2];
    ULONG Value = 0;
    SIZE_T SubLen = (wcslen(Sub) + 1) * sizeof(WCHAR);
    PWCHAR Path = HfspAlloc(Key->Length + SubLen);
    if (!Path) return Missing;
    RtlCopyMemory(Path, Key->Buffer, Key->Length);
    RtlCopyMemory((PUCHAR)Path + Key->Length, Sub, SubLen);
    RtlZeroMemory(t, sizeof(t));
    t[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    t[0].Name = (PWSTR)Name;
    t[0].EntryContext = &Value;
    t[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Path, t, NULL, NULL);
    HfspFree(Path);
    return Value != 0;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Registry)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\FileSystem\\ApfsHfs");
    UNICODE_STRING Control = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control");
    NTSTATUS Status;
    ULONG i;
    static const UCHAR Major[] = {
        IRP_MJ_CREATE, IRP_MJ_CLEANUP, IRP_MJ_CLOSE, IRP_MJ_READ, IRP_MJ_WRITE,
        IRP_MJ_QUERY_INFORMATION, IRP_MJ_SET_INFORMATION, IRP_MJ_QUERY_VOLUME_INFORMATION,
        IRP_MJ_SET_VOLUME_INFORMATION, IRP_MJ_DIRECTORY_CONTROL, IRP_MJ_FILE_SYSTEM_CONTROL,
        IRP_MJ_DEVICE_CONTROL, IRP_MJ_LOCK_CONTROL, IRP_MJ_FLUSH_BUFFERS, IRP_MJ_SHUTDOWN, IRP_MJ_PNP
    };

    Global.ReadOnly = Setting(Registry, L"\\Parameters", L"ReadOnly", TRUE);
    Global.NoTrim = Setting(&Control, L"\\FileSystem", L"DisableDeleteNotification", TRUE);

    Status = IoCreateDevice(Driver, 0, &Name, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &Global.FsDevice);
    if (!NT_SUCCESS(Status)) return Status;
    ExInitializeResourceLite(&Global.Lock);
    InitializeListHead(&Global.Vcbs);
    InitializeListHead(&Global.Closes);
    KeInitializeSpinLock(&Global.CloseSpin);
    ExInitializeWorkItem(&Global.CloseItem, HfspCloseWorker, NULL);
    for (i = 0; i < RTL_NUMBER_OF(Major); i++) Driver->MajorFunction[Major[i]] = HfspDispatch;
    Status = HfspInitFastIo(Driver);
    if (!NT_SUCCESS(Status)) {
        ExDeleteResourceLite(&Global.Lock);
        IoDeleteDevice(Global.FsDevice);
        return Status;
    }
    if (!NT_SUCCESS(HfspStartSync())) Global.ReadOnly = TRUE;       /* sans validation periodique, ne rien ecrire */
    (VOID)HfspStartPress();     /* sans lui, un gros fichier modifie reste ordinaire */
    Driver->FastIoDispatch = &Global.FastIo;
    Driver->DriverUnload = NULL;    /* un systeme de fichiers enregistre reste charge */
    Global.FsDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    IoRegisterFileSystem(Global.FsDevice);
    ObReferenceObject(Global.FsDevice);
    HfspWatchVolumes(Driver);
    DbgPrint("apfshfsd 0.3 charge (APFS, HFS+, HFS : lecture%s)\n", Global.ReadOnly ? "" : " et ecriture");
    return STATUS_SUCCESS;
}
