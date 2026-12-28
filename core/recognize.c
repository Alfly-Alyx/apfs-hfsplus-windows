// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include "recognize.h"
#include "cs.h"

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

/* Marques a place fixe, par ordre de bloc de 4 Kio ; loin de ce que nos en-tetes occupent. Les outils de formatage effacent en general celles des autres. */
static const struct { uint32_t at; uint8_t len; char mark[13]; } marks[] = {
    { 0, 6, "LUKS\xba\xbe" }, { 0, 4, "XFSB" }, { 0, 4, "\xfc\x4e\x2b\xa9" }, { 0, 4, "\xa9\x2b\x4e\xfc" },  /* chiffrement, XFS, md 1.1 */
    { 3, 8, "-FVE-FS-" }, { 3, 8, "ReFS\0\0\0\0" },                                                             /* BitLocker, ReFS */
    { 0, 8, "LABELONE" }, { 512, 8, "LABELONE" }, { 1536, 8, "LABELONE" },                                      /* LVM ; 1024 : notre en-tete, ou APFS ci-dessous */
    { 4086, 10, "SWAPSPACE2" }, { 4086, 10, "SWAP-SPACE" },
    { 4096, 4, "\xfc\x4e\x2b\xa9" }, { 4096, 4, "\xa9\x2b\x4e\xfc" },                                       /* md 1.2 */
    { 4096 + 24, 4, "\xc6\x85\x73\xf6" },                                                                       /* bcache, bcachefs */
    { 8192, 6, "OCFSV2" }, { 8192 + 52, 6, "ReIsEr" }, { 8192 + 1372, 4, "\x54\x19\x01\0" }, { 32768, 4, "JFS1" }, /* OCFS2, ReiserFS, UFS1, JFS */
    { 65536 + 52, 6, "ReIsEr" }, { 65536, 7, "ReIsEr4" }, { 65536 + 64, 8, "_BHRfS_M" }, { 65536, 4, "\x01\x16\x19\x70" },
    { 65536 + 1372, 4, "\x19\x01\x54\x19" },                                                                   /* Btrfs, GFS2, UFS2 */
};
/* Dans le bloc 0 d'un APFS, la ou HFS et HFS+ ont leur propre en-tete. */
static const struct { uint32_t at; uint8_t len; char mark[9]; } over_apfs[] = {
    { 1024, 8, "LABELONE" }, { 1024, 4, "\x10\x20\xf5\xf2" },                                               /* LVM, F2FS */
};

#define ZFS_AT 131072u
#define ZFS_MAX 128

/* Le noyau n'a que quelques Kio de pile : tout passe par ce tampon. */
#define BUF 4096u

static int read_at(const struct hfsp_ops *ops, void *ctx, uint64_t size, uint64_t at, uint8_t *b, uint32_t n)
{
    if (at > size || n > size - at) { memset(b, 0, n); return HFSP_OK; }
    return ops->read(ctx, at, b, n);
}

/* Un formatage FAT ou NTFS garde ce qu'il n'utilise pas des premiers Kio. */
static int boot_sector(const uint8_t *b)
{
    if (b[510] != 0x55 || b[511] != 0xaa || (b[0] != 0xeb && b[0] != 0xe9)) return 0;
    return !memcmp(b + 3, "NTFS    ", 8) || !memcmp(b + 3, "EXFAT   ", 8) || !memcmp(b + 54, "FAT", 3) || !memcmp(b + 82, "FAT32", 5);
}

/* En fin de volume : md 1.0 et 0.90, RAID d'Apple, de cartes meres (DDF, Intel). */
static int foreign_end(const struct hfsp_ops *ops, void *ctx, uint64_t size, uint8_t *b, int *yes)
{
    uint64_t at[4];
    uint32_t i, k = 0;
    int e;
    *yes = 0;
    if (size < 262144) return HFSP_OK;
    at[k++] = ((size / 512 - 16) & ~7ull) * 512;
    at[k++] = (size & ~65535ull) - 65536;
    at[k++] = (size / 4096 - 1) * 4096;
    for (i = 0; i < k; i++) {
        e = read_at(ops, ctx, size, at[i], b, 512);
        if (e) return e;
        if (le32(b) == 0xa92b4efc || be32(b) == 0xa92b4efc || !memcmp(b, "AppleRAID", 9)) { *yes = 1; return HFSP_OK; }
    }
    e = read_at(ops, ctx, size, (size / 512 - 2) * 512, b, 1024);
    if (!e && (!memcmp(b, "Intel Raid ISM Cfg Sig.", 23) || be32(b + 512) == 0xde11de11)) *yes = 1;
    return e;
}

static int foreign(const struct hfsp_ops *ops, void *ctx, uint64_t size, int kind, uint8_t *b, int *yes)
{
    uint32_t i, n = 0, have = 0;
    int e = read_at(ops, ctx, size, 0, b, BUF);
    *yes = 1;
    if (e) return e;
    if (boot_sector(b)) return HFSP_OK;
    if (kind == KIND_APFS || kind == KIND_CS) {
        for (i = 0; i < sizeof(over_apfs) / sizeof(*over_apfs); i++) if (!memcmp(b + over_apfs[i].at, over_apfs[i].mark, over_apfs[i].len)) return HFSP_OK;
        if (le16(b + 1080) == 0xef53 && le32(b + 1048) <= 6 && le32(b + 1100) <= 1) return HFSP_OK;     /* ext2, 3, 4 : taille de bloc, version */
        if (le16(b + 1030) == 0x3434 && le32(b + 1024) == 2) return HFSP_OK;                            /* NILFS2 */
    } else if (!memcmp(b + 88, "CS", 2) && le16(b + 8) == 1 && le16(b + 10) == 0x10) return HFSP_OK;    /* Core Storage */
    for (i = 0; i < sizeof(marks) / sizeof(*marks); i++) {
        uint32_t at = marks[i].at / BUF * BUF;
        if (at != have) { e = read_at(ops, ctx, size, have = at, b, BUF); if (e) return e; }
        if (!memcmp(b + (marks[i].at - at), marks[i].mark, marks[i].len)) return HFSP_OK;
    }
    /* ZFS : 128 places tournantes, d'un Kio. Quatre suffisent, une seule pourrait etre un hasard. */
    for (i = 0; i < ZFS_MAX && n < 4; i++) {
        if (!(i % (BUF / 1024))) { e = read_at(ops, ctx, size, ZFS_AT + 1024 * i, b, BUF); if (e) return e; }
        n += le32(b + i % (BUF / 1024) * 1024) == 0x00bab10c || be32(b + i % (BUF / 1024) * 1024 + 4) == 0x00bab10c;
    }
    if (n == 4) return HFSP_OK;
    return foreign_end(ops, ctx, size, b, yes);
}

int recognize(const struct hfsp_ops *ops, void *ctx, uint64_t size, int *kind)
{
    uint8_t *b;
    const uint8_t *h;
    int e, other;
    *kind = KIND_NONE;
    if (size < 4096) return HFSP_OK;
    b = ops->alloc(ctx, BUF);
    if (!b) return HFSP_E_NOMEM;
    h = b + 1024;
    e = ops->read(ctx, 0, b, 2048);
    if (e) goto out;
    /* APFS ecrit tout son bloc 0 : un en-tete HFS+ dedans est plus recent que lui. */
    if (!memcmp(h, "H+\0\4", 4) || !memcmp(h, "HX\0\5", 4)) *kind = KIND_HFSP;
    else if (!memcmp(b + 32, "NXSB", 4) && !(!memcmp(h, "BD", 2) && hfs_head_ok(h, size))) *kind = KIND_APFS;
    else if (!memcmp(h, "BD", 2) && memcmp(h + 124, "HX", 2)) *kind = memcmp(h + 124, "H+", 2) ? KIND_HFS : KIND_WRAPPED;
    /* CoreStorage remplit aussi son bloc 0 : un en-tete HFS+ a sa place habituelle est plus recent. */
    if (!*kind && cs_head_ok(b)) *kind = KIND_CS;
    if (!*kind) goto out;
    e = foreign(ops, ctx, size, *kind, b, &other);
    if (e || other) *kind = KIND_NONE;
out:
    ops->free(ctx, b);
    return e;
}

int hfs_head_ok(const uint8_t *h, uint64_t size)
{
    uint32_t sig = be16(h), bs;
    if (sig == 0x4244) {
        bs = be32(h + 0x14);
        return bs >= 512 && !(bs % 512) && be16(h + 0x12) && h[0x24] <= 27 && (uint64_t)be16(h + 0x1c) * 512 + (uint64_t)be16(h + 0x12) * bs <= size &&
               (uint64_t)be16(h + 0x0e) * 512 + (be16(h + 0x12) + 7) / 8 <= (uint64_t)be16(h + 0x1c) * 512;
    }
    if (!((sig == 0x482b && be16(h + 2) == 4) || (sig == 0x4858 && be16(h + 2) == 5))) return 0;
    bs = be32(h + 40);
    return bs >= 512 && !(bs & (bs - 1)) && bs <= 1u << 30 && be32(h + 44) && (uint64_t)be32(h + 44) * bs <= size;
}

/* ---- types de partition ----------------------------------------------- */

/* Octets tels que sur le disque et dans un GUID de Windows. */
static const uint8_t ours[][16] = {
    { 0xef, 0x57, 0x34, 0x7c, 0, 0, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac },              /* APFS */
    { 0x00, 0x53, 0x46, 0x48, 0, 0, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac },              /* HFS, HFS+ */
};
static const uint8_t storage[16] = { 0x72, 0x6f, 0x74, 0x53, 0x67, 0x61, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac };   /* CoreStorage */
static const uint8_t basic[16] = { 0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7 };
static const uint8_t never[][16] = {
    { 0x44, 0x49, 0x41, 0x52, 0, 0, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac },              /* RAID d'Apple */
    { 0x44, 0x49, 0x41, 0x52, 0x4f, 0x5f, 0xaa, 0x11, 0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac },        /* le meme, hors ligne */
    { 0x0f, 0x88, 0x9d, 0xa1, 0xfc, 0x05, 0x3b, 0x4d, 0xa0, 0x06, 0x74, 0x3f, 0x0f, 0x84, 0x91, 0x1e },     /* RAID de Linux */
    { 0x79, 0xd3, 0xd6, 0xe6, 0x07, 0xf5, 0xc2, 0x44, 0xa2, 0x3c, 0x23, 0x8f, 0x2a, 0x3d, 0xf9, 0x28 },     /* LVM */
    { 0xcb, 0x7c, 0x7d, 0xca, 0xed, 0x63, 0x53, 0x4c, 0x86, 0x1c, 0x17, 0x42, 0x53, 0x60, 0x59, 0xcc },     /* LUKS */
    { 0xc9, 0xc5, 0xfe, 0x7f, 0x00, 0x2d, 0xb7, 0x49, 0x89, 0x41, 0x3e, 0xa1, 0x0a, 0x55, 0x86, 0xb7 },     /* dm-crypt */
    { 0x6d, 0xfd, 0x57, 0x06, 0xab, 0xa4, 0xc4, 0x43, 0x84, 0xe5, 0x09, 0x33, 0xc8, 0x4b, 0x4f, 0x4f },     /* memoire d'echange de Linux */
    { 0xc3, 0x8c, 0x89, 0x6a, 0xd2, 0x1d, 0xb2, 0x11, 0x99, 0xa6, 0x08, 0x00, 0x20, 0x73, 0x66, 0x31 },     /* ZFS */
    { 0xba, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b },     /* ZFS de FreeBSD */
    { 0x8f, 0xaf, 0x5c, 0xe7, 0x80, 0xf6, 0xee, 0x4c, 0xaf, 0xa3, 0xb0, 0x01, 0xe5, 0x6e, 0xfc, 0x2d },     /* espaces de stockage */
};

enum part_type part_type_gpt(const uint8_t guid[16])
{
    uint32_t i;
    for (i = 0; i < sizeof(ours) / 16; i++) if (!memcmp(guid, ours[i], 16)) return PART_OURS;
    if (!memcmp(guid, storage, 16)) return PART_CS;
    for (i = 0; i < sizeof(never) / 16; i++) if (!memcmp(guid, never[i], 16)) return PART_FOREIGN;
    return memcmp(guid, basic, 16) ? PART_OTHER : PART_UNKNOWN;
}

enum part_type part_type_mbr(uint8_t type)
{
    switch (type) {
    case 0xaf: return PART_OURS;
    case 0x82: case 0x8e: case 0xe8: case 0xfd: return PART_FOREIGN;
    case 0: case 1: case 4: case 6: case 7: case 0xb: case 0xc: case 0xe: return PART_UNKNOWN;      /* types donnes d'office par Windows */
    }
    return PART_OTHER;
}

/* Le type de la partition suffit : son en-tete peut etre abime, et sa copie bonne. Sous un autre type, ce serait un reste. */
int is_storage(enum part_type type, int kind) { return type == PART_CS || (kind == KIND_CS && type != PART_OTHER); }
