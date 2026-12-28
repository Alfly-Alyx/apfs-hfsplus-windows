/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Moteur HFS+ et HFS simple. Aucun appel au systeme : tout passe par
 * struct hfsp_ops, pour etre compile dans le pilote et dans les tests.
 *
 * L'appelant doit serialiser les appels sur un meme volume (cache de noeuds).
 */
#ifndef HFSP_H
#define HFSP_H
#include <stddef.h>
#include <stdint.h>

enum hfsp_err {
    HFSP_OK = 0,
    HFSP_E_IO = -1,           /* lecture du disque impossible */
    HFSP_E_NOMEM = -2,
    HFSP_E_NOTFOUND = -3,
    HFSP_E_CORRUPT = -4,      /* structure invalide sur le disque */
    HFSP_E_NOTHFS = -5,       /* ce n'est pas un volume connu */
    HFSP_E_UNSUPPORTED = -6,
    HFSP_E_END = -7,          /* fin de liste */
    HFSP_E_INVAL = -8,
    HFSP_E_NOSPACE = -9,
    HFSP_E_EXIST = -10,
    HFSP_E_NOTEMPTY = -11,
    HFSP_E_READONLY = -12,
    HFSP_E_LOCKED = -13,      /* chiffre, et la cle n'a pas ete donnee */
    HFSP_E_PASSWORD = -14     /* ce mot de passe n'est pas le bon */
};

#define HFSP_NAME_MAX   255
#define HFSP_ROOT_CNID  2u

struct hfsp_span { uint64_t off, len; };      /* octets, dans la partition */

struct hfsp_ops {
    /* Lit len octets a l'offset off du volume, sans contrainte d'alignement. */
    int (*read)(void *ctx, uint64_t off, void *buf, uint32_t len);
    void *(*alloc)(void *ctx, size_t len);
    void (*free)(void *ctx, void *p);
    /* Seulement pour ecrire : off et len multiples du secteur donne a hfsp_rw_begin.
     * flush : tout ce qui est ecrit avant est sur le support avant ce qui suit. */
    int (*write)(void *ctx, uint64_t off, const void *buf, uint32_t len);
    int (*flush)(void *ctx);
    /* Facultatif (TRIM) : plus rien sur le disque ne designe ces octets, leur contenu peut disparaitre.
     * Appele seulement apres la validation qui les a rendus. */
    void (*discard)(void *ctx, const struct hfsp_span *s, uint32_t n);
};
#define HFSP_SPANS 8         /* au plus par appel de discard */

struct hfsp_extent { uint32_t start, count; };

struct hfsp_fork {
    uint64_t size;
    uint32_t blocks;
    struct hfsp_extent ext[8];
};

/* Une plage contigue d'un fichier. */
struct hfsp_run { uint32_t file_block, disk_block, count; };

struct hfsp_map {
    uint32_t nruns, cap;
    struct hfsp_run *runs;
};

struct hfsp_btree {
    struct hfsp_map map;
    uint64_t size;
    uint32_t node_size, root, first_leaf, node_count;
    uint32_t last_leaf, leaf_recs, free_nodes, clump, hint, cnid;
    uint16_t depth, max_key;
    uint8_t big_index;        /* cles d'index de longueur variable */
    uint8_t binary_compare;   /* HFSX sensible a la casse */
    uint8_t plain;
};

/* Attributs du volume sans sens connu, ou connus mais non geres : contenu chiffre (30), dates etendues (29). */
#define HFSP_ATTR_UNKNOWN 0x7fff407fu

#define HFSP_CACHE_NODES 32
struct hfsp_cache_slot { struct hfsp_btree *bt; uint32_t node; uint32_t stamp; uint8_t *data; };

struct hfsp_vol {
    const struct hfsp_ops *ops;
    void *ctx;
    uint64_t base;            /* debut du HFS+ dans la partition (enveloppe HFS) */
    uint64_t part_size;
    uint32_t block_size, total_blocks, free_blocks;
    uint32_t file_count, folder_count;
    uint32_t create_date;     /* heure locale, secondes depuis 1904 */
    uint8_t uuid[8];
    uint32_t journal_files[2];  /* .journal et .journal_info_block : ni modifies, ni deplaces, ni supprimes */
    uint8_t hfsx, journaled, unclean;
    uint8_t damaged;            /* note comme incoherent par un systeme precedent, ou journal illisible : a reparer */
    uint8_t locked;           /* protege en ecriture par son en-tete */
    uint8_t strange;          /* utilise une fonction inconnue ici : jamais modifie, ni annonce abime, ni repare */
    struct hfsp_btree attr;   /* attributs, ouverts a la demande : passer par hfsp_xattr */
    struct hfsp_fork attr_fork;
    uint8_t attr_open;
    uint32_t gen;             /* change a chaque modification */
    struct hfsp_w *w;         /* pages en memoire : ecriture, ou journal relu */
    uint8_t plain;            /* HFS simple */
    struct hfsp_btree cat, ext;
    uint32_t private_dir;     /* dossier cache des liens physiques, 0 si absent */
    struct hfsp_cache_slot cache[HFSP_CACHE_NODES];
    uint32_t stamp;
    uint16_t label[HFSP_NAME_MAX];
    uint16_t label_len;
};

enum hfsp_kind { HFSP_DIR = 1, HFSP_FILE = 2, HFSP_SYMLINK = 3, HFSP_SPECIAL = 4 };

struct hfsp_info {
    uint32_t cnid, parent;
    uint8_t kind;
    uint8_t compressed;       /* contenu dans un attribut ou la branche de ressources */
    uint8_t invisible;
    uint8_t locked;           /* fichier verrouille par le Finder */
    uint8_t alias;            /* note comme alias par le Finder */
    uint32_t links;
    uint32_t create, modify, access; /* GMT, secondes depuis 1904 */
    struct hfsp_fork data;
    uint64_t rsrc_size;
    struct hfsp_fork rsrc;    /* rempli pour un alias ou un fichier compresse */
};

/* gen et last : retrouvent la place si le volume a change entre deux appels. */
struct hfsp_dirpos { uint32_t node, rec, gen; uint16_t last_len, last[HFSP_NAME_MAX]; uint8_t started; };

int  hfsp_mount(struct hfsp_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size);
void hfsp_unmount(struct hfsp_vol *v);

/* Noms en UTF-16 hote, forme Windows (composee, caracteres interdits remplaces). */
int  hfsp_get(struct hfsp_vol *v, uint32_t cnid, struct hfsp_info *out);
/* Nom d'un objet et son dossier. HFSP_E_NOTFOUND : inconnu, ou fichier HFS sans fil. name : HFSP_NAME_MAX unites. */
/* Attribut range dans l'arbre des attributs ; name en ASCII. HFSP_E_UNSUPPORTED : range ailleurs, ou plus long que max. */
int  hfsp_xattr(struct hfsp_vol *v, uint32_t cnid, const char *name, uint8_t *out, uint32_t max, uint32_t *len);
int  hfsp_name(struct hfsp_vol *v, uint32_t cnid, uint32_t *parent, uint16_t *name, uint16_t *len);
int  hfsp_lookup(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                 struct hfsp_info *out, uint16_t *real_name, uint16_t *real_len);
int  hfsp_readdir(struct hfsp_vol *v, uint32_t dir, struct hfsp_dirpos *pos,
                  uint16_t *name, uint16_t *len, struct hfsp_info *out);

/* Construit la liste complete des plages d'un fork (0 = donnees). */
int  hfsp_map_fork(struct hfsp_vol *v, uint32_t cnid, uint8_t fork, const struct hfsp_fork *f,
                   struct hfsp_map *map);
void hfsp_map_free(struct hfsp_vol *v, struct hfsp_map *map);
/* Traduit un offset de fichier en offset de partition ; *run = octets contigus. */
int  hfsp_map_offset(const struct hfsp_vol *v, const struct hfsp_map *map, uint64_t off,
                     uint64_t *disk, uint64_t *run);

/* ---- ecriture ---------------------------------------------------------
 *
 * Les modifications restent en memoire jusqu'a hfsp_sync, ou jusqu'a ce que le
 * journal soit assez rempli. Elles arrivent alors sur le disque toutes ou
 * aucune : par le journal d'Apple s'il existe, sinon par un journal a nous dans
 * des blocs libres. Une operation qui echoue ne change rien.
 *
 * Donnees : reserver les blocs (hfsp_reserve), ecrire les donnees, puis donner
 * la taille (hfsp_set_size). La taille ne doit jamais depasser ce qui est ecrit.
 * Un fichier est designe par son dossier et son numero, comme dans hfsp_info.
 */
/* HFSP_E_READONLY : volume verrouille, mal ferme et sans journal, ou enveloppe HFS. */
int  hfsp_rw_begin(struct hfsp_vol *v, uint32_t sector, uint32_t now_gmt, uint32_t now_local);
int  hfsp_rw_end(struct hfsp_vol *v);           /* valide, puis marque le volume ferme */
void hfsp_now(struct hfsp_vol *v, uint32_t gmt, uint32_t local);
int  hfsp_sync(struct hfsp_vol *v);
int  hfsp_is_dirty(const struct hfsp_vol *v);
int  hfsp_create(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, int dir,
                 struct hfsp_info *out);
/* Defragmentation : rassemble le contenu d'un fichier, un morceau par appel. Chaque appel laisse un
 * fichier valide ; s'arreter au milieu est permis. Mettre at a 0 pour commencer, target au bloc
 * ou chercher de la place (0 : partout) ; fini quand done = 1. Les plages sont a relire apres chaque
 * appel. HFSP_E_NOSPACE : pas de place d'un seul tenant, ou elle vient d'etre prise.
 * HFSP_E_UNSUPPORTED : fichier a laisser en place (journal, clone, fichier a trous). */
struct hfsp_gather { uint64_t target, at; uint32_t extents, done; };    /* extents : avant de commencer */
int  hfsp_gather(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, struct hfsp_gather *g, struct hfsp_info *out);
/* Valide, puis signale au disque tout l'espace libre. */
int  hfsp_trim(struct hfsp_vol *v, uint64_t *bytes);
/* Donne un nom de plus au fichier (lien physique) ; ce nom ne doit pas exister. */
int  hfsp_link(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
               uint32_t to, const uint16_t *nname, uint32_t nlen);
/* Remplace l'element vide (ou le lien symbolique) de ce nom par un lien vers text, ou si text est NULL
 * par un dossier ou un fichier vide. L'element recoit un nouveau numero. */
int  hfsp_swap(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len, int dir,
               const uint8_t *text, uint32_t size, struct hfsp_info *out);
int  hfsp_remove(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len);
/* replace : un fichier (ou un dossier vide) deja present sous le nouveau nom est supprime d'abord. */
int  hfsp_rename(struct hfsp_vol *v, uint32_t parent, const uint16_t *name, uint32_t len,
                 uint32_t to, const uint16_t *nname, uint32_t nlen, int replace);
int  hfsp_reserve(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t bytes, struct hfsp_info *out);
/* Comme apfs_place. */
int  hfsp_place(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint32_t start, uint32_t count, struct hfsp_info *out);
/* Change la taille et rend les blocs au-dela. Les blocs doivent deja exister. */
int  hfsp_set_size(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, struct hfsp_info *out);
/* Change la taille sans rendre les blocs reserves. */
/* Fichier compresse : comme apfs_unpack et apfs_unpacked. */
void hfsp_unpack(struct hfsp_vol *v, int on);
int  hfsp_unpacked(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, int rsrc, struct hfsp_info *out);
/* L'inverse, comme apfs_part, apfs_part_drop et apfs_packed : le contenu compresse se prepare dans la branche de ressources, dont la
 * taille reste nulle jusque-la. *fork : cette branche. */
int  hfsp_part(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t bytes, struct hfsp_fork *fork);
int  hfsp_part_drop(struct hfsp_vol *v, uint32_t parent, uint32_t cnid);
int  hfsp_packed(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, const uint8_t *attr, uint32_t len, uint64_t packed,
                 struct hfsp_info *out);
/* Plus longue valeur d'un attribut de ce nom ; 0 : ce volume n'en a pas. */
uint32_t hfsp_attr_max(const struct hfsp_vol *v, const char *name);
int  hfsp_mark(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, const char *name, int on);
int  hfsp_set_used(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint64_t size, struct hfsp_info *out);
/* Nom du volume, forme Windows. */
int  hfsp_set_label(struct hfsp_vol *v, const uint16_t *name, uint32_t len);
/* Vrai si l'en-tete sur le disque est celui de la derniere validation. */
int  hfsp_unchanged(struct hfsp_vol *v);
#define HFSP_SET_CREATE 1
#define HFSP_SET_MODIFY 2
#define HFSP_SET_ACCESS 4
#define HFSP_SET_LOCKED 8
#define HFSP_SET_HIDDEN 16
/* Prend dans *i les champs create, modify, access, locked, invisible choisis par mask. */
int  hfsp_set_info(struct hfsp_vol *v, uint32_t parent, uint32_t cnid, uint32_t mask, const struct hfsp_info *i);

/* Caracteres interdits sous Windows <-> U+F000 + code. */
uint16_t hfsp_to_win(uint16_t c, int last);
uint16_t hfsp_from_win(uint16_t c);
/* Nom Windows vers nom disque (decompose). out : HFSP_NAME_MAX + 3 unites. */
int  hfsp_name_to_disk(const uint16_t *in, uint32_t len, uint16_t *out, uint32_t *outlen);

/* 1904 (GMT) vers unites de 100 ns depuis 1601 ; 0 reste 0. */
uint64_t hfsp_time_to_nt(uint32_t t);
#endif
