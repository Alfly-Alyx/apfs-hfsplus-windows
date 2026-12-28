// SPDX-License-Identifier: GPL-2.0-only
/* Ouverture, cleanup et fermeture. */
#include "hfspfs.h"

#define WRITE_BITS (FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | \
                    FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE)
#define PATH_MAX_CHARS 32767

static VOID FreeFcb(PHFSP_FCB Fcb)
{
    if (Fcb->Link.Flink) RemoveEntryList(&Fcb->Link);
    FsRtlTeardownPerStreamContexts(&Fcb->Header);
    FsRtlUninitializeFileLock(&Fcb->Locks);
    fs_map_free(&Fcb->Vcb->V, &Fcb->Map);
    fs_pack_close(&Fcb->Vcb->V, Fcb->Pack);
    if (Fcb->DelPath.Buffer) HfspFree(Fcb->DelPath.Buffer);
    ExDeleteResourceLite(&Fcb->Main);
    ExDeleteResourceLite(&Fcb->Paging);
    ExDeleteResourceLite(&Fcb->Extend);
    HfspFree(Fcb);
}

/* Vcb.Lock tenu exclusif. Un fichier a valider reste en memoire jusqu'a HfspFlushVolume, un fichier a compresser jusqu'a son tour. */
VOID HfspDerefFcb(PHFSP_FCB Fcb)
{
    if (--Fcb->Refs == 0 && ((!Fcb->Dirty && !Fcb->PressDue) || Fcb->Vcb->Dead)) FreeFcb(Fcb);
}

static VOID FreeCcb(PHFSP_CCB Ccb)
{
    if (Ccb->Path.Buffer) HfspFree(Ccb->Path.Buffer);
    if (Ccb->Pattern.Buffer) HfspFree(Ccb->Pattern.Buffer);
    HfspFree(Ccb);
}

/* Rend un FCB avec une reference de plus. Vcb.Lock tenu exclusif. */
static NTSTATUS GetFcb(PHFSP_VCB Vcb, FCB_KIND Kind, const struct fs_info *Info, PHFSP_FCB *Out)
{
    PLIST_ENTRY l;
    PHFSP_FCB Fcb;

    for (l = Vcb->Fcbs.Flink; l != &Vcb->Fcbs; l = l->Flink) {
        Fcb = CONTAINING_RECORD(l, HFSP_FCB, Link);
        if (Fcb->Kind == Kind && (Kind == FcbVolume || (!Fcb->Deleted && Fcb->Info.id == Info->id && Fcb->Info.vol == Info->vol))) {
            Fcb->Refs++;
            *Out = Fcb;
            return STATUS_SUCCESS;
        }
    }
    Fcb = HfspAlloc(sizeof(*Fcb));
    if (!Fcb) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Fcb, sizeof(*Fcb));
    Fcb->Vcb = Vcb;
    Fcb->Kind = Kind;
    Fcb->Refs = 1;
    if (Info) Fcb->Info = *Info;
    InitializeListHead(&Fcb->Ccbs);
    ExInitializeResourceLite(&Fcb->Main);
    ExInitializeResourceLite(&Fcb->Paging);
    ExInitializeResourceLite(&Fcb->Extend);
    ExInitializeFastMutex(&Fcb->HeaderMutex);
    FsRtlSetupAdvancedHeader(&Fcb->Header, &Fcb->HeaderMutex);
    FsRtlInitializeFileLock(&Fcb->Locks, NULL, NULL);
    Fcb->Header.NodeTypeCode = FCB_TYPE;
    Fcb->Header.NodeByteSize = sizeof(*Fcb);
    Fcb->Header.Resource = &Fcb->Main;
    Fcb->Header.PagingIoResource = &Fcb->Paging;
    Fcb->Header.IsFastIoPossible = FastIoIsNotPossible;
    if (Kind == FcbFile) {
        if ((Info->size || (Vcb->V.writable && Info->alloc)) && !Info->compressed) {
            int e;
            ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
            e = fs_map_file(&Vcb->V, Info, &Fcb->Map);
            ExReleaseResourceLite(&Vcb->Meta);
            if (e) { FreeFcb(Fcb); return HfspStatus(e); }
        }
        Fcb->Header.FileSize.QuadPart = (LONGLONG)Info->size;
        Fcb->Header.ValidDataLength.QuadPart = (LONGLONG)Info->size;
        Fcb->Header.AllocationSize.QuadPart =
            (LONGLONG)max(Info->alloc, Info->size);
        HfspFastIo(Fcb);
    } else if (Kind == FcbVolume) {
        Fcb->Header.FileSize.QuadPart = Fcb->Header.ValidDataLength.QuadPart =
            Fcb->Header.AllocationSize.QuadPart = (LONGLONG)Vcb->Size;
    }
    InsertTailList(&Vcb->Fcbs, &Fcb->Link);
    *Out = Fcb;
    return STATUS_SUCCESS;
}

/* Suit Name depuis Base ("\..." deja resolu, vide si racine) et rend le chemin reel.
 * STATUS_REPARSE : un lien est sur le chemin (en dernier, seulement si Follow) ; Info est ce lien et *At la
 * position qui suit son nom.
 * *LastMissing : seul le dernier element manque ; Info est alors son dossier et Path le chemin a creer. */
static NTSTATUS Walk(PHFSP_VCB Vcb, PUNICODE_STRING Base, const struct fs_info *Start, PUNICODE_STRING Name,
                     struct fs_info *Info, PUNICODE_STRING Path, PBOOLEAN LastMissing, BOOLEAN Follow, PULONG At)
{
    ULONG i = 0, n = Name->Length / sizeof(WCHAR), Out = 0, b;
    PWCHAR Buf;
    struct fs_info Dir;
    int e = HFSP_OK;

    *LastMissing = FALSE;
    *At = 0;
    Buf = HfspAlloc((PATH_MAX_CHARS + 1) * sizeof(WCHAR));
    if (!Buf) return STATUS_INSUFFICIENT_RESOURCES;
    if (Base && Base->Length > sizeof(WCHAR)) {     /* une base "\" n'apporte rien */
        RtlCopyMemory(Buf, Base->Buffer, Base->Length);
        Out = Base->Length / sizeof(WCHAR);
    }
    *Info = *Start;
    ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
    while (!e) {
        uint16_t RealLen = 0;
        while (i < n && Name->Buffer[i] == L'\\') i++;
        if (i >= n) break;
        for (b = i; i < n && Name->Buffer[i] != L'\\'; i++) {}
        if (i - b > HFSP_NAME_MAX) { e = HFSP_E_INVAL; break; }
        if (Out + 1 + HFSP_NAME_MAX > PATH_MAX_CHARS) { e = HFSP_E_INVAL; break; }
        if (Info->kind != HFSP_DIR) { e = HFSP_E_NOTFOUND; break; }
        Buf[Out++] = L'\\';
        Dir = *Info;
        e = fs_lookup(&Vcb->V, &Dir, (const uint16_t *)Name->Buffer + b, i - b, Info,
                        (uint16_t *)Buf + Out, &RealLen);
        Out += RealLen;
        if (!e && Info->link) {
            for (b = i; b < n && Name->Buffer[b] == L'\\'; b++) {}
            if (b < n || Follow) { *At = i; break; }
        }
        if (e == HFSP_E_NOTFOUND) {
            RealLen = 0;
            while (i < n && Name->Buffer[i] == L'\\') i++;
            *LastMissing = i >= n;
        }
    }
    ExReleaseResourceLite(&Vcb->Meta);
    if (*At) { HfspFree(Buf); return STATUS_REPARSE; }
    if (e == HFSP_E_NOTFOUND && *LastMissing) {
        while (n && Name->Buffer[n - 1] == L'\\') n--;
        for (b = n; b && Name->Buffer[b - 1] != L'\\'; b--) {}
        RtlCopyMemory(Buf + Out, Name->Buffer + b, (n - b) * sizeof(WCHAR));
        Out += n - b;
        *Info = Dir;
    }
    if (!e || *LastMissing) {
        if (!Out) Buf[Out++] = L'\\';
        Path->Buffer = HfspAlloc(Out * sizeof(WCHAR));
        if (Path->Buffer) {
            RtlCopyMemory(Path->Buffer, Buf, Out * sizeof(WCHAR));
            Path->Length = Path->MaximumLength = (USHORT)(Out * sizeof(WCHAR));
        } else {
            e = HFSP_E_NOMEM;
            *LastMissing = FALSE;
        }
    }
    HfspFree(Buf);
    if (e == HFSP_E_NOTFOUND) return *LastMissing ? STATUS_OBJECT_NAME_NOT_FOUND : STATUS_OBJECT_PATH_NOT_FOUND;
    if (e == HFSP_E_INVAL) return STATUS_OBJECT_NAME_INVALID;
    return HfspStatus(e);
}

/* Retire "::$DATA" et refuse les noms qu'aucun fichier ne peut porter. */
NTSTATUS HfspCheckName(PUNICODE_STRING Name)
{
    static const UNICODE_STRING Data = RTL_CONSTANT_STRING(L"::$DATA");
    ULONG i;
    if (Name->Length >= Data.Length) {
        UNICODE_STRING Tail;
        Tail.Length = Tail.MaximumLength = Data.Length;
        Tail.Buffer = Name->Buffer + (Name->Length - Data.Length) / sizeof(WCHAR);
        if (RtlEqualUnicodeString(&Tail, &Data, TRUE)) Name->Length -= Data.Length;
    }
    for (i = 0; i < Name->Length / sizeof(WCHAR); i++) {
        WCHAR c = Name->Buffer[i];
        if (c < 32 || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' ||
            c == L'|' || c == L'/')
            return STATUS_OBJECT_NAME_INVALID;
    }
    return STATUS_SUCCESS;
}

/* Attributs demandes a la creation. */
static NTSTATUS NewAttributes(PHFSP_VCB Vcb, struct fs_info *Info, PUNICODE_STRING Path, ULONG Attributes)
{
    UNICODE_STRING Leaf;
    int e;
    HfspSplit(Path, &Leaf);
    Info->locked = Info->kind != HFSP_DIR && (Attributes & FILE_ATTRIBUTE_READONLY);
    Info->invisible = (Attributes & FILE_ATTRIBUTE_HIDDEN) && Leaf.Length && Leaf.Buffer[0] != L'.';
    if (!Info->locked && !Info->invisible) return STATUS_SUCCESS;
    HfspMetaEnter(Vcb);
    e = fs_set_info(&Vcb->V, Info, HFSP_SET_LOCKED | HFSP_SET_HIDDEN);
    HfspMetaLeave(Vcb);
    return HfspStatus(e);
}

/* Cree le dernier element de Path dans le dossier *Info, qui devient le nouvel element. */
static NTSTATUS MakeNew(PHFSP_VCB Vcb, PIO_STACK_LOCATION Sp, struct fs_info *Info, PUNICODE_STRING Path, BOOLEAN IsDir)
{
    BOOLEAN Press = Info->marked && !(Sp->Parameters.Create.Options & FILE_NO_COMPRESSION);
    struct fs_info Dir = *Info;
    UNICODE_STRING Leaf;
    int e;
    if (!Vcb->V.writable) return STATUS_MEDIA_WRITE_PROTECTED;
    HfspSplit(Path, &Leaf);
    if (HfspDotName(&Leaf)) return STATUS_OBJECT_NAME_INVALID;
    HfspMetaEnter(Vcb);
    e = fs_create(&Vcb->V, &Dir, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), IsDir, Info);
    /* Dans un dossier marque : un sous-dossier l'est aussi ; un fichier sera compresse a sa fermeture. */
    if (!e && Press && IsDir) (VOID)fs_mark(&Vcb->V, Info, FS_MARK_WANTED);
    HfspMetaLeave(Vcb);
    if (!e && Press) Info->marked = FS_MARK_WANTED;
    if (e == HFSP_E_INVAL) return STATUS_OBJECT_NAME_INVALID;
    if (e) return HfspStatus(e);
    return NewAttributes(Vcb, Info, Path, Sp->Parameters.Create.FileAttributes);
}

/* Premiere etape d'un renommage : ouvrir le dossier d'arrivee, et dire si le nom y existe. */
static NTSTATUS OpenTarget(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp, PHFSP_CCB RelCcb, PUNICODE_STRING Name)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    UNICODE_STRING Up = *Name, Leaf;
    struct fs_info *Info;
    BOOLEAN Missing;
    PHFSP_FCB Fcb = NULL;
    PHFSP_CCB Ccb;
    PWCHAR Real;
    uint16_t n;
    ULONG At;
    NTSTATUS Status;
    int e;

    while (Up.Length && Up.Buffer[Up.Length / sizeof(WCHAR) - 1] == L'\\') Up.Length -= sizeof(WCHAR);
    HfspSplit(&Up, &Leaf);
    if (!Leaf.Length || Leaf.Length > HFSP_NAME_MAX * sizeof(WCHAR) || HfspDotName(&Leaf)) return STATUS_OBJECT_NAME_INVALID;
    Up.Length = (USHORT)((PUCHAR)Leaf.Buffer - (PUCHAR)Up.Buffer);
    Ccb = HfspAlloc(sizeof(*Ccb));
    Info = HfspAlloc(2 * sizeof(*Info));
    Real = HfspAlloc(HFSP_NAME_MAX * sizeof(WCHAR));
    Status = STATUS_INSUFFICIENT_RESOURCES;
    if (Ccb) RtlZeroMemory(Ccb, sizeof(*Ccb));
    if (Ccb && Info && Real) {
        Status = Walk(Vcb, RelCcb ? &RelCcb->Path : NULL, RelCcb ? &RelCcb->Fcb->Info : &Vcb->V.root, &Up, Info, &Ccb->Path, &Missing, TRUE, &At);
        if (Status == STATUS_REPARSE) {
            Status = HfspFollow(Vcb, Irp, Info, (USHORT)(Fo->FileName.Length - At * sizeof(WCHAR)));
            HfspFree(Real); HfspFree(Info); FreeCcb(Ccb);
            return Status;
        }
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND) Status = STATUS_OBJECT_PATH_NOT_FOUND;
        if (NT_SUCCESS(Status) && Info->kind != HFSP_DIR) Status = STATUS_OBJECT_PATH_NOT_FOUND;
    }
    if (NT_SUCCESS(Status)) {
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        e = fs_lookup(&Vcb->V, Info, (const uint16_t *)Leaf.Buffer, Leaf.Length / sizeof(WCHAR), Info + 1, (uint16_t *)Real, &n);
        ExReleaseResourceLite(&Vcb->Meta);
        if (e && e != HFSP_E_NOTFOUND && e != HFSP_E_INVAL) Status = HfspStatus(e);
        else Irp->IoStatus.Information = e ? FILE_DOES_NOT_EXIST : FILE_EXISTS;
    }
    if (NT_SUCCESS(Status)) Status = GetFcb(Vcb, FcbDir, Info, &Fcb);
    if (NT_SUCCESS(Status)) {
        ACCESS_MASK Access = Sp->Parameters.Create.SecurityContext->DesiredAccess;
        if (Fcb->DeletePending) Status = STATUS_DELETE_PENDING;
        else if (Fcb->Share.OpenCount) Status = IoCheckShareAccess(Access, Sp->Parameters.Create.ShareAccess, Fo, &Fcb->Share, TRUE);
        else IoSetShareAccess(Access, Sp->Parameters.Create.ShareAccess, Fo, &Fcb->Share);
        if (!NT_SUCCESS(Status)) HfspDerefFcb(Fcb);
    }
    if (Real) HfspFree(Real);
    if (NT_SUCCESS(Status)) {
        Ccb->Fcb = Fcb;
        Ccb->Parent = Info->parent;
        InsertTailList(&Fcb->Ccbs, &Ccb->Link);
        Fcb->Handles++;
        Vcb->Refs++;
        Vcb->Handles++;
        Fo->FsContext = Fcb;
        Fo->FsContext2 = Ccb;
        Fo->SectionObjectPointer = &Fcb->Section;
        Fo->Vpb = Vcb->Vpb;
        /* Le renommage lira ici le nouveau nom, sans son chemin. */
        n = Leaf.Length;
        RtlMoveMemory(Fo->FileName.Buffer, Leaf.Buffer, n);
        Fo->FileName.Length = n;
    } else if (Ccb) FreeCcb(Ccb);
    if (Info) HfspFree(Info);
    return Status;
}

static NTSTATUS OpenLocked(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject, Rel = Fo->RelatedFileObject;
    PHFSP_FCB RelFcb = Rel ? Rel->FsContext : NULL, Fcb = NULL;
    PHFSP_CCB RelCcb = Rel ? Rel->FsContext2 : NULL, Ccb;
    ULONG Options = Sp->Parameters.Create.Options & FILE_VALID_OPTION_FLAGS;
    ULONG Disp = Sp->Parameters.Create.Options >> 24;
    ACCESS_MASK Access = Sp->Parameters.Create.SecurityContext->DesiredAccess;
    UNICODE_STRING Name = Fo->FileName;
    struct fs_info Info;
    BOOLEAN Trailing = FALSE, Volume, LastMissing = FALSE, Created = FALSE, Overwrite;
    FCB_KIND Kind;
    ULONG At;
    NTSTATUS Status;

    if (Access & MAXIMUM_ALLOWED)
        Access = (Access & ~(ULONG)MAXIMUM_ALLOWED) | FILE_GENERIC_READ | FILE_EXECUTE;
    if (Vcb->LockFile) return STATUS_ACCESS_DENIED;
    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    if (Options & FILE_OPEN_BY_FILE_ID) return STATUS_NOT_SUPPORTED;
    if (Sp->Flags & SL_OPEN_PAGING_FILE) return STATUS_ACCESS_DENIED;
    if (Name.Length & 1) return STATUS_OBJECT_NAME_INVALID;
    if (Rel && (!RelFcb || !RelCcb)) return STATUS_INVALID_PARAMETER;

    Volume = !Name.Length && (!Rel || RelFcb->Kind == FcbVolume);
    if (!Volume) {
        if (Rel) {
            if (RelFcb->Kind == FcbVolume) return STATUS_INVALID_PARAMETER;
            if (Name.Length && Name.Buffer[0] == L'\\') return STATUS_OBJECT_NAME_INVALID;
            if (Name.Length && RelFcb->Kind != FcbDir) return STATUS_OBJECT_PATH_NOT_FOUND;
        } else if (Name.Buffer[0] != L'\\') {
            return STATUS_OBJECT_NAME_INVALID;
        }
        Status = HfspCheckName(&Name);
        if (!NT_SUCCESS(Status)) return Status;
        if (Name.Length > sizeof(WCHAR) && Name.Buffer[Name.Length / sizeof(WCHAR) - 1] == L'\\') Trailing = TRUE;
        if (Sp->Flags & SL_OPEN_TARGET_DIRECTORY) return OpenTarget(Vcb, Irp, Sp, Rel ? RelCcb : NULL, &Name);
    }

    Ccb = HfspAlloc(sizeof(*Ccb));
    if (!Ccb) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Ccb, sizeof(*Ccb));

    if (Volume) {
        Kind = FcbVolume;
        Status = STATUS_SUCCESS;
        if (Options & FILE_DIRECTORY_FILE) Status = STATUS_NOT_A_DIRECTORY;
        else if (Disp != FILE_OPEN && Disp != FILE_OPEN_IF) Status = STATUS_ACCESS_DENIED;
    } else {
        Status = Walk(Vcb, Rel ? &RelCcb->Path : NULL, Rel ? &RelFcb->Info : &Vcb->V.root, &Name,
                      &Info, &Ccb->Path, &LastMissing, !(Options & FILE_OPEN_REPARSE_POINT), &At);
        if (Status == STATUS_REPARSE) {
            FreeCcb(Ccb);
            return HfspFollow(Vcb, Irp, &Info, (USHORT)(Fo->FileName.Length - At * sizeof(WCHAR)));
        }
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND && LastMissing && Disp != FILE_OPEN && Disp != FILE_OVERWRITE) {
            if (!(Options & FILE_DIRECTORY_FILE) && Trailing) Status = STATUS_OBJECT_NAME_INVALID;
            else Status = MakeNew(Vcb, Sp, &Info, &Ccb->Path, (Options & FILE_DIRECTORY_FILE) != 0);
            Created = NT_SUCCESS(Status);
        }
        Kind = NT_SUCCESS(Status) && Info.kind == HFSP_DIR ? FcbDir : FcbFile;
        if (NT_SUCCESS(Status)) {
            BOOLEAN Replace = !Created && (Disp == FILE_SUPERSEDE || Disp == FILE_OVERWRITE || Disp == FILE_OVERWRITE_IF);
            Ccb->Parent = Info.parent;
            if (Created) Status = STATUS_SUCCESS;
            else if (Disp == FILE_CREATE) Status = STATUS_OBJECT_NAME_COLLISION;
            else if ((Kind == FcbDir || Info.link == FS_LINK_DIR) && (Options & FILE_NON_DIRECTORY_FILE)) Status = STATUS_FILE_IS_A_DIRECTORY;
            else if (Kind == FcbFile && Info.link != FS_LINK_DIR && (Options & FILE_DIRECTORY_FILE)) Status = STATUS_NOT_A_DIRECTORY;
            else if (Kind == FcbFile && !Info.link && Trailing) Status = STATUS_OBJECT_NAME_INVALID;
            else if (Kind == FcbDir && Replace) Status = STATUS_OBJECT_NAME_COLLISION;
            else if (!fs_can_write(&Vcb->V, &Info) && (Replace || (Options & FILE_DELETE_ON_CLOSE) || (Access & WRITE_BITS)))
                Status = STATUS_MEDIA_WRITE_PROTECTED;
            else if (Kind == FcbFile && (Info.locked || Info.kind != HFSP_FILE) &&
                     (Replace || (!Info.link && (Access & (FILE_WRITE_DATA | FILE_APPEND_DATA))))) Status = STATUS_ACCESS_DENIED;
            else if ((Options & FILE_DELETE_ON_CLOSE) && (Info.root || (Kind == FcbFile && Info.locked)))
                Status = STATUS_CANNOT_DELETE;
        }
    }
    Overwrite = !Volume && !Created && Kind == FcbFile &&
                (Disp == FILE_SUPERSEDE || Disp == FILE_OVERWRITE || Disp == FILE_OVERWRITE_IF);
    if (NT_SUCCESS(Status)) Status = GetFcb(Vcb, Kind, Volume ? NULL : &Info, &Fcb);
    if (NT_SUCCESS(Status) && !Volume && Kind == FcbFile && Fcb->Info.compressed && !Fcb->Pack &&
        (Overwrite || (Access & (FILE_READ_DATA | FILE_EXECUTE | FILE_WRITE_DATA | FILE_APPEND_DATA)))) {
        int e;                          /* compresse par macOS : methode inconnue, donc refus plutot qu'un fichier vide trompeur */
        ExAcquireResourceExclusiveLite(&Vcb->Meta, TRUE);
        e = fs_pack_open(&Vcb->V, &Fcb->Info, &Fcb->Pack);
        ExReleaseResourceLite(&Vcb->Meta);
        if (e) { Status = HfspStatus(e); Irp->IoStatus.Information = HFSP_CONTENT; HfspDerefFcb(Fcb); }
    }
    if (NT_SUCCESS(Status)) {
        /* Remplacer le contenu demande le droit d'ecrire, meme si l'appelant ne l'a pas dit. */
        ACCESS_MASK Extra = Overwrite ? Access | FILE_WRITE_DATA : Access;
        if (Fcb->DeletePending) Status = STATUS_DELETE_PENDING;
        else if (Kind == FcbFile && ((Extra & (FILE_WRITE_DATA | FILE_APPEND_DATA)) || (Options & FILE_DELETE_ON_CLOSE)) &&
                 !MmFlushImageSection(&Fcb->Section, MmFlushForWrite)) Status = STATUS_SHARING_VIOLATION;
        else if (Fcb->Share.OpenCount && Extra != Access)
            Status = IoCheckShareAccess(Extra, Sp->Parameters.Create.ShareAccess, Fo, &Fcb->Share, FALSE);
        if (!NT_SUCCESS(Status)) {}
        else if (Fcb->Share.OpenCount)
            Status = IoCheckShareAccess(Access, Sp->Parameters.Create.ShareAccess, Fo, &Fcb->Share, TRUE);
        else
            IoSetShareAccess(Access, Sp->Parameters.Create.ShareAccess, Fo, &Fcb->Share);
        if (NT_SUCCESS(Status) && Overwrite) {
            Fo->SectionObjectPointer = &Fcb->Section;
            ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
            Fcb->TimeSet = FALSE;
            Status = HfspResize(Fcb, Fo, 0);
            if (NT_SUCCESS(Status)) Status = NewAttributes(Vcb, &Fcb->Info, &Ccb->Path, Sp->Parameters.Create.FileAttributes);
            ExReleaseResourceLite(&Fcb->Main);
            if (!NT_SUCCESS(Status)) { IoRemoveShareAccess(Fo, &Fcb->Share); Fo->SectionObjectPointer = NULL; }
        }
        if (!NT_SUCCESS(Status)) HfspDerefFcb(Fcb);
    }
    if (!NT_SUCCESS(Status)) {
        FreeCcb(Ccb);
        return Status;
    }

    Ccb->Fcb = Fcb;
    Fo->FsContext = Fcb;
    Fo->FsContext2 = Ccb;
    Fo->SectionObjectPointer = &Fcb->Section;
    Fo->Vpb = Vcb->Vpb;
    if (Kind == FcbVolume) Fo->Flags |= FO_NO_INTERMEDIATE_BUFFERING;
    else if (Kind == FcbFile && !(Options & FILE_NO_INTERMEDIATE_BUFFERING)) Fo->Flags |= FO_CACHE_SUPPORTED;
    Ccb->MayChange = (Access & (FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | GENERIC_WRITE)) != 0;
    Ccb->DeleteOnClose = !Volume && (Options & FILE_DELETE_ON_CLOSE) != 0;
    InsertTailList(&Fcb->Ccbs, &Ccb->Link);
    Fcb->Handles++;
    Vcb->Refs++;
    Vcb->Handles++;
    if (Created) HfspNotify(Vcb, &Ccb->Path, HfspNameFilter(Fcb), FILE_ACTION_ADDED);
    else if (Overwrite) HfspNotify(Vcb, &Ccb->Path, FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE, FILE_ACTION_MODIFIED);
    Irp->IoStatus.Information = Created ? FILE_CREATED : !Overwrite ? FILE_OPENED :
                                Disp == FILE_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
    return STATUS_SUCCESS;
}

NTSTATUS HfspCreate(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    NTSTATUS Status;

    /* Support peut-etre change : le verifier avant d'ouvrir. */
    if ((Vcb->Real->Flags & DO_VERIFY_VOLUME) && !(Sp->Flags & SL_OVERRIDE_VERIFY_VOLUME) && !Vcb->Dead) {
        Status = IoVerifyVolume(Vcb->Real, FALSE);
        if (Vcb->Dead) {
            Irp->IoStatus.Information = IO_REMOUNT;
            return STATUS_REPARSE;
        }
        if (!NT_SUCCESS(Status)) return Status;
    }
    if (Sp->FileObject->FileName.Length & 1) return STATUS_OBJECT_NAME_INVALID;
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    __try {
        Status = OpenLocked(Vcb, Irp, Sp);
    } __finally {
        ExReleaseResourceLite(&Vcb->Lock);
    }
    return Status;
}

NTSTATUS HfspCleanup(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_FCB Fcb = Fo->FsContext;
    PHFSP_CCB Ccb = Fo->FsContext2;
    KIRQL Irql;
    BOOLEAN Unlocked, Press = FALSE;

    if (!Fcb || !Ccb) return STATUS_SUCCESS;
    Unlocked = Vcb->LockFile == Fo;
    if (Unlocked) ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
    ExAcquireResourceExclusiveLite(&Fcb->Main, TRUE);
    if (Fcb->Kind == FcbDir) FsRtlNotifyCleanup(Vcb->NotifySync, &Vcb->NotifyList, Ccb);
    RemoveEntryList(&Ccb->Link);
    Fcb->Handles--;
    if (Ccb->DeleteOnClose && !Fcb->Deleted) (VOID)HfspMarkDelete(Fcb, Ccb, Fo);
    if (Fcb->DeletePending && !Fcb->Handles) HfspDelete(Fcb);
    if (Fcb->Kind == FcbFile) {
        LARGE_INTEGER Zero;
        Zero.QuadPart = 0;
        FsRtlFastUnlockAll(&Fcb->Locks, Fo, IoGetRequestorProcess(Irp), NULL);
        CcUninitializeCacheMap(Fo, Fcb->Deleted ? &Zero : NULL, NULL);
        if (!Fcb->Handles) {
            Fcb->TimeSet = FALSE;
            if ((Fo->Flags & FO_FILE_MODIFIED) && !Fcb->Deleted)
                HfspNotify(Vcb, &Ccb->Path, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE, FILE_ACTION_MODIFIED);
            /* La validation rend les blocs reserves en trop et vide les pages ecrites par projection. */
            if (Fo->WriteAccess && !Fcb->Deleted && Vcb->V.writable && Fcb->Info.kind == HFSP_FILE && !Fcb->Info.compressed &&
                (Fcb->Section.DataSectionObject ||
                 Fcb->Header.AllocationSize.QuadPart >= Fcb->Header.FileSize.QuadPart + (LONGLONG)Vcb->V.block_size))
                HfspSetDirty(Fcb);
            Press = HfspWantsPress(Fcb);
        }
    }
    IoRemoveShareAccess(Fo, &Fcb->Share);
    if (Unlocked) {
        if (Vcb->Dead) HfspKill(Vcb, TRUE);     /* le volume peut etre remonte */
        Vcb->LockFile = NULL;
        HfspBeginWrites(Vcb);
        IoAcquireVpbSpinLock(&Irql);
        Vcb->Vpb->Flags &= ~VPB_LOCKED;
        IoReleaseVpbSpinLock(Irql);
    }
    Vcb->Handles--;
    Fo->Flags |= FO_CLEANUP_COMPLETE;
    ExReleaseResourceLite(&Fcb->Main);
    ExReleaseResourceLite(&Vcb->Lock);
    if (Unlocked) ExReleaseResourceLite(&Global.Lock);
    if (Unlocked) FsRtlNotifyVolumeEvent(Fo, FSRTL_VOLUME_UNLOCK);
    if (Press) HfspPressClosed(Fcb);            /* garde en memoire par Fo jusqu'a IRP_MJ_CLOSE */
    return STATUS_SUCCESS;
}

/* Vcb.Lock tenu exclusif. */
static VOID CloseOne(PHFSP_VCB Vcb, PHFSP_CCB Ccb)
{
    HfspDerefFcb(Ccb->Fcb);
    FreeCcb(Ccb);
    Vcb->Refs--;
}

/* Termine les fermetures en attente de ce volume. Vcb.Lock tenu exclusif. */
VOID HfspDrainCloses(PHFSP_VCB Vcb)
{
    LIST_ENTRY Mine;
    PLIST_ENTRY l, Next;
    KIRQL Irql;

    InitializeListHead(&Mine);
    KeAcquireSpinLock(&Global.CloseSpin, &Irql);
    for (l = Global.Closes.Flink; l != &Global.Closes; l = Next) {
        Next = l->Flink;
        if (CONTAINING_RECORD(l, HFSP_CCB, CloseLink)->Fcb->Vcb == Vcb) {
            RemoveEntryList(l);
            InsertTailList(&Mine, l);
        }
    }
    KeReleaseSpinLock(&Global.CloseSpin, Irql);
    while (!IsListEmpty(&Mine))
        CloseOne(Vcb, CONTAINING_RECORD(RemoveHeadList(&Mine), HFSP_CCB, CloseLink));
}

VOID NTAPI HfspCloseWorker(PVOID Context)
{
    KIRQL Irql;
    PLIST_ENTRY l, Next;
    UNREFERENCED_PARAMETER(Context);

    FsRtlEnterFileSystem();
    ExAcquireResourceExclusiveLite(&Global.Lock, TRUE);
    KeAcquireSpinLock(&Global.CloseSpin, &Irql);
    Global.CloseQueued = FALSE;
    KeReleaseSpinLock(&Global.CloseSpin, Irql);
    for (l = Global.Vcbs.Flink; l != &Global.Vcbs; l = Next) {
        PHFSP_VCB Vcb = CONTAINING_RECORD(l, HFSP_VCB, Link);
        Next = l->Flink;
        ExAcquireResourceExclusiveLite(&Vcb->Lock, TRUE);
        HfspDrainCloses(Vcb);
        ExReleaseResourceLite(&Vcb->Lock);
        HfspTryDelete(Vcb);
    }
    ExReleaseResourceLite(&Global.Lock);
    FsRtlExitFileSystem();
}

/* Une fermeture peut arriver dans un fil qui tient deja des verrous (Cc, Mm) :
 * ne jamais attendre ici, differer si besoin. */
VOID HfspClose(PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_CCB Ccb = Fo->FsContext2;
    PHFSP_VCB Vcb;
    KIRQL Irql;
    BOOLEAN Queue = FALSE;

    if (!Fo->FsContext || !Ccb) return;
    Vcb = Ccb->Fcb->Vcb;
    Fo->FsContext = Fo->FsContext2 = NULL;
    if (ExAcquireResourceExclusiveLite(&Global.Lock, FALSE)) {
        if (ExAcquireResourceExclusiveLite(&Vcb->Lock, FALSE)) {
            CloseOne(Vcb, Ccb);
            ExReleaseResourceLite(&Vcb->Lock);
            /* Encore tenu par ce fil : l'appelant exterieur s'occupera du volume. */
            if (!ExIsResourceAcquiredExclusiveLite(&Vcb->Lock)) HfspTryDelete(Vcb);
            ExReleaseResourceLite(&Global.Lock);
            return;
        }
        ExReleaseResourceLite(&Global.Lock);
    }
    KeAcquireSpinLock(&Global.CloseSpin, &Irql);
    InsertTailList(&Global.Closes, &Ccb->CloseLink);
    if (!Global.CloseQueued) { Global.CloseQueued = TRUE; Queue = TRUE; }
    KeReleaseSpinLock(&Global.CloseSpin, Irql);
    if (Queue) ExQueueWorkItem(&Global.CloseItem, CriticalWorkQueue);
}
