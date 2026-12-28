/* SPDX-License-Identifier: GPL-2.0-only */
/* Fichiers compresses : ce que fs.c partage avec le controle (pack_check.c). */
#ifndef FS_INT_H
#define FS_INT_H
#include "fs.h"

#define PACK_INSIDE_MAX 65552u

struct fs_pack {
    uint32_t method, chunks, inside_len, have;  /* have : morceau present dans out */
    uint64_t size, packed;
    uint8_t *inside, *table, *out;              /* contenu de l'attribut ; position et longueur de chaque morceau */
    struct fs_map map;
    uint64_t stream;                            /* APFS : flux de la branche de ressources */
    uint8_t mapped, loose;                      /* loose : un morceau perdu (longueur 0) se lit comme des zeros */
};

int fs_pack_attr(struct fs_vol *v, const struct fs_info *i, uint8_t *buf, uint32_t max, uint32_t *len);
int fs_pack_head(const uint8_t *b, uint32_t len, uint32_t *method, uint64_t *size);
int fs_rsrc_map(struct fs_vol *v, const struct fs_info *i, struct fs_map *m, uint64_t *size, const uint8_t **data);
int fs_map_read(struct fs_vol *v, const struct fs_map *m, uint64_t off, uint8_t *b, uint32_t len);
/* fs_unpack, avec le contenu que decrit p. size nul : seulement enlever la marque et l'attribut, en gardant le reste. */
int fs_unpack_from(struct fs_vol *v, struct fs_info *i, struct fs_pack *p);
int fs_unflag(struct fs_vol *v, struct fs_info *i);
#endif
