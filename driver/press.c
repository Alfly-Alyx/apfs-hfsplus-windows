// SPDX-License-Identifier: GPL-2.0-only
/* Compression des fichiers, au format de macOS : FSCTL_SET_COMPRESSION, dossiers dont les nouveaux fichiers sont compresses, et fichiers
 * compresses qui ont change.
 * Un fichier compresse redevient ordinaire a la premiere ecriture (HfspPlain) ; une marque dit de le compresser de nouveau. C'est fait a la
 * derniere fermeture s'il est petit, sinon par un fil a part, quand il est reste ferme un moment. Main n'est tenu qu'un morceau a la fois :
 * tout ce qui touche au contenu ou a sa place avance Fcb.Changes, et la compression s'arrete la, sans rien avoir change. */
#include "hfspfs.h"

#define PRESS_CHUNKS 4                  /* morceaux de 64 Kio entre deux arrets possibles */
#define PRESS_SMALL  0x40000            /* compresse des la fermeture */
#define PRESS_LINE   512                /* fichiers en attente : au-dela, la fermeture attend */
#define PRESS_QUIET  (3 * 10000000ll)   /* 3 s sans personne */

/* Marque sur le disque. Main tenu exclusif. */
static NTSTATUS Mark(PHFSP_FCB Fcb, int Value)
{
    int e;
    HfspMetaEnter(Fcb->Vcb);
    e = fs_mark(&Fcb->Vcb->V, &Fcb->Info, Value);
    HfspMetaLeave(Fcb->Vcb);
    return HfspStatus(e);
}

NTSTATUS HfspPlain(PHFSP_FCB Fcb)
{
    NTSTATUS Status = STATUS_SUCCESS;
    HfspChanged(Fcb);
    if (Fcb->Info.compressed) {
        Status = HfspUnpack(Fcb);
        if (NT_SUCCESS(Status)) { (VOID)Mark(Fcb, FS_MARK_WANTED); Fcb->Info.marked = FS_MARK_WANTED; }
    } else if (Fcb->Info.marked == FS_MARK_TRIED) {
        (VOID)Mark(Fcb, FS_MARK_WANTED);
        Fcb->Info.marked = FS_MARK_WANTED;
    }
    return Status;
}

/* Fichier compresse dont le lecteur n'est pas ouvert : la memoire manquait. */
NTSTATUS HfspOpenPack(PHFSP_FCB Fcb)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    int e = HFSP_OK;
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
    if (Fcb->Info.compressed && !Fcb->Pack) e = fs_pack_open(&Vcb->V, &Fcb->Info, &Fcb->Pack);
    ExReleaseResourceLite(&Vcb->Meta);
    ExReleaseResourceLite(&Fcb->Paging);
    return HfspStatus(e);
}

/* Pourquoi s'arreter ; STATUS_SUCCESS : continuer. Main tenu exclusif. */
static NTSTATUS Stop(PHFSP_FCB Fcb, PIRP Irp, BOOLEAN Behind, LONG Changes)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    if (Vcb->Dead || Vcb->Closing) return STATUS_VOLUME_DISMOUNTED;
    if (!fs_can_write(&Vcb->V, &Fcb->Info)) return STATUS_MEDIA_WRITE_PROTECTED;
    if (Fcb->Deleted || Fcb->DeletePending) return STATUS_FILE_DELETED;
    if (Fcb->Changes != Changes || MmDoesFileHaveUserWritableReferences(&Fcb->Section)) return STATUS_USER_MAPPED_FILE;
    if (Behind && Vcb->Wanted) return STATUS_CANCELLED;
    if (Irp && (Irp->Cancel || PsIsThreadTerminating(PsGetCurrentThread()))) return STATUS_CANCELLED;
    return STATUS_SUCCESS;
}

/* Tout le contenu sur le disque, sans blocs en trop. Main tenu exclusif. */
static NTSTATUS Settle(PHFSP_FCB Fcb)
{
    NTSTATUS Status;
    Fcb->Settle = TRUE;
    HfspSetDirty(Fcb);
    Status = HfspFlushFile(Fcb);
    Fcb->Settle = FALSE;
    if (NT_SUCCESS(Status) && (Fcb->MapStale || Fcb->Info.size != (ULONGLONG)Fcb->Header.FileSize.QuadPart ||
                               Fcb->Header.ValidDataLength.QuadPart != Fcb->Header.FileSize.QuadPart)) Status = STATUS_USER_MAPPED_FILE;
    return Status;
}

/* Compresse le fichier. Aucun verrou tenu, Vcb.Pressing compte. STATUS_USER_MAPPED_FILE : il a change entre temps, ou est projete en ecriture ; il reste
 * ordinaire et marque. Behind : par le fil a part, qui cede la place a qui veut le volume. */
static NTSTATUS PressFile(PHFSP_FCB Fcb, PIRP Irp, BOOLEAN Behind)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    struct fs_press *p = NULL;
    struct fs_info Info;
    struct fs_pack *Pack = NULL;
    NTSTATUS Status;
    LONG Changes;
    int e = HFSP_OK, Done = 0;

    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    Changes = Fcb->Changes;
    Status = Stop(Fcb, Irp, Behind, Changes);
    if (NT_SUCCESS(Status) && Fcb->Info.compressed) { ExReleaseResourceLite(&Fcb->Main); return STATUS_SUCCESS; }
    if (NT_SUCCESS(Status)) Status = Settle(Fcb);
    if (NT_SUCCESS(Status)) {
        Changes = Fcb->Changes;                 /* valider a pu remplir la fin du fichier */
        HfspMetaEnter(Vcb);
        e = fs_press_begin(&Vcb->V, &Fcb->Info, &p);
        HfspMetaLeave(Vcb);
    }
    while (p && !e && !Done && NT_SUCCESS(Status)) {
        ExReleaseResourceLite(&Fcb->Main);      /* les autres passent ici */
        ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
        Status = Stop(Fcb, Irp, Behind, Changes);
        if (!NT_SUCCESS(Status)) break;
        HfspMetaEnter(Vcb);
        fs_press_follow(p, &Fcb->Info);
        e = fs_press_step(&Vcb->V, p, PRESS_CHUNKS, &Done);
        HfspMetaLeave(Vcb);
    }
    if (p && !e && NT_SUCCESS(Status) && Fcb->Dirty) Status = HfspFlushFile(Fcb);       /* une date */
    if (p && !e && NT_SUCCESS(Status)) Status = Stop(Fcb, Irp, Behind, Changes);
    if (p) {
        BOOLEAN Keep = !e && NT_SUCCESS(Status);
        Info = Fcb->Info;
        /* Les blocs d'avant sont rendus : aucune lecture ne doit etre en route. */
        ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
        HfspMetaEnter(Vcb);
        fs_press_follow(p, &Fcb->Info);
        if (Keep) {
            e = fs_press_end(&Vcb->V, p, &Info);
            if (!e) (VOID)fs_pack_open(&Vcb->V, &Info, &Pack);
        } else (VOID)fs_press_end(&Vcb->V, p, NULL);
        HfspMetaLeave(Vcb);
        if (Keep && !e) {
            struct fs_map Old = Fcb->Map;
            RtlZeroMemory(&Fcb->Map, sizeof(Fcb->Map));
            Fcb->Pack = Pack;                   /* avant Info : voir HfspRead */
            Fcb->Info = Info;
            Fcb->OwnFrom = Fcb->OwnTo = 0;
            Fcb->Header.AllocationSize.QuadPart = (LONGLONG)max(Info.alloc, Info.size);
            fs_map_free(&Vcb->V, &Old);
            HfspFastIo(Fcb);
            HfspChanged(Fcb);
        }
        ExReleaseResourceLite(&Fcb->Paging);
    }
    if (NT_SUCCESS(Status) && !e) (VOID)Mark(Fcb, 0);
    else if (NT_SUCCESS(Status) && e == FS_NO_GAIN) Status = Mark(Fcb, FS_MARK_TRIED);
    else if (NT_SUCCESS(Status)) {
        Status = HfspStatus(e);
        /* Jamais possible pour ce fichier : ne pas recommencer a chaque fermeture. */
        if (e != HFSP_E_NOMEM && e != HFSP_E_NOSPACE) (VOID)Mark(Fcb, Fcb->Info.marked ? FS_MARK_TRIED : 0);
    }
    ExReleaseResourceLite(&Fcb->Main);
    return Status;
}

/* Pressing : le chiffrement d'un volume existant (convert.c) ne deplace rien pendant ce temps, car p garde ses cartes entre deux morceaux. */
static NTSTATUS Press(PHFSP_FCB Fcb, PIRP Irp, BOOLEAN Behind)
{
    NTSTATUS Status;
    InterlockedIncrement(&Fcb->Vcb->Pressing);
    __try {
        Status = PressFile(Fcb, Irp, Behind);
    } __finally {
        InterlockedDecrement(&Fcb->Vcb->Pressing);
    }
    return Status;
}

static BOOLEAN MayPress(PHFSP_FCB Fcb)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    return Fcb->Info.marked == FS_MARK_WANTED && !Fcb->Info.compressed && Fcb->Info.kind == HFSP_FILE && !Fcb->Info.link && !Fcb->Deleted &&
           !Vcb->Dead && !Vcb->Closing && fs_can_write(&Vcb->V, &Fcb->Info) && fs_can_press(&Vcb->V);
}

/* Pour le fil a part. Vcb.Lock et Main tenus exclusifs. */
static VOID Later(PHFSP_FCB Fcb)
{
    LARGE_INTEGER Now;
    KeQuerySystemTime(&Now);
    Fcb->Quiet = Now.QuadPart;
    Fcb->PressDue = TRUE;
    InterlockedIncrement(&Fcb->Vcb->PressDue);
    (VOID)Mark(Fcb, FS_MARK_WANTED);            /* disque retire avant : la prochaine fermeture reprendra */
    Fcb->Info.marked = FS_MARK_WANTED;
}

/* Vcb.Lock et Main tenus exclusifs, derniere fermeture. Used : ce programme pouvait lire ou ecrire.
 * TRUE : l'appelant doit appeler HfspPressClosed une fois les verrous rendus. */
BOOLEAN HfspWantsPress(PHFSP_FCB Fcb, BOOLEAN Used)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    LARGE_INTEGER Now;
    if (!MayPress(Fcb)) return FALSE;
    if (Fcb->PressDue && !Used) return FALSE;       /* regarder ses attributs ne repousse pas la compression */
    KeQuerySystemTime(&Now);
    Fcb->Quiet = Now.QuadPart;
    if (Fcb->PressDue) return FALSE;
    if (Fcb->Header.FileSize.QuadPart <= PRESS_SMALL || Vcb->PressDue >= PRESS_LINE) return TRUE;
    Later(Fcb);
    return FALSE;
}

/* Apres un essai interrompu : le fil a part recommencera, sauf si le fichier est ouvert ; sa fermeture s'en chargera. Vcb.Lock tenu exclusif. */
static VOID Again(PHFSP_FCB Fcb, NTSTATUS Status)
{
    if (Status != STATUS_CANCELLED && Status != STATUS_USER_MAPPED_FILE) return;
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    if (!Fcb->Handles && !Fcb->PressDue && MayPress(Fcb)) Later(Fcb);
    ExReleaseResourceLite(&Fcb->Main);
}

VOID HfspPressClosed(PHFSP_FCB Fcb)
{
    NTSTATUS Status = Press(Fcb, NULL, FALSE);
    if (NT_SUCCESS(Status)) return;
    ExAcquireResourceExclusiveLite(&Fcb->Vcb->Lock, TRUE);
    Again(Fcb, Status);
    ExReleaseResourceLite(&Fcb->Vcb->Lock);
}

/* Vcb.Lock tenu exclusif. */
VOID HfspDropPress(PHFSP_FCB Fcb)
{
    if (!Fcb->PressDue) return;
    Fcb->PressDue = FALSE;
    InterlockedDecrement(&Fcb->Vcb->PressDue);
}

NTSTATUS HfspCompression(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_FCB Fcb = Fo->FsContext;
    PHFSP_CCB Ccb = Fo->FsContext2;
    PUSHORT Buf = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS Status = STATUS_SUCCESS;
    USHORT Want;
    BOOLEAN Closed;

    if (!Ccb || Fcb->Kind == FcbVolume) return STATUS_INVALID_PARAMETER;
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    if (Sp->Parameters.FileSystemControl.FsControlCode == FSCTL_GET_COMPRESSION) {
        if (!Buf || Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(*Buf)) return STATUS_INVALID_PARAMETER;
        *Buf = HfspCompressed(&Fcb->Info) ? COMPRESSION_FORMAT_LZNT1 : COMPRESSION_FORMAT_NONE;
        Irp->IoStatus.Information = sizeof(*Buf);
        return STATUS_SUCCESS;
    }
    if (!Buf || Sp->Parameters.FileSystemControl.InputBufferLength < sizeof(*Buf)) return STATUS_INVALID_PARAMETER;
    Want = *Buf & 0xff;
    if (Want != COMPRESSION_FORMAT_NONE && Want != COMPRESSION_FORMAT_DEFAULT && Want != COMPRESSION_FORMAT_LZNT1) return STATUS_INVALID_PARAMETER;
    if (Vcb->V.type == FS_HFSP && Vcb->V.u.h.plain) return STATUS_INVALID_DEVICE_REQUEST;       /* HFS : aucun format */
    if (!Vcb->V.writable) return STATUS_MEDIA_WRITE_PROTECTED;
    if (Fcb->Kind == FcbFile && Fcb->Info.kind != HFSP_FILE) return STATUS_SUCCESS;             /* un lien : rien a compresser */

    if (Fcb->Kind == FcbFile && Want != COMPRESSION_FORMAT_NONE) {
        Status = Press(Fcb, Irp, FALSE);
        if (Status == STATUS_USER_MAPPED_FILE) {        /* un autre programme s'en sert : a la derniere fermeture */
            ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
            Status = Fcb->Info.compressed ? STATUS_SUCCESS : Mark(Fcb, FS_MARK_WANTED);
            ExReleaseResourceLite(&Fcb->Main);
        }
    } else {
        ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
        Closed = Vcb->Closing;
        ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
        if (Vcb->Dead || Closed) Status = STATUS_VOLUME_DISMOUNTED;
        else if (Fcb->Deleted) Status = STATUS_FILE_DELETED;
        else if (Fcb->Kind == FcbFile) {
            HfspChanged(Fcb);
            if (Fcb->Info.compressed) Status = HfspUnpack(Fcb);
            if (NT_SUCCESS(Status)) Status = Mark(Fcb, 0);
        } else Status = Mark(Fcb, Want != COMPRESSION_FORMAT_NONE);
        if (NT_SUCCESS(Status) && Fcb->Info.root) Vcb->V.root.marked = Fcb->Info.marked;
        ExReleaseResourceLite(&Fcb->Main);
        ExReleaseResourceLite(&Vcb->Lock);
    }
    if (NT_SUCCESS(Status)) {
        ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
        HfspNotify(Vcb, &Ccb->Path, FILE_NOTIFY_CHANGE_ATTRIBUTES, FILE_ACTION_MODIFIED);
        ExReleaseResourceLite(&Vcb->Lock);
    }
    return Status;
}

/* Un fichier pret, avec une reference de plus. Vcb.Lock tenu exclusif. */
static PHFSP_FCB NextDue(PHFSP_VCB Vcb, LONGLONG Now)
{
    PLIST_ENTRY l;
    for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
        PHFSP_FCB Fcb = CONTAINING_RECORD(l, HFSP_FCB, Link);
        if (!Fcb->PressDue || Fcb->Handles || (Now >= Fcb->Quiet && Now - Fcb->Quiet < PRESS_QUIET)) continue;
        HfspDropPress(Fcb);
        Fcb->Refs++;
        return Fcb;
    }
    return NULL;
}

static VOID NTAPI PressThread(PVOID Context)
{
    LARGE_INTEGER Wait, Now;
    UNREFERENCED_PARAMETER(Context);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_PRIORITY + 6);
    Wait.QuadPart = -10000000ll;
    for (;;) {
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
        FsRtlEnterFileSystem();
        for (;;) {
            PHFSP_VCB Vcb = NULL;
            PHFSP_FCB Fcb = NULL;
            PLIST_ENTRY l;
            NTSTATUS Status;
            KeQuerySystemTime(&Now);
            ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
            for (l = Global.Vcbs.Flink; l != &Global.Vcbs && !Fcb; l = l->Flink) {
                Vcb = CONTAINING_RECORD(l, HFSP_VCB, Link);
                if (Vcb->Dead || !Vcb->PressDue || Vcb->Wanted || !ExAcquireResourceExclusiveLite(&Vcb->Lock, FALSE)) continue;
                if (!Vcb->Closing) Fcb = NextDue(Vcb, Now.QuadPart);
                ExReleaseResourceLite(&Vcb->Lock);
            }
            if (Fcb) Vcb->Busy++;
            ExReleaseResourceLite(&Global.Lock);
            if (!Fcb) break;
            Status = STATUS_UNSUCCESSFUL;
            IoSetTopLevelIrp((PIRP)FSRTL_FSP_TOP_LEVEL_IRP);
            __try {
                Status = Press(Fcb, NULL, TRUE);
                if (!NT_SUCCESS(Status)) HfspTrace(("apfshfsd : compression remise (%x)\n", Status));
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                DbgPrint("apfshfsd : exception %x pendant une compression\n", GetExceptionCode());
            }
            IoSetTopLevelIrp(NULL);
            ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
            ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
            Again(Fcb, Status);
            HfspDerefFcb(Fcb);
            ExReleaseResourceLite(&Vcb->Lock);
            Vcb->Busy--;
            HfspTryDelete(Vcb);
            ExReleaseResourceLite(&Global.Lock);
        }
        FsRtlExitFileSystem();
    }
}

NTSTATUS HfspStartPress(VOID)
{
    HANDLE Thread;
    NTSTATUS Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, PressThread, NULL);
    if (NT_SUCCESS(Status)) ZwClose(Thread);
    return Status;
}
