/* SPDX-License-Identifier: GPL-2.0-only */
/* Creation de volumes HFS+, HFSX et HFS. Independant du systeme. */
#ifndef HFSP_FORMAT_H
#define HFSP_FORMAT_H
#include "hfsp.h"
#include "bitlocker.h"

struct hfsfmt_ops {
    /* off et len sont multiples de la taille de secteur. */
    int (*write)(void *ctx, uint64_t off, const void *buf, uint32_t len);
    int (*flush)(void *ctx);
    void *(*alloc)(void *ctx, size_t len);
    void (*free)(void *ctx, void *p);
};

struct hfsfmt_opts {
    uint64_t size;              /* taille de la partition, en octets */
    uint32_t sector;            /* taille de secteur logique */
    uint32_t block_size;        /* 0 : automatique */
    const uint16_t *label;      /* UTF-16 */
    uint32_t label_len;
    uint8_t case_sensitive;     /* HFS+ : volume HFSX */
    uint8_t journaled;          /* HFS+ seulement */
    uint32_t now_gmt, now_local;/* secondes depuis 1904 */
    uint8_t uuid[8];            /* aleatoire */
    /* Zones ou rien ne doit etre ecrit (BitLocker) : notees occupees, sans etre a personne jusqu'a fs_guard_make. */
    const struct fs_zone *avoid;
    uint32_t navoid;
};

/* L'en-tete principal est ecrit en dernier : un formatage interrompu laisse un
 * volume non reconnu, jamais un volume a moitie valide.
 * HFSP_E_INVAL : option impossible ; HFSP_E_UNSUPPORTED : taille impossible. */
int hfsp_format(const struct hfsfmt_ops *ops, void *ctx, const struct hfsfmt_opts *o);
int hfs_format(const struct hfsfmt_ops *ops, void *ctx, const struct hfsfmt_opts *o);
/* Le nom tient-il en Mac Roman, sur 27 caracteres ? 0 si oui. */
int hfs_check_label(const uint16_t *label, uint32_t len);
#endif
