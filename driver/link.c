// SPDX-License-Identifier: GPL-2.0-only
/*
 * Liens symboliques et jonctions.
 *
 * Windows suit lui-meme les liens : l'ouverture rend STATUS_REPARSE avec la cible, comme NTFS. Un lien
 * fait sur un Mac se lit comme un lien symbolique relatif au volume. Un lien fait ici vers ce volume
 * est un vrai lien pour le Mac ; vers un autre volume, il est garde sans pouvoir y etre suivi.
 * Un alias du Finder dont la cible est dans le meme volume se suit de meme, sans jamais etre modifie.
 */
#include "hfspfs.h"

#define BUFFER_MAX (sizeof(REPARSE_DATA_BUFFER) + 4 * FS_LINK_MAX * sizeof(WCHAR))
#define HEADER     FIELD_OFFSET(REPARSE_DATA_BUFFER, GenericReparseBuffer)
#define RELATIVE   1u              /* SYMLINK_FLAG_RELATIVE */

/* Tampon de cible, a liberer par ExFreePool (Windows le fait apres STATUS_REPARSE). *Bytes : sa taille utile. */
static NTSTATUS Build(PHFSP_VCB Vcb, const struct fs_info *Info, USHORT Rest, PREPARSE_DATA_BUFFER *Out, PULONG Bytes)
{
    PREPARSE_DATA_BUFFER b;
    PWCHAR Target = HfspAlloc(FS_LINK_MAX * sizeof(WCHAR)), Path;
    uint32_t n = 0, Skip;
    int Form, e;
    if (!Target) return STATUS_INSUFFICIENT_RESOURCES;
    ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
    e = fs_read_link(&Vcb->V, Info, (uint16_t *)Target, &n, &Form);
    ExReleaseResourceLite(&Vcb->Meta);
    if (e) { HfspFree(Target); return HfspStatus(e); }
    /* La barre finale note un dossier ; elle ne reste que derriere "C:" ou "Volume{...}". */
    if (n > 1 && Target[n - 1] == L'\\' && Target[n - 2] != L':' && Target[n - 2] != L'}') n--;
    b = ExAllocatePoolWithTag(PagedPool, BUFFER_MAX, HFSP_TAG);
    if (!b) { HfspFree(Target); return STATUS_INSUFFICIENT_RESOURCES; }
    RtlZeroMemory(b, BUFFER_MAX);
    Skip = Form == FS_TO_HERE || n < 4 ? 0 : 4;     /* nom a montrer : sans "\??\" */
    if (Form == FS_TO_JUNCTION) {
        b->ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
        b->MountPointReparseBuffer.SubstituteNameLength = (USHORT)(n * sizeof(WCHAR));
        b->MountPointReparseBuffer.PrintNameOffset = (USHORT)((n + 1) * sizeof(WCHAR));
        b->MountPointReparseBuffer.PrintNameLength = (USHORT)((n - Skip) * sizeof(WCHAR));
        Path = b->MountPointReparseBuffer.PathBuffer;
    } else {
        b->ReparseTag = IO_REPARSE_TAG_SYMLINK;
        b->SymbolicLinkReparseBuffer.SubstituteNameLength = (USHORT)(n * sizeof(WCHAR));
        b->SymbolicLinkReparseBuffer.PrintNameOffset = (USHORT)((n + 1) * sizeof(WCHAR));
        b->SymbolicLinkReparseBuffer.PrintNameLength = (USHORT)((n - Skip) * sizeof(WCHAR));
        b->SymbolicLinkReparseBuffer.Flags = Form == FS_TO_HERE ? RELATIVE : 0;
        Path = b->SymbolicLinkReparseBuffer.PathBuffer;
    }
    RtlCopyMemory(Path, Target, n * sizeof(WCHAR));
    RtlCopyMemory(Path + n + 1, Target + Skip, (n - Skip) * sizeof(WCHAR));
    *Bytes = (ULONG)((PUCHAR)(Path + n + 1 + n - Skip + 1) - (PUCHAR)b);
    b->ReparseDataLength = (USHORT)(*Bytes - HEADER);
    b->Reserved = Rest;
    HfspFree(Target);
    *Out = b;
    return STATUS_SUCCESS;
}

/* Le chemin demande traverse ce lien. Rest : octets du chemin qui suivent son nom. */
NTSTATUS HfspFollow(PHFSP_VCB Vcb, PIRP Irp, const struct fs_info *Info, USHORT Rest)
{
    PREPARSE_DATA_BUFFER b;
    ULONG Bytes;
    NTSTATUS Status = Build(Vcb, Info, Rest, &b, &Bytes);
    if (!NT_SUCCESS(Status)) return Status;
    Irp->IoStatus.Information = b->ReparseTag;
    Irp->Tail.Overlay.AuxiliaryBuffer = (PVOID)b;
    return STATUS_REPARSE;
}

ULONG HfspReparseTag(PHFSP_VCB Vcb, const struct fs_info *Info)
{
    PREPARSE_DATA_BUFFER b;
    ULONG Bytes, Tag = 0;
    if (Info->link && NT_SUCCESS(Build(Vcb, Info, 0, &b, &Bytes))) { Tag = b->ReparseTag; ExFreePool(b); }
    return Tag;
}

static NTSTATUS Get(PHFSP_VCB Vcb, PHFSP_FCB Fcb, PIRP Irp, ULONG Room)
{
    PREPARSE_DATA_BUFFER b;
    ULONG Bytes;
    NTSTATUS Status;
    if (!Fcb->Info.link) return STATUS_NOT_A_REPARSE_POINT;
    if (Room < HEADER) return STATUS_BUFFER_TOO_SMALL;
    Status = Build(Vcb, &Fcb->Info, 0, &b, &Bytes);
    if (!NT_SUCCESS(Status)) return Status;
    if (Bytes > Room) { Bytes = Room; Status = STATUS_BUFFER_OVERFLOW; }
    RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, b, Bytes);
    Irp->IoStatus.Information = Bytes;
    ExFreePool(b);
    return Status;
}

/* "\??\X:\..." designe-t-il ce volume ? *Skip : octets a oter pour ne garder que "\...". */
static BOOLEAN IsHere(PHFSP_VCB Vcb, PCUNICODE_STRING Path, PUSHORT Skip)
{
    OBJECT_ATTRIBUTES Oa;
    UNICODE_STRING Dev = *Path, To;
    POBJECT_NAME_INFORMATION Mine;
    HANDLE Link;
    ULONG i = 4, n = Path->Length / sizeof(WCHAR), Got;
    BOOLEAN Same = FALSE;
    PWCHAR Buf;
    while (i < n && Path->Buffer[i] != L'\\') i++;
    if (i >= n) return FALSE;
    Dev.Length = Dev.MaximumLength = (USHORT)(i * sizeof(WCHAR));
    Buf = HfspAlloc(1024);
    if (!Buf) return FALSE;
    To.Buffer = Buf; To.Length = 0; To.MaximumLength = 512;
    Mine = (POBJECT_NAME_INFORMATION)((PUCHAR)Buf + 512);
    InitializeObjectAttributes(&Oa, &Dev, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenSymbolicLinkObject(&Link, SYMBOLIC_LINK_QUERY, &Oa))) {
        if (NT_SUCCESS(ZwQuerySymbolicLinkObject(Link, &To, NULL)) &&
            NT_SUCCESS(ObQueryNameString(Vcb->Real, Mine, 512, &Got)))
            Same = RtlEqualUnicodeString(&To, &Mine->Name, TRUE);
        ZwClose(Link);
    }
    HfspFree(Buf);
    *Skip = Dev.Length;
    return Same;
}

/* L'element ouvert vient d'etre remplace par un autre du meme nom. Vcb.Lock et Main tenus exclusifs. */
static VOID Replaced(PHFSP_FCB Fcb, const struct fs_info *New, PHFSP_CCB Ccb)
{
    PHFSP_VCB Vcb = Fcb->Vcb;
    ExAcquireResourceExclusiveLite(&Fcb->Paging, TRUE);
    fs_map_free(&Vcb->V, &Fcb->Map);
    RtlZeroMemory(&Fcb->Map, sizeof(Fcb->Map));
    Fcb->MapStale = FALSE;
    Fcb->Info = *New;
    Fcb->Kind = New->kind == HFSP_DIR ? FcbDir : FcbFile;
    Fcb->OwnFrom = Fcb->OwnTo = 0;
    Fcb->Header.FileSize.QuadPart = Fcb->Header.ValidDataLength.QuadPart = Fcb->Header.AllocationSize.QuadPart = 0;
    ExReleaseResourceLite(&Fcb->Paging);
    InterlockedExchange(&Fcb->Dirty, 0);
    HfspNotify(Vcb, &Ccb->Path, FILE_NOTIFY_CHANGE_ATTRIBUTES, FILE_ACTION_MODIFIED);
}

/* Vcb.Lock et Main tenus exclusifs. In : tampon de l'appelant, deja verifie ; NULL pour retirer le lien. */
static NTSTATUS Change(PHFSP_VCB Vcb, PHFSP_FCB Fcb, PHFSP_CCB Ccb, PREPARSE_DATA_BUFFER In, PUNICODE_STRING Path, int Form)
{
    struct fs_info *Work = HfspAlloc(2 * sizeof(*Work));
    UNICODE_STRING Leaf;
    int IsDir = Fcb->Kind == FcbDir || Fcb->Info.link == FS_LINK_DIR, e;
    if (!Work) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Work, sizeof(*Work));
    Work->id = Ccb->Parent; Work->vol = Fcb->Info.vol; Work->kind = HFSP_DIR;
    HfspSplit(&Ccb->Path, &Leaf);
    HfspMetaEnter(Vcb);
    if (In) e = fs_make_link(&Vcb->V, Work, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), IsDir,
                             (const uint16_t *)Path->Buffer, Path->Length / sizeof(WCHAR), Form, Work + 1);
    else e = fs_drop_link(&Vcb->V, Work, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), IsDir, Work + 1);
    HfspMetaLeave(Vcb);
    if (!e) Replaced(Fcb, Work + 1, Ccb);
    HfspFree(Work);
    return HfspStatus(e);
}

/* Lit le tampon de FSCTL_SET_REPARSE_POINT. */
static NTSTATUS Parse(PHFSP_VCB Vcb, PREPARSE_DATA_BUFFER b, ULONG Len, PUNICODE_STRING Path, int *Form)
{
    ULONG Off, n, Base;
    USHORT Skip;
    if (Len < HEADER || b->ReparseDataLength != Len - HEADER) return STATUS_IO_REPARSE_DATA_INVALID;
    if (b->ReparseTag == IO_REPARSE_TAG_SYMLINK) {
        Base = FIELD_OFFSET(REPARSE_DATA_BUFFER, SymbolicLinkReparseBuffer.PathBuffer);
        if (Len < Base) return STATUS_IO_REPARSE_DATA_INVALID;
        Off = b->SymbolicLinkReparseBuffer.SubstituteNameOffset; n = b->SymbolicLinkReparseBuffer.SubstituteNameLength;
        *Form = b->SymbolicLinkReparseBuffer.Flags & RELATIVE ? FS_TO_HERE : FS_TO_LINK;
    } else if (b->ReparseTag == IO_REPARSE_TAG_MOUNT_POINT) {
        Base = FIELD_OFFSET(REPARSE_DATA_BUFFER, MountPointReparseBuffer.PathBuffer);
        if (Len < Base) return STATUS_IO_REPARSE_DATA_INVALID;
        Off = b->MountPointReparseBuffer.SubstituteNameOffset; n = b->MountPointReparseBuffer.SubstituteNameLength;
        *Form = FS_TO_JUNCTION;
    } else return STATUS_IO_REPARSE_TAG_NOT_HANDLED;
    if (!n || (Off | n) & 1 || Off > Len - Base || n > Len - Base - Off) return STATUS_IO_REPARSE_DATA_INVALID;
    Path->Buffer = (PWCHAR)((PUCHAR)b + Base + Off);
    Path->Length = Path->MaximumLength = (USHORT)n;
    if (*Form == FS_TO_HERE) return STATUS_SUCCESS;
    if (n < 5 * sizeof(WCHAR) || !RtlEqualMemory(Path->Buffer, L"\\??\\", 4 * sizeof(WCHAR))) return STATUS_IO_REPARSE_DATA_INVALID;
    if (!Vcb->V.root.vol && Vcb->V.type == FS_APFS) return STATUS_SUCCESS;  /* plusieurs volumes sous une lettre : garder tel quel */
    if (IsHere(Vcb, Path, &Skip)) {
        Path->Buffer += Skip / sizeof(WCHAR);
        Path->Length -= Skip;
        *Form = FS_TO_HERE;
    }
    return STATUS_SUCCESS;
}

/* FSCTL_GET_, SET_ et DELETE_REPARSE_POINT. */
NTSTATUS HfspReparse(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_FCB Fcb = Fo->FsContext;
    PHFSP_CCB Ccb = Fo->FsContext2;
    ULONG Code = Sp->Parameters.FileSystemControl.FsControlCode, Len = Sp->Parameters.FileSystemControl.InputBufferLength;
    PREPARSE_DATA_BUFFER In = Irp->AssociatedIrp.SystemBuffer;
    UNICODE_STRING Path;
    int Form = 0;
    NTSTATUS Status;

    if (!Ccb || Fcb->Kind == FcbVolume) return STATUS_INVALID_PARAMETER;
    if (Code == FSCTL_SET_REPARSE_POINT) {
        if (!In) return STATUS_INVALID_PARAMETER;
        Status = Parse(Vcb, In, Len, &Path, &Form);
        if (!NT_SUCCESS(Status)) return Status;
    }
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    __try {
        if (Vcb->Dead) Status = STATUS_VOLUME_DISMOUNTED;
        else if (Fcb->Deleted || Fcb->DeletePending) Status = STATUS_DELETE_PENDING;
        else if (Code == FSCTL_GET_REPARSE_POINT)
            Status = In ? Get(Vcb, Fcb, Irp, Sp->Parameters.FileSystemControl.OutputBufferLength) : STATUS_BUFFER_TOO_SMALL;
        else if (!fs_can_write(&Vcb->V, &Fcb->Info)) Status = STATUS_MEDIA_WRITE_PROTECTED;
        else if (!Ccb->MayChange) Status = STATUS_ACCESS_DENIED;
        /* Alias du Finder et fichier compresse gardent leur contenu : ils ne deviennent pas un autre lien. */
        else if (fs_is_top(&Vcb->V, &Fcb->Info) || Fcb->Info.alias || Fcb->Info.compressed) Status = STATUS_ACCESS_DENIED;
        else if (Code == FSCTL_DELETE_REPARSE_POINT) {
            if (!Fcb->Info.link) Status = STATUS_NOT_A_REPARSE_POINT;
            else if (!In || Len < HEADER) Status = STATUS_IO_REPARSE_DATA_INVALID;
            else Status = Change(Vcb, Fcb, Ccb, NULL, NULL, 0);
        }
        /* Le contenu serait perdu : seuls un dossier vide et un fichier vide deviennent un lien. */
        else if (Fcb->Kind == FcbFile && (Fcb->Header.FileSize.QuadPart || Fcb->Section.DataSectionObject ||
                                          (Fcb->Info.kind != HFSP_FILE && !Fcb->Info.link)))
            Status = STATUS_INVALID_PARAMETER;
        else Status = Change(Vcb, Fcb, Ccb, In, &Path, Form);
    } __finally {
        ExReleaseResourceLite(&Fcb->Main);
        ExReleaseResourceLite(&Vcb->Lock);
    }
    return Status;
}
