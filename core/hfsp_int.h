/* SPDX-License-Identifier: GPL-2.0-only */
/* Interne au moteur HFS : partage entre la lecture (hfsp.c), le journal
 * (hfsp_log.c) et l'ecriture (hfsp_write.c). */
#ifndef HFSP_INT_H
#define HFSP_INT_H
#include <string.h>
#include "hfsp.h"

#define CNID_EXT      3u
#define CNID_CAT      4u
#define CNID_ALLOC    6u
#define CNID_ATTR     8u
#define HI_E_LOG      (-100)    /* l'operation ne tient pas avec les precedentes dans le journal */

static inline uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return ((uint32_t)be16(p) << 16) | be16(p + 2); }
static inline uint64_t be64(const uint8_t *p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
static inline void wb16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wb32(uint8_t *p, uint32_t v) { wb16(p, v >> 16); wb16(p + 2, v); }
static inline void wb64(uint8_t *p, uint64_t v) { wb32(p, (uint32_t)(v >> 32)); wb32(p + 4, (uint32_t)v); }

/* ---- pages de metadonnees --------------------------------------------- */

struct hi_page {
    struct hi_page *hnext, *prev, *next, *unext;
    uint64_t no;
    uint8_t *data, *undo;       /* undo : contenu avant l'operation en cours */
    uint8_t dirty, was_dirty;
};

/* Etat qui accompagne les pages : copie au debut d'une operation, repris si elle echoue. */
struct hi_state {
    uint32_t free_blocks, next_alloc, next_cnid, file_count, folder_count, root_files, root_dirs;
    uint32_t npend, pend_blocks;
    struct hfsp_fork ext, cat, attr;
    uint8_t alt;                /* l'en-tete de secours est a recopier */
};

enum hi_log { LOG_NONE, LOG_APPLE, LOG_OWN };

#define HI_HASH 1024
struct hfsp_w {
    uint32_t ps;                /* taille d'une page : jamais de donnees de fichier a cote des metadonnees */
    uint32_t sector;
    struct hi_page *hash[HI_HASH];
    struct hi_page clean, dirty;/* listes circulaires ; clean : la plus recente en tete */
    uint32_t nclean, ndirty, maxclean;
    struct hi_page *undo;
    struct hi_state st, saved;
    struct hfsp_extent *pend;   /* blocs liberes, rendus a la carte a la validation */
    uint32_t pend_cap;
    struct hfsp_btree attr;
    struct hfsp_map bitmap;     /* HFS+ ; HFS simple : bitmap_off */
    uint64_t bitmap_off;
    uint8_t rw, dead, in_op, marked, changed;
    uint8_t unpack;             /* un fichier compresse est en cours de conversion : voir hfsp_unpack */
    uint32_t now_gmt, now_local;
    /* journal */
    enum hi_log log;
    uint64_t log_off, log_size; /* octets, dans la partition */
    uint32_t log_unit;          /* jhdr_size */
    uint32_t log_blhdr, log_seq;
    uint64_t log_cap;           /* octets de pages acceptes par transaction */
    uint32_t res_start, res_count; /* blocs libres pretes a notre journal */
    uint32_t vh_sum;
    uint8_t trusted;            /* le journal garantit l'etat du volume */
    uint8_t *io;                /* tampon d'ecriture groupee */
    uint8_t *nb;                /* 4 noeuds */
    uint8_t *bm;                /* tampon de la carte */
#ifdef ESSAI_ALIAS          /* les attributs que l'essai ecrit sont plus longs */
    uint8_t rec[1200], ents[8192];
#else
    uint8_t rec[1200], ents[3 * 560];
#endif
};
#define HI_IO (128u * 1024)

static inline uint64_t hi_vh_off(const struct hfsp_vol *v) { return v->plain ? 1024 : v->base + 1024; }

int  hi_w_open(struct hfsp_vol *v, uint32_t sector);
void hi_w_close(struct hfsp_vol *v);
int  hi_read(struct hfsp_vol *v, uint64_t off, void *buf, uint32_t len);
int  hi_write(struct hfsp_vol *v, uint64_t off, const void *buf, uint32_t len);
void hi_op_begin(struct hfsp_vol *v);
int  hi_op_end(struct hfsp_vol *v, int e);
uint64_t hi_tx_pages(const struct hfsp_vol *v);
void hi_drop_nodes(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node); /* bt NULL : tout */

/* Journal. hi_log_replay : au montage, relit un journal non vide dans les pages. */
int  hi_log_replay(struct hfsp_vol *v, const uint8_t *vh);
int  hi_log_begin(struct hfsp_vol *v);          /* ouvre le journal pour ecrire ; videe si elle etait pleine */
int  hi_log_commit(struct hfsp_vol *v);         /* pages modifiees vers le disque, tout ou rien */
int  hi_log_end(struct hfsp_vol *v);
int  hi_log_settle(struct hfsp_vol *v, uint32_t sector, int *done);  /* journal relu : ecrit sa suite et le vide */

/* ---- lecture ---------------------------------------------------------- */

struct ext_key { uint32_t cnid, block; uint8_t fork; };
struct cat_key { uint32_t parent; const uint16_t *name; uint32_t len; };
typedef int (*key_cmp)(const struct hfsp_btree *bt, const void *want, const uint8_t *key, uint32_t klen);

int  hi_plain_to_disk(const uint16_t *in, uint32_t len, uint16_t *out);
int  hi_map_add(struct hfsp_vol *v, struct hfsp_map *m, uint32_t fb, uint32_t db, uint32_t n);
int  hi_read_mapped(struct hfsp_vol *v, const struct hfsp_map *m, uint64_t off, uint8_t *buf, uint32_t len);
int  hi_get_node(struct hfsp_vol *v, struct hfsp_btree *bt, uint32_t node, const uint8_t **out);
int  hi_node_rec(const struct hfsp_btree *bt, const uint8_t *n, uint32_t rec,
                 const uint8_t **key, uint32_t *klen, const uint8_t **data, uint32_t *dlen);
struct attr_key { uint32_t id, start, len; uint8_t name[254]; };
int  hi_cmp_attr(const struct hfsp_btree *bt, const void *want, const uint8_t *k, uint32_t kl);
void hi_attr_close(struct hfsp_vol *v);
int  hi_bt_open(struct hfsp_vol *v, struct hfsp_btree *bt, const struct hfsp_fork *f, uint32_t cnid);
int  hi_bt_find(struct hfsp_vol *v, struct hfsp_btree *bt, const void *want, key_cmp cmp,
                uint32_t *node, uint32_t *rec, int *exact);
int  hi_cmp_ext(const struct hfsp_btree *bt, const void *want, const uint8_t *k, uint32_t kl);
int  hi_cmp_cat(const struct hfsp_btree *bt, const void *want, const uint8_t *k, uint32_t kl);
uint32_t hi_ext_count(const struct hfsp_vol *v, const uint8_t *d, uint32_t i);
void hi_parse_fork(const uint8_t *p, struct hfsp_fork *f);
void hi_plain_fork(const struct hfsp_vol *v, uint32_t size, uint32_t phys, const uint8_t *ext, struct hfsp_fork *f);
int  hi_parse_rec(const struct hfsp_vol *v, const uint8_t *d, uint32_t dl, struct hfsp_info *o, uint32_t *link);
int  hi_cat_find(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                 const uint8_t **k, uint32_t *kl, const uint8_t **d, uint32_t *dl);
int  hi_follow_link(struct hfsp_vol *v, struct hfsp_info *o, uint32_t link);
int  hi_get_thread(struct hfsp_vol *v, uint32_t cnid, uint32_t *parent, uint16_t *name, uint32_t *len);
static inline int hi_is_journal(const struct hfsp_vol *v, uint32_t cnid)
{ return cnid && (cnid == v->journal_files[0] || cnid == v->journal_files[1]); }
#endif
