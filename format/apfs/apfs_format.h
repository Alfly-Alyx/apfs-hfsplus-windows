/* SPDX-License-Identifier: GPL-2.0-only */
/* Creation d'un conteneur APFS contenant un volume. Code d'apfsprogs (mkapfs). */
#ifndef APFS_FORMAT_H
#define APFS_FORMAT_H
#include "../../core/hfsp_format.h"

struct apfsfmt_opts {
    uint64_t size;
    uint32_t sector;
    const char *label;          /* UTF-8, 255 octets au plus ; "" : nom par defaut */
    uint8_t case_sensitive;
    uint64_t now_ns;            /* depuis 1970, GMT */
    uint8_t uuid[2][16];        /* conteneur et volume, aleatoires */
    const struct fs_zone *avoid; uint32_t navoid;   /* comme dans hfsfmt_opts */
};

/* Un seul formatage a la fois (variables globales de mkapfs). Rend un code HFSP_E_*. */
int apfs_format(const struct hfsfmt_ops *ops, void *ctx, const struct apfsfmt_opts *o);
#endif
