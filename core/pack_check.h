/* SPDX-License-Identifier: GPL-2.0-only */
/* Controle et reparation des fichiers compresses, APFS et HFS+. Hors du noyau, une fois les arbres sains (apfs_check, hfsp_check) :
 * tout le contenu compresse est lu. */
#ifndef PACK_CHECK_H
#define PACK_CHECK_H
#include "apfs_check.h"

struct pack_check {
    int repair;
    uint32_t sector;
    uint64_t gmt; int32_t tz;   /* comme fs_rw_begin */
    void (*say)(void *ctx, const char *line);
    void *say_ctx;
    const char *(*text)(const char *);
    const struct apfs_check_key *keys;
    uint32_t nkeys;
    /* resultats */
    uint32_t found, left, files;        /* files : fichiers compresses lus */
};

/* Un contenu encore lisible n'est jamais change. Dans un fichier abime, les morceaux de 64 Kio lisibles sont gardes et les autres remplaces
 * par des zeros, chacun annonce. Methode inconnue : le fichier est laisse tel quel. Une coupure laisse l'ancien etat du fichier ou le nouveau. */
int pack_check(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, struct pack_check *r);
#endif
