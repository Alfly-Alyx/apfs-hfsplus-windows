// SPDX-License-Identifier: GPL-2.0-only
/* Montage, demontage, verification et retrait du disque.
 * La gestion du VPB suit le principe de l'exemple CDFS de Microsoft : le pilote garde une
 * reference sur le VPB et ne detruit le volume qu'une fois seul a l'utiliser. */
#include "hfspfs.h"

/* Des en-tetes a nous peuvent rester sous un RAID, un LVM... : la table des partitions aide a trancher. */
static enum part_type PartType(PDEVICE_OBJECT Dev)
{
    PARTITION_INFORMATION_EX p;
    if (!NT_SUCCESS(HfspIoctl(Dev, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0, &p, sizeof(p)))) return PART_UNKNOWN;
    return p.PartitionStyle == PARTITION_STYLE_GPT ? part_type_gpt((const uint8_t *)&p.Gpt.PartitionType) :
           p.PartitionStyle == PARTITION_STYLE_MBR ? part_type_mbr(p.Mbr.PartitionType) : PART_UNKNOWN;
}

static VOID FreeVcbParts(PHFSP_VCB Vcb)
{
    fs_unmount(&Vcb->V);
    if (Vcb->NotifySync) FsRtlNotifyUninitializeSync(&Vcb->NotifySync);
    if (Vcb->SwapVpb) ExFreePool(Vcb->SwapVpb);
    if (Vcb->Spare) HfspFree(Vcb->Spare);
    ExDeleteResourceLite(&Vcb->Meta);
    ExDeleteResourceLite(&Vcb->Lock);
}

static NTSTATUS HfspMount(PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PDEVICE_OBJECT Target = Sp->Parameters.MountVolume.DeviceObject, Dev = NULL;
    PVPB Vpb = Sp->Parameters.MountVolume.Vpb;
    DISK_GEOMETRY Geo;
    GET_LENGTH_INFORMATION Len;
    PHFSP_VCB Vcb;
    NTSTATUS Status;
    KIRQL Irql;
    ULONG n;
    UNREFERENCED_PARAMETER(Irp);

    ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    HfspScan();
    ExReleaseResourceLite(&Global.Lock);

    if (!NT_SUCCESS(HfspIoctl(Target, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &Geo, sizeof(Geo))) ||
        !NT_SUCCESS(HfspIoctl(Target, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &Len, sizeof(Len))))
        return STATUS_UNRECOGNIZED_VOLUME;
    if (Geo.BytesPerSector < 512 || Geo.BytesPerSector > 65536 || (Geo.BytesPerSector & (Geo.BytesPerSector - 1)) ||
        Len.Length.QuadPart < 4096)
        return STATUS_UNRECOGNIZED_VOLUME;

    Status = IoCreateDevice(Global.FsDevice->DriverObject, sizeof(HFSP_VCB), NULL,
                            FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &Dev);
    if (!NT_SUCCESS(Status)) return Status;
    Vcb = Dev->DeviceExtension;
    RtlZeroMemory(Vcb, sizeof(*Vcb));
    Vcb->Device = Dev;
    Vcb->Target = Target;
    Vcb->Vpb = Vpb;
    Vcb->Real = Vpb->RealDevice;
    Vcb->Sector = Geo.BytesPerSector;
    Vcb->Size = (ULONGLONG)Len.Length.QuadPart;
    ExInitializeResourceLite(&Vcb->Lock);
    ExInitializeResourceLite(&Vcb->Meta);
    InitializeListHead(&Vcb->Fcbs);
    InitializeListHead(&Vcb->NotifyList);
    KeInitializeEvent(&Vcb->SpareFree, SynchronizationEvent, TRUE);

    __try {
        FsRtlNotifyInitializeSync(&Vcb->NotifySync);
        Status = STATUS_SUCCESS;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Vcb->NotifySync = NULL;
        Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (NT_SUCCESS(Status)) {
        Vcb->SwapVpb = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(VPB), HFSP_TAG);
        if (!Vcb->SwapVpb) Status = STATUS_INSUFFICIENT_RESOURCES;
        else RtlZeroMemory(Vcb->SwapVpb, sizeof(VPB));
    }
    if (NT_SUCCESS(Status)) {
        int e;
        Vcb->Checking = TRUE;
        e = fs_mount_part(&Vcb->V, &HfspOps, Vcb, Vcb->Size, PartType(Target));
        if (!e) {
            Vcb->WriteProtected = !NT_SUCCESS(HfspIoctl(Target, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0));
            HfspProbeBitLocker(Vcb);
            HfspProbeDisk(Vcb);
            HfspBeginWrites(Vcb);
        }
        Vcb->Checking = FALSE;
        /* Laisser sa chance a un autre systeme de fichiers, sauf erreur du disque. */
        if (e) Status = e == HFSP_E_IO || e == HFSP_E_NOMEM ? HfspStatus(e) : STATUS_UNRECOGNIZED_VOLUME;
    }
    if (!NT_SUCCESS(Status)) {
        FreeVcbParts(Vcb);
        IoDeleteDevice(Dev);
        return Status;
    }
    if (HfspNeedsRepair(Vcb))
        DbgPrint("apfshfsd : volume %s, a reparer%s\n", Vcb->V.damaged ? "abime" : "mal demonte", Vcb->V.writable ? "" : " ; lecture seule");

    n = min(Vcb->V.label_len, MAXIMUM_VOLUME_LABEL_LENGTH / sizeof(WCHAR));
    RtlCopyMemory(Vpb->VolumeLabel, Vcb->V.label, n * sizeof(WCHAR));
    Vpb->VolumeLabelLength = (USHORT)(n * sizeof(WCHAR));
    RtlCopyMemory(&n, Vcb->V.uuid, 4);
    Vpb->SerialNumber = n ? n : (ULONG)(Vcb->V.create >> 20);

    Dev->StackSize = (CCHAR)(Target->StackSize + 1);
    if (Target->AlignmentRequirement > Dev->AlignmentRequirement)
        Dev->AlignmentRequirement = Target->AlignmentRequirement;
    Dev->SectorSize = (USHORT)Vcb->Sector;
    ObReferenceObject(Target);          /* nos references, rendues a la destruction */
    ObReferenceObject(Vcb->Real);

    ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    Vcb->Magic = VCB_MAGIC;
    InsertTailList(&Global.Vcbs, &Vcb->Link);
    IoAcquireVpbSpinLock(&Irql);
    Vpb->ReferenceCount++;              /* notre reference sur le VPB */
    Vpb->DeviceObject = Dev;
    IoReleaseVpbSpinLock(Irql);
    Dev->Flags &= ~DO_DEVICE_INITIALIZING;
    ExReleaseResourceLite(&Global.Lock);

    HfspLogDamage(Vcb);
    ObDereferenceObject(Target);        /* celle prise par le gestionnaire d'E/S pour le montage */
    return STATUS_SUCCESS;
}

/* Ferme les fichiers gardes ouverts par le cache. Ce qui n'est pas encore ecrit est perdu :
 * appeler HfspFlushVolume ou HfspEndWrites avant. Global.Lock et Vcb.Lock tenus exclusifs. */
VOID HfspPurge(PHFSP_VCB Vcb)
{
    PHFSP_FCB Fcb, Next;
    PLIST_ENTRY l;
    BOOLEAN Was = Vcb->Purging;
    HfspDrainCloses(Vcb);
    Vcb->Purging = TRUE;                /* les fermetures en cascade ne detruisent pas le volume */
    Fcb = NULL;
    if (!IsListEmpty(&Vcb->Fcbs)) {
        Fcb = CONTAINING_RECORD(Vcb->Fcbs.Flink, HFSP_FCB, Link);
        Fcb->Refs++;
    }
    while (Fcb) {
        if (Vcb->Dead || Vcb->Closing) HfspDropPress(Fcb);
        if (Fcb->Section.ImageSectionObject) MmFlushImageSection(&Fcb->Section, MmFlushForWrite);
        if (Fcb->Section.DataSectionObject) CcPurgeCacheSection(&Fcb->Section, NULL, 0, FALSE);
        if (Fcb->Section.DataSectionObject) (VOID)MmForceSectionClosed(&Fcb->Section, TRUE);
        l = Fcb->Link.Flink;
        Next = NULL;
        if (Vcb->Dead) Fcb->Dirty = 0;
        if (l != &Vcb->Fcbs) { Next = CONTAINING_RECORD(l, HFSP_FCB, Link); Next->Refs++; }
        HfspDerefFcb(Fcb);
        Fcb = Next;
    }
    HfspDrainCloses(Vcb);
    Vcb->Purging = Was;
}

/* Detruit le volume s'il est mort et que plus personne ne l'utilise.
 * Global.Lock tenu exclusif, Vcb.Lock libre. Rend TRUE si Vcb n'existe plus. */
BOOLEAN HfspTryDelete(PHFSP_VCB Vcb)
{
    PVPB Vpb = Vcb->Vpb, FreeVpb = NULL;
    PDEVICE_OBJECT Dev = Vcb->Device, Target = Vcb->Target, Real = Vcb->Real;
    KIRQL Irql;

    if (!Vcb->Dead || Vcb->Purging || Vcb->Refs || Vcb->Busy) return FALSE;
    IoAcquireVpbSpinLock(&Irql);
    if (Vpb->ReferenceCount != 1) {     /* une ouverture est encore en route */
        IoReleaseVpbSpinLock(Irql);
        return FALSE;
    }
    Vpb->ReferenceCount = 0;
    if (Real->Vpb == Vpb) {              /* rendu au gestionnaire d'E/S */
        Vpb->DeviceObject = NULL;
        Vpb->Flags &= ~(VPB_MOUNTED | VPB_LOCKED);
    } else {
        FreeVpb = Vpb;
    }
    IoReleaseVpbSpinLock(Irql);
    Vcb->Magic = 0;
    RemoveEntryList(&Vcb->Link);
    FreeVcbParts(Vcb);
    if (FreeVpb) ExFreePool(FreeVpb);
    IoDeleteDevice(Dev);
    ObDereferenceObject(Real);
    ObDereferenceObject(Target);
    return TRUE;
}

/* Volumes morts dont la derniere reference au VPB est tombee sans nous prevenir. Global.Lock exclusif. */
VOID HfspScan(VOID)
{
    PLIST_ENTRY l = Global.Vcbs.Flink, Next;
    for (; l != &Global.Vcbs; l = Next) {
        Next = l->Flink;
        HfspTryDelete(CONTAINING_RECORD(l, HFSP_VCB, Link));
    }
}

/* Rend le volume inutilisable et le detache du disque. Swap = FALSE pendant une verification :
 * le gestionnaire d'E/S cree alors lui-meme le VPB suivant. Global.Lock et Vcb.Lock tenus exclusifs. */
VOID HfspKill(PHFSP_VCB Vcb, BOOLEAN Swap)
{
    KIRQL Irql;
    Vcb->Dead = TRUE;
    HfspPurge(Vcb);
    IoAcquireVpbSpinLock(&Irql);
    if (Swap && Vcb->SwapVpb && Vcb->Real->Vpb == Vcb->Vpb && (Vcb->Refs || Vcb->Vpb->ReferenceCount != 1)) {
        PVPB New = Vcb->SwapVpb;
        New->Type = IO_TYPE_VPB;
        New->Size = sizeof(VPB);
        New->Flags = Vcb->Vpb->Flags & VPB_REMOVE_PENDING;
        New->RealDevice = Vcb->Real;
        New->RealDevice->Vpb = New;
        Vcb->Vpb->Flags &= ~VPB_MOUNTED;
        Vcb->Vpb->Flags |= VPB_PERSISTENT;      /* nous le libererons */
        Vcb->SwapVpb = NULL;
    }
    IoReleaseVpbSpinLock(Irql);
}

/* Prend Global.Lock quand aucune validation periodique n'utilise ce volume : une ecriture en route
 * ne doit pas arriver apres un formatage ou un nouveau montage. */
static VOID LockIdle(PHFSP_VCB Vcb)
{
    LARGE_INTEGER Wait;
    Wait.QuadPart = -200000ll;          /* 20 ms */
    InterlockedIncrement(&Vcb->Wanted);
    for (;;) {
        ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
        if (Vcb->Magic != VCB_MAGIC || !Vcb->Busy) { InterlockedDecrement(&Vcb->Wanted); return; }
        ExReleaseResourceLite(&Global.Lock);
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
    }
}

static NTSTATUS HfspVerify(PIO_STACK_LOCATION Sp)
{
    PDEVICE_OBJECT Dev = Sp->Parameters.VerifyVolume.DeviceObject;
    PHFSP_VCB Vcb = Dev->DeviceExtension;
    NTSTATUS Status = STATUS_WRONG_VOLUME;
    ULONG Zero = 0;

    ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    if (Vcb->Magic != VCB_MAGIC) { ExReleaseResourceLite(&Global.Lock); return STATUS_WRONG_VOLUME; }
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    if (!Vcb->Dead) {
        struct fs_vol *New = HfspAlloc(sizeof(*New));
        GET_LENGTH_INFORMATION Len;
        int e = HFSP_E_NOMEM;
        (VOID)HfspIoctl(Vcb->Target, IOCTL_DISK_CHECK_VERIFY, NULL, 0, &Zero, sizeof(Zero));
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        Vcb->Checking = TRUE;
        if (Vcb->V.writable) {          /* notre derniere validation est-elle toujours celle du disque ? */
            e = HFSP_OK;
            if (fs_unchanged(&Vcb->V)) Status = STATUS_SUCCESS;
            if (New) HfspFree(New);
        } else if (New) {
            e = HFSP_E_IO;
            if (NT_SUCCESS(HfspIoctl(Vcb->Target, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &Len, sizeof(Len))) &&
                (ULONGLONG)Len.Length.QuadPart == Vcb->Size)
                e = fs_mount_part(New, &HfspOps, Vcb, Vcb->Size, PartType(Vcb->Target));
            if (!e && Vcb->V.cs && !Vcb->V.shut && fs_locked(New, 1)) {      /* deverrouille : comparer son contenu */
                UCHAR Key[32];
                if (!fs_get_key(&Vcb->V, 1, Key)) (VOID)fs_set_key(New, 1, Key);
                crypt_wipe(Key, sizeof(Key));
            }
            /* Meme volume et inchange : sinon le cache serait faux. */
            if (!e && RtlEqualMemory(New->uuid, Vcb->V.uuid, 8) && New->type == Vcb->V.type &&
                (New->type == FS_APFS || New->create == Vcb->V.create) && New->stamp == Vcb->V.stamp)
                Status = STATUS_SUCCESS;
            if (!e) fs_unmount(New);
            HfspFree(New);
        }
        Vcb->Checking = FALSE;
        ExReleaseResourceLite(&Vcb->Meta);
        if (e == HFSP_E_NOMEM) Status = STATUS_INSUFFICIENT_RESOURCES;
        if (Status == STATUS_WRONG_VOLUME) HfspKill(Vcb, FALSE);
        else if (NT_SUCCESS(Status)) Vcb->Real->Flags &= ~DO_VERIFY_VOLUME;
    }
    ExReleaseResourceLite(&Vcb->Lock);
    ExReleaseResourceLite(&Global.Lock);
    return Status;
}

static NTSTATUS TrimAll(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    HFSP_TRIM_RESULT r;
    uint64_t Bytes = 0;
    NTSTATUS Status;
    if (((PHFSP_FCB)Sp->FileObject->FsContext)->Kind != FcbVolume) return STATUS_INVALID_PARAMETER;
    if (Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(r)) return STATUS_BUFFER_TOO_SMALL;
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
    else if (!Vcb->V.writable) Status = STATUS_MEDIA_WRITE_PROTECTED;
    else if (!Vcb->Trim) Status = STATUS_NOT_SUPPORTED;
    else {
        HfspMetaEnter(Vcb);
        Status = HfspStatus(fs_trim(&Vcb->V, &Bytes));
        r.Bytes = Bytes;
        r.Accepted = Vcb->Trimmed;
        HfspMetaLeave(Vcb);
    }
    ExReleaseResourceLite(&Vcb->Lock);
    if (NT_SUCCESS(Status)) {
        RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &r, sizeof(r));
        Irp->IoStatus.Information = sizeof(r);
    }
    return Status;
}

#define PASSWORD_MAX 1024u

/* Une cle par volume que ces donnees ouvrent. Le calcul est long : sans aucun verrou qui arrete les autres volumes. */
static NTSTATUS FindKeys(PHFSP_VCB Vcb, const HFSP_UNLOCK *u, const UCHAR *Data, UCHAR (*Keys)[33], ULONG Count)
{
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    ULONG i, k;
    for (i = 0; i < Count; i++) {
        int e = HFSP_E_INVAL;
        if (u->Volume && u->Volume != i + 1) continue;
        ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        if (!Vcb->Dead && fs_locked(&Vcb->V, i + 1)) {
            if (u->Kind == HFSP_PASSWORD) e = fs_find_key(&Vcb->V, i + 1, Data, u->Size, Keys[i]);
            else for (k = 0; k < u->Size / sizeof(HFSP_KEY); k++) {
                const HFSP_KEY *Key = (const HFSP_KEY *)Data + k;
                if (RtlEqualMemory(Key->Volume, fs_uuid(&Vcb->V, i + 1), 16)) { RtlCopyMemory(Keys[i], Key->Key, 32); e = HFSP_OK; break; }
            }
        }
        ExReleaseResourceLite(&Vcb->Meta);
        ExReleaseResourceLite(&Vcb->Lock);
        if (!e) { Keys[i][32] = 1; Status = STATUS_SUCCESS; }
        else if (!NT_SUCCESS(Status) && e != HFSP_E_INVAL && Status != STATUS_WRONG_PASSWORD) Status = HfspStatus(e);
    }
    return Status;
}

/* Le volume garde sa lettre, son nom et ce qui y est ouvert : seule sa racine se remplit. */
static NTSTATUS OpenLocked(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    ULONG In = Sp->Parameters.FileSystemControl.InputBufferLength, Count, i;
    PUCHAR Data = Irp->AssociatedIrp.SystemBuffer;
    HFSP_UNLOCK u;
    UCHAR (*Keys)[33] = NULL, (*Spare)[HFSP_SPARE] = NULL;
    PLIST_ENTRY l;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    LUID Manage = RtlConvertLongToLuid(SE_MANAGE_VOLUME_PRIVILEGE);

    if (!Data || In < sizeof(u)) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&u, Data, sizeof(u));
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    Count = fs_volumes(&Vcb->V);
    ExReleaseResourceLite(&Vcb->Lock);
    if (u.Size > In - sizeof(u) || u.Zero || !Count || u.Volume > Count) goto out;
    if (u.Kind == HFSP_RAW_KEYS ? u.Size % sizeof(HFSP_KEY) != 0 : u.Kind != HFSP_PASSWORD || u.Size > PASSWORD_MAX) goto out;
    if (u.Kind == HFSP_RAW_KEYS && !SeSinglePrivilegeCheck(Manage, Irp->RequestorMode)) { Status = STATUS_PRIVILEGE_NOT_HELD; goto out; }
    Keys = HfspAlloc(Count * sizeof(*Keys));
    Spare = HfspAlloc(sizeof(*Spare));
    if (!Keys || !Spare) { Status = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    RtlZeroMemory(Keys, Count * sizeof(*Keys));
    Status = FindKeys(Vcb, &u, Data + sizeof(u), Keys, Count);
    if (!NT_SUCCESS(Status)) goto out;

    LockIdle(Vcb);
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
    else if (Vcb->LockFile && Vcb->LockFile != Sp->FileObject) Status = STATUS_ACCESS_DENIED;
    else {
        HfspEndWrites(Vcb);             /* un autre volume du conteneur peut etre en service */
        if (!Vcb->Spare) { Vcb->Spare = (PUCHAR)Spare; Spare = NULL; }
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        for (i = 0; i < Count; i++) {
            int e;
            if (!Keys[i][32] || !fs_locked(&Vcb->V, i + 1)) continue;
            e = fs_set_key(&Vcb->V, i + 1, Keys[i]);
            if (e) Status = HfspStatus(e);
        }
        ExReleaseResourceLite(&Vcb->Meta);
        if (!Vcb->LockFile) HfspBeginWrites(Vcb);
        for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {      /* dates de la racine deja ouverte */
            PHFSP_FCB Fcb = CONTAINING_RECORD(l, HFSP_FCB, Link);
            if (Fcb->Kind == FcbDir && Fcb->Info.root) Fcb->Info = Vcb->V.root;
        }
    }
    ExReleaseResourceLite(&Vcb->Lock);
    ExReleaseResourceLite(&Global.Lock);
out:
    crypt_wipe(Data, In);
    if (Keys) { crypt_wipe(Keys, Count * sizeof(*Keys)); HfspFree(Keys); }
    if (Spare) HfspFree(Spare);
    return Status;
}

static NTSTATUS GiveKeys(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    HFSP_KEY *Out = Irp->AssociatedIrp.SystemBuffer;
    ULONG Room = Sp->Parameters.FileSystemControl.OutputBufferLength / sizeof(*Out), i, n = 0;
    NTSTATUS Status = STATUS_SUCCESS;
    LUID Manage = RtlConvertLongToLuid(SE_MANAGE_VOLUME_PRIVILEGE);
    if (!SeSinglePrivilegeCheck(Manage, Irp->RequestorMode)) return STATUS_PRIVILEGE_NOT_HELD;
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    if (((PHFSP_FCB)Sp->FileObject->FsContext)->Kind != FcbVolume) Status = STATUS_INVALID_PARAMETER;
    else if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
    for (i = 0; NT_SUCCESS(Status) && i < fs_volumes(&Vcb->V); i++) {
        UCHAR Key[32];
        if (fs_get_key(&Vcb->V, i + 1, Key)) continue;
        if (n < Room) {
            RtlCopyMemory(Out[n].Volume, fs_uuid(&Vcb->V, i + 1), 16);
            RtlCopyMemory(Out[n++].Key, Key, 32);
        } else Status = STATUS_BUFFER_TOO_SMALL;
        crypt_wipe(Key, sizeof(Key));
    }
    ExReleaseResourceLite(&Vcb->Lock);
    if (NT_SUCCESS(Status)) Irp->IoStatus.Information = n * sizeof(*Out);
    else if (n) crypt_wipe(Out, n * sizeof(*Out));
    return Status;
}

/* Vcb.Lock tenu. */
static HFSP_STATE State(PHFSP_VCB Vcb)
{
    HFSP_STATE s = { 0, 0 };
    UCHAR Key[32];
    ULONG i, n = Vcb->Dead ? 0 : fs_volumes(&Vcb->V);
    for (i = 1; i <= n; i++) {
        if (fs_locked(&Vcb->V, i)) s.Locked += !Vcb->V.cs || Vcb->V.shut == HFSP_E_LOCKED;     /* autrement, aucun mot de passe ne l'ouvre */
        else if (!fs_get_key(&Vcb->V, i, Key)) s.Unlocked++;
    }
    crypt_wipe(Key, sizeof(Key));
    return s;
}

static NTSTATUS GiveState(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    if (Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(HFSP_STATE)) return STATUS_BUFFER_TOO_SMALL;
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    *(HFSP_STATE *)Irp->AssociatedIrp.SystemBuffer = State(Vcb);
    ExReleaseResourceLite(&Vcb->Lock);
    Irp->IoStatus.Information = sizeof(HFSP_STATE);
    return STATUS_SUCCESS;
}

/* Prend Global.Lock et Vcb.Lock, refuse les ecritures (Closing) et vide tout. Allowed : ce que le demandeur a lui-meme d'ouvert. Apres des
 * ecritures, Windows garde encore un moment les fichiers que les programmes ont fermes : lui laisser le temps de les rendre, sinon le volume
 * parait utilise. Vcb.Dead, Vcb.LockFile et Vcb.Refs restent a verifier. */
static VOID HoldQuiet(PHFSP_VCB Vcb, LONG Allowed)
{
    ULONG i;
    for (i = 0; ; i++) {
        LockIdle(Vcb);
        if (Vcb->Magic != VCB_MAGIC) return;
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        if (Vcb->Dead || Vcb->LockFile) return;
        HfspSetClosing(Vcb, TRUE);
        (VOID)HfspFlushVolume(Vcb, TRUE);
        HfspPurge(Vcb);
        if (Vcb->Refs <= Allowed || Vcb->Handles > Allowed || i == 4) return;
        HfspSetClosing(Vcb, FALSE);     /* entre deux essais, les programmes continuent */
        ExReleaseResourceLite(&Vcb->Lock);
        ExReleaseResourceLite(&Global.Lock);
        (VOID)CcWaitForCurrentLazyWriterActivity();
    }
}

/* Le demandeur est le seul a avoir quelque chose d'ouvert : comme un verrouillage suivi d'un demontage. */
static NTSTATUS CloseAgain(PHFSP_VCB Vcb, PIO_STACK_LOCATION Sp)
{
    NTSTATUS Status = STATUS_SUCCESS;
    FsRtlNotifyVolumeEvent(Sp->FileObject, FSRTL_VOLUME_LOCK);      /* l'Explorateur ferme ses dossiers ; hors de tout verrou */
    HoldQuiet(Vcb, 1);
    if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
    else if (Vcb->LockFile) Status = STATUS_ACCESS_DENIED;
    else {
        if (!State(Vcb).Unlocked) Status = STATUS_INVALID_PARAMETER;
        else if (Vcb->Handles > 1 || Vcb->Refs > 1) Status = STATUS_ACCESS_DENIED;
        else Status = HfspFlushVolume(Vcb, TRUE);
        if (NT_SUCCESS(Status)) { HfspEndWrites(Vcb); HfspKill(Vcb, TRUE); }
        else HfspSetClosing(Vcb, FALSE);
    }
    ExReleaseResourceLite(&Vcb->Lock);
    ExReleaseResourceLite(&Global.Lock);
    FsRtlNotifyVolumeEvent(Sp->FileObject, NT_SUCCESS(Status) ? FSRTL_VOLUME_DISMOUNT : FSRTL_VOLUME_LOCK_FAILED);
    return Status;
}

static NTSTATUS HfspUserFs(PDEVICE_OBJECT Dev, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PHFSP_VCB Vcb = Dev->DeviceExtension;
    PHFSP_FCB Fcb;
    NTSTATUS Status;
    KIRQL Irql;
    ULONG Code = Sp->Parameters.FileSystemControl.FsControlCode;

    if (Dev == Global.FsDevice || Vcb->Magic != VCB_MAGIC || !Sp->FileObject) return STATUS_INVALID_DEVICE_REQUEST;
    Fcb = Sp->FileObject->FsContext;
    if (!Fcb) return STATUS_INVALID_PARAMETER;
    if (Code == FSCTL_IS_VOLUME_MOUNTED) return Vcb->Dead ? STATUS_VOLUME_DISMOUNTED : STATUS_SUCCESS;
    if (Code == FSCTL_GET_REPARSE_POINT || Code == FSCTL_SET_REPARSE_POINT || Code == FSCTL_DELETE_REPARSE_POINT)
        return HfspReparse(Vcb, Irp, Sp);
    if (Code == FSCTL_GET_COMPRESSION || Code == FSCTL_SET_COMPRESSION) return HfspCompression(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_TRIM) return TrimAll(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_GATHER) return HfspGather(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_UNLOCK) return OpenLocked(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_KEYS) return GiveKeys(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_STATE) return GiveState(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_LOCK) return CloseAgain(Vcb, Sp);
    if (Code == FSCTL_HFSP_ENCRYPT) return HfspEncrypt(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_ENCRYPTING) return HfspEncrypting(Vcb, Irp, Sp);
    if (Code == FSCTL_HFSP_DISK) {
        if (Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        *(PULONG)Irp->AssociatedIrp.SystemBuffer = (Vcb->Trim ? HFSP_SSD : 0) | (Vcb->Seeks ? HFSP_HDD : 0);
        Irp->IoStatus.Information = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    if (Code == FSCTL_IS_VOLUME_DIRTY) {        /* memes reponses que FAT */
        if (!Irp->AssociatedIrp.SystemBuffer) return STATUS_INVALID_USER_BUFFER;
        if (Fcb->Kind != FcbVolume || Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(ULONG)) return STATUS_INVALID_PARAMETER;
        if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
        *(PULONG)Irp->AssociatedIrp.SystemBuffer = HfspNeedsRepair(Vcb) ? VOLUME_IS_DIRTY : 0;
        Irp->IoStatus.Information = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    if (Code != FSCTL_LOCK_VOLUME && Code != FSCTL_UNLOCK_VOLUME && Code != FSCTL_DISMOUNT_VOLUME)
        return STATUS_INVALID_DEVICE_REQUEST;
    if (Fcb->Kind != FcbVolume) return STATUS_INVALID_PARAMETER;
    /* Previent l'Explorateur pour qu'il ferme ses dossiers ; hors de tout verrou. */
    if (Code == FSCTL_LOCK_VOLUME) FsRtlNotifyVolumeEvent(Sp->FileObject, FSRTL_VOLUME_LOCK);
    if (Code == FSCTL_DISMOUNT_VOLUME) FsRtlNotifyVolumeEvent(Sp->FileObject, FSRTL_VOLUME_DISMOUNT);

    if (Code == FSCTL_LOCK_VOLUME) HoldQuiet(Vcb, 1);
    else {
        LockIdle(Vcb);
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    }
    Status = STATUS_SUCCESS;
    if (Code == FSCTL_UNLOCK_VOLUME) {
        if (Vcb->LockFile != Sp->FileObject) Status = STATUS_NOT_LOCKED;
        else {
            if (Vcb->Dead) HfspKill(Vcb, TRUE);
            Vcb->LockFile = NULL;
            HfspBeginWrites(Vcb);
            IoAcquireVpbSpinLock(&Irql);
            Vcb->Vpb->Flags &= ~VPB_LOCKED;
            IoReleaseVpbSpinLock(Irql);
        }
    } else if (Vcb->Dead) {
        Status = STATUS_VOLUME_DISMOUNTED;
    } else if (Code == FSCTL_LOCK_VOLUME) {
        if (Vcb->LockFile || Vcb->Handles > 1 || Vcb->Refs > 1) Status = STATUS_ACCESS_DENIED;
        if (!NT_SUCCESS(Status) && !Vcb->LockFile) HfspSetClosing(Vcb, FALSE);
#ifdef HFSP_ESSAI
        if (!NT_SUCCESS(Status)) {      /* essai : qui empeche le verrou */
            PLIST_ENTRY l;
            ULONG v = (ULONG)Vcb->Handles << 16 | (ULONG)Vcb->Refs;
            RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"apfshfsd\\Trace", L"verrou refuse", REG_DWORD, &v, sizeof(v));
            for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
                PHFSP_FCB x = CONTAINING_RECORD(l, HFSP_FCB, Link);
                ULONGLONG q[3] = { x->Info.id, (ULONGLONG)x->Kind << 32 | (ULONG)x->Handles, (ULONGLONG)x->Refs };
                RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"apfshfsd\\Trace", x->Handles ? L"verrou, ouvert" : L"verrou, garde", REG_BINARY, q, sizeof(q));
            }
        }
#endif
        else {
            HfspEndWrites(Vcb);         /* le verrouilleur voit un volume ferme proprement */
            Vcb->LockFile = Sp->FileObject;
            IoAcquireVpbSpinLock(&Irql);
            Vcb->Vpb->Flags |= VPB_LOCKED;
            IoReleaseVpbSpinLock(Irql);
        }
    } else {
        /* Verrouille : le VPB reste en place pour que personne ne remonte le volume avant la fin.
         * Destruction a la fermeture du dernier fichier. */
        HfspEndWrites(Vcb);
        HfspKill(Vcb, Vcb->LockFile == NULL);
    }
    ExReleaseResourceLite(&Vcb->Lock);
    ExReleaseResourceLite(&Global.Lock);
    if (Code == FSCTL_LOCK_VOLUME && !NT_SUCCESS(Status))
        FsRtlNotifyVolumeEvent(Sp->FileObject, FSRTL_VOLUME_LOCK_FAILED);
    if (Code == FSCTL_UNLOCK_VOLUME && NT_SUCCESS(Status))
        FsRtlNotifyVolumeEvent(Sp->FileObject, FSRTL_VOLUME_UNLOCK);
    return Status;
}

NTSTATUS HfspFsControl(PDEVICE_OBJECT Dev, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    switch (Sp->MinorFunction) {
    case IRP_MN_MOUNT_VOLUME:
        return Dev == Global.FsDevice ? HfspMount(Irp, Sp) : STATUS_INVALID_DEVICE_REQUEST;
    case IRP_MN_VERIFY_VOLUME:
        return HfspVerify(Sp);
    case IRP_MN_USER_FS_REQUEST:
    case IRP_MN_KERNEL_CALL:
        return HfspUserFs(Dev, Irp, Sp);
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

NTSTATUS HfspPnp(PDEVICE_OBJECT Dev, PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx)
{
    PHFSP_VCB Vcb = Dev->DeviceExtension;
    NTSTATUS Status;

    if (Sp->MinorFunction == IRP_MN_QUERY_REMOVE_DEVICE) HoldQuiet(Vcb, 0);
    else ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    if (Vcb->Magic != VCB_MAGIC) { ExReleaseResourceLite(&Global.Lock); return STATUS_INVALID_PARAMETER; }

    switch (Sp->MinorFunction) {
    case IRP_MN_QUERY_REMOVE_DEVICE:
        /* Un volume verrouille par le demandeur de l'ejection garde un seul objet ouvert. */
        if (Vcb->Refs > (Vcb->LockFile ? 1 : 0)) {
            Status = STATUS_ACCESS_DENIED;
            if (!Vcb->LockFile) HfspSetClosing(Vcb, FALSE);
            ExReleaseResourceLite(&Vcb->Lock);
        } else {
            HfspEndWrites(Vcb);
            Status = HfspForward(Vcb->Target, Irp);
            if (NT_SUCCESS(Status)) { Vcb->Gone = TRUE; HfspKill(Vcb, TRUE); }
            else if (!Vcb->LockFile) HfspBeginWrites(Vcb);
            ExReleaseResourceLite(&Vcb->Lock);
            HfspTryDelete(Vcb);
        }
        ExReleaseResourceLite(&Global.Lock);
        return Status;

    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_REMOVE_DEVICE:
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        Vcb->Dead = Vcb->Gone = TRUE;   /* plus aucune requete ne part vers le disque */
        Status = HfspForward(Vcb->Target, Irp);
        HfspKill(Vcb, TRUE);
        ExReleaseResourceLite(&Vcb->Lock);
        HfspTryDelete(Vcb);
        ExReleaseResourceLite(&Global.Lock);
        return Status;

    default: {
        PDEVICE_OBJECT Target = Vcb->Target;
        ExReleaseResourceLite(&Global.Lock);
        IoSkipCurrentIrpStackLocation(Irp);
        Ctx->Result = IoCallDriver(Target, Irp);
        return HFSP_OWNED;
    }
    }
}
