// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lettre de lecteur pour les partitions de type Apple.
 *
 * Windows n'en donne d'office qu'aux partitions de donnees de type Microsoft. On demande donc au
 * gestionnaire de montage ce qu'il fait lui-meme pour elles : il garde ensuite la meme lettre a chaque
 * demarrage, et n'en rend pas une que l'utilisateur a retiree. Un volume abime en recoit une aussi, comme
 * avec NTFS, pour pouvoir etre repare. Aucune pour un volume chiffre ou inconnu : l'Explorateur proposerait
 * de le formater.
 */
#include "hfspfs.h"
#include <mountmgr.h>
#include <mountdev.h>

#define TRIES 20            /* le gestionnaire de montage apprend l'arrivee du volume en meme temps que nous */
#define PAUSE (-2500000LL)  /* 250 ms */

static const GUID VolumeInterface = { 0x53f5630d, 0xb6bf, 0x11d0, { 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };
/* Windows range parmi les volumes caches ceux dont il ne connait pas le type de partition. */
static const GUID HiddenInterface = { 0x7f108a28, 0x9833, 0x4b3b, { 0xb7, 0x80, 0x2c, 0x6b, 0x5f, 0xa5, 0xc0, 0x62 } };
static const GUID Arrival = { 0xcb3a4004, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };
static const GUID AppleTypes[] = {
    { 0x7c3457ef, 0x0000, 0x11aa, { 0xaa, 0x11, 0x00, 0x30, 0x65, 0x43, 0xec, 0xac } },     /* APFS */
    { 0x48465300, 0x0000, 0x11aa, { 0xaa, 0x11, 0x00, 0x30, 0x65, 0x43, 0xec, 0xac } },     /* HFS, HFS+ */
};

typedef struct { UNICODE_STRING Link; ULONG Kind; WCHAR Buf[1]; } ARRIVAL;

#ifdef HFSP_ESSAI
int __cdecl _snwprintf(wchar_t *, size_t, const wchar_t *, ...);
/* Essai : ou s'arrete la demande, lisible dans la cle du service. */
static VOID Trace(PCWSTR Name, ULONG Value)
{
    static LONG Turn;
    WCHAR n[40] = { 0 };
    _snwprintf(n, 40, L"%02ld %ws", InterlockedIncrement(&Turn), Name);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"apfshfsd\\Trace", n, REG_DWORD, &Value, sizeof(Value));
}
#else
#define Trace(Name, Value) ((void)0)
#endif

static BOOLEAN IsApple(PDEVICE_OBJECT Dev)
{
    PARTITION_INFORMATION_EX p;
    ULONG i;
    if (!NT_SUCCESS(HfspIoctl(Dev, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0, &p, sizeof(p)))) return FALSE;
    if (p.PartitionStyle == PARTITION_STYLE_MBR) return p.Mbr.PartitionType == 0xaf;
    if (p.PartitionStyle != PARTITION_STYLE_GPT) return FALSE;
    for (i = 0; i < RTL_NUMBER_OF(AppleTypes); i++)
        if (RtlEqualMemory(&p.Gpt.PartitionType, &AppleTypes[i], sizeof(GUID))) return TRUE;
    return FALSE;
}

/* Une lettre fixe, comme pour un volume NTFS. */
static VOID AskLetter(PDEVICE_OBJECT Dev)
{
    UNICODE_STRING Manager = RTL_CONSTANT_STRING(MOUNTMGR_DEVICE_NAME);
    struct { USHORT Length; WCHAR Name[256]; } t;       /* MOUNTDEV_NAME, puis MOUNTMGR_DRIVE_LETTER_TARGET */
    MOUNTMGR_DRIVE_LETTER_INFORMATION Got;
    PFILE_OBJECT Fo;
    PDEVICE_OBJECT Mgr;
    LARGE_INTEGER Wait;
    NTSTATUS Status;
    ULONG i;
    Status = HfspIoctl(Dev, IOCTL_MOUNTDEV_QUERY_DEVICE_NAME, NULL, 0, &t, sizeof(t));
    if (!NT_SUCCESS(Status) || t.Length > sizeof(t.Name)) return;
    if (!NT_SUCCESS(IoGetDeviceObjectPointer(&Manager, FILE_READ_ATTRIBUTES, &Fo, &Mgr))) return;
    Wait.QuadPart = PAUSE;
    for (i = 0; i < TRIES; i++) {
        Status = HfspIoctl(Mgr, IOCTL_MOUNTMGR_NEXT_DRIVE_LETTER, &t, FIELD_OFFSET(MOUNTMGR_DRIVE_LETTER_TARGET, DeviceName) + t.Length,
                           &Got, sizeof(Got));
        if (NT_SUCCESS(Status)) break;
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
    }
    ObDereferenceObject(Fo);
    Trace(L"demande", Status);
    Trace(L"donnee", NT_SUCCESS(Status) ? Got.DriveLetterWasAssigned << 8 | Got.CurrentDriveLetter : 0);
}

static PDEVICE_OBJECT PhysicalDevice(PDEVICE_OBJECT Dev)
{
    PDEVICE_OBJECT Pdo = NULL;
    IO_STATUS_BLOCK Iosb;
    KEVENT Event;
    PIRP Irp;
    PIO_STACK_LOCATION Sp;
    NTSTATUS Status;
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Dev, NULL, 0, NULL, &Event, &Iosb);
    if (!Irp) return NULL;
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Sp = IoGetNextIrpStackLocation(Irp);
    Sp->MinorFunction = IRP_MN_QUERY_DEVICE_RELATIONS;
    Sp->Parameters.QueryDeviceRelations.Type = TargetDeviceRelation;
    Status = IoCallDriver(Dev, Irp);
    if (Status == STATUS_PENDING) { KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL); Status = Iosb.Status; }
    if (NT_SUCCESS(Status) && Iosb.Information) {
        PDEVICE_RELATIONS r = (PDEVICE_RELATIONS)Iosb.Information;
        if (r->Count) Pdo = r->Objects[0];          /* deja reference */
        ExFreePool(r);
    }
    return Pdo;
}

/* Le gestionnaire de montage ne regarde pas les volumes caches. On declare celui-ci comme un volume ordinaire :
 * Windows fait alors le reste, retrait du disque compris. L'interface disparait avec le disque. */
static VOID Publish(PDEVICE_OBJECT Dev)
{
    PDEVICE_OBJECT Pdo = PhysicalDevice(Dev);
    UNICODE_STRING Link;
    NTSTATUS Status;
    Trace(L"peripherique", Pdo != NULL);
    if (!Pdo) return;
    Status = IoRegisterDeviceInterface(Pdo, &VolumeInterface, NULL, &Link);
    Trace(L"interface", Status);
    if (NT_SUCCESS(Status)) {
        Status = IoSetDeviceInterfaceState(&Link, TRUE);
        Trace(L"annonce", Status);
        RtlFreeUnicodeString(&Link);
    }
    ObDereferenceObject(Pdo);
}

static VOID NTAPI Worker(PVOID Context)
{
    ARRIVAL *a = Context;
    PFILE_OBJECT Fo;
    PDEVICE_OBJECT Dev;
    BOOLEAN Ours = FALSE;
    /* Lire des attributs n'ouvre pas le systeme de fichiers : les autres partitions restent intouchees. */
    if (NT_SUCCESS(IoGetDeviceObjectPointer(&a->Link, FILE_READ_ATTRIBUTES, &Fo, &Dev))) {
        PDEVICE_OBJECT Volume = Fo->DeviceObject;
        BOOLEAN Apple = IsApple(Volume);
        Trace(L"arrivee", a->Kind << 4 | Apple);
        if (Apple) {
            PFILE_OBJECT Fs;
            PDEVICE_OBJECT Top;
            ULONG i;
            if (NT_SUCCESS(IoGetDeviceObjectPointer(&a->Link, FILE_READ_DATA, &Fs, &Top))) {
                Ours = Fs->Vpb && Fs->Vpb->DeviceObject && Fs->Vpb->DeviceObject->DriverObject == Global.FsDevice->DriverObject;
                ObDereferenceObject(Fs);
            }
            for (i = 0; i < DAMAGED_MAX && !Ours; i++)
                Ours = InterlockedCompareExchangePointer(&Global.Damaged[i], NULL, Volume) == Volume;
            Trace(L"monte par nous, ou abime", Ours);
            if (Ours && a->Kind) Publish(Volume);
            else if (Ours) AskLetter(Volume);
        }
        ObDereferenceObject(Fo);
    }
    HfspFree(a);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS NTAPI Arrived(PVOID Note, PVOID Context)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION n = Note;
    ARRIVAL *a;
    HANDLE Thread;
    OBJECT_ATTRIBUTES Oa;
    if (!RtlEqualMemory(&n->Event, &Arrival, sizeof(GUID))) return STATUS_SUCCESS;
    a = HfspAlloc(sizeof(*a) + n->SymbolicLinkName->Length);
    if (!a) return STATUS_SUCCESS;
    a->Kind = (ULONG)(ULONG_PTR)Context;
    a->Link.Buffer = a->Buf;
    a->Link.Length = a->Link.MaximumLength = n->SymbolicLinkName->Length;
    RtlCopyMemory(a->Buf, n->SymbolicLinkName->Buffer, a->Link.Length);
    /* Ouvrir un volume pendant cet appel bloquerait le Plug and Play. */
    InitializeObjectAttributes(&Oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, &Oa, NULL, NULL, Worker, a))) ZwClose(Thread);
    else HfspFree(a);
    return STATUS_SUCCESS;
}

/* Volumes deja presents compris. Un echec prive seulement de la lettre automatique. */
VOID HfspWatchVolumes(PDRIVER_OBJECT Driver)
{
    static const GUID *const Kinds[] = { &VolumeInterface, &HiddenInterface };
    static PVOID Entry[RTL_NUMBER_OF(Kinds)];
    ULONG_PTR i;
    for (i = 0; i < RTL_NUMBER_OF(Kinds); i++)
        (VOID)IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange, PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
                                             (PVOID)Kinds[i], Driver, Arrived, (PVOID)i, &Entry[i]);
}
