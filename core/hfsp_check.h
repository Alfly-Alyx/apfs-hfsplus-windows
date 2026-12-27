/* SPDX-License-Identifier: GPL-2.0-only */
/* Verification et reparation HFS+ et HFS. Hors du noyau : tout le catalogue tient en memoire. */
#ifndef HFSP_CHECK_H
#define HFSP_CHECK_H
#include "hfsp.h"

struct hfsp_check {
    int repair;
    uint32_t sector;            /* secteur du disque ; ecritures alignees dessus */
    uint32_t now_gmt, now_local;    /* secondes depuis 1904 */
    void (*say)(void *ctx, const char *line);   /* UTF-8, sans fin de ligne */
    void *say_ctx;
    const char *(*text)(const char *);          /* traduit un message ; NULL : francais */
    /* resultats */
    uint32_t found;             /* anomalies au premier passage */
    uint32_t left;              /* apres reparation ; egal a found sans reparation */
    uint32_t files, folders;
};

/* HFSP_E_NOTHFS : ni HFS+ ni HFS, rien n'a ete ecrit. HFSP_E_NOSPACE : pas la place de reecrire les
 * catalogues, volume inchange. Les nouveaux catalogues vont dans de l'espace libre, puis un seul secteur
 * les met en service : une coupure laisse le volume d'avant ou le volume repare. (HFS : une coupure peut
 * laisser en plus des blocs perdus, repris a la reparation suivante.) */
int hfsp_check(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, struct hfsp_check *r);
#endif
