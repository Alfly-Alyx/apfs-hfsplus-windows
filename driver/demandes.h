/* SPDX-License-Identifier: GPL-2.0-only */
/* Demandes propres a ce pilote (FSCTL), partagees avec l'utilitaire. A envoyer sur le volume (\\.\X:). */
#ifndef HFSP_DEMANDES_H
#define HFSP_DEMANDES_H

/* Signale au disque tout l'espace libre. STATUS_NOT_SUPPORTED si le disque ne connait pas TRIM. */
#define FSCTL_HFSP_TRIM CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA10, METHOD_BUFFERED, FILE_WRITE_DATA)
typedef struct {
    ULONGLONG Bytes;        /* espace libre signale par cette demande */
    ULONGLONG Accepted;     /* octets acceptes par le disque depuis le montage, suppressions comprises */
} HFSP_TRIM_RESULT;

/* Ce que le disque demande : HFSP_SSD, HFSP_HDD, aucun des deux si le disque ne le dit pas. */
#define FSCTL_HFSP_DISK CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA11, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define HFSP_SSD 1u         /* TRIM connu et permis */
#define HFSP_HDD 2u         /* plateaux : defragmenter */

/* Rassemble un fichier, un morceau par demande. A envoyer sur le fichier, avec le privilege
 * SeManageVolumePrivilege ; entree et sortie : cette structure, a zero au debut, puis telle que rendue.
 * Done = HFSP_COUNT en entree : compte les morceaux, sans rien deplacer ; rend alors dans Target les octets
 * du fichier sur le disque, et dans At ceux de ses morceaux de moins de HFSP_BIG s'il en a plusieurs.
 * ERROR_DISK_FULL : pas de place d'un seul tenant. ERROR_NOT_SUPPORTED : fichier a laisser en place. */
#define FSCTL_HFSP_GATHER CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA12, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct {
    ULONGLONG Target, At;
    ULONG Extents;          /* morceaux avant de commencer */
    ULONG Done;             /* 1 : fini */
#define HFSP_COUNT 2u
#define HFSP_BIG   (64ull << 20)     /* au-dela, comme Windows : rassembler n'apporte presque rien */
} HFSP_GATHER;

#endif
