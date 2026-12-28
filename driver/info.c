// SPDX-License-Identifier: GPL-2.0-only
/* Informations sur les fichiers et sur le volume. */
#include "hfspfs.h"

#ifndef FILE_READ_ONLY_VOLUME
#define FILE_READ_ONLY_VOLUME 0x00080000
#endif

ULONGLONG HfspFileId(const struct fs_info *I)
{
    /* Dans un conteneur APFS, deux volumes peuvent avoir les memes numeros. */
    return I->vol > 1 ? I->id ^ (ULONGLONG)I->vol << 56 : I->id;
}

ULONG HfspAttributes(const struct fs_info *I, const WCHAR *Name, ULONG Chars)
{
    ULONG a = I->kind == HFSP_DIR ? FILE_ATTRIBUTE_DIRECTORY : 0;
    if (I->locked && I->kind != HFSP_DIR) a |= FILE_ATTRIBUTE_READONLY;
    /* Les fichiers en ".nom" sont caches sur Mac ; "." et ".." ne le sont pas. */
    if (!I->root &&
        (I->invisible || (Chars > 1 && Name[0] == L'.' && !(Chars == 2 && Name[1] == L'.'))))
        a |= FILE_ATTRIBUTE_HIDDEN;
    if (HfspCompressed(I) && !I->link) a |= FILE_ATTRIBUTE_COMPRESSED;
    if (I->link) a |= FILE_ATTRIBUTE_REPARSE_POINT | (I->link == FS_LINK_DIR ? FILE_ATTRIBUTE_DIRECTORY : 0);
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}

static VOID Basic(PHFSP_FCB Fcb, PHFSP_CCB Ccb, PFILE_BASIC_INFORMATION o)
{
    ULONG n = Ccb->Path.Length / sizeof(WCHAR), b = n;
    while (b && Ccb->Path.Buffer[b - 1] != L'\\') b--;
    RtlZeroMemory(o, sizeof(*o));
    o->CreationTime.QuadPart = (LONGLONG)Fcb->Info.create;
    o->LastAccessTime.QuadPart = (LONGLONG)Fcb->Info.access;
    o->LastWriteTime.QuadPart = (LONGLONG)Fcb->Info.modify;
    o->ChangeTime = o->LastWriteTime;
    o->FileAttributes = HfspAttributes(&Fcb->Info, Ccb->Path.Buffer + b, n - b);
}

/* Place prise sur le disque. */
static LARGE_INTEGER Taken(PHFSP_FCB Fcb)
{
    LARGE_INTEGER n = Fcb->Header.AllocationSize;
    if (Fcb->Kind == FcbFile && Fcb->Info.compressed) n.QuadPart = (LONGLONG)Fcb->Info.alloc;
    return n;
}

static VOID Standard(PHFSP_FCB Fcb, PFILE_STANDARD_INFORMATION o)
{
    RtlZeroMemory(o, sizeof(*o));
    o->AllocationSize = Taken(Fcb);
    o->EndOfFile = Fcb->Header.FileSize;
    o->NumberOfLinks = Fcb->Info.links ? Fcb->Info.links : 1;
    o->Directory = Fcb->Kind == FcbDir || Fcb->Info.link == FS_LINK_DIR;
    o->DeletePending = Fcb->DeletePending;
}

/* Copie un nom, tronque si besoin. Rend le nombre d'octets copies. */
static ULONG CopyName(PVOID Dst, ULONG Room, PCUNICODE_STRING Src, NTSTATUS *Status)
{
    ULONG n = Src->Length;
    if (n > Room) { n = Room & ~1u; *Status = STATUS_BUFFER_OVERFLOW; }
    RtlCopyMemory(Dst, Src->Buffer, n);
    return n;
}

#define NEED(t) do { if (Len < sizeof(t)) return STATUS_INFO_LENGTH_MISMATCH; Used = sizeof(t); } while (0)

static NTSTATUS QueryInfo(PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PFILE_OBJECT Fo = Sp->FileObject;
    PHFSP_FCB Fcb = Fo->FsContext;
    PHFSP_CCB Ccb = Fo->FsContext2;
    PVOID Buf = Irp->AssociatedIrp.SystemBuffer;
    ULONG Len = Sp->Parameters.QueryFile.Length, Used = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    if (!Fcb || !Ccb || Fcb->Kind == FcbVolume) return STATUS_INVALID_PARAMETER;
    switch ((ULONG)Sp->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation:
        NEED(FILE_BASIC_INFORMATION);
        Basic(Fcb, Ccb, Buf);
        break;
    case FileStandardInformation:
        NEED(FILE_STANDARD_INFORMATION);
        Standard(Fcb, Buf);
        break;
    case FileInternalInformation:
        NEED(FILE_INTERNAL_INFORMATION);
        ((PFILE_INTERNAL_INFORMATION)Buf)->IndexNumber.QuadPart = (LONGLONG)HfspFileId(&Fcb->Info);
        break;
    case FileEaInformation:
        NEED(FILE_EA_INFORMATION);
        ((PFILE_EA_INFORMATION)Buf)->EaSize = 0;
        break;
    case FilePositionInformation:
        NEED(FILE_POSITION_INFORMATION);
        ((PFILE_POSITION_INFORMATION)Buf)->CurrentByteOffset = Fo->CurrentByteOffset;
        break;
    case FileNetworkOpenInformation: {
        PFILE_NETWORK_OPEN_INFORMATION o = Buf;
        FILE_BASIC_INFORMATION b;
        NEED(FILE_NETWORK_OPEN_INFORMATION);
        Basic(Fcb, Ccb, &b);
        RtlZeroMemory(o, sizeof(*o));
        o->CreationTime = b.CreationTime;
        o->LastAccessTime = b.LastAccessTime;
        o->LastWriteTime = b.LastWriteTime;
        o->ChangeTime = b.ChangeTime;
        o->AllocationSize = Taken(Fcb);
        o->EndOfFile = Fcb->Header.FileSize;
        o->FileAttributes = b.FileAttributes;
        break;
    }
    case FileAttributeTagInformation: {
        PFILE_ATTRIBUTE_TAG_INFORMATION o = Buf;
        FILE_BASIC_INFORMATION b;
        NEED(FILE_ATTRIBUTE_TAG_INFORMATION);
        Basic(Fcb, Ccb, &b);
        o->FileAttributes = b.FileAttributes;
        o->ReparseTag = HfspReparseTag(Fcb->Vcb, &Fcb->Info);
        break;
    }
    case FileNameInformation:
    case 48: {      /* FileNormalizedNameInformation : le chemin garde est deja celui du disque */
        PFILE_NAME_INFORMATION o = Buf;
        ULONG h = FIELD_OFFSET(FILE_NAME_INFORMATION, FileName);
        if (Len < sizeof(FILE_NAME_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
        o->FileNameLength = Ccb->Path.Length;
        Used = h + CopyName(o->FileName, Len - h, &Ccb->Path, &Status);
        break;
    }
    case FileAllInformation: {
        PFILE_ALL_INFORMATION o = Buf;
        ULONG h = FIELD_OFFSET(FILE_ALL_INFORMATION, NameInformation.FileName);
        if (Len < sizeof(FILE_ALL_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
        Basic(Fcb, Ccb, &o->BasicInformation);
        Standard(Fcb, &o->StandardInformation);
        o->InternalInformation.IndexNumber.QuadPart = (LONGLONG)HfspFileId(&Fcb->Info);
        o->EaInformation.EaSize = 0;
        o->PositionInformation.CurrentByteOffset = Fo->CurrentByteOffset;
        /* Acces, mode et alignement : remplis par le gestionnaire d'E/S. */
        o->NameInformation.FileNameLength = Ccb->Path.Length;
        Used = h + CopyName(o->NameInformation.FileName, Len - h, &Ccb->Path, &Status);
        break;
    }
    case FileCompressionInformation: {          /* GetCompressedFileSize */
        PFILE_COMPRESSION_INFORMATION o = Buf;
        NEED(FILE_COMPRESSION_INFORMATION);
        RtlZeroMemory(o, sizeof(*o));
        o->CompressedFileSize = Taken(Fcb);
        if (HfspCompressed(&Fcb->Info)) {
            o->CompressionFormat = COMPRESSION_FORMAT_LZNT1;    /* le seul que Windows sache nommer */
            o->CompressionUnitShift = o->ChunkShift = 16;
        }
        break;
    }
    case FileStreamInformation: {
        static const UNICODE_STRING Data = RTL_CONSTANT_STRING(L"::$DATA");
        PFILE_STREAM_INFORMATION o = Buf;
        ULONG h = FIELD_OFFSET(FILE_STREAM_INFORMATION, StreamName);
        if (Fcb->Kind == FcbDir) break;
        if (Len < sizeof(FILE_STREAM_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
        o->NextEntryOffset = 0;
        o->StreamNameLength = Data.Length;
        o->StreamSize = Fcb->Header.FileSize;
        o->StreamAllocationSize = Taken(Fcb);
        Used = h + CopyName(o->StreamName, Len - h, &Data, &Status);
        break;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
    Irp->IoStatus.Information = Used;
    return Status;
}

NTSTATUS HfspQueryInfo(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    NTSTATUS Status;
    /* Windows demande la taille en tenant Fcb.Main : pas de Vcb.Lock dans ce cas. Les autres
     * reponses lisent le chemin, qu'un renommage peut changer. */
    if (Sp->Parameters.QueryFile.FileInformationClass == FileStandardInformation) return QueryInfo(Irp, Sp);
    ExAcquireResourceSharedLite(&Vcb->Lock, TRUE);
    __try {
        Status = QueryInfo(Irp, Sp);
    } __finally {
        ExReleaseResourceLite(&Vcb->Lock);
    }
    return Status;
}

NTSTATUS HfspQueryVolume(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp)
{
    PVOID Buf = Irp->AssociatedIrp.SystemBuffer;
    ULONG Len = Sp->Parameters.QueryVolume.Length, Used = 0;
    /* Un bloc HFS simple peut ne pas etre un multiple du secteur. */
    ULONG Bps = Vcb->V.block_size % Vcb->Sector ? 512 : Vcb->Sector, Spu = Vcb->V.block_size / Bps;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Vcb->Dead) return STATUS_VOLUME_DISMOUNTED;
    switch ((ULONG)Sp->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: {
        PFILE_FS_VOLUME_INFORMATION o = Buf;
        ULONG h = FIELD_OFFSET(FILE_FS_VOLUME_INFORMATION, VolumeLabel);
        UNICODE_STRING Label;
        if (Len < sizeof(FILE_FS_VOLUME_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
        Label.Buffer = Vcb->Vpb->VolumeLabel;
        Label.Length = Label.MaximumLength = Vcb->Vpb->VolumeLabelLength;
        o->VolumeCreationTime.QuadPart = (LONGLONG)Vcb->V.create;
        o->VolumeSerialNumber = Vcb->Vpb->SerialNumber;
        o->SupportsObjects = FALSE;
        o->VolumeLabelLength = Label.Length;
        Used = h + CopyName(o->VolumeLabel, Len - h, &Label, &Status);
        break;
    }
    case FileFsSizeInformation: {
        PFILE_FS_SIZE_INFORMATION o = Buf;
        NEED(FILE_FS_SIZE_INFORMATION);
        o->TotalAllocationUnits.QuadPart = (LONGLONG)Vcb->V.total_blocks;
        o->AvailableAllocationUnits.QuadPart = (LONGLONG)Vcb->V.free_blocks;
        o->SectorsPerAllocationUnit = Spu;
        o->BytesPerSector = Bps;
        break;
    }
    case FileFsFullSizeInformation: {
        PFILE_FS_FULL_SIZE_INFORMATION o = Buf;
        NEED(FILE_FS_FULL_SIZE_INFORMATION);
        o->TotalAllocationUnits.QuadPart = (LONGLONG)Vcb->V.total_blocks;
        o->CallerAvailableAllocationUnits.QuadPart = (LONGLONG)Vcb->V.free_blocks;
        o->ActualAvailableAllocationUnits.QuadPart = (LONGLONG)Vcb->V.free_blocks;
        o->SectorsPerAllocationUnit = Spu;
        o->BytesPerSector = Bps;
        break;
    }
    case FileFsDeviceInformation: {
        PFILE_FS_DEVICE_INFORMATION o = Buf;
        NEED(FILE_FS_DEVICE_INFORMATION);
        o->DeviceType = FILE_DEVICE_DISK;
        o->Characteristics = Vcb->Target->Characteristics;
        break;
    }
    case FileFsAttributeInformation: {
        UNICODE_STRING Fs;
        PFILE_FS_ATTRIBUTE_INFORMATION o = Buf;
        ULONG h = FIELD_OFFSET(FILE_FS_ATTRIBUTE_INFORMATION, FileSystemName);
        if (Len < sizeof(FILE_FS_ATTRIBUTE_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
        RtlInitUnicodeString(&Fs, (PCWSTR)Vcb->V.fsname);
        o->FileSystemAttributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK | FILE_SUPPORTS_REPARSE_POINTS |
                                  (Vcb->V.type == FS_HFSP && Vcb->V.u.h.plain ? 0 : FILE_SUPPORTS_HARD_LINKS | FILE_FILE_COMPRESSION) |
                                  (Vcb->V.writable ? 0 : FILE_READ_ONLY_VOLUME) |
                                  (Vcb->V.case_sensitive ? FILE_CASE_SENSITIVE_SEARCH : 0);
        o->MaximumComponentNameLength = HFSP_NAME_MAX;
        o->FileSystemNameLength = Fs.Length;
        Used = h + CopyName(o->FileSystemName, Len - h, &Fs, &Status);
        break;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
    Irp->IoStatus.Information = Used;
    return Status;
}
