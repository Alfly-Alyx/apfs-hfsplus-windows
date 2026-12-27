// SPDX-License-Identifier: GPL-2.0-only
/* Contenu des dossiers. */
#include "hfspfs.h"

/* Place du nom et des champs propres a chaque classe ; les 64 premiers octets sont communs. */
typedef struct { ULONG Name, Id; } LAYOUT;

static BOOLEAN GetLayout(ULONG Class, LAYOUT *L)
{
    L->Id = 0;
    switch (Class) {
    case FileDirectoryInformation:       L->Name = FIELD_OFFSET(FILE_DIRECTORY_INFORMATION, FileName); return TRUE;
    case FileFullDirectoryInformation:   L->Name = FIELD_OFFSET(FILE_FULL_DIR_INFORMATION, FileName); return TRUE;
    case FileBothDirectoryInformation:   L->Name = FIELD_OFFSET(FILE_BOTH_DIR_INFORMATION, FileName); return TRUE;
    case FileNamesInformation:           L->Name = FIELD_OFFSET(FILE_NAMES_INFORMATION, FileName); return TRUE;
    case FileIdBothDirectoryInformation: L->Name = FIELD_OFFSET(FILE_ID_BOTH_DIR_INFORMATION, FileName);
                                         L->Id = FIELD_OFFSET(FILE_ID_BOTH_DIR_INFORMATION, FileId); return TRUE;
    case FileIdFullDirectoryInformation: L->Name = FIELD_OFFSET(FILE_ID_FULL_DIR_INFORMATION, FileName);
                                         L->Id = FIELD_OFFSET(FILE_ID_FULL_DIR_INFORMATION, FileId); return TRUE;
    default: return FALSE;
    }
}

static VOID Fill(PHFSP_VCB Vcb, PUCHAR e, ULONG Class, const LAYOUT *L, const struct fs_info *I,
                 const WCHAR *Name, ULONG Chars, ULONG CopyBytes)
{
    RtlZeroMemory(e, L->Name);
    if (Class == FileNamesInformation) {
        ((PFILE_NAMES_INFORMATION)e)->FileNameLength = Chars * sizeof(WCHAR);
    } else {
        PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)e;
        d->CreationTime.QuadPart = (LONGLONG)I->create;
        d->LastAccessTime.QuadPart = (LONGLONG)I->access;
        d->LastWriteTime.QuadPart = (LONGLONG)I->modify;
        d->ChangeTime = d->LastWriteTime;
        if (I->kind != HFSP_DIR) {
            d->EndOfFile.QuadPart = (LONGLONG)I->size;
            d->AllocationSize.QuadPart = (LONGLONG)max(I->alloc, I->size);
        }
        d->FileAttributes = HfspAttributes(I, Name, Chars);
        d->FileNameLength = Chars * sizeof(WCHAR);
        /* Pour un lien, la taille des attributs etendus porte sa nature ; meme place dans toutes ces classes. */
        if (I->link && Class != FileDirectoryInformation) ((PFILE_FULL_DIR_INFORMATION)e)->EaSize = HfspReparseTag(Vcb, I);
        if (L->Id) *(LONGLONG UNALIGNED *)(e + L->Id) = (LONGLONG)HfspFileId(I);
    }
    RtlCopyMemory(e + L->Name, Name, CopyBytes);
}

/* Entree suivante qui correspond au motif. Name : HFSP_NAME_MAX caracteres. */
static NTSTATUS NextEntry(PHFSP_VCB Vcb, PHFSP_FCB Fcb, PHFSP_CCB Ccb, PWCHAR Name, uint16_t *Chars,
                          struct fs_info *Info)
{
    int e;
    if (!Ccb->MatchAll && !FsRtlDoesNameContainWildCards(&Ccb->Pattern)) {
        /* Nom exact, cas de FindFirstFile sur un chemin : une seule recherche. */
        if (Ccb->Dots) return STATUS_NO_MORE_FILES;
        Ccb->Dots = 2;
        if (Ccb->Pattern.Length > HFSP_NAME_MAX * sizeof(WCHAR)) return STATUS_NO_MORE_FILES;
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        e = fs_lookup(&Vcb->V, &Fcb->Info, (const uint16_t *)Ccb->Pattern.Buffer,
                        Ccb->Pattern.Length / sizeof(WCHAR), Info, (uint16_t *)Name, Chars);
        ExReleaseResourceLite(&Vcb->Meta);
        if (!e) HfspOverlay(Vcb, Info);
        return e == HFSP_E_NOTFOUND || e == HFSP_E_INVAL ? STATUS_NO_MORE_FILES : HfspStatus(e);
    }
    for (;;) {
        UNICODE_STRING s;
        if (Ccb->Dots < 2 && !Fcb->Info.root) {
            Name[0] = Name[1] = L'.';
            *Chars = (uint16_t)++Ccb->Dots;
            *Info = Fcb->Info;
            if (Ccb->Dots == 2) Info->id = Fcb->Info.parent;
        } else {
            ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
            e = fs_readdir(&Vcb->V, &Fcb->Info, &Ccb->Pos, (uint16_t *)Name, Chars, Info);
            ExReleaseResourceLite(&Vcb->Meta);
            if (e) return HfspStatus(e);
            HfspOverlay(Vcb, Info);
        }
        if (Ccb->MatchAll) return STATUS_SUCCESS;
        s.Buffer = Name;
        s.Length = s.MaximumLength = (USHORT)(*Chars * sizeof(WCHAR));
        if (FsRtlIsNameInExpression(&Ccb->Pattern, &s, TRUE, NULL)) return STATUS_SUCCESS;
    }
}

static NTSTATUS SetPattern(PHFSP_CCB Ccb, PUNICODE_STRING File)
{
    UNICODE_STRING Up;
    Ccb->HasPattern = TRUE;
    if (!File || !File->Length || (File->Length == sizeof(WCHAR) && File->Buffer[0] == L'*')) {
        Ccb->MatchAll = TRUE;
        return STATUS_SUCCESS;
    }
    Up.Buffer = HfspAlloc(File->Length);
    if (!Up.Buffer) { Ccb->HasPattern = FALSE; return STATUS_INSUFFICIENT_RESOURCES; }
    Up.Length = 0;
    Up.MaximumLength = File->Length;
    /* Un motif doit etre en majuscules pour FsRtlIsNameInExpression ; un nom exact reste
     * tel quel, car un volume HFSX distingue la casse. */
    if (FsRtlDoesNameContainWildCards(File)) (VOID)RtlUpcaseUnicodeString(&Up, File, FALSE);
    else RtlCopyUnicodeString(&Up, File);
    Ccb->Pattern = Up;
    return STATUS_SUCCESS;
}

static NTSTATUS Query(PHFSP_VCB Vcb, PHFSP_FCB Fcb, PHFSP_CCB Ccb, PIRP Irp, PIO_STACK_LOCATION Sp, PWCHAR Name, struct fs_pos *Saved)
{
    ULONG Class = (ULONG)Sp->Parameters.QueryDirectory.FileInformationClass;
    ULONG Len = Sp->Parameters.QueryDirectory.Length, Pos = 0, End = 0, Last = 0, Count = 0;
    BOOLEAN First;
    LAYOUT L;
    PUCHAR Buf;
    NTSTATUS Status;

    if (!GetLayout(Class, &L)) return STATUS_INVALID_INFO_CLASS;
    if (Len < L.Name + sizeof(WCHAR)) return STATUS_INFO_LENGTH_MISMATCH;
    Status = HfspMapUser(Irp, Len, IoWriteAccess, (PVOID *)&Buf);
    if (!NT_SUCCESS(Status)) return Status;

    if (!Ccb->HasPattern) {
        Status = SetPattern(Ccb, (PUNICODE_STRING)Sp->Parameters.QueryDirectory.FileName);
        if (!NT_SUCCESS(Status)) return Status;
    }
    if (Sp->Flags & SL_RESTART_SCAN) {
        Ccb->Dots = 0;
        RtlZeroMemory(&Ccb->Pos, sizeof(Ccb->Pos));
        Ccb->Started = FALSE;
    }
    First = !Ccb->Started;
    Ccb->Started = TRUE;

    for (;;) {
        struct fs_info Info;
        ULONG SavedDots = Ccb->Dots, Bytes;
        uint16_t Chars = 0;

        *Saved = Ccb->Pos;
        Status = NextEntry(Vcb, Fcb, Ccb, Name, &Chars, &Info);
        if (!NT_SUCCESS(Status)) {
            if (Count) { Ccb->Pos = *Saved; Ccb->Dots = SavedDots; Status = STATUS_SUCCESS; }
            else if (Status == STATUS_NO_MORE_FILES && First) Status = STATUS_NO_SUCH_FILE;
            break;
        }
        Bytes = Chars * (ULONG)sizeof(WCHAR);
        if (Pos >= Len || Len - Pos < L.Name + Bytes) {
            if (Count) {                /* pour l'appel suivant */
                Ccb->Pos = *Saved;
                Ccb->Dots = SavedDots;
                Status = STATUS_SUCCESS;
            } else {                    /* meme seule elle ne tient pas : nom tronque */
                Bytes = (Len - L.Name) & ~1u;
                Fill(Vcb, Buf, Class, &L, &Info, Name, Chars, Bytes);
                End = L.Name + Bytes;
                Status = STATUS_BUFFER_OVERFLOW;
            }
            break;
        }
        Fill(Vcb, Buf + Pos, Class, &L, &Info, Name, Chars, Bytes);
        if (Count) *(PULONG)(Buf + Last) = Pos - Last;
        Last = Pos;
        End = Pos + L.Name + Bytes;
        Pos = (End + 7) & ~7u;
        Count++;
        if (Sp->Flags & SL_RETURN_SINGLE_ENTRY) break;
    }
    Irp->IoStatus.Information = End;
    return Status;
}

NTSTATUS HfspDirectory(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx)
{
    PHFSP_FCB Fcb = Sp->FileObject->FsContext;
    PHFSP_CCB Ccb = Sp->FileObject->FsContext2;
    NTSTATUS Status;
    PWCHAR Name;

    if (!Fcb || !Ccb || Fcb->Kind != FcbDir) return STATUS_INVALID_PARAMETER;
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;

    if (Sp->MinorFunction == IRP_MN_NOTIFY_CHANGE_DIRECTORY) {
        ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
        __try {
            FsRtlNotifyFullChangeDirectory(Vcb->NotifySync, &Vcb->NotifyList, Ccb, (PSTRING)&Ccb->Path,
                                           (Sp->Flags & SL_WATCH_TREE) != 0, FALSE,
                                           Sp->Parameters.NotifyDirectory.CompletionFilter, Irp, NULL, NULL);
        } __finally {
            ExReleaseResourceLite(&Vcb->Lock);
        }
        Ctx->Result = STATUS_PENDING;
        return HFSP_OWNED;
    }
    if (Sp->MinorFunction != IRP_MN_QUERY_DIRECTORY) return STATUS_INVALID_DEVICE_REQUEST;

    Name = HfspAlloc(sizeof(struct fs_pos) + HFSP_NAME_MAX * sizeof(WCHAR));
    if (!Name) return STATUS_INSUFFICIENT_RESOURCES;
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    __try {
        Status = Query(Vcb, Fcb, Ccb, Irp, Sp, (PWCHAR)((PUCHAR)Name + sizeof(struct fs_pos)), (struct fs_pos *)Name);
    } __finally {
        ExReleaseResourceLite(&Fcb->Main);
        ExReleaseResourceLite(&Vcb->Lock);
        HfspFree(Name);
    }
    return Status;
}
