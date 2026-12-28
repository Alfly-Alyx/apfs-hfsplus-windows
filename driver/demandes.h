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

/* Deverrouille un volume APFS chiffre, ou un volume HFS+ chiffre par CoreStorage (Volume = 1). Sur le volume ou, pour qui n'a pas le droit de l'ouvrir, sur son dossier racine : c'est le mot
 * de passe qui autorise.
 * Entree : cette structure, suivie de Size octets. HFSP_PASSWORD : le mot de passe en UTF-8, 1024 octets au plus ; il est essaye sur
 * chaque volume verrouille du conteneur (Volume = 0) ou sur un seul (son numero, a partir de 1). HFSP_RAW_KEYS : des HFSP_KEY rendues
 * par FSCTL_HFSP_KEYS, avec le privilege SeManageVolumePrivilege. Le driver efface son exemplaire et ne garde que la cle du volume,
 * en memoire, jusqu'au demontage. ERROR_INVALID_PASSWORD : rien n'a ete ouvert ; ERROR_NOT_SUPPORTED : la cle est dans la puce du Mac. */
#define FSCTL_HFSP_UNLOCK CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA13, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct { ULONG Kind, Volume, Size, Zero; } HFSP_UNLOCK;
#define HFSP_PASSWORD 1u
#define HFSP_RAW_KEYS 2u
typedef struct { UCHAR Volume[16], Key[32]; } HFSP_KEY;

/* Cles des volumes deverrouilles, pour que la reparation puisse les lire une fois le volume demonte. Demande le
 * privilege SeManageVolumePrivilege. Sortie : des HFSP_KEY. */
#define FSCTL_HFSP_KEYS CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA14, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Combien de volumes du disque attendent un mot de passe, et combien ont ete ouverts par un mot de passe. Sur le dossier racine ou le volume. */
#define FSCTL_HFSP_STATE CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA15, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct { ULONG Locked, Unlocked; } HFSP_STATE;

/* Reverrouille : tout est ecrit, les cles sont oubliees et le disque est remonte verrouille. Memes endroits, sans etre administrateur,
 * comme pour ejecter. ERROR_ACCESS_DENIED : un fichier ou un dossier du disque est encore ouvert, rien n'a change.
 * ERROR_INVALID_PARAMETER : rien n'y est deverrouille. */
#define FSCTL_HFSP_LOCK CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xA16, METHOD_BUFFERED, FILE_ANY_ACCESS)

#endif
