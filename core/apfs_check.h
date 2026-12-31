/* SPDX-License-Identifier: GPL-2.0-only */
/* Verification et reparation APFS. Hors du noyau : les catalogues tiennent en memoire. */
#ifndef APFS_CHECK_H
#define APFS_CHECK_H
#include "apfs.h"

struct apfs_check_key { uint8_t volume[16], key[32]; };      /* comme HFSP_KEY, dans driver/demandes.h */

struct apfs_check {
    int repair;
    uint32_t sector;            /* secteur du disque ; ecritures alignees dessus */
    int64_t now;                /* ns depuis 1970 */
    void (*say)(void *ctx, const char *line);   /* UTF-8, sans fin de ligne */
    void *say_ctx;
    const char *(*text)(const char *);          /* traduit un message ; NULL : francais */
    const struct apfs_check_key *keys;          /* volumes chiffres a controler aussi ; sans sa cle, un volume n'est ni lu ni modifie */
    uint32_t nkeys;
    /* resultats */
    uint32_t found;             /* anomalies au premier passage */
    uint32_t left;              /* apres reparation ; egal a found sans reparation */
    uint32_t skipped;           /* volumes non controles en entier (verrouilles, scelles, instantanes) */
    uint32_t files, folders;
};

/* HFSP_E_NOTHFS : pas de l'APFS, rien n'a ete ecrit. HFSP_E_NOSPACE : pas assez de place pour finir.
 * HFSP_E_LOCKED : que des volumes chiffres dont la cle manque.
 * HFSP_E_CORRUPT : aucun point de controle utilisable, rien n'a ete ecrit.
 * La reparation passe par les points de controle : une coupure laisse l'etat precedent entier. */
int apfs_check(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, struct apfs_check *r);

/* Conteneur trop abime pour etre monte : ses volumes chiffres, retrouves comme le ferait la reparation, pour y essayer un mot de passe
 * (apfs_find_key). NULL : il se monte normalement, il n'y a rien a trouver, ou il est illisible. Ne lit que. */
struct apfs_ct *apfs_check_open(const struct hfsp_ops *ops, void *ctx, uint64_t part_size);
void apfs_check_close(struct apfs_ct *c);
#endif
