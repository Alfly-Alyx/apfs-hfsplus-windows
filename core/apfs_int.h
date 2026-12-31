/* SPDX-License-Identifier: GPL-2.0-only */
/* Partage interne du moteur APFS : lecture (apfs.c), arbres (apfs_tree.c),
 * transactions (apfs_tx.c), fichiers (apfs_write.c). */
#ifndef APFS_INT_H
#define APFS_INT_H
#include "apfs.h"
#include <string.h>

#define T_NXSB      1u
#define T_BTREE     2u
#define T_BTNODE    3u
#define T_SPACEMAN  5u
#define T_CIB       7u
#define T_FREEQ     9u
#define T_OMAP      11u
#define T_CPMAP     12u
#define T_FS        13u
#define T_REAPER    17u
#define O_PHYSICAL  0x40000000u
#define O_CRYPT     0x10000000u         /* noeud chiffre */
#define O_EPHEMERAL 0x80000000u

#define K_SNAPNAME  11u                 /* arbre des instantanes */
#define K_PHYS      2u
#define K_INODE     3u
#define K_XATTR     4u
#define K_SIBLING   5u
#define K_DSTREAM   6u
#define K_CRYPTO    7u                  /* etat de chiffrement : celui de tout le volume a pour numero CRYPTO_SOFT */
#define K_EXTENT    8u
#define K_DREC      9u
#define K_DIRSTATS  10u
#define K_SIBMAP    12u

#define ID_MASK     0x0fffffffffffffffull
#define LEN_MASK    0x00ffffffffffffffull
#define EXT_TWEAK   (1ull << 56)        /* plage chiffree : son numero de cle est une position de chiffrement */
#define EXT_AHEAD   (2ull << 56)        /* plage reservee au-dela de la taille */
#define CRYPTO_SOFT 4ull                /* cle de tout le volume, note dans les flux d'un volume chiffre par logiciel */
#define CLEAR       (~0ull)             /* dans une plage ou une carte : donnees encore en clair d'un volume en cours de chiffrement */
#define FS_MIXED    (1ull << 62)        /* superbloc du volume, a nous : en cours de chiffrement. Bit inconnu ailleurs, donc volume refuse */
#define HASH_MASK   0xfffffc00u
#define NODE_HEAD   56u
#define NODE_FOOT   40u
#define N_ROOT      1u
#define N_LEAF      2u
#define N_FIXED     4u

/* drapeaux internes d'un inode */
#define I_DIRSTATS      0x2ull
#define I_DS_ORIGIN     0x4ull
#define I_CLONED        0x10ull
#define I_SPARSE        0x200ull
#define I_EVER_CLONED   0x400ull
#define I_RSRC          0x4000ull
#define I_NO_RSRC       0x8000ull
#define I_PLAIN_SIZE    0x40000ull          /* IN_PLAIN vaut la taille une fois decompresse */
#define I_PURGEABLE     0x800000ull

static inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t le32(const uint8_t *p)
{ return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static inline void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static inline void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

/* ---- arbres B ---------------------------------------------------------- */

enum ap_kind {
    AP_OMAP,                    /* cles et valeurs fixes, enfants par numero de bloc */
    AP_CAT,                     /* fichiers d'un volume, enfants par oid */
    AP_EXT                      /* plages physiques, enfants par numero de bloc */
};
struct ap_tree {
    enum ap_kind kind;
    struct apfs_fs *fs;         /* volume proprietaire ; nul : le conteneur */
    uint64_t *root;             /* bloc de la racine, ou son oid (AP_CAT) */
};
struct ap_key { uint64_t id, num; const uint8_t *name; uint32_t type; };   /* name : fini par un zero, ou nul */
struct ap_rec { const uint8_t *k, *v; uint32_t klen, vlen; };

static inline struct ap_tree ap_omap(struct apfs_ct *c, struct apfs_fs *f)
{ struct ap_tree t = { AP_OMAP, f, f ? &f->s.omap : &c->omap }; return t; }
static inline struct ap_tree ap_cat(struct apfs_fs *f)
{ struct ap_tree t = { AP_CAT, f, &f->root }; return t; }
static inline struct ap_tree ap_ext(struct apfs_fs *f)
{ struct ap_tree t = { AP_EXT, f, &f->s.ext }; return t; }

enum { POS_NEW, POS_AT, POS_END };
struct ap_pos { uint8_t state, depth; uint16_t idx[APFS_DEPTH_MAX]; };

/* Pointeurs rendus : valables jusqu'au prochain appel qui lit un bloc. */
int  ap_block(struct apfs_ct *c, uint64_t block, uint32_t type, const uint8_t **out);
/* Noeud d'un volume chiffre : key le dechiffre ; nulle : bloc en clair. */
int  ap_block_key(struct apfs_ct *c, const struct xts_key *key, uint64_t block, uint32_t type, const uint8_t **out);
void ap_cache_drop(struct apfs_ct *c, uint64_t block);
int  ap_fs_open(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid);
/* Places des trousseaux des volumes (debut, longueur en blocs), selon celui du conteneur. */
/* Trousseau du conteneur, dechiffre ; a effacer puis rendre par ops->free. *len : octets d'entrees, en-tete du trousseau compris (16). */
int  ap_bag_load(struct apfs_ct *c, uint8_t **out, uint32_t *len);
int  ap_bag_runs(struct apfs_ct *c, uint64_t (*runs)[2], uint32_t max, uint32_t *n);
void ap_key_drop(struct apfs_ct *c, struct apfs_fs *f);
uint64_t ap_checksum(const uint8_t *b, uint32_t size);
int  ap_is_nxsb(const uint8_t *b, uint32_t size);
int  ap_node(struct apfs_ct *c, const struct ap_tree *t, uint64_t ref, uint32_t level, int root, const uint8_t **out);
int  ap_node_rec(const struct apfs_ct *c, const struct ap_tree *t, const uint8_t *n, uint32_t i, struct ap_rec *r);
int  ap_read_key(const struct ap_tree *t, const uint8_t *k, uint32_t klen, struct ap_key *out);
int  ap_key_cmp(const struct ap_key *a, const struct ap_key *b);
/* Nombre d'enregistrements < want (ou <= want si equal). */
int  ap_node_search(const struct apfs_ct *c, const struct ap_tree *t, const uint8_t *n, const struct ap_key *want,
                    int equal, uint32_t *out);
/* Bloc actuel d'un objet virtuel, et la transaction qui l'a ecrit. */
int  ap_omap_find(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid, uint64_t *block, uint64_t *xid);
int  ap_seek(struct apfs_ct *c, const struct ap_tree *t, const struct ap_key *want, struct ap_pos *p);
int  ap_next(struct apfs_ct *c, const struct ap_tree *t, struct ap_pos *p);
int  ap_get(struct apfs_ct *c, const struct ap_tree *t, const struct ap_pos *p, struct ap_rec *r, struct ap_key *k);
/* Dernier enregistrement <= want. */
int  ap_last_le(struct apfs_ct *c, const struct ap_tree *t, const struct ap_key *want, struct ap_rec *r, struct ap_key *k);

int  apfs_xattr(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, const uint8_t **data, uint64_t *size,
                uint64_t *stream);

/* ---- noms --------------------------------------------------------------- */
/* Cherche une entree ; rend sa cle (nom compris) dans key, et sa valeur dans *r. */
int  ap_find_name(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len, struct ap_rec *r);
/* Cle d'une entree de dossier. key : 12 + 256 octets. HFSP_E_INVAL : nom impossible. */
int  ap_name_key(struct apfs_ct *c, const struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
                 uint8_t *key, uint32_t *klen, uint32_t *head);
/* Nom Windows vers UTF-8, zero final compris. */
int  ap_to_utf16(const uint8_t *p, uint32_t len, uint32_t max, uint16_t *out, uint16_t *outlen);
uint32_t ap_utf8_get(const uint8_t *p, uint32_t len, uint32_t *c);     /* octets lus, 0 : texte invalide */
uint32_t ap_utf8_put(uint8_t *o, uint32_t c);
/* Empreinte d'un nom, sans son zero final. */
int  ap_utf8_hash(struct apfs_ct *c, const struct apfs_fs *f, const uint8_t *name, uint32_t len, uint32_t *hash);
int  ap_to_utf8(const uint16_t *name, uint32_t len, uint8_t *out, uint32_t max, uint32_t *outlen);

/* ---- transactions ------------------------------------------------------- */

/* key : a chiffrer en l'ecrivant ; la page, elle, reste en clair. */
struct ap_page { struct ap_page *next, *hnext; uint64_t block; uint8_t *data; const struct xts_key *key; uint32_t op; uint8_t raw, dead; };
struct ap_undo { struct ap_page *p; uint8_t *old; uint8_t dead; };      /* old nul : page nee dans l'operation */
struct ap_range { uint64_t xid, start, len; };
struct ap_list { struct ap_range *r; uint32_t n, cap; };
struct ap_chunk { uint64_t xid, bitmap, moved; uint8_t *bits; uint32_t count, free; uint8_t dirty, lost; };
struct ap_eph { uint32_t type, subtype, size, pad; uint64_t fs, oid; uint8_t *data; };
struct ap_scratch { uint8_t *copy, *copy2; struct ap_rec *rec; };

#define AP_HASH 1024u
#define AP_INO_MAX 2048u
struct apfs_w {
    uint32_t sector;
    int64_t now;
    uint8_t open, broken, dirty, closing, committing;
    uint8_t unpack;             /* un fichier compresse est en cours de conversion : voir apfs_unpack */
    uint8_t odd, stale;         /* verification : comptes de l'espace a refaire ; gestionnaire d'une transaction passee */
    /* pages modifiees */
    struct ap_page *hash[AP_HASH], *pages;
    uint32_t npages, op, nundo, capundo;
    struct ap_undo *undo;
    uint64_t save_oid, save_free, save_omap, save_nxomap;
    /* espace */
    uint32_t bpc, per_cib, nchunks, ncibs, ndirty, maxdirty, capfree;
    struct ap_chunk *chunk;
    uint64_t free, reserve, meta_hint, data_hint;
    struct ap_list freed, allocs, fq[2];    /* 0 : pool interne, 1 : disque */
    struct ap_list trim;        /* rendus a la carte par la transaction en cours */
    uint32_t freed_mark;
    uint8_t *ipmap;
    uint64_t ipbase, ipblocks;
    uint32_t ipmaps;
    /* objets ephemeres */
    struct ap_eph *eph;
    uint32_t neph;
    uint8_t *sm;
    uint32_t smlen;
    uint8_t *fqroot[2];
    uint64_t fqoid[2], *fqchild[2];
    uint32_t nfqchild[2], fqlimit[2];
    uint64_t next_oid, nxomap;
    struct ap_scratch s[2];     /* 0 : omap, 1 : autres arbres */
    uint8_t *ino, *key, *val;   /* AP_INO_MAX chacun */
};

int  ap_begin(struct apfs_ct *c);
int  ap_end(struct apfs_ct *c, int e);              /* e non nul : tout est annule */
int  ap_commit(struct apfs_ct *c);
/* Efface les blocs libres d'un morceau de l'espace, a partir de *at. *at : la suite ; ~0 : fini. */
int  ap_wipe_free(struct apfs_ct *c, uint64_t *at);
void ap_close(struct apfs_ct *c);
/* Fait repasser l'appel apres une validation quand la place rendue n'est pas encore reutilisable. */
#define AP_RUN(c, e, call) do { int ap_try; \
    for (ap_try = 0; ; ap_try++) { \
        (e) = ap_begin(c); if (!(e)) (e) = (call); (e) = ap_end(c, e); \
        if ((e) != HFSP_E_NOSPACE || ap_try || ap_commit(c)) break; } } while (0)
struct ap_page *ap_page_find(const struct apfs_w *w, uint64_t block);
int  ap_page_new(struct apfs_ct *c, uint64_t block, int raw, struct ap_page **out);
int  ap_touch(struct apfs_ct *c, struct ap_page *p);
/* Premiere place libre de want blocs d'un seul tenant, a partir de *start si possible. */
int  ap_find_run(struct apfs_ct *c, uint64_t want, uint64_t *start);
/* Alloue de 1 a want blocs d'un seul tenant. goal : bloc prefere, 0 sinon. */
int  ap_zero(struct apfs_ct *c, uint64_t start, uint64_t len);
int  ap_alloc(struct apfs_ct *c, struct apfs_fs *f, uint64_t want, int data, uint64_t goal, uint64_t *start, uint64_t *got);
/* Vrai (1) si tous ces blocs sont notes occupes ; negatif : erreur. */
int  ap_all_used(struct apfs_ct *c, uint64_t start, uint64_t len);
int  ap_free(struct apfs_ct *c, struct apfs_fs *f, uint64_t start, uint64_t len);
int  ap_chunk_load(struct apfs_ct *c, struct ap_chunk *k);
int  ap_list_add(struct apfs_ct *c, struct ap_list *l, uint64_t xid, uint64_t start, uint64_t len);

/* ---- modification des arbres -------------------------------------------- */
int  ap_put(struct apfs_ct *c, const struct ap_tree *t, const uint8_t *k, uint32_t klen, const uint8_t *v, uint32_t vlen);
int  ap_del(struct apfs_ct *c, const struct ap_tree *t, const uint8_t *k, uint32_t klen);   /* HFSP_E_NOTFOUND */
/* Racine vide d'un arbre neuf : bloc, ou oid pour AP_CAT (note dans l'omap de t->fs). */
int  ap_root_new(struct apfs_ct *c, const struct ap_tree *t, uint32_t subtype, uint64_t *root);
/* Reecrit ailleurs, chiffre, un noeud encore en clair. */
int  ap_node_seal(struct apfs_ct *c, const struct ap_tree *t, uint64_t oid);
int  ap_node_free(struct apfs_ct *c, const struct ap_tree *t, uint64_t ref);
int  ap_omap_set(struct apfs_ct *c, struct apfs_fs *f, uint64_t oid, uint64_t block);

/* ---- inodes ------------------------------------------------------------- */
struct ap_ino { uint64_t id; uint32_t len; uint8_t *v; };      /* v : AP_INO_MAX octets */
#define IN_PARENT   0
#define IN_STREAM   8
#define IN_CREATE   16
#define IN_MODIFY   24
#define IN_CHANGE   32
#define IN_ACCESS   40
#define IN_FLAGS    48
#define IN_LINKS    56              /* dossier : nombre d'elements */
#define IN_GEN      64
#define IN_BSD      68
#define IN_OWNER    72
#define IN_GROUP    76
#define IN_MODE     80
#define IN_PLAIN    84
#define IN_FIELDS   92
#define X_NAME      4
#define X_DSTREAM   8
#define X_DIRSTATS  10
#define X_SPARSE    13
/* Position des donnees d'un champ supplementaire, 0 s'il est absent. */
uint32_t ap_field(const struct ap_ino *n, uint32_t type, uint32_t *size);
/* Ajoute, remplace, ou retire (data nul) un champ. tmp : AP_INO_MAX octets. */
int  ap_field_set(uint8_t *tmp, struct ap_ino *n, uint32_t type, uint32_t flags, const void *data, uint32_t size);
#endif
