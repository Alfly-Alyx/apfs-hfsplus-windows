// SPDX-License-Identifier: GPL-2.0-only
/*
 * Ecriture des fichiers et validation periodique.
 *
 * Trois tailles : FileSize (vue des programmes), ValidDataLength (ce qui a ete
 * ecrit ; au-dela, lire rend des zeros) et Info.size (celle du disque). La
 * taille du disque n'avance qu'apres l'ecriture des donnees, dans HfspFlushFile :
 * une coupure ne montre donc jamais d'anciens octets du disque dans un fichier.
 *
 * Fcb.Map change avec Main et Paging tenus exclusifs. ValidDataLength recule avec
 * Paging exclusif ; il avance avec Paging partage et Extend exclusif, car Mm peut
 * deja tenir Paging partage quand une page modifiee nous arrive.
 */
#include "hfspfs.h"

#define MAX_IO      0x100000u
#define ZERO_CHUNK  0x10000u
#define OWN_CHUNK   0x10000ull
#define SYNC_DELAY  (2 * 10000000ll)    /* 2 s */

VOID HfspMetaEnter(PHFSP_VCB Vcb)
{
    LARGE_INTEGER Now, Local;
    ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
    KeQuerySystemTime(&Now);
    ExSystemTimeToLocalTime(&Now, &Local);
    fs_now(&Vcb->V, (uint64_t)Now.QuadPart, (int32_t)((Local.QuadPart - Now.QuadPart) / 10000000));
}
VOID HfspMetaLeave(PHFSP_VCB Vcb) { ExReleaseResourceLite(&Vcb->Meta); }

VOID HfspSetDirty(PHFSP_FCB Fcb)
{
    InterlockedExchange(&Fcb->Dirty, 1);
    InterlockedExchange(&Fcb->Vcb->DirtyFiles, 1);
}

/* Relit les plages apres un changement de blocs. Main tenu exclusif. */
NTSTATUS HfspRemap(PHFSP_FCB Fcb)
{
    struct fs_map New, Old;
    int e;
    RtlZeroMemory(&New, sizeof(New));
    ExAcquireResourceExclusiveLite(&Fcb->Vcb->Meta, TRUE);
    e = Fcb->Info.alloc ? fs_map_file(&Fcb->Vcb->V, &Fcb->Info, &New) : HFSP_OK;
    ExReleaseResourceLite(&Fcb->Vcb->Meta);
    Fcb->MapStale = e != HFSP_OK;       /* a refaire avant tout usage des nouveaux blocs */
    if (e) return HfspStatus(e);
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    Old = Fcb->Map;
    Fcb->Map = New;
    Fcb->Header.AllocationSize.QuadPart = (LONGLONG)max(Fcb->Info.alloc, (ULONGLONG)Fcb->Header.FileSize.QuadPart);
    ExReleaseResourceLite(&Fcb->Paging);
    fs_map_free(&Fcb->Vcb->V, &Old);
    return STATUS_SUCCESS;
}

/* La carte n'a pas pu etre relue apres un deplacement de blocs, faute de memoire : nouvel essai avant
 * de toucher au disque. Tant qu'il echoue, ReadDirect et WriteDirect refusent. */
VOID HfspFreshMap(PHFSP_FCB Fcb)
{
    if (!Fcb->MapStale || !ExAcquireResourceExclusiveLite(&Fcb->Paging, FALSE)) return;
    if (Fcb->MapStale) (VOID)HfspRemap(Fcb);
    ExReleaseResourceLite(&Fcb->Paging);
}

/* Reserve les blocs pour Need octets, avec de l'avance. Main tenu exclusif. */
static NTSTATUS Grow(PHFSP_FCB Fcb, ULONGLONG Need)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    ULONGLONG More;
    int e;
    if (Need <= Fcb->Info.alloc) return Fcb->MapStale ? HfspRemap(Fcb) : STATUS_SUCCESS;
    HfspChanged(Fcb);
    /* Aucune avance a la premiere ecriture : beaucoup de petits fichiers laisseraient autant de trous derriere eux. */
    More = Fcb->Info.alloc ? min(max(Need / 8, 0x10000ull), 0x1000000ull) : 0;
    HfspMetaEnter(Vcb);
    e = fs_reserve(&Vcb->V, &Fcb->Info, Need + More);
    if (e == HFSP_E_NOSPACE) e = fs_reserve(&Vcb->V, &Fcb->Info, Need);
    HfspMetaLeave(Vcb);
    if (e) return HfspStatus(e);
    HfspSetDirty(Fcb);
    return HfspRemap(Fcb);
}

/* Avant d'ecrire dans [From, To[ : remplace les trous et les blocs partages d'APFS (fichier a trous,
 * clone) par des blocs propres a ce fichier. Une page modifiee en memoire a deja les siens : ce qui
 * est copie ici ne se trouve que sur le disque. Main tenu exclusif. */
NTSTATUS HfspOwn(PHFSP_FCB Fcb, ULONGLONG From, ULONGLONG To)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    NTSTATUS Status;
    int e;
    if (!Fcb->Info.split) return STATUS_SUCCESS;
    To = min(To, Fcb->Info.alloc);
    if (From >= To || (From >= Fcb->OwnFrom && To <= Fcb->OwnTo)) return STATUS_SUCCESS;
    From &= ~(OWN_CHUNK - 1);
    HfspChanged(Fcb);
    To = min((To + OWN_CHUNK - 1) & ~(OWN_CHUNK - 1), Fcb->Info.alloc);
    /* Les anciens blocs peuvent etre rendus, puis perdre leur contenu, des que Meta est lache :
     * personne ne doit lire par l'ancienne carte. */
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    HfspMetaEnter(Vcb);
    e = fs_own(&Vcb->V, &Fcb->Info, From, To);
    HfspMetaLeave(Vcb);
    Status = HfspRemap(Fcb);                /* meme apres un echec : une partie a pu changer de place */
    ExReleaseResourceLite(&Fcb->Paging);
    if (e) return HfspStatus(e);
    HfspSetDirty(Fcb);
    if (From > Fcb->OwnTo || To < Fcb->OwnFrom) { Fcb->OwnFrom = From; Fcb->OwnTo = To; }
    else { Fcb->OwnFrom = min(Fcb->OwnFrom, From); Fcb->OwnTo = max(Fcb->OwnTo, To); }
    return Status;
}

/* All : octets sur le disque ; Small : ceux des morceaux de moins de HFSP_BIG, zero si le fichier est d'un seul tenant. */
static NTSTATUS CountRuns(PHFSP_FCB Fcb, uint32_t *Count, uint64_t *All, uint64_t *Small)
{
    uint64_t Off = 0, Next = 0, Len = 0, Disk, Run;
    *Count = 0; *All = *Small = 0;
    if (Fcb->MapStale) return STATUS_INSUFFICIENT_RESOURCES;
    while (Off < Fcb->Info.alloc) {
        int e = fs_map_offset(&Fcb->Vcb->V, &Fcb->Map, Off, &Disk, &Run);
        if (e || !Run) return STATUS_FILE_CORRUPT_ERROR;
        if (Disk != FS_HOLE) {
            if (!*Count || Disk != Next) {
                if (Len < HFSP_BIG) *Small += Len;
                ++*Count; Len = 0;
            }
            Next = Disk + Run; Len += Run; *All += Run;
        }
        Off += Run;
    }
    if (Len < HFSP_BIG) *Small += Len;
    if (*Count < 2) *Small = 0;
    return STATUS_SUCCESS;
}

/* Defragmentation : un morceau du fichier change de place. Les pages en memoire, modifiees ou non,
 * restent bonnes : seule la carte change, et Paging exclusif suspend les acces au disque. */
NTSTATUS HfspGather(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PHFSP_FCB Fcb = Sp->FileObject->FsContext;
    HFSP_GATHER *b = Irp->AssociatedIrp.SystemBuffer;
    struct hfsp_gather g;
    NTSTATUS Status, Again;
    LUID Manage = RtlConvertLongToLuid(SE_MANAGE_VOLUME_PRIVILEGE);
    int e;
    if (!SeSinglePrivilegeCheck(Manage, Irp->RequestorMode)) return STATUS_PRIVILEGE_NOT_HELD;
    if (Fcb->Kind != FcbFile) return STATUS_INVALID_PARAMETER;
    if (Sp->Parameters.FileSystemControl.InputBufferLength < sizeof(*b) ||
        Sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(*b)) return STATUS_BUFFER_TOO_SMALL;
    g.target = b->Target; g.at = b->At; g.extents = b->Extents; g.done = 0;
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
    else if (Fcb->Deleted || Fcb->DeletePending) Status = STATUS_FILE_DELETED;
    else if (!Vcb->V.writable) Status = STATUS_MEDIA_WRITE_PROTECTED;
    else if (b->Done == HFSP_COUNT && (Fcb->Info.compressed || (Vcb->V.guard && !fs_can_write(&Vcb->V, &Fcb->Info)))) {
        /* Son contenu n'est pas dans ses donnees, ou il tient les zones de BitLocker : rien a rassembler. */
        g.target = g.at = g.extents = 0; g.done = 1; Status = STATUS_SUCCESS;
    }
    else if (Fcb->Info.link || Fcb->Info.compressed) Status = STATUS_NOT_SUPPORTED;
    else if (b->Done == HFSP_COUNT) { Status = CountRuns(Fcb, &g.extents, &g.target, &g.at); g.done = 1; }
    else {
        HfspChanged(Fcb);
        ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
        HfspMetaEnter(Vcb);
        e = fs_gather(&Vcb->V, &Fcb->Info, &g);
        HfspMetaLeave(Vcb);
        Status = HfspStatus(e);
        Again = HfspRemap(Fcb);
        if (NT_SUCCESS(Status)) Status = Again;
        ExReleaseResourceLite(&Fcb->Paging);
    }
    ExReleaseResourceLite(&Fcb->Main);
    ExReleaseResourceLite(&Vcb->Lock);
    if (NT_SUCCESS(Status)) {
        b->Target = g.target; b->At = g.at; b->Extents = g.extents; b->Done = g.done;
        Irp->IoStatus.Information = sizeof(*b);
    }
    return Status;
}

/* Met des zeros sur le disque dans [From, To[. Paging exclusif, ou partage avec Extend. */
static NTSTATUS ZeroDisk(PHFSP_FCB Fcb, ULONGLONG From, ULONGLONG To)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    ULONG Mask = Vcb->Sector - 1;
    PUCHAR Buf;
    NTSTATUS Status = STATUS_SUCCESS;
    if (From >= To) return STATUS_SUCCESS;
    if (Fcb->MapStale) return STATUS_INSUFFICIENT_RESOURCES;
    Buf = HfspAlloc(ZERO_CHUNK);
    if (!Buf) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Buf, ZERO_CHUNK);
    To = (To + Mask) & ~(ULONGLONG)Mask;
    while (From < To && NT_SUCCESS(Status)) {
        ULONG Head = (ULONG)From & Mask, n;
        const struct xts_key *Key;
        uint64_t Disk, Run, Unit;
        int e;
        From -= Head;
        e = fs_map_offset(&Vcb->V, &Fcb->Map, From, &Disk, &Run);
        if (e || Disk == FS_HOLE) { Status = STATUS_FILE_CORRUPT_ERROR; break; }
        n = (ULONG)min(min(Run, (uint64_t)(To - From)), (uint64_t)ZERO_CHUNK);
        if (HfspReserved(Vcb, Disk, max(n, Vcb->Sector))) { Status = STATUS_FILE_CORRUPT_ERROR; break; }
        Key = fs_map_key(&Vcb->V, &Fcb->Map, From, &Unit);
        if (Head) {                     /* garder le debut du secteur */
            n = Vcb->Sector;
            Status = HfspDiskRead(Vcb->Target, Vcb->Sector, Disk, Buf, n, FALSE);
            if (Key) xts_decrypt(Key, Unit, Buf, n);
            RtlZeroMemory(Buf + Head, n - Head);
        }
        if (NT_SUCCESS(Status) && Key) Status = HfspDiskSeal(Vcb, Key, Unit, Disk, Buf, n);
        else if (NT_SUCCESS(Status)) Status = HfspDiskWrite(Vcb->Target, Disk, Buf, n, FALSE);
        if (Head) RtlZeroMemory(Buf, Head);
        From += n;
    }
    HfspFree(Buf);
    return Status;
}

/* Ecrit des secteurs entiers. Paging tenu. */
static NTSTATUS WriteDirect(PHFSP_FCB Fcb, PIRP Irp, ULONGLONG Off, ULONG Len)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    ULONG Done = 0;
    PUCHAR Va;
    NTSTATUS Status = Fcb->MapStale ? STATUS_INSUFFICIENT_RESOURCES : HfspMapUser(Irp, Len, IoReadAccess, (PVOID *)&Va);
    while (NT_SUCCESS(Status) && Done < Len) {
        const struct xts_key *Key;
        uint64_t Disk, Run, Unit;
        ULONG n;
        int e;
        if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
        e = fs_map_offset(&Vcb->V, &Fcb->Map, Off + Done, &Disk, &Run);
        if (e || Disk == FS_HOLE || Disk >= Vcb->Size) return STATUS_FILE_CORRUPT_ERROR;
        n = (ULONG)min(min(Run, (uint64_t)MAX_IO), (uint64_t)(Len - Done));
        if ((n & (Vcb->Sector - 1)) || HfspReserved(Vcb, Disk, n)) return STATUS_FILE_CORRUPT_ERROR;
        Key = fs_map_key(&Vcb->V, &Fcb->Map, Off + Done, &Unit);
        Status = Key ? HfspDiskSeal(Vcb, Key, Unit, Disk, Va + Done, n) :
                       HfspDiskMdl(Vcb->Target, Disk, Irp->MdlAddress, Done, n, FALSE, TRUE);
        Done += n;
    }
    return Status;
}

static NTSTATUS TellCache(PHFSP_FCB Fcb, PFILE_OBJECT Fo)
{
    __try {
        CcSetFileSizes(Fo, (PCC_FILE_SIZES)&Fcb->Header.AllocationSize);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
    return STATUS_SUCCESS;
}

/* Ecrit [Off, Off+Len[ et avance ValidDataLength. */
static NTSTATUS WriteValid(PHFSP_FCB Fcb, PFILE_OBJECT Fo, PIRP Irp, ULONGLONG Off, ULONG Len, BOOLEAN PagingIo)
{
    ULONG Mask = Fcb->Vcb->Sector - 1;
    ULONGLONG Size, End;
    BOOLEAN Extend = FALSE, Grown = FALSE;
    NTSTATUS Status = STATUS_SUCCESS;

    HfspFreshMap(Fcb);
    ExAcquireResourceSharedLite(&Fcb->Paging, TRUE);
    Size = (ULONGLONG)Fcb->Header.FileSize.QuadPart;    /* ne change pas tant que Paging est tenu */
    if (Off >= Size) {
        ExReleaseResourceLite(&Fcb->Paging);
        if (PagingIo) Irp->IoStatus.Information = Len;
        return PagingIo ? STATUS_SUCCESS : STATUS_END_OF_FILE;
    }
    End = min(Off + Len, Size);
    if (End > (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart) {
        ExAcquireResourceExclusiveLite(&Fcb->Extend, TRUE);
        Extend = TRUE;
    }
    if (Off > (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart)
        Status = ZeroDisk(Fcb, (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart, Off);
    if (NT_SUCCESS(Status)) Status = WriteDirect(Fcb, Irp, Off, ((ULONG)(End - Off) + Mask) & ~Mask);
    if (NT_SUCCESS(Status)) {
        if (End > (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart) {
            Fcb->Header.ValidDataLength.QuadPart = (LONGLONG)End;
            Grown = TRUE;
        }
        Irp->IoStatus.Information = PagingIo ? Len : (ULONG)(End - Off);
    }
    if (Extend) ExReleaseResourceLite(&Fcb->Extend);
    ExReleaseResourceLite(&Fcb->Paging);
    if (!NT_SUCCESS(Status)) return Status;
    /* Le cache rend des zeros au-dela de la limite qu'il connait : la lui donner, sauf s'il copie
     * lui-meme ces donnees et l'a donc deja avancee. */
    if (Grown && !Fcb->Copying && CcIsFileCached(Fo)) (VOID)TellCache(Fcb, Fo);
    /* Page modifiee par projection : aucun appel d'ecriture n'a note la date. */
    if (PagingIo && !Fcb->Dirty && Fcb->Handles) HfspTouch(Fcb);
    if (!Fcb->Dirty && (End > Fcb->Info.size || Fcb->Handles)) HfspSetDirty(Fcb);
    return Status;
}

static NTSTATUS SetSize(PHFSP_FCB Fcb, PFILE_OBJECT Fo, LONGLONG Size)
{
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    Fcb->Header.FileSize.QuadPart = Size;
    if (Fcb->Header.ValidDataLength.QuadPart > Size) Fcb->Header.ValidDataLength.QuadPart = Size;
    if (Fcb->Header.AllocationSize.QuadPart < Size) Fcb->Header.AllocationSize.QuadPart = Size;
    ExReleaseResourceLite(&Fcb->Paging);
    return CcIsFileCached(Fo) ? TellCache(Fcb, Fo) : STATUS_SUCCESS;
}

/* Change la taille du fichier. Main tenu exclusif. */
NTSTATUS HfspResize(PHFSP_FCB Fcb, PFILE_OBJECT Fo, LONGLONG Size)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    LARGE_INTEGER New;
    NTSTATUS Status = STATUS_SUCCESS;
    int e = HFSP_OK;
    New.QuadPart = Size;
    if (Size == Fcb->Header.FileSize.QuadPart) return STATUS_SUCCESS;
    Status = HfspPlain(Fcb);
    if (!NT_SUCCESS(Status)) return Status;
    if (Size > Fcb->Header.FileSize.QuadPart) {
        Status = Grow(Fcb, (ULONGLONG)Size);
        New = Fcb->Header.FileSize;
        if (NT_SUCCESS(Status)) Status = SetSize(Fcb, Fo, Size);
        if (!NT_SUCCESS(Status)) (VOID)SetSize(Fcb, Fo, New.QuadPart);
    } else {
        if (!MmCanFileBeTruncated(&Fcb->Section, &New)) return STATUS_USER_MAPPED_FILE;
        /* Sans carte de cache, d'anciennes pages peuvent rester en memoire : elles
         * reapparaitraient si le fichier grandissait de nouveau. */
        if (!CcIsFileCached(Fo) && Fcb->Section.DataSectionObject) {
            IO_STATUS_BLOCK Iosb;
            CcFlushCache(&Fcb->Section, NULL, 0, &Iosb);
            if (!CcPurgeCacheSection(&Fcb->Section, NULL, 0, FALSE)) return STATUS_USER_MAPPED_FILE;
        }
        (VOID)SetSize(Fcb, Fo, Size);         /* plus aucune page au-dela ne partira vers le disque */
        if ((ULONGLONG)Size < Fcb->Info.size) {
            HfspMetaEnter(Vcb);
            e = fs_set_size(&Vcb->V, &Fcb->Info, (ULONGLONG)Size, 0);
            HfspMetaLeave(Vcb);
            Fcb->OwnTo = min(Fcb->OwnTo, Fcb->Info.alloc);
            Fcb->OwnFrom = min(Fcb->OwnFrom, Fcb->OwnTo);
            Status = e ? HfspStatus(e) : HfspRemap(Fcb);
        }
    }
    HfspSetDirty(Fcb);
    HfspTouch(Fcb);
    return Status;
}

/* Windows peut-il lire et ecrire ce fichier dans le cache sans passer par le driver ? Main tenu exclusif. */
VOID HfspFastIo(PHFSP_FCB Fcb)
{
    Fcb->Header.IsFastIoPossible = Fcb->Kind != FcbFile || Fcb->Info.compressed || Fcb->Vcb->Closing ? FastIoIsNotPossible :
        FsRtlAreThereCurrentFileLocks(&Fcb->Locks) ? FastIoIsQuestionable : FastIoIsPossible;
}

/* Fichier compresse, avant sa premiere ecriture : il redevient ordinaire. Main tenu exclusif. Paging l'est aussi
 * jusqu'au bout : une lecture en cours suivrait sinon des blocs deja rendus. */
NTSTATUS HfspUnpack(PHFSP_FCB Fcb)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    struct fs_map Map;
    struct fs_info Info = Fcb->Info;
    int e, m = HFSP_OK;
    RtlZeroMemory(&Map, sizeof(Map));
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    HfspMetaEnter(Vcb);
    e = fs_unpack(&Vcb->V, &Info);
    if (!e && Info.alloc) m = fs_map_file(&Vcb->V, &Info, &Map);
    HfspMetaLeave(Vcb);
    if (!e) {
        fs_pack_close(&Vcb->V, Fcb->Pack);
        Fcb->Pack = NULL;
        Fcb->Info = Info;
        Fcb->Map = Map;                 /* il n'y en avait pas */
        Fcb->MapStale = m != HFSP_OK;
        Fcb->Header.AllocationSize.QuadPart = (LONGLONG)max(Info.alloc, Info.size);
        HfspFastIo(Fcb);
    }
    ExReleaseResourceLite(&Fcb->Paging);
    return HfspStatus(e);
}

NTSTATUS HfspSetAllocation(PHFSP_FCB Fcb, PFILE_OBJECT Fo, LONGLONG Size)
{
    NTSTATUS Status;
    if (Size < Fcb->Header.FileSize.QuadPart) return HfspResize(Fcb, Fo, Size);
    Status = HfspPlain(Fcb);
    if (!NT_SUCCESS(Status)) return Status;
    return Grow(Fcb, (ULONGLONG)Size);
}

VOID HfspTouch(PHFSP_FCB Fcb)
{
    LARGE_INTEGER Now;
    if (Fcb->TimeSet) return;           /* date choisie par un programme : la garder */
    KeQuerySystemTime(&Now);
    Fcb->Info.modify = (uint64_t)Now.QuadPart;
}

/* Donnees, puis taille et date dans le catalogue. Les pages ecrites par projection ne mettent pas
 * Dirty : le cache est donc toujours vide. Main libre ou deja tenu exclusif par ce fil. */
NTSTATUS HfspFlushFile(PHFSP_FCB Fcb)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONGLONG Size, OldAlloc;
    BOOLEAN Last;
    int e;

    if (Fcb->Kind != FcbFile || (!Fcb->Dirty && !Fcb->Section.DataSectionObject)) return STATUS_SUCCESS;
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    if (Fcb->Deleted) goto out;
    if (Vcb->Dead) { Status = STATUS_VOLUME_DISMOUNTED; goto out; }
    Iosb.Status = STATUS_SUCCESS;
    if (Fcb->Section.DataSectionObject) CcFlushCache(&Fcb->Section, NULL, 0, &Iosb);
    Status = Iosb.Status;
    if (!NT_SUCCESS(Status)) { HfspSetDirty(Fcb); goto out; }
    /* Avant de lire ValidDataLength : ce qui arrive ensuite remettra Dirty. */
    if (!InterlockedExchange(&Fcb->Dirty, 0)) goto out;

    Last = Fcb->Handles == 0 || Fcb->Settle;
    if (Last && Fcb->Header.ValidDataLength.QuadPart < Fcb->Header.FileSize.QuadPart) {
        Status = HfspOwn(Fcb, (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart, (ULONGLONG)Fcb->Header.FileSize.QuadPart);
        if (!NT_SUCCESS(Status)) { InterlockedExchange(&Fcb->Dirty, 1); goto out; }
        ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
        Status = ZeroDisk(Fcb, (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart, (ULONGLONG)Fcb->Header.FileSize.QuadPart);
        if (NT_SUCCESS(Status)) Fcb->Header.ValidDataLength = Fcb->Header.FileSize;
        ExReleaseResourceLite(&Fcb->Paging);
        if (!NT_SUCCESS(Status)) { InterlockedExchange(&Fcb->Dirty, 1); goto out; }
    }
    Size = (ULONGLONG)Fcb->Header.ValidDataLength.QuadPart;
    OldAlloc = Fcb->Info.alloc;
    HfspMetaEnter(Vcb);
    e = Fcb->Info.compressed ? HFSP_OK : fs_set_size(&Vcb->V, &Fcb->Info, Size, !Last);     /* compresse : sa date seulement */
    if (!e) e = fs_set_info(&Vcb->V, &Fcb->Info, HFSP_SET_MODIFY);
    HfspMetaLeave(Vcb);
    Status = HfspStatus(e);
    if (e) InterlockedExchange(&Fcb->Dirty, 1);
    else if (Fcb->Info.alloc != OldAlloc) Status = HfspRemap(Fcb);
out:
    ExReleaseResourceLite(&Fcb->Main);
    return Status;
}

/* Tout le volume, puis une validation. Held : Vcb.Lock est deja tenu exclusif, et les pages
 * ecrites par projection partent aussi ; sinon seuls les fichiers notes modifies, et Vcb.Busy empeche sa destruction. */
NTSTATUS HfspFlushVolume(PHFSP_VCB Vcb, BOOLEAN Held)
{
    PLIST_ENTRY l;
    PHFSP_FCB Fcb;
    ULONG Pass;
    NTSTATUS Status = STATUS_SUCCESS, s;
    int e;

    if (!Vcb->V.writable || Vcb->Dead) return STATUS_SUCCESS;
    if (!Held) ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    InterlockedExchange(&Vcb->DirtyFiles, 0);
    Pass = ++Vcb->FlushPass;
    for (;;) {
        Fcb = NULL;
        for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
            Fcb = CONTAINING_RECORD(l, HFSP_FCB, Link);
            if (Fcb->FlushPass != Pass && (Fcb->Dirty || (Held && Fcb->Section.DataSectionObject))) break;
            Fcb = NULL;
        }
        if (!Fcb) break;
        Fcb->FlushPass = Pass;
        Fcb->Refs++;
        if (!Held) ExReleaseResourceLite(&Vcb->Lock);
        s = HfspFlushFile(Fcb);
        if (!NT_SUCCESS(s)) Status = s;
        if (!Held) ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        if (Fcb->Dirty) InterlockedExchange(&Vcb->DirtyFiles, 1);
        HfspDerefFcb(Fcb);
    }
    if (!Held) ExReleaseResourceLite(&Vcb->Lock);
    HfspMetaEnter(Vcb);
    e = fs_sync(&Vcb->V);
    HfspMetaLeave(Vcb);
    if (e) { DbgPrint("apfshfsd : validation impossible (%d)\n", e); Status = HfspStatus(e); }
    if (Status == STATUS_FILE_CORRUPT_ERROR) InterlockedExchange(&Vcb->Damaged, 1);
    return Status;
}

/* Vcb.Lock tenu exclusif. Une ecriture commencee avant finit ici ; les suivantes voient Closing et attendent Vcb.Lock.
 * A faire avant de vider puis de purger : ce qui serait accepte entre les deux serait perdu sans que le programme le sache. */
VOID HfspSetClosing(PHFSP_VCB Vcb, BOOLEAN Closing)
{
    PLIST_ENTRY l;
    Vcb->Closing = Closing;
    for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
        PHFSP_FCB Fcb = CONTAINING_RECORD(l, HFSP_FCB, Link);
        if (Fcb->Kind != FcbFile) continue;
        ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
        HfspFastIo(Fcb);
        HfspChanged(Fcb);
        ExReleaseResourceLite(&Fcb->Main);
    }
}

/* Vide tout et marque le volume ferme. Global.Lock et Vcb.Lock tenus exclusifs. */
VOID HfspEndWrites(PHFSP_VCB Vcb)
{
    int e;
    if (!Vcb->V.writable || Vcb->Dead) return;
    HfspSetClosing(Vcb, TRUE);
    (VOID)HfspFlushVolume(Vcb, TRUE);
    HfspMetaEnter(Vcb);
    e = fs_rw_end(&Vcb->V);
    HfspMetaLeave(Vcb);
    if (e) DbgPrint("apfshfsd : fermeture inachevee (%d)\n", e);
}

/* Montage, ou reprise apres un verrouillage sans demontage. */
VOID HfspBeginWrites(PHFSP_VCB Vcb)
{
    LARGE_INTEGER Now, Local;
    int e;
    if (Vcb->Dead) return;
    if (Global.ReadOnly || Vcb->WriteProtected || Vcb->V.writable) goto out;
    KeQuerySystemTime(&Now);
    ExSystemTimeToLocalTime(&Now, &Local);
    ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
    if (Vcb->BitLocker || Vcb->ZoneCount) Vcb->BitLocker = fs_guard_check(&Vcb->V, Vcb->Zones, Vcb->ZoneCount) != HFSP_OK;
    e = Vcb->BitLocker ? HFSP_E_READONLY : fs_rw_begin(&Vcb->V, Vcb->Sector, (uint64_t)Now.QuadPart, (int32_t)((Local.QuadPart - Now.QuadPart) / 10000000));
    ExReleaseResourceLite(&Vcb->Meta);
    if (e) DbgPrint("apfshfsd : volume en lecture seule (%d)\n", e);
out:
    if (Vcb->Closing) HfspSetClosing(Vcb, FALSE);
}

/* Valide chaque volume modifie, toutes les 2 secondes au plus. */
static VOID NTAPI SyncThread(PVOID Context)
{
    LARGE_INTEGER Wait, Now;
    UNREFERENCED_PARAMETER(Context);
    Wait.QuadPart = -10000000ll;
    for (;;) {
        PLIST_ENTRY l;
        PHFSP_VCB Vcb;
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
        FsRtlEnterFileSystem();
        for (;;) {
            Vcb = NULL;
            KeQuerySystemTime(&Now);
            ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
            for (l = Global.Vcbs.Flink; l != &Global.Vcbs; l = l->Flink) {
                Vcb = CONTAINING_RECORD(l, HFSP_VCB, Link);
                if (!Vcb->Dead && Vcb->V.writable && (Vcb->DirtyFiles || fs_is_dirty(&Vcb->V)) &&
                    (Now.QuadPart - Vcb->LastSync >= SYNC_DELAY || Now.QuadPart < Vcb->LastSync)) break;
                Vcb = NULL;
            }
            if (Vcb) { Vcb->Busy++; Vcb->LastSync = Now.QuadPart; }
            ExReleaseResourceLite(&Global.Lock);
            if (!Vcb) break;
            if (Vcb->Real->Flags & DO_VERIFY_VOLUME) (VOID)IoVerifyVolume(Vcb->Real, FALSE);
            IoSetTopLevelIrp((PIRP)FSRTL_FSP_TOP_LEVEL_IRP);
            __try {
                (VOID)HfspFlushVolume(Vcb, FALSE);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                DbgPrint("apfshfsd : exception %x pendant une validation\n", GetExceptionCode());
            }
            IoSetTopLevelIrp(NULL);
            KeQuerySystemTime(&Now);
            ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
            Vcb->LastSync = Now.QuadPart;
            Vcb->Busy--;
            HfspTryDelete(Vcb);
            ExReleaseResourceLite(&Global.Lock);
        }
        FsRtlExitFileSystem();
    }
}

NTSTATUS HfspStartSync(VOID)
{
    HANDLE Thread;
    NTSTATUS Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, SyncThread, NULL);
    if (NT_SUCCESS(Status)) ZwClose(Thread);
    return Status;
}

/* Arret de Windows. */
VOID HfspShutdown(VOID)
{
    PLIST_ENTRY l;
    ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    for (l = Global.Vcbs.Flink; l != &Global.Vcbs; l = l->Flink) {
        PHFSP_VCB Vcb = CONTAINING_RECORD(l, HFSP_VCB, Link);
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        HfspEndWrites(Vcb);
        ExReleaseResourceLite(&Vcb->Lock);
    }
    ExReleaseResourceLite(&Global.Lock);
}

static NTSTATUS WriteCached(PHFSP_FCB Fcb, PFILE_OBJECT Fo, PIRP Irp, PLARGE_INTEGER Off, ULONG Len, BOOLEAN Mdl)
{
    LARGE_INTEGER Valid;
    LONGLONG End = Off->QuadPart + Len;
    NTSTATUS Status;
    PVOID Va;
    Fcb->Copying = TRUE;                /* remis a FALSE par l'appelant */
    if (!Fo->PrivateCacheMap)
        CcInitializeCacheMap(Fo, (PCC_FILE_SIZES)&Fcb->Header.AllocationSize, FALSE, &Global.Cache, Fcb);
    Valid = Fcb->Header.ValidDataLength;
    if (Off->QuadPart > Valid.QuadPart) (VOID)CcZeroData(Fo, &Valid, Off, TRUE);
    if (Mdl) {
        CcPrepareMdlWrite(Fo, Off, Len, &Irp->MdlAddress, &Irp->IoStatus);
        Status = Irp->IoStatus.Status;
    } else {
        Status = HfspMapUser(Irp, Len, IoReadAccess, &Va);
        if (!NT_SUCCESS(Status)) return Status;
        if (!CcCopyWrite(Fo, Off, Len, TRUE, Va)) return STATUS_UNEXPECTED_IO_ERROR;
        Irp->IoStatus.Information = Len;
    }
    if (NT_SUCCESS(Status)) {
        ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
        if (End > Fcb->Header.ValidDataLength.QuadPart) Fcb->Header.ValidDataLength.QuadPart = End;
        ExReleaseResourceLite(&Fcb->Paging);
    }
    return Status;
}

NTSTATUS HfspWriteFile(PHFSP_VCB Vcb, PHFSP_FCB Fcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    LARGE_INTEGER Off = Sp->Parameters.Write.ByteOffset;
    ULONG Len = Sp->Parameters.Write.Length;
    BOOLEAN PagingIo = (Irp->Flags & IRP_PAGING_IO) != 0, Direct = (Irp->Flags & IRP_NOCACHE) != 0, Done = FALSE, Closed;
    NTSTATUS Status = STATUS_SUCCESS;
    LONGLONG Old;

    if (Sp->MinorFunction & IRP_MN_COMPLETE) {
        CcMdlWriteComplete(Fo, &Off, Irp->MdlAddress);
        Irp->MdlAddress = NULL;
        return STATUS_SUCCESS;
    }
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    Irp->IoStatus.Information = 0;
    if (!Len) return STATUS_SUCCESS;
    if (PagingIo) {
        if (Off.QuadPart < 0 || (Off.LowPart & (Vcb->Sector - 1))) return STATUS_INVALID_PARAMETER;
        if (Fcb->Info.compressed) return STATUS_ACCESS_DENIED;  /* n'arrive pas : une projection en ecriture le rend ordinaire */
        return WriteValid(Fcb, Fo, Irp, (ULONGLONG)Off.QuadPart, Len, TRUE);
    }
    if (Fcb->Info.kind != HFSP_FILE) return STATUS_ACCESS_DENIED;
    if (Direct) {                       /* une faute de page ici prendrait Paging : avant les verrous */
        PVOID Va;
        Status = HfspMapUser(Irp, Len, IoReadAccess, &Va);
        if (!NT_SUCCESS(Status)) return Status;
    } else {
        (VOID)CcCanIWrite(Fo, Len, TRUE, FALSE);
    }

    /* Volume en train d'etre vide pour de bon : attendre la fin, puis refuser, ou reprendre s'il s'est rouvert. Accepter
     * maintenant ferait perdre cette ecriture sans que le programme le sache. */
    for (;;) {
        ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
        if (!Vcb->Closing) break;
        ExReleaseResourceLite(&Fcb->Main);
        ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
        Closed = Vcb->Closing;
        ExReleaseResourceLite(&Vcb->Lock);
        if (Closed) return STATUS_VOLUME_DISMOUNTED;
    }
    if (!fs_can_write(&Vcb->V, &Fcb->Info)) {
        ExReleaseResourceLite(&Fcb->Main);
        return Vcb->Dead ? STATUS_VOLUME_DISMOUNTED : STATUS_MEDIA_WRITE_PROTECTED;
    }
    Old = Fcb->Header.FileSize.QuadPart;
    __try {
        if (Off.HighPart == -1 && Off.LowPart == FILE_USE_FILE_POINTER_POSITION) Off = Fo->CurrentByteOffset;
        else if (Off.HighPart == -1 && Off.LowPart == FILE_WRITE_TO_END_OF_FILE) Off.QuadPart = Old;
        if (Off.QuadPart < 0 || Off.QuadPart > MAXLONGLONG - Len) Status = STATUS_INVALID_PARAMETER;
        else if (Fcb->Deleted) Status = STATUS_FILE_DELETED;
        else if (Direct && ((Off.LowPart | Len) & (Vcb->Sector - 1))) Status = STATUS_INVALID_PARAMETER;
        else if (!FsRtlCheckLockForWriteAccess(&Fcb->Locks, Irp)) Status = STATUS_FILE_LOCK_CONFLICT;
        if (NT_SUCCESS(Status)) Status = HfspPlain(Fcb);
        if (NT_SUCCESS(Status) && Off.QuadPart + Len > Old) {
            Status = Grow(Fcb, (ULONGLONG)Off.QuadPart + Len);
            if (NT_SUCCESS(Status)) Status = SetSize(Fcb, Fo, Off.QuadPart + Len);
        }
        if (NT_SUCCESS(Status))
            Status = HfspOwn(Fcb, (ULONGLONG)min(Off.QuadPart, Fcb->Header.ValidDataLength.QuadPart), (ULONGLONG)Off.QuadPart + Len);
        if (NT_SUCCESS(Status) && Direct) {
            if (Fcb->Section.DataSectionObject) {
                IO_STATUS_BLOCK Iosb;
                CcFlushCache(&Fcb->Section, &Off, Len, &Iosb);
                Status = Iosb.Status;
                CcPurgeCacheSection(&Fcb->Section, &Off, Len, FALSE);
            }
            /* Des octets avant Off peuvent n'etre que dans le cache : WriteValid ne met des
             * zeros qu'au-dela de ValidDataLength, qui les couvre deja. */
            if (NT_SUCCESS(Status)) Status = WriteValid(Fcb, Fo, Irp, (ULONGLONG)Off.QuadPart, Len, FALSE);
        } else if (NT_SUCCESS(Status)) {
            Status = WriteCached(Fcb, Fo, Irp, &Off, Len, (Sp->MinorFunction & IRP_MN_MDL) != 0);
        }
        if (NT_SUCCESS(Status)) {
            Done = TRUE;
            HfspTouch(Fcb);
            HfspSetDirty(Fcb);
            Fo->Flags |= FO_FILE_MODIFIED;
            if (Off.QuadPart + Len > Old) Fo->Flags |= FO_FILE_SIZE_CHANGED;
            if (Fo->Flags & FO_SYNCHRONOUS_IO) Fo->CurrentByteOffset.QuadPart = Off.QuadPart + (LONGLONG)Len;
        }
    } __finally {
        Fcb->Copying = FALSE;
        if (!Done && Fcb->Header.FileSize.QuadPart > Old) (VOID)SetSize(Fcb, Fo, Old);
        ExReleaseResourceLite(&Fcb->Main);
    }
    /* Ecriture immediate demandee : la taille aussi doit etre sur le disque. */
    if (Done && (Fo->Flags & FO_WRITE_THROUGH)) {
        Status = HfspFlushFile(Fcb);
        if (NT_SUCCESS(Status)) {
            int e;
            HfspMetaEnter(Vcb);
            e = fs_sync(&Vcb->V);
            HfspMetaLeave(Vcb);
            Status = HfspStatus(e);
        }
    }
    return Status;
}
