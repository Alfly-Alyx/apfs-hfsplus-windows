// SPDX-License-Identifier: GPL-2.0-only
/*
 * Chiffrement d'un volume APFS qui a deja un contenu, pendant qu'il sert.
 *
 * Un pas change de place les donnees d'un seul flux, que le moteur annonce au pas precedent. Vcb.Lock exclusif : aucun fichier ne s'ouvre
 * pendant ce temps ; si celui-ci est deja ouvert, son Paging exclusif suspend les acces au disque, puis sa carte est relue. Les pages en
 * memoire restent bonnes. Entre deux pas, tout est libre.
 */
#include "hfspfs.h"
#include "../core/apfs_newkey.h"

C_ASSERT(sizeof(struct apfs_seed) == sizeof(((HFSP_ENCRYPT *)0)->Seed));

#define PASSWORD_MAX 1024u

static PHFSP_FCB FindStream(PHFSP_VCB Vcb, ULONG Volume, uint64_t Stream)
{
    PLIST_ENTRY l;
    if (!Stream) return NULL;
    for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
        PHFSP_FCB Fcb = CONTAINING_RECORD(l, HFSP_FCB, Link);
        if (Fcb->Kind == FcbFile && !Fcb->Deleted && Fcb->Info.vol == Volume &&
            (Fcb->Info.stream == Stream || (Fcb->Pack && fs_pack_stream(Fcb->Pack) == Stream))) return Fcb;
    }
    return NULL;
}

/* Un pas. *Stream : voir fs_convert_step. FALSE : pas maintenant, une compression est en cours. */
static BOOLEAN Step(PHFSP_VCB Vcb, uint64_t *Stream)
{
    PHFSP_FCB Fcb;
    ULONG Volume;
    int e = HFSP_OK, Done = 0;
    BOOLEAN Free = TRUE;
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    Volume = Vcb->Dead || Vcb->Closing || !Vcb->V.writable ? 0 : fs_converting(&Vcb->V);
    if (Volume) {
        Fcb = FindStream(Vcb, Volume, *Stream);
        if (Fcb) {
            ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
            ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
        }
        HfspMetaEnter(Vcb);
        /* Meta tenu : ni compression ni ouverture d'un fichier compresse ne peut plus commencer avec une ancienne carte. */
        Free = !Vcb->Pressing && FindStream(Vcb, Volume, *Stream) == Fcb;
        if (Free) e = fs_convert_step(&Vcb->V, Volume, Stream, &Done);
        if (Free && Fcb && Fcb->Pack) { /* ses morceaux ont pu bouger */
            struct fs_pack *New = NULL;
            if (!fs_pack_open(&Vcb->V, &Fcb->Info, &New)) { fs_pack_close(&Vcb->V, Fcb->Pack); Fcb->Pack = New; }
            else { fs_pack_close(&Vcb->V, Fcb->Pack); Fcb->Pack = NULL; }       /* lectures refusees, jamais fausses */
        }
        HfspMetaLeave(Vcb);
        if (Fcb) {
            if (Free && !Fcb->Info.compressed) (VOID)HfspRemap(Fcb);
            ExReleaseResourceLite(&Fcb->Paging);
            ExReleaseResourceLite(&Fcb->Main);
        }
        if (Free) Vcb->Converting = HfspStatus(e);
        if (Done) DbgPrint("apfshfsd : volume chiffre en entier\n");
    }
    ExReleaseResourceLite(&Vcb->Lock);
    return Free;
}

/* Un pas a la fois sur chaque volume concerne. Apres une erreur, dont le manque de place, nouvel essai dix secondes plus tard. */
static VOID NTAPI ConvertThread(PVOID Context)
{
    LARGE_INTEGER Idle, Rest, Now;
    PHFSP_VCB Last = NULL;
    uint64_t Stream = 0;
    UNREFERENCED_PARAMETER(Context);
    Idle.QuadPart = -20000000ll;
    Rest.QuadPart = -10000ll;           /* 1 ms : les programmes passent */
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY / 2 - 1);
    for (;;) {
        PLIST_ENTRY l;
        PHFSP_VCB Vcb = NULL;
        BOOLEAN Free = TRUE;
        FsRtlEnterFileSystem();
        KeQuerySystemTime(&Now);
        ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
        for (l = Global.Vcbs.Flink; l != &Global.Vcbs; l = l->Flink) {
            PHFSP_VCB v = CONTAINING_RECORD(l, HFSP_VCB, Link);
            if (v->Dead || !v->V.writable || v->Closing || v->NextStep > Now.QuadPart || !fs_converting(&v->V)) continue;
            Vcb = v;
            break;
        }
        if (Vcb) Vcb->Busy++;
        ExReleaseResourceLite(&Global.Lock);
        if (Vcb) {
            if (Vcb != Last) { Stream = 0; Last = Vcb; }
            IoSetTopLevelIrp((PIRP)FSRTL_FSP_TOP_LEVEL_IRP);
            __try {
                Free = Step(Vcb, &Stream);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Vcb->Converting = GetExceptionCode();
            }
            IoSetTopLevelIrp(NULL);
            KeQuerySystemTime(&Now);
            Vcb->NextStep = !Free ? Now.QuadPart + 1000000ll : NT_SUCCESS(Vcb->Converting) ? 0 : Now.QuadPart + 100000000ll;
            ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
            Vcb->Busy--;
            HfspTryDelete(Vcb);
            ExReleaseResourceLite(&Global.Lock);
        } else Last = NULL;
        FsRtlExitFileSystem();
        KeDelayExecutionThread(KernelMode, FALSE, Vcb ? &Rest : &Idle);
    }
}

NTSTATUS HfspStartConvert(VOID)
{
    HANDLE Thread;
    NTSTATUS Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, ConvertThread, NULL);
    if (NT_SUCCESS(Status)) ZwClose(Thread);
    return Status;
}

NTSTATUS HfspEncrypt(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    ULONG In = Sp->Parameters.FileSystemControl.InputBufferLength, Volume;
    HFSP_ENCRYPT *b = Irp->AssociatedIrp.SystemBuffer;
    PUCHAR Spare = NULL;
    NTSTATUS Status;
    LUID Manage = RtlConvertLongToLuid(SE_MANAGE_VOLUME_PRIVILEGE);
    if (!b || In < sizeof(*b)) return STATUS_INVALID_PARAMETER;
    Volume = b->Volume;
    if (((PHFSP_FCB)Sp->FileObject->FsContext)->Kind != FcbVolume || !b->Size || b->Size > PASSWORD_MAX || b->Size > In - sizeof(*b))
        Status = STATUS_INVALID_PARAMETER;
    else if (!SeSinglePrivilegeCheck(Manage, Irp->RequestorMode)) Status = STATUS_PRIVILEGE_NOT_HELD;
    else if (!(Spare = HfspAlloc(HFSP_SPARE))) Status = STATUS_INSUFFICIENT_RESOURCES;
    else {
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        if (Vcb->Dead || Vcb->Closing) Status = STATUS_VOLUME_DISMOUNTED;
        else if (!Vcb->V.writable) Status = STATUS_MEDIA_WRITE_PROTECTED;
        else if (fs_converting(&Vcb->V)) Status = STATUS_DEVICE_BUSY;
        else {
            int e;
            if (!Volume && Vcb->V.type == FS_APFS && fs_volumes(&Vcb->V) == 1) Volume = 1;
            if (!Vcb->Spare) { Vcb->Spare = Spare; Spare = NULL; }      /* avant la premiere ecriture chiffree */
            /* Les cartes deja lues restent justes : elles disent que ces donnees sont en clair, et rien n'est encore deplace. */
            HfspMetaEnter(Vcb);
            e = !Volume ? HFSP_E_UNSUPPORTED : fs_convert_start(&Vcb->V, Volume, (const uint8_t *)(b + 1), b->Size, (const struct apfs_seed *)b->Seed);
            HfspMetaLeave(Vcb);
            Status = HfspStatus(e);
            Vcb->Converting = STATUS_SUCCESS;
            Vcb->NextStep = 0;
        }
        ExReleaseResourceLite(&Vcb->Lock);
    }
    if (Spare) HfspFree(Spare);
    crypt_wipe(b, In);
    return Status;
}

NTSTATUS HfspEncrypting(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    HFSP_PROGRESS r;
    NTSTATUS Status = STATUS_SUCCESS;
    if (Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(r)) return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(&r, sizeof(r));
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    if (!Vcb->Dead && Vcb->V.type == FS_APFS) {
        const PHFSP_FCB Fcb = Sp->FileObject->FsContext;
        ULONG i;
        r.Volumes = fs_volumes(&Vcb->V);
        for (i = 1; i <= r.Volumes; i++) r.Clear += !fs_coded(&Vcb->V, i);
        if (Fcb->Kind != FcbVolume) { r.Here = Fcb->Info.vol; r.Coded = r.Here && fs_coded(&Vcb->V, r.Here); }
    }
    if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
    else if ((r.Volume = fs_converting(&Vcb->V)) != 0) {
        int Phase;
        uint64_t Done, Total;
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        fs_convert_progress(&Vcb->V, r.Volume, &Phase, &Done, &Total);
        ExReleaseResourceLite(&Vcb->Meta);
        r.Phase = (ULONG)Phase; r.Done = Done; r.Total = Total; r.Error = Vcb->Converting;
    }
    ExReleaseResourceLite(&Vcb->Lock);
    if (NT_SUCCESS(Status)) {
        RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &r, sizeof(r));
        Irp->IoStatus.Information = sizeof(r);
    }
    return Status;
}
