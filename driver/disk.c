// SPDX-License-Identifier: GPL-2.0-only
/* Acces au disque sous-jacent. Tous synchrones. */
#include "hfspfs.h"

static NTSTATUS NTAPI HfspDone(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Event)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent(Event, IO_DISK_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Off et Len alignes sur le secteur ; Source est un MDL deja verrouille. */
NTSTATUS HfspDiskMdl(PDEVICE_OBJECT Target, ULONGLONG Off, PMDL Source, ULONG MdlOff, ULONG Len, BOOLEAN Override, BOOLEAN Write)
{
    PUCHAR Va = (PUCHAR)MmGetMdlVirtualAddress(Source) + MdlOff;
    PMDL Mdl = IoAllocateMdl(Va, Len, FALSE, FALSE, NULL);
    PIRP Irp = IoAllocateIrp(Target->StackSize, FALSE);
    PIO_STACK_LOCATION Sp;
    KEVENT Event;
    NTSTATUS Status;

    if (!Mdl || !Irp) {
        if (Mdl) IoFreeMdl(Mdl);
        if (Irp) IoFreeIrp(Irp);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    IoBuildPartialMdl(Source, Mdl, Va, Len);
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp->MdlAddress = Mdl;
    Irp->UserBuffer = Va;
    Irp->Flags = IRP_NOCACHE;
    Irp->Tail.Overlay.Thread = PsGetCurrentThread();
    Sp = IoGetNextIrpStackLocation(Irp);
    Sp->MajorFunction = Write ? IRP_MJ_WRITE : IRP_MJ_READ;     /* memes parametres */
    Sp->Flags = Override ? SL_OVERRIDE_VERIFY_VOLUME : 0;
    if (Write) Sp->Flags |= SL_WRITE_THROUGH | SL_FORCE_DIRECT_WRITE;
    Sp->Parameters.Read.Length = Len;
    Sp->Parameters.Read.ByteOffset.QuadPart = (LONGLONG)Off;
    IoSetCompletionRoutine(Irp, HfspDone, &Event, TRUE, TRUE, TRUE);
    /* La fin est toujours signalee par l'evenement, meme si l'appel rend la main tout de suite. */
    (VOID)IoCallDriver(Target, Irp);
    KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
    Status = Irp->IoStatus.Status;
    if (NT_SUCCESS(Status) && Irp->IoStatus.Information != Len) Status = STATUS_END_OF_FILE;
    /* Support change : la prochaine ouverture verifiera le volume. */
    if (Status == STATUS_VERIFY_REQUIRED) Status = STATUS_DEVICE_NOT_READY;
    MmPrepareMdlForReuse(Mdl);
    IoFreeMdl(Mdl);
    IoFreeIrp(Irp);
    return Status;
}

/* Sans contrainte d'alignement : passe par un tampon. */
NTSTATUS HfspDiskRead(PDEVICE_OBJECT Target, ULONG Sector, ULONGLONG Off, PVOID Buf, ULONG Len, BOOLEAN Override)
{
    ULONGLONG Start = Off & ~(ULONGLONG)(Sector - 1);
    ULONG Head = (ULONG)(Off - Start), Total;
    PUCHAR Bounce;
    PMDL Mdl;
    NTSTATUS Status;

    if (!Len) return STATUS_SUCCESS;
    if (Len > 0x1000000) return STATUS_INVALID_PARAMETER;
    Total = (Head + Len + Sector - 1) & ~(Sector - 1);
    Bounce = HfspAlloc(Total);
    if (!Bounce) return STATUS_INSUFFICIENT_RESOURCES;
    Mdl = IoAllocateMdl(Bounce, Total, FALSE, FALSE, NULL);
    if (!Mdl) { HfspFree(Bounce); return STATUS_INSUFFICIENT_RESOURCES; }
    MmBuildMdlForNonPagedPool(Mdl);
    Status = HfspDiskMdl(Target, Start, Mdl, 0, Total, Override, FALSE);
    if (NT_SUCCESS(Status)) RtlCopyMemory(Buf, Bounce + Head, Len);
    IoFreeMdl(Mdl);
    HfspFree(Bounce);
    return Status;
}

/* Off et Len alignes ; Buf en memoire non paginee. */
NTSTATUS HfspDiskWrite(PDEVICE_OBJECT Target, ULONGLONG Off, const VOID *Buf, ULONG Len, BOOLEAN Override)
{
    PMDL Mdl = IoAllocateMdl((PVOID)Buf, Len, FALSE, FALSE, NULL);
    NTSTATUS Status;
    if (!Mdl) return STATUS_INSUFFICIENT_RESOURCES;
    MmBuildMdlForNonPagedPool(Mdl);
    Status = HfspDiskMdl(Target, Off, Mdl, 0, Len, Override, TRUE);
    IoFreeMdl(Mdl);
    return Status;
}

NTSTATUS HfspDiskOpen(PHFSP_VCB Vcb, const struct xts_key *Key, uint64_t Unit, ULONGLONG Disk, PIRP Irp, PUCHAR Va, ULONG MdlOff,
                      ULONG Len, ULONG Room)
{
    ULONG Mask = max(Vcb->Sector, XTS_SECTOR) - 1, Head = (ULONG)Disk & Mask, Whole = (Head + Len + Mask) & ~Mask;
    PUCHAR Buf;
    NTSTATUS Status;
    if (!Head && Whole <= Room) {
        Status = HfspDiskMdl(Vcb->Target, Disk, Irp->MdlAddress, MdlOff, Whole, FALSE, FALSE);
        if (NT_SUCCESS(Status)) xts_decrypt(Key, Unit, Va, Whole);
        return Status;
    }
    Buf = HfspAlloc(Whole);
    if (!Buf) return STATUS_INSUFFICIENT_RESOURCES;
    Status = HfspDiskRead(Vcb->Target, Vcb->Sector, Disk - Head, Buf, Whole, FALSE);
    if (NT_SUCCESS(Status)) {
        xts_decrypt(Key, Unit - Head / XTS_SECTOR, Buf, Whole);
        RtlCopyMemory(Va, Buf + Head, Len);
    }
    HfspFree(Buf);
    return Status;
}

NTSTATUS HfspDiskSeal(PHFSP_VCB Vcb, const struct xts_key *Key, uint64_t Unit, ULONGLONG Disk, const UCHAR *Va, ULONG Len)
{
    ULONG Step = min(Len, 4 * HFSP_SPARE), Done = 0, n;
    PUCHAR Own = HfspAlloc(Step), Buf = Own;
    NTSTATUS Status = STATUS_SUCCESS;
    if (!Own) {                         /* Windows ecrit ses pages pour liberer de la memoire : il faut pouvoir continuer sans */
        Step = min(Len, HFSP_SPARE);
        Buf = Vcb->Spare;
        KeWaitForSingleObject(&Vcb->SpareFree, Executive, KernelMode, FALSE, NULL);
    }
    for (; Done < Len && NT_SUCCESS(Status); Done += n) {
        n = min(Step, Len - Done);
        RtlCopyMemory(Buf, Va + Done, n);
        xts_encrypt(Key, Unit + Done / XTS_SECTOR, Buf, n);
        Status = HfspDiskWrite(Vcb->Target, Disk + Done, Buf, n, FALSE);
    }
    if (Own) HfspFree(Own); else KeSetEvent(&Vcb->SpareFree, IO_NO_INCREMENT, FALSE);
    return Status;
}

/* Vide le cache du disque. Certains supports ne connaissent pas cette demande : rien a vider. */
static NTSTATUS DiskFlush(PDEVICE_OBJECT Target)
{
    KEVENT Event;
    IO_STATUS_BLOCK Iosb;
    PIRP Irp;
    NTSTATUS Status;
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_FLUSH_BUFFERS, Target, NULL, 0, NULL, &Event, &Iosb);
    if (!Irp) return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(Irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;
    Status = IoCallDriver(Target, Irp);
    if (Status == STATUS_PENDING) {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Iosb.Status;
    }
    return Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_SUPPORTED || Status == STATUS_NOT_IMPLEMENTED
               ? STATUS_SUCCESS : Status;
}

NTSTATUS HfspIoctl(PDEVICE_OBJECT Target, ULONG Code, PVOID In, ULONG InLen, PVOID Out, ULONG OutLen)
{
    KEVENT Event;
    IO_STATUS_BLOCK Iosb;
    PIRP Irp;
    NTSTATUS Status;
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(Code, Target, In, InLen, Out, OutLen, FALSE, &Event, &Iosb);
    if (!Irp) return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(Irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;
    Status = IoCallDriver(Target, Irp);
    if (Status == STATUS_PENDING) {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Iosb.Status;
    }
    return Status;
}

static BOOLEAN Property(PDEVICE_OBJECT Target, STORAGE_PROPERTY_ID Id, PVOID Out, ULONG Len)
{
    STORAGE_PROPERTY_QUERY q;
    RtlZeroMemory(&q, sizeof(q));
    RtlZeroMemory(Out, Len);
    q.PropertyId = Id;
    q.QueryType = PropertyStandardQuery;
    return NT_SUCCESS(HfspIoctl(Target, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), Out, Len)) &&
           ((PSTORAGE_DESCRIPTOR_HEADER)Out)->Size >= Len;
}

/* TRIM connu ? Plateaux ? Sans reponse du disque : ni TRIM, ni defragmentation. */
VOID HfspProbeDisk(PHFSP_VCB Vcb)
{
    DEVICE_TRIM_DESCRIPTOR t;
    DEVICE_SEEK_PENALTY_DESCRIPTOR s;
    Vcb->Trim = !Global.NoTrim && Property(Vcb->Target, StorageDeviceTrimProperty, &t, sizeof(t)) && t.TrimEnabled;
    Vcb->Seeks = Property(Vcb->Target, StorageDeviceSeekPenaltyProperty, &s, sizeof(s)) && s.IncursSeekPenalty;
}

/* 4096 octets du disque physique, dans une page. */
static BOOLEAN RawRead(ULONG Number, LONGLONG At, PUCHAR Page)
{
    WCHAR Text[48];
    UNICODE_STRING Name = { 0, 32 * sizeof(WCHAR), Text }, Digits = { 0, 12 * sizeof(WCHAR), Text + 32 };
    PFILE_OBJECT Fo;
    PDEVICE_OBJECT Disk;
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Off;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status = STATUS_INSUFFICIENT_RESOURCES;
    (VOID)RtlIntegerToUnicodeString(Number, 10, &Digits);
    (VOID)RtlAppendUnicodeToString(&Name, L"\\??\\PhysicalDrive");
    (VOID)RtlAppendUnicodeStringToString(&Name, &Digits);
    /* Lire des attributs n'ouvre que le disque : aucun systeme de fichiers n'est cherche dessus. */
    if (!NT_SUCCESS(IoGetDeviceObjectPointer(&Name, FILE_READ_ATTRIBUTES, &Fo, &Disk))) return FALSE;
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Off.QuadPart = At;
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_READ, Disk, Page, 4096, &Off, &Event, &Iosb);
    if (Irp) {
        IoGetNextIrpStackLocation(Irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;
        Status = IoCallDriver(Disk, Irp);
        if (Status == STATUS_PENDING) { KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL); Status = Iosb.Status; }
    }
    ObDereferenceObject(Fo);
    return NT_SUCCESS(Status);
}

/* Voir bitlocker.h. Vcb->Zones reste vide si leur place n'est pas connue. Sans disque connu (conteneur de VeraCrypt) ou illisible : pas de
 * BitLocker. */
VOID HfspProbeBitLocker(PHFSP_VCB Vcb)
{
    ULONG Room = FIELD_OFFSET(VOLUME_DISK_EXTENTS, Extents) + 32 * sizeof(DISK_EXTENT), i, n;
    VOLUME_DISK_EXTENTS *x = HfspAlloc(Room);
    PUCHAR Page[4] = { NULL };
    uint64_t Where[3];
    if (!x) return;
    for (n = 0; n < 4 && (Page[n] = ExAllocatePoolWithTag(NonPagedPoolNx, PAGE_SIZE, HFSP_TAG)) != NULL; n++) {}   /* pages entieres : alignees pour tous les disques */
    if (n && NT_SUCCESS(HfspIoctl(Vcb->Target, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, x, Room)))
        for (i = 0; i < x->NumberOfDiskExtents && !Vcb->BitLocker; i++) {
            LONGLONG Start = x->Extents[i].StartingOffset.QuadPart;
            if (!RawRead(x->Extents[i].DiskNumber, Start, Page[0]) || !is_bitlocker(Page[0])) continue;
            Vcb->BitLocker = TRUE;
            if (n < 4 || x->NumberOfDiskExtents != 1 || !bitlocker_where(Page[0], Vcb->Size, Where)) continue;
            for (n = 1; n < 4 && RawRead(x->Extents[0].DiskNumber, Start + (LONGLONG)Where[n - 1], Page[n]); n++) {}
            if (n == 4 && bitlocker_zones(Where, (const uint8_t *const *)Page + 1, Vcb->Size, Vcb->Zones)) Vcb->ZoneCount = BITLOCKER_ZONES;
            n = 4;
        }
    for (i = 0; i < 4; i++) if (Page[i]) ExFreePoolWithTag(Page[i], HFSP_TAG);
    HfspFree(x);
}

/* Envoie l'IRP au disque et attend ; l'IRP reste a terminer par l'appelant. */
NTSTATUS HfspForward(PDEVICE_OBJECT Target, PIRP Irp)
{
    KEVENT Event;
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, HfspDone, &Event, TRUE, TRUE, TRUE);
    (VOID)IoCallDriver(Target, Irp);
    KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
    return Irp->IoStatus.Status;
}

/* Verrouille le tampon de l'appelant et rend une adresse valable dans tout contexte. */
NTSTATUS HfspMapUser(PIRP Irp, ULONG Len, LOCK_OPERATION Op, PVOID *Va)
{
    if (!Irp->MdlAddress) {
        PMDL Mdl = IoAllocateMdl(Irp->UserBuffer, Len, FALSE, FALSE, NULL);
        if (!Mdl) return STATUS_INSUFFICIENT_RESOURCES;
        __try {
            MmProbeAndLockPages(Mdl, Irp->RequestorMode, Op);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            IoFreeMdl(Mdl);
            return STATUS_INVALID_USER_BUFFER;
        }
        Irp->MdlAddress = Mdl;      /* libere par le gestionnaire d'E/S */
    }
    *Va = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
    return *Va ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static int CoreRead(void *ctx, uint64_t off, void *buf, uint32_t len)
{
    PHFSP_VCB Vcb = ctx;
    NTSTATUS s;
    if (Vcb->Dead || off + len < off || off + len > Vcb->Size) return HFSP_E_IO;
    s = HfspDiskRead(Vcb->Target, Vcb->Sector, off, buf, len, Vcb->Checking);
    return NT_SUCCESS(s) ? HFSP_OK : s == STATUS_INSUFFICIENT_RESOURCES ? HFSP_E_NOMEM : HFSP_E_IO;
}
static void *CoreAlloc(void *ctx, size_t n) { UNREFERENCED_PARAMETER(ctx); return HfspAlloc(n); }
static void CoreFree(void *ctx, void *p) { UNREFERENCED_PARAMETER(ctx); HfspFree(p); }
static int CoreWrite(void *ctx, uint64_t off, const void *buf, uint32_t len)
{
    PHFSP_VCB Vcb = ctx;
    NTSTATUS s;
    if (Vcb->Dead || off + len < off || off + len > Vcb->Size || HfspReserved(Vcb, off, len)) return HFSP_E_IO;
    s = HfspDiskWrite(Vcb->Target, off, buf, len, Vcb->Checking);
    if (!NT_SUCCESS(s)) DbgPrint("apfshfsd : ecriture refusee par le disque (%x)\n", s);
    return NT_SUCCESS(s) ? HFSP_OK : HFSP_E_IO;
}
static int CoreFlush(void *ctx)
{
    PHFSP_VCB Vcb = ctx;
    return !Vcb->Dead && NT_SUCCESS(DiskFlush(Vcb->Target)) ? HFSP_OK : HFSP_E_IO;
}
typedef struct { DEVICE_MANAGE_DATA_SET_ATTRIBUTES a; ULONG Pad; DEVICE_DATA_SET_RANGE r[HFSP_SPANS]; } DISCARD;

/* Un refus ne coute que de la vitesse au disque : il n'est jamais rendu a l'appelant. Meta tenu. */
static void CoreDiscard(void *ctx, const struct hfsp_span *s, uint32_t n)
{
    PHFSP_VCB Vcb = ctx;
    DISCARD d;
    ULONGLONG Sum = 0;
    ULONG i;
    NTSTATUS Status;
    if (!Vcb->Trim || Vcb->Dead || !n || n > HFSP_SPANS) return;
    for (i = 0; i < n; i++) {
        if (s[i].off > Vcb->Size || s[i].len > Vcb->Size - s[i].off || HfspReserved(Vcb, s[i].off, s[i].len)) return;
        d.r[i].StartingOffset = (LONGLONG)s[i].off;
        d.r[i].LengthInBytes = s[i].len;
        Sum += s[i].len;
    }
    RtlZeroMemory(&d.a, sizeof(d.a));
    d.a.Size = sizeof(d.a);
    d.a.Action = DeviceDsmAction_Trim;
    d.a.DataSetRangesOffset = FIELD_OFFSET(DISCARD, r);
    d.a.DataSetRangesLength = n * sizeof(d.r[0]);
    Status = HfspIoctl(Vcb->Target, IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES, &d,
                       d.a.DataSetRangesOffset + d.a.DataSetRangesLength, NULL, 0);
    if (NT_SUCCESS(Status)) Vcb->Trimmed += Sum;
    else if (Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_SUPPORTED || Status == STATUS_NOT_IMPLEMENTED)
        Vcb->Trim = FALSE;
}
const struct hfsp_ops HfspOps = { CoreRead, CoreAlloc, CoreFree, CoreWrite, CoreFlush, CoreDiscard };
