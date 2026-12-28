/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Pilote de systeme de fichiers APFS, HFS+ et HFS pour Windows 10 et 11.
 * Decoupage des fichiers et des fonctions d'apres Ext4Fsd (Matt Wu, Bo Branten).
 *
 * Ordre des verrous : Global.Lock > Vcb.Lock > Fcb.Main > Fcb.Paging > Vcb.Meta.
 * Seul un programme qui a verrouille le volume (formatage) peut ecrire secteur
 * par secteur ; le volume est alors demonte. Ecriture des fichiers : voir write.c.
 */
#ifndef HFSPFS_H
#define HFSPFS_H
#include <ntifs.h>
#include <ntdddisk.h>
#include <ntddstor.h>
#include <ntddvol.h>
#include "demandes.h"
#include "../core/fs.h"

#ifndef MdlMappingNoExecute
#define MdlMappingNoExecute 0x40000000
#endif
#define HFSP_TAG     'pSFH'
#define HFSP_SPARE   0x10000u
#define VCB_MAGIC    0x42435648u
#define FCB_TYPE     ((CSHORT)0x4846)

typedef enum { FcbFile, FcbDir, FcbVolume } FCB_KIND;

typedef struct _HFSP_VCB {
    ULONG Magic;                    /* remis a 0 quand le volume est detruit */
    LIST_ENTRY Link;                /* Global.Vcbs */
    PDEVICE_OBJECT Device, Target, Real;
    PVPB Vpb, SwapVpb;
    ERESOURCE Lock;                 /* etat du volume, liste des FCB, ouvertures */
    ERESOURCE Meta;                 /* moteur du systeme de fichiers */
    struct fs_vol V;
    LIST_ENTRY Fcbs;
    LONG Refs;                      /* objets fichier non fermes */
    LONG Handles;                   /* objets fichier avant leur cleanup */
    PFILE_OBJECT LockFile;
    LONG Busy;                      /* validation en cours ; protege par Global.Lock */
    LONG DirtyFiles;
    LONG Damaged;                   /* structure invalide rencontree depuis le montage ; voir aussi V.damaged et V.unclean */
    LONG Told;                      /* Windows est prevenu */
    LONG Logged;                    /* evenement 55 ecrit */
    ULONG FlushPass;
    LONGLONG LastSync;
    BOOLEAN BitLocker;              /* sous BitLocker, sans fichier qui tienne ses zones : rien a ecrire, rien a annoncer */
    ULONG ZoneCount;                /* zones de BitLocker, ou jamais rien n'est ecrit */
    struct fs_zone Zones[BITLOCKER_ZONES];
    NTSTATUS Converting;            /* resultat du dernier pas de chiffrement */
    LONGLONG NextStep;              /* pas avant cette heure, apres une erreur */
    BOOLEAN Closing;                /* derniere vidange faite ou en cours : plus d'ecriture directe dans le cache ; Vcb.Lock exclusif */
    BOOLEAN WriteProtected;
    BOOLEAN Trim;                   /* le disque connait TRIM, et Windows l'autorise */
    BOOLEAN Seeks;                  /* disque a plateaux : la defragmentation sert */
    ULONGLONG Trimmed;              /* octets acceptes ; protege par Meta */
    BOOLEAN Dead;                   /* disque retire ou volume demonte */
    BOOLEAN Gone;                   /* disque retire : plus aucun acces */
    BOOLEAN Purging;                /* protege par Global.Lock */
    LONG Wanted;                    /* quelqu'un attend que Busy retombe : la compression s'arrete */
    LONG Pressing;                  /* compressions en cours : voir Step, dans convert.c */
    LONG PressDue;                  /* fichiers a compresser quand ils seront restes fermes un moment */
    BOOLEAN Checking;               /* montage ou verification : ignorer DO_VERIFY_VOLUME */
    ULONG Sector;
    ULONGLONG Size;
    PUCHAR Spare;                   /* volume chiffre : de quoi chiffrer HFSP_SPARE octets quand la memoire manque */
    KEVENT SpareFree;
    PNOTIFY_SYNC NotifySync;
    LIST_ENTRY NotifyList;
} HFSP_VCB, *PHFSP_VCB;

typedef struct _HFSP_FCB {
    FSRTL_ADVANCED_FCB_HEADER Header;       /* doit rester en premier */
    SECTION_OBJECT_POINTERS Section;
    FAST_MUTEX HeaderMutex;
    ERESOURCE Main, Paging;
    LIST_ENTRY Link;
    PHFSP_VCB Vcb;
    FCB_KIND Kind;
    struct fs_info Info;
    struct fs_map Map;
    struct fs_pack *Pack;           /* fichier compresse par macOS, ouvert a la premiere lecture */
    LONG Refs;
    LONG Handles;                   /* ouvertures avant leur cleanup */
    LIST_ENTRY Ccbs;                /* ces ouvertures ; protege par Vcb.Lock */
    LONG Dirty;                     /* taille, date ou donnees plus recentes que le disque */
    ULONG FlushPass;
    BOOLEAN DeletePending, Deleted;
    LONG Changes;                   /* change avec le contenu ou sa place : une compression en cours repart de zero */
    BOOLEAN Settle;                 /* valider comme si personne ne l'avait ouvert ; protege par Main */
    BOOLEAN PressDue;               /* a compresser ; protege par Vcb.Lock, garde le Fcb en memoire */
    LONGLONG Quiet;                 /* heure ou un programme qui lisait ou ecrivait l'a ferme */
    BOOLEAN TimeSet;                /* date de modification choisie par un programme */
    BOOLEAN MapStale;
    BOOLEAN Copying;                /* copie vers le cache en cours ; protege par Main */
    ULONGLONG OwnFrom, OwnTo;       /* octets dont les blocs ne sont ni partages ni des trous ; protege par Main */
    ERESOURCE Extend;               /* avance de ValidDataLength ; se prend apres Paging */
    UNICODE_STRING DelPath;
    ULONGLONG DelParent;
    SHARE_ACCESS Share;
    FILE_LOCK Locks;
} HFSP_FCB, *PHFSP_FCB;

typedef struct _HFSP_CCB {
    LIST_ENTRY CloseLink;           /* fermeture differee */
    LIST_ENTRY Link;                /* Fcb.Ccbs, jusqu'au cleanup */
    PHFSP_FCB Fcb;
    UNICODE_STRING Path;            /* chemin complet depuis la racine ; protege par Vcb.Lock */
    ULONGLONG Parent;               /* dossier qui contient ce nom */
    BOOLEAN DeleteOnClose;
    BOOLEAN MayChange;              /* ouvert avec un droit d'ecriture */
    /* enumeration, protegee par Fcb.Main exclusif */
    UNICODE_STRING Pattern;
    BOOLEAN HasPattern, MatchAll, Started;
    ULONG Dots;                     /* entrees . et .. deja rendues */
    struct fs_pos Pos;
} HFSP_CCB, *PHFSP_CCB;

typedef struct _HFSP_GLOBAL {
    PDEVICE_OBJECT FsDevice;
    ERESOURCE Lock;
    LIST_ENTRY Vcbs;
    LIST_ENTRY Closes;              /* protegee par CloseSpin */
    KSPIN_LOCK CloseSpin;
    BOOLEAN CloseQueued;
    WORK_QUEUE_ITEM CloseItem;
    FAST_IO_DISPATCH FastIo;
    CACHE_MANAGER_CALLBACKS Cache;
    BOOLEAN ReadOnly;               /* Parameters\ReadOnly = 1 */
    BOOLEAN NoTrim;                 /* reglage de Windows : fsutil behavior set DisableDeleteNotify 1 */
} HFSP_GLOBAL;
extern HFSP_GLOBAL Global;

#if DBG
#define HfspTrace(x) DbgPrint x
#else
#define HfspTrace(x) ((void)0)
#endif

/* Une fonction qui garde ou transmet l'IRP rend HFSP_OWNED ; *Result est alors rendu tel quel. */
#define HFSP_OWNED ((NTSTATUS)0xE0480001L)
/* Le volume demande une reparation. */
#define HfspNeedsRepair(Vcb) (!(Vcb)->V.hands_off && !(Vcb)->BitLocker && ((Vcb)->Damaged || (Vcb)->V.damaged || (Vcb)->V.unclean))
typedef struct { NTSTATUS Result; } HFSP_CTX;

PVOID HfspAlloc(SIZE_T n);
VOID HfspFree(PVOID p);
NTSTATUS HfspStatus(int e);

/* disk.c */
extern const struct hfsp_ops HfspOps;
NTSTATUS HfspDiskMdl(PDEVICE_OBJECT Target, ULONGLONG Off, PMDL Source, ULONG MdlOff, ULONG Len, BOOLEAN Override, BOOLEAN Write);
NTSTATUS HfspDiskRead(PDEVICE_OBJECT Target, ULONG Sector, ULONGLONG Off, PVOID Buf, ULONG Len, BOOLEAN Override);
NTSTATUS HfspDiskWrite(PDEVICE_OBJECT Target, ULONGLONG Off, const VOID *Buf, ULONG Len, BOOLEAN Override);
/* Morceau d'un fichier de volume chiffre. Unit : voir fs_map_key. Dans le tampon de l'IRP, lu puis dechiffre sur place. */
NTSTATUS HfspDiskOpen(PHFSP_VCB Vcb, const struct xts_key *Key, uint64_t Unit, ULONGLONG Disk, PIRP Irp, PUCHAR Va, ULONG MdlOff,
                      ULONG Len, ULONG Room);
/* Ecrit Len octets de Va, chiffres dans une copie : le tampon de l'appelant n'est jamais touche. */
NTSTATUS HfspDiskSeal(PHFSP_VCB Vcb, const struct xts_key *Key, uint64_t Unit, ULONGLONG Disk, const UCHAR *Va, ULONG Len);
NTSTATUS HfspIoctl(PDEVICE_OBJECT Target, ULONG Code, PVOID In, ULONG InLen, PVOID Out, ULONG OutLen);
VOID HfspProbeDisk(PHFSP_VCB Vcb);
VOID HfspProbeBitLocker(PHFSP_VCB Vcb);
/* Ces octets touchent-ils une zone de BitLocker ? Le fichier qui les tient l'empeche deja : dernier rempart, car l'ecriture y serait perdue. */
#define HfspReserved(Vcb, Off, Len) ((Vcb)->ZoneCount && zones_touch((Vcb)->Zones, (Vcb)->ZoneCount, (Off), (Len)))
NTSTATUS HfspForward(PDEVICE_OBJECT Target, PIRP Irp);
NTSTATUS HfspMapUser(PIRP Irp, ULONG Len, LOCK_OPERATION Op, PVOID *Va);

/* init.c */
VOID HfspLogDamage(PHFSP_VCB Vcb);

/* mount.c */
NTSTATUS HfspFsControl(PDEVICE_OBJECT Dev, PIRP Irp, PIO_STACK_LOCATION Sp);
VOID HfspPurge(PHFSP_VCB Vcb);
VOID HfspKill(PHFSP_VCB Vcb, BOOLEAN Swap);
VOID HfspScan(VOID);
BOOLEAN HfspTryDelete(PHFSP_VCB Vcb);
NTSTATUS HfspPnp(PDEVICE_OBJECT Dev, PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx);

/* convert.c */
NTSTATUS HfspEncrypt(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspEncrypting(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspStartConvert(VOID);

/* letter.c */
VOID HfspWatchVolumes(PDRIVER_OBJECT Driver);

/* create.c */
NTSTATUS HfspCreate(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspCleanup(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
VOID HfspClose(PIO_STACK_LOCATION Sp);
VOID HfspDrainCloses(PHFSP_VCB Vcb);
VOID NTAPI HfspCloseWorker(PVOID Context);
VOID HfspDerefFcb(PHFSP_FCB Fcb);
NTSTATUS HfspCheckName(PUNICODE_STRING Name);

/* read.c */
NTSTATUS HfspRead(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspWrite(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspLock(PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx);
NTSTATUS HfspInitFastIo(PDRIVER_OBJECT Driver);

/* write.c */
NTSTATUS HfspWriteFile(PHFSP_VCB Vcb, PHFSP_FCB Fcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspResize(PHFSP_FCB Fcb, PFILE_OBJECT Fo, LONGLONG Size);
NTSTATUS HfspUnpack(PHFSP_FCB Fcb);
VOID HfspFreshMap(PHFSP_FCB Fcb);

/* press.c : compression au format de macOS */
#define HfspChanged(Fcb) ((void)InterlockedIncrement(&(Fcb)->Changes))
/* Ce fichier doit-il etre montre comme compresse ? */
#define HfspCompressed(I) ((I)->compressed || (I)->marked)
NTSTATUS HfspPlain(PHFSP_FCB Fcb);      /* avant de changer le contenu ; Main tenu exclusif */
NTSTATUS HfspOpenPack(PHFSP_FCB Fcb);
NTSTATUS HfspCompression(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
BOOLEAN HfspWantsPress(PHFSP_FCB Fcb, BOOLEAN Used);
VOID HfspPressClosed(PHFSP_FCB Fcb);
VOID HfspDropPress(PHFSP_FCB Fcb);
NTSTATUS HfspStartPress(VOID);
NTSTATUS HfspRemap(PHFSP_FCB Fcb);
NTSTATUS HfspGather(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspOwn(PHFSP_FCB Fcb, ULONGLONG From, ULONGLONG To);
NTSTATUS HfspSetAllocation(PHFSP_FCB Fcb, PFILE_OBJECT Fo, LONGLONG Size);
NTSTATUS HfspFlushFile(PHFSP_FCB Fcb);
NTSTATUS HfspFlushVolume(PHFSP_VCB Vcb, BOOLEAN Held);
VOID HfspBeginWrites(PHFSP_VCB Vcb);
VOID HfspEndWrites(PHFSP_VCB Vcb);
VOID HfspFastIo(PHFSP_FCB Fcb);
VOID HfspSetClosing(PHFSP_VCB Vcb, BOOLEAN Closing);
VOID HfspShutdown(VOID);
NTSTATUS HfspStartSync(VOID);
VOID HfspMetaEnter(PHFSP_VCB Vcb);      /* verrou du moteur, heure a jour */
VOID HfspMetaLeave(PHFSP_VCB Vcb);
VOID HfspSetDirty(PHFSP_FCB Fcb);
VOID HfspTouch(PHFSP_FCB Fcb);

/* change.c */
VOID HfspSplit(PCUNICODE_STRING Path, PUNICODE_STRING Leaf);
VOID HfspNotify(PHFSP_VCB Vcb, PUNICODE_STRING Path, ULONG Filter, ULONG Action);
BOOLEAN HfspDotName(PCUNICODE_STRING Leaf);
ULONG HfspNameFilter(PHFSP_FCB Fcb);
VOID HfspDelete(PHFSP_FCB Fcb);
NTSTATUS HfspMarkDelete(PHFSP_FCB Fcb, PHFSP_CCB Ccb, PFILE_OBJECT Fo);
VOID HfspOverlay(PHFSP_VCB Vcb, struct fs_info *Info);
NTSTATUS HfspSetInfo(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspSetVolume(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);

/* link.c */
NTSTATUS HfspFollow(PHFSP_VCB Vcb, PIRP Irp, const struct fs_info *Info, USHORT Rest);
ULONG HfspReparseTag(PHFSP_VCB Vcb, const struct fs_info *Info);
NTSTATUS HfspReparse(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);

/* info.c */
NTSTATUS HfspQueryInfo(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
NTSTATUS HfspQueryVolume(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp);
ULONGLONG HfspFileId(const struct fs_info *I);
ULONG HfspAttributes(const struct fs_info *I, const WCHAR *Name, ULONG Chars);

/* dir.c */
NTSTATUS HfspDirectory(PHFSP_VCB Vcb, PIRP Irp, PIO_STACK_LOCATION Sp, HFSP_CTX *Ctx);
#endif
