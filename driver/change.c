// SPDX-License-Identifier: GPL-2.0-only
/* Changements de nom, suppression, dates, attributs et nom du volume. */
#include "hfspfs.h"

VOID HfspSplit(PCUNICODE_STRING Path, PUNICODE_STRING Leaf)
{
    ULONG n = Path->Length / sizeof(WCHAR), b = n;
    while (b && Path->Buffer[b - 1] != L'\\') b--;
    Leaf->Buffer = Path->Buffer + b;
    Leaf->Length = Leaf->MaximumLength = (USHORT)((n - b) * sizeof(WCHAR));
}

VOID HfspNotify(PHFSP_VCB Vcb, PUNICODE_STRING Path, ULONG Filter, ULONG Action)
{
    UNICODE_STRING Leaf;
    if (!Path->Buffer || !Path->Length) return;
    HfspSplit(Path, &Leaf);
    FsRtlNotifyFullReportChange(Vcb->NotifySync, &Vcb->NotifyList, (PSTRING)Path,
                                (USHORT)((PUCHAR)Leaf.Buffer - (PUCHAR)Path->Buffer), NULL, NULL, Filter, Action, NULL);
}

static VOID DirInfo(const struct fs_info *Like, ULONGLONG Id, struct fs_info *Out)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->id = Id;
    Out->vol = Like->vol;
    Out->kind = HFSP_DIR;
}

/* "." et ".." ne designent jamais un nouvel element. */
BOOLEAN HfspDotName(PCUNICODE_STRING Leaf)
{
    ULONG n = Leaf->Length / sizeof(WCHAR);
    return n && n <= 2 && Leaf->Buffer[0] == L'.' && Leaf->Buffer[n - 1] == L'.';
}

ULONG HfspNameFilter(PHFSP_FCB Fcb) { return Fcb->Kind == FcbDir ? FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME; }

/* Le contenu ne sert plus : rien ne doit plus partir vers le disque. Main tenu exclusif. */
static VOID Forget(PHFSP_FCB Fcb)
{
    Fcb->Deleted = TRUE;
    InterlockedExchange(&Fcb->Dirty, 0);
    if (Fcb->Kind != FcbFile) return;
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    Fcb->Header.FileSize.QuadPart = Fcb->Header.ValidDataLength.QuadPart = 0;
    ExReleaseResourceLite(&Fcb->Paging);
}

/* Derniere fermeture d'un element a supprimer. Vcb.Lock et Fcb.Main tenus exclusifs. */
VOID HfspDelete(PHFSP_FCB Fcb)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    struct fs_info Dir;
    UNICODE_STRING Leaf;
    BOOLEAN Whole = Fcb->Info.links <= 1;
    int e;

    Fcb->DeletePending = FALSE;
    if (Vcb->Dead || !Fcb->DelPath.Buffer) return;
    if (Whole) Forget(Fcb);             /* d'autres noms : le contenu reste */
    HfspSplit(&Fcb->DelPath, &Leaf);
    DirInfo(&Fcb->Info, Fcb->DelParent, &Dir);
    HfspMetaEnter(Vcb);
    e = fs_remove(&Vcb->V, &Dir, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR));
    HfspMetaLeave(Vcb);
    if (e) DbgPrint("apfshfsd : suppression impossible (%d)\n", e);
    else {
        if (!Whole) Fcb->Info.links--;
        HfspNotify(Vcb, &Fcb->DelPath, HfspNameFilter(Fcb), FILE_ACTION_REMOVED);
    }
    HfspFree(Fcb->DelPath.Buffer);
    Fcb->DelPath.Buffer = NULL;
}

/* Note qu'il faudra supprimer, a la derniere fermeture. Vcb.Lock et Fcb.Main tenus exclusifs. */
NTSTATUS HfspMarkDelete(PHFSP_FCB Fcb, PHFSP_CCB Ccb, PFILE_OBJECT Fo)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    PWCHAR Copy;
    if (!fs_can_write(&Vcb->V, &Fcb->Info)) return STATUS_MEDIA_WRITE_PROTECTED;
    if (fs_is_top(&Vcb->V, &Fcb->Info) || (Fcb->Info.locked && Fcb->Kind == FcbFile)) return STATUS_CANNOT_DELETE;
    if (Fcb->DeletePending) return STATUS_SUCCESS;
    if (Fcb->Kind == FcbFile) {
        if (!MmFlushImageSection(&Fcb->Section, MmFlushForDelete)) return STATUS_CANNOT_DELETE;
    } else {
        struct fs_pos *Pos = HfspAlloc(sizeof(*Pos));
        struct fs_info *One = HfspAlloc(sizeof(*One));
        PWCHAR Name = HfspAlloc(HFSP_NAME_MAX * sizeof(WCHAR));
        uint16_t n;
        int e = HFSP_E_NOMEM;
        if (Pos && One && Name) {
            RtlZeroMemory(Pos, sizeof(*Pos));
            ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
            e = fs_readdir(&Vcb->V, &Fcb->Info, Pos, (uint16_t *)Name, &n, One);
            ExReleaseResourceLite(&Vcb->Meta);
        }
        if (Pos) HfspFree(Pos);
        if (One) HfspFree(One);
        if (Name) HfspFree(Name);
        if (!e) return STATUS_DIRECTORY_NOT_EMPTY;
        if (e != HFSP_E_END) return HfspStatus(e);
    }
    Copy = HfspAlloc(Ccb->Path.Length);
    if (!Copy) return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Copy, Ccb->Path.Buffer, Ccb->Path.Length);
    Fcb->DelPath.Buffer = Copy;
    Fcb->DelPath.Length = Fcb->DelPath.MaximumLength = Ccb->Path.Length;
    Fcb->DelParent = Ccb->Parent;
    Fcb->DeletePending = TRUE;
    Fo->DeletePending = TRUE;
    if (Fcb->Kind == FcbDir)            /* reveille ceux qui surveillent ce dossier */
        FsRtlNotifyFullChangeDirectory(Vcb->NotifySync, &Vcb->NotifyList, Ccb, NULL, FALSE, FALSE, 0, NULL, NULL, NULL);
    return STATUS_SUCCESS;
}

static VOID UnmarkDelete(PHFSP_FCB Fcb, PFILE_OBJECT Fo)
{
    Fcb->DeletePending = FALSE;
    Fo->DeletePending = FALSE;
    if (Fcb->DelPath.Buffer) HfspFree(Fcb->DelPath.Buffer);
    Fcb->DelPath.Buffer = NULL;
}

static PHFSP_FCB FindFcb(PHFSP_VCB Vcb, const struct fs_info *Info)
{
    PLIST_ENTRY l;
    for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
        PHFSP_FCB f = CONTAINING_RECORD(l, HFSP_FCB, Link);
        if (f->Kind != FcbVolume && !f->Deleted && f->Info.id == Info->id && f->Info.vol == Info->vol) return f;
    }
    return NULL;
}

/* Taille et dates d'un fichier ouvert, plus recentes que celles du disque. Vcb.Lock tenu. */
VOID HfspOverlay(PHFSP_VCB Vcb, struct fs_info *Info)
{
    PHFSP_FCB f = Info->kind == HFSP_DIR ? NULL : FindFcb(Vcb, Info);
    if (!f) return;
    Info->size = (uint64_t)f->Header.FileSize.QuadPart;
    Info->alloc = f->Info.compressed ? f->Info.alloc : (uint64_t)f->Header.AllocationSize.QuadPart;
    Info->compressed = f->Info.compressed; Info->marked = f->Info.marked;
    Info->create = f->Info.create; Info->modify = f->Info.modify; Info->access = f->Info.access;
    Info->locked = f->Info.locked; Info->invisible = f->Info.invisible;
}

/* Un element ouvert sous ce dossier ? */
static BOOLEAN OpenBelow(PHFSP_VCB Vcb, PCUNICODE_STRING Dir)
{
    PLIST_ENTRY l, c;
    for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
        PHFSP_FCB f = CONTAINING_RECORD(l, HFSP_FCB, Link);
        for (c = f->Ccbs.Flink; c != &f->Ccbs; c = c->Flink) {
            PUNICODE_STRING p = &CONTAINING_RECORD(c, HFSP_CCB, Link)->Path;
            if (p->Length > Dir->Length && p->Buffer[Dir->Length / sizeof(WCHAR)] == L'\\' &&
                RtlEqualMemory(p->Buffer, Dir->Buffer, Dir->Length)) return TRUE;
        }
    }
    return FALSE;
}

/* Nouveau nom, ou nom de plus si Link (lien physique ; FILE_LINK_INFORMATION a la meme forme). Vcb.Lock tenu exclusif. */
static NTSTATUS Rename(PHFSP_VCB Vcb, PIO_STACK_LOCATION Sp, PFILE_RENAME_INFORMATION In, ULONG InLen, BOOLEAN Link)
{
    PFILE_OBJECT Fo = Sp->FileObject, To = Sp->Parameters.SetFile.FileObject;
    PHFSP_FCB Fcb = Fo->FsContext, Target = NULL;
    PHFSP_CCB Ccb = Fo->FsContext2;
    UNICODE_STRING Name, Leaf, Base, New, OldPath;
    struct fs_info *Work = NULL, *Dir, *Dst, *Hit;
    BOOLEAN Replace = Sp->Parameters.SetFile.ReplaceIfExists, Exists;
    ULONGLONG OldParent = Ccb->Parent;
    uint16_t Real = 0;
    PLIST_ENTRY c;
    PWCHAR Buf;
    NTSTATUS Status;
    int e;

    if (fs_is_top(&Vcb->V, &Fcb->Info)) return STATUS_INVALID_PARAMETER;
    if (Fcb->DeletePending) return STATUS_DELETE_PENDING;
    if (Link && Fcb->Kind != FcbFile) return STATUS_FILE_IS_A_DIRECTORY;
    if (Link && Fcb->Info.link) return STATUS_NOT_SUPPORTED;
    Base.Buffer = NULL; Base.Length = 0;
    if (To) {
        PHFSP_FCB d = To->FsContext;
        PHFSP_CCB dc = To->FsContext2;
        if (!d || !dc || d->Kind != FcbDir || d->Vcb != Vcb) return STATUS_NOT_SAME_DEVICE;
        Name = To->FileName;
        Base = dc->Path;
    } else {
        if (InLen < (ULONG)FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) ||
            In->FileNameLength > InLen - FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) || In->FileNameLength > 0xfffe ||
            (In->FileNameLength & 1)) return STATUS_INVALID_PARAMETER;
        Name.Buffer = In->FileName;
        Name.Length = Name.MaximumLength = (USHORT)In->FileNameLength;
        HfspSplit(&Ccb->Path, &Leaf);
        Base.Buffer = Ccb->Path.Buffer;
        Base.Length = (USHORT)((PUCHAR)Leaf.Buffer - (PUCHAR)Ccb->Path.Buffer);
        if (Base.Length > sizeof(WCHAR)) Base.Length -= sizeof(WCHAR);
    }
    HfspSplit(&Name, &Leaf);
    if (!To && Leaf.Length != Name.Length) return STATUS_OBJECT_NAME_INVALID;
    if (!Leaf.Length || Leaf.Length > HFSP_NAME_MAX * sizeof(WCHAR) || HfspDotName(&Leaf)) return STATUS_OBJECT_NAME_INVALID;
    Status = HfspCheckName(&Leaf);
    if (!NT_SUCCESS(Status)) return Status;
    if (Fcb->Kind == FcbDir && OpenBelow(Vcb, &Ccb->Path)) return STATUS_ACCESS_DENIED;
    if (Base.Length == sizeof(WCHAR)) Base.Length = 0;              /* racine */
    if (Base.Length + (HFSP_NAME_MAX + 1) * sizeof(WCHAR) > 0xfffe) return STATUS_OBJECT_NAME_INVALID;

    Work = HfspAlloc(3 * sizeof(*Work));
    Buf = HfspAlloc(Base.Length + (HFSP_NAME_MAX + 1) * sizeof(WCHAR));
    if (!Work || !Buf) { Status = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    Dir = Work; Dst = Work + 1; Hit = Work + 2;
    DirInfo(&Fcb->Info, OldParent, Dir);
    if (To) *Dst = ((PHFSP_FCB)To->FsContext)->Info; else *Dst = *Dir;

    /* Autre volume du meme conteneur APFS : Windows fera une copie. */
    if (Dst->vol != Fcb->Info.vol) { Status = STATUS_NOT_SAME_DEVICE; goto out; }

    ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
    e = fs_lookup(&Vcb->V, Dst, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), Hit, (uint16_t *)Buf, &Real);
    ExReleaseResourceLite(&Vcb->Meta);
    if (e && e != HFSP_E_NOTFOUND && e != HFSP_E_INVAL) { Status = HfspStatus(e); goto out; }
    if (!e && Link && Hit->id == Fcb->Info.id) { Status = STATUS_OBJECT_NAME_COLLISION; goto out; }
    Exists = !e && Hit->id != Fcb->Info.id;
    if (Exists) {
        Target = FindFcb(Vcb, Hit);
        if (!Replace) { Status = STATUS_OBJECT_NAME_COLLISION; goto out; }
        if (Hit->kind == HFSP_DIR || Hit->locked || (Target && Target->Handles)) { Status = STATUS_ACCESS_DENIED; goto out; }
        if (Target && Hit->links <= 1) {
            if (!MmFlushImageSection(&Target->Section, MmFlushForDelete)) { Status = STATUS_ACCESS_DENIED; goto out; }
            ExAcquireResourceExclusiveLite(&Target->Main, TRUE);
            Forget(Target);
            CcPurgeCacheSection(&Target->Section, NULL, 0, FALSE);
            ExReleaseResourceLite(&Target->Main);
        }
    }
    {
        UNICODE_STRING Was;
        HfspSplit(&Ccb->Path, &Was);
        HfspMetaEnter(Vcb);
        if (Link) {
            e = Exists ? fs_remove(&Vcb->V, Dst, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR)) : HFSP_OK;
            if (!e) e = fs_link(&Vcb->V, Dir, (const uint16_t *)Was.Buffer, Was.Length / sizeof(WCHAR), Dst,
                                (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR));
        }
        else e = fs_rename(&Vcb->V, Dir, (const uint16_t *)Was.Buffer, Was.Length / sizeof(WCHAR), Dst,
                      (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), Exists);
        /* Nom tel que le disque le garde. */
        RtlCopyMemory(Buf, Base.Buffer, Base.Length);
        Buf[Base.Length / sizeof(WCHAR)] = L'\\';
        if (!e) e = fs_lookup(&Vcb->V, Dst, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), Hit,
                              (uint16_t *)Buf + Base.Length / sizeof(WCHAR) + 1, &Real);
        HfspMetaLeave(Vcb);
    }
    if (e) { Status = e == HFSP_E_INVAL ? STATUS_OBJECT_NAME_INVALID : HfspStatus(e); goto out; }
    if (Target && !Target->Deleted) Target->Info.links--;
    New.Buffer = Buf;
    New.Length = New.MaximumLength = (USHORT)(Base.Length + (Real + 1) * sizeof(WCHAR));
    if (Link) {
        Fcb->Info.links++;
        HfspNotify(Vcb, &New, FILE_NOTIFY_CHANGE_FILE_NAME, Exists ? FILE_ACTION_MODIFIED : FILE_ACTION_ADDED);
        Status = STATUS_SUCCESS;
        goto out;
    }
    Fcb->Info.parent = Dst->id;

    /* Meme nom ouvert plusieurs fois : tous suivent. Le chemin remplace est garde pour l'annonce. */
    OldPath = Ccb->Path;
    for (c = Fcb->Ccbs.Flink; c != &Fcb->Ccbs; c = c->Flink) {
        PHFSP_CCB o = CONTAINING_RECORD(c, HFSP_CCB, Link);
        PWCHAR p;
        if (o->Parent != OldParent || !RtlEqualUnicodeString(&o->Path, &OldPath, FALSE)) continue;
        p = HfspAlloc(New.Length);
        if (!p) continue;               /* chemin perime : seulement pour l'affichage */
        RtlCopyMemory(p, New.Buffer, New.Length);
        if (o != Ccb) HfspFree(o->Path.Buffer);
        o->Path.Buffer = p;
        o->Path.Length = o->Path.MaximumLength = New.Length;
        o->Parent = Dst->id;
    }
    if (Exists) HfspNotify(Vcb, &New, FILE_NOTIFY_CHANGE_FILE_NAME, FILE_ACTION_REMOVED);
    if (OldParent == Dst->id) {
        HfspNotify(Vcb, &OldPath, HfspNameFilter(Fcb), FILE_ACTION_RENAMED_OLD_NAME);
        HfspNotify(Vcb, &New, HfspNameFilter(Fcb), FILE_ACTION_RENAMED_NEW_NAME);
    } else {
        HfspNotify(Vcb, &OldPath, HfspNameFilter(Fcb), FILE_ACTION_REMOVED);
        HfspNotify(Vcb, &New, HfspNameFilter(Fcb), FILE_ACTION_ADDED);
    }
    if (OldPath.Buffer != Ccb->Path.Buffer) HfspFree(OldPath.Buffer);
    Status = STATUS_SUCCESS;
out:
    if (Work) HfspFree(Work);
    if (Buf) HfspFree(Buf);
    return Status;
}

/* Main tenu exclusif. */
static NTSTATUS SetBasic(PHFSP_FCB Fcb, PHFSP_CCB Ccb, PFILE_BASIC_INFORMATION b)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    struct fs_info Old = Fcb->Info;
    uint32_t Mask = 0;
    ULONG Filter = 0;
    int e = HFSP_OK;

    if (b->CreationTime.QuadPart > 0) { Fcb->Info.create = (uint64_t)b->CreationTime.QuadPart; Mask |= HFSP_SET_CREATE; Filter |= FILE_NOTIFY_CHANGE_CREATION; }
    if (b->LastAccessTime.QuadPart > 0) { Fcb->Info.access = (uint64_t)b->LastAccessTime.QuadPart; Mask |= HFSP_SET_ACCESS; }
    if (b->LastWriteTime.QuadPart > 0) {
        Fcb->Info.modify = (uint64_t)b->LastWriteTime.QuadPart;
        Fcb->TimeSet = TRUE;
        Mask |= HFSP_SET_MODIFY; Filter |= FILE_NOTIFY_CHANGE_LAST_WRITE;
    }
    if (b->FileAttributes) {
        if ((b->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && Fcb->Kind != FcbDir) { Fcb->Info = Old; return STATUS_INVALID_PARAMETER; }
        Fcb->Info.locked = Fcb->Kind == FcbFile && (b->FileAttributes & FILE_ATTRIBUTE_READONLY);
        Fcb->Info.invisible = (b->FileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
        /* Un nom en ".x" est deja cache : ne pas l'inscrire en plus. */
        if (Fcb->Info.invisible && !Old.invisible) {
            UNICODE_STRING Leaf;
            HfspSplit(&Ccb->Path, &Leaf);
            if (Leaf.Length && Leaf.Buffer[0] == L'.') Fcb->Info.invisible = 0;
        }
        if (Fcb->Info.locked != Old.locked) Mask |= HFSP_SET_LOCKED;
        if (Fcb->Info.invisible != Old.invisible) Mask |= HFSP_SET_HIDDEN;
        Filter |= FILE_NOTIFY_CHANGE_ATTRIBUTES;
    }
    if (Mask) {
        HfspMetaEnter(Vcb);
        e = fs_set_info(&Vcb->V, &Fcb->Info, Mask);
        HfspMetaLeave(Vcb);
    }
    if (e) { Fcb->Info = Old; return HfspStatus(e); }
    if (Filter) HfspNotify(Vcb, &Ccb->Path, Filter, FILE_ACTION_MODIFIED);
    return STATUS_SUCCESS;
}

NTSTATUS HfspSetInfo(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PVOID Buf = Irp->AssociatedIrp.SystemBuffer;
    ULONG Len = Sp->Parameters.SetFile.Length, Class = (ULONG)Sp->Parameters.SetFile.FileInformationClass;
    PHFSP_FCB Fcb = Fo->FsContext;
    PHFSP_CCB Ccb = Fo->FsContext2;
    BOOLEAN Names = Class == FileRenameInformation || Class == FileLinkInformation || Class == FileDispositionInformation;
    NTSTATUS Status;

    if (!Fcb || !Ccb || Fcb->Kind == FcbVolume) return STATUS_INVALID_PARAMETER;
    if (Class == FilePositionInformation) {
        PFILE_POSITION_INFORMATION p = Buf;
        if (Len < sizeof(*p) || p->CurrentByteOffset.QuadPart < 0) return STATUS_INVALID_PARAMETER;
        if ((Fo->Flags & FO_NO_INTERMEDIATE_BUFFERING) && (p->CurrentByteOffset.LowPart & (Vcb->Sector - 1)))
            return STATUS_INVALID_PARAMETER;
        Fo->CurrentByteOffset = p->CurrentByteOffset;
        return STATUS_SUCCESS;
    }
    if (Class == FileEndOfFileInformation && Sp->Parameters.SetFile.AdvanceOnly)
        return STATUS_SUCCESS;          /* HfspFlushFile s'en charge */
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    if (!Vcb->V.writable) return STATUS_MEDIA_WRITE_PROTECTED;

    if (Names) ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    __try {
        if (Fcb->Deleted) Status = STATUS_FILE_DELETED;
        else switch (Class) {
        case FileBasicInformation:
            Status = Len < sizeof(FILE_BASIC_INFORMATION) ? STATUS_INFO_LENGTH_MISMATCH : SetBasic(Fcb, Ccb, Buf);
            break;
        case FileDispositionInformation:
            if (Len < sizeof(FILE_DISPOSITION_INFORMATION)) Status = STATUS_INFO_LENGTH_MISMATCH;
            else if (((PFILE_DISPOSITION_INFORMATION)Buf)->DeleteFile) Status = HfspMarkDelete(Fcb, Ccb, Fo);
            else { UnmarkDelete(Fcb, Fo); Status = STATUS_SUCCESS; }
            break;
        case FileRenameInformation:
        case FileLinkInformation:
            Status = Rename(Vcb, Sp, Buf, Len, Class == FileLinkInformation);
            break;
        case FileEndOfFileInformation:
        case FileAllocationInformation: {
            LONGLONG Size;
            if (Len < sizeof(LARGE_INTEGER)) { Status = STATUS_INFO_LENGTH_MISMATCH; break; }
            Size = ((PLARGE_INTEGER)Buf)->QuadPart;
            if (Fcb->Kind != FcbFile || Size < 0) Status = STATUS_INVALID_PARAMETER;
            else if (Fcb->Info.kind != HFSP_FILE) Status = STATUS_ACCESS_DENIED;
            else Status = Class == FileEndOfFileInformation ? HfspResize(Fcb, Fo, Size) : HfspSetAllocation(Fcb, Fo, Size);
            if (NT_SUCCESS(Status)) HfspNotify(Vcb, &Ccb->Path, FILE_NOTIFY_CHANGE_SIZE, FILE_ACTION_MODIFIED);
            break;
        }
        default:
            Status = STATUS_INVALID_PARAMETER;  /* Windows se rabat alors sur les anciennes classes */
        }
    } __finally {
        ExReleaseResourceLite(&Fcb->Main);
        if (Names) ExReleaseResourceLite(&Vcb->Lock);
    }
    return Status;
}

/* Nom du volume. */
NTSTATUS HfspSetVolume(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_FS_LABEL_INFORMATION l = Irp->AssociatedIrp.SystemBuffer;
    ULONG Len = Sp->Parameters.SetVolume.Length;
    NTSTATUS Status;
    int e;
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    if (!Vcb->V.writable) return STATUS_MEDIA_WRITE_PROTECTED;
    if ((ULONG)Sp->Parameters.SetVolume.FsInformationClass != FileFsLabelInformation) return STATUS_INVALID_PARAMETER;
    if (Len < sizeof(*l) || l->VolumeLabelLength > Len - FIELD_OFFSET(FILE_FS_LABEL_INFORMATION, VolumeLabel) ||
        l->VolumeLabelLength > MAXIMUM_VOLUME_LABEL_LENGTH || (l->VolumeLabelLength & 1)) return STATUS_INVALID_VOLUME_LABEL;
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    HfspMetaEnter(Vcb);
    e = fs_set_label(&Vcb->V, (const uint16_t *)l->VolumeLabel, l->VolumeLabelLength / sizeof(WCHAR));
    HfspMetaLeave(Vcb);
    Status = e == HFSP_E_INVAL ? STATUS_INVALID_VOLUME_LABEL : HfspStatus(e);
    if (!e) {
        RtlCopyMemory(Vcb->Vpb->VolumeLabel, l->VolumeLabel, l->VolumeLabelLength);
        Vcb->Vpb->VolumeLabelLength = (USHORT)l->VolumeLabelLength;
    }
    ExReleaseResourceLite(&Vcb->Lock);
    return Status;
}
