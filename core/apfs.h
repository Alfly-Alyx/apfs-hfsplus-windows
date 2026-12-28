/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Moteur APFS. Memes regles que hfsp.h : aucun appel au
 * systeme, et l'appelant serialise les appels sur un meme conteneur.
 */
#ifndef APFS_H
#define APFS_H
#include "hfsp.h"
#include "crypt.h"

#define APFS_ROOT_ID     2u
#define APFS_DEPTH_MAX   12
#define APFS_CACHE_NODES 64
#define APFS_HOLE        (~0ull)
#define APFS_LABEL_MAX   127
#define APFS_NORM_MAX    4096

/* Lecture d'un dossier : dernier nom rendu. A zero au depart. */
struct apfs_dirpos { uint32_t num; uint8_t name[1024]; };

/* octets ; disk = APFS_HOLE : zeros. tweak : volume chiffre, position qu'avait le premier bloc quand il a ete chiffre. */
struct apfs_run { uint64_t off, disk, len, tweak; };
struct apfs_map { uint32_t nruns, cap, block_size; const struct xts_key *key; struct apfs_run *runs; };  /* key nulle : en clair */

/* Ce qu'une operation annulee doit retrouver. Blocs, puis compteurs du volume. */
struct apfs_fs_state {
    uint64_t sblock, omap_obj, omap, ext;       /* en-tete, objet omap, racines des arbres */
    uint64_t used, alloced, freed, next_id, files, dirs, links, others;
};

/* Ou se trouve un objet virtuel : remplace l'omap quand il est illisible. Trie par oid. */
struct apfs_where { uint64_t oid, block, xid; };

struct apfs_fs {
    int err;                    /* autre que 0 : volume non lisible, et pourquoi */
    int ro;                     /* autre que 0 : volume non modifiable, et pourquoi */
    uint64_t oid, root, xid;    /* root : oid de la racine des fichiers */
    struct apfs_fs_state s, save;
    uint64_t quota, held;       /* blocs : maximum permis, minimum garanti */
    uint8_t uuid[16];
    uint8_t fold, hashed;       /* casse ignoree ; noms ranges par empreinte */
    uint8_t prealloc;           /* les plages au-dela de la taille portent un drapeau */
    uint8_t dirty, relabel;
    uint8_t tidy;               /* rien n'attend d'etre rendu */
    uint8_t strange;            /* utilise une fonction inconnue ici : jamais modifie, ni annonce abime, ni repare */
    struct xts_key *key;        /* volume chiffre et deverrouille */
    uint8_t mixed;              /* chiffrement en cours : une partie est encore en clair (apfs_convert_step) */
    struct apfs_conv *conv;
    struct apfs_where *map;     /* verification seulement */
    uint32_t nmap;
    uint64_t snaps;             /* arbre des instantanes */
    uint64_t nsnap;             /* nombre d'instantanes */
    uint64_t snap;              /* transaction du dernier instantane : ce qui date d'elle ou d'avant ne bouge plus */
    uint16_t label[APFS_LABEL_MAX];
    uint16_t label_len;
};

struct apfs_slot { uint64_t block; uint32_t stamp; uint8_t *data; };

struct apfs_ct {
    const struct hfsp_ops *ops;
    void *ctx;
    uint32_t block_size, stamp, nfs;
    uint64_t blocks, free_blocks, xid, omap;
    uint8_t uuid[16];
    uint8_t older;              /* le point de controle le plus recent etait illisible */
    uint8_t strange;            /* comme dans apfs_fs, pour tout le conteneur */
    uint8_t mixed;              /* un volume au moins est en cours de chiffrement */
    struct apfs_fs *fs;
    struct apfs_slot cache[APFS_CACHE_NODES];
    uint32_t *norm;             /* 2 noms normalises */
    uint8_t *sb;                /* en-tete du conteneur, et son bloc */
    uint64_t sb_block;
    struct apfs_w *w;           /* ouvert en ecriture */
    /* Verification : cherche les objets d'un volume (nul : du conteneur) dont l'omap est illisible.
     * Son existence rend aussi le montage plus tolerant : les defauts sont notes, pas refuses. */
    int (*rescue)(struct apfs_ct *c, struct apfs_fs *f, uint64_t omap);
    struct apfs_where *map;
    uint32_t nmap;
    uint64_t top;               /* plus grande transaction vue, meme illisible */
};

struct apfs_info {
    uint64_t id, parent, stream; /* stream : cle des plages */
    uint8_t kind, compressed, invisible, locked;    /* kind : enum hfsp_kind */
    uint8_t alias;              /* note comme alias par le Finder */
    uint8_t split;              /* trous ou blocs partages possibles : voir apfs_own */
    uint32_t links;
    int64_t create, modify, access;                 /* ns depuis 1970 */
    uint64_t size, alloc;
};

int  apfs_mount(struct apfs_ct *c, const struct hfsp_ops *ops, void *ctx, uint64_t part_size);
/* Pour la verification : point de controle le plus recent avant below. */
int  apfs_mount_below(struct apfs_ct *c, const struct hfsp_ops *ops, void *ctx, uint64_t part_size, uint64_t below,
                      int (*rescue)(struct apfs_ct *, struct apfs_fs *, uint64_t));
void apfs_unmount(struct apfs_ct *c);
/* Vrai si aucun volume n'est de ceux qu'on sait modifier : ni le conteneur ni ses volumes ne sont a reparer. */
int  apfs_hands_off(const struct apfs_ct *c);
/* Le montage a echoue : reste-t-il un en-tete sur, pour un conteneur de la taille de cette partition ? ours : la table des partitions le
 * dit aussi, la taille peut alors differer. Rend HFSP_OK, HFSP_E_NOTHFS, ou une erreur de lecture ; uuid : 16 octets. */
int  apfs_plausible(const struct hfsp_ops *ops, void *ctx, uint64_t part_size, int ours, uint8_t *uuid);
int  apfs_get(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct apfs_info *out);
int  apfs_lookup(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
                 struct apfs_info *out, uint16_t *real, uint16_t *real_len);
int  apfs_readdir(struct apfs_ct *c, struct apfs_fs *f, uint64_t dir, struct apfs_dirpos *pos,
                  uint16_t *name, uint16_t *len, struct apfs_info *out);
/* Noms Windows egaux, casse ignoree. */
int  apfs_same_name(struct apfs_ct *c, const uint16_t *a, uint32_t la, const uint16_t *b, uint32_t lb);
/* Premier nom d'un objet et son dossier. name : FS_NAME_MAX unites. */
int  apfs_name(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t *parent, uint16_t *name, uint16_t *len);
int  apfs_read_link(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint8_t *out, uint32_t max, uint32_t *len);
int  apfs_map_file(struct apfs_ct *c, struct apfs_fs *f, const struct apfs_info *i, struct apfs_map *m);
void apfs_map_free(struct apfs_ct *c, struct apfs_map *m);
/* tweak : voir apfs_run ; numero du bloc qui contient off. */
int  apfs_map_offset(const struct apfs_map *m, uint64_t off, uint64_t *disk, uint64_t *run, uint64_t *tweak);

/* ---- volumes chiffres --------------------------------------------------
 *
 * Un volume chiffre par mot de passe a pour erreur HFSP_E_LOCKED tant que sa cle n'est pas donnee ; rien n'est alors lu ni ecrit
 * chez lui. Deverrouille, il se lit comme un autre, mais les donnees des fichiers restent a dechiffrer par l'appelant :
 * xts_decrypt(f->key, tweak * (block_size / XTS_SECTOR) + ..., ...). pass : UTF-8, jamais garde.
 */
int  apfs_unlock(struct apfs_ct *c, struct apfs_fs *f, const uint8_t *pass, uint32_t plen);
/* Les deux temps d'apfs_unlock. Le premier, long expres (PBKDF2), ne change rien. HFSP_E_PASSWORD : ce mot de passe n'ouvre rien ;
 * HFSP_E_UNSUPPORTED : la cle ne depend d'aucun mot de passe. */
int  apfs_find_key(struct apfs_ct *c, const struct apfs_fs *f, const uint8_t *pass, uint32_t plen, uint8_t key[32]);
int  apfs_set_key(struct apfs_ct *c, struct apfs_fs *f, const uint8_t key[32]);
/* Chiffre un volume qui a deja un contenu, par petites operations entre lesquelles il sert normalement. Chaque morceau est recopie chiffre
 * ailleurs, puis remplace l'ancien dans une meme transaction : apres une coupure, on reprend simplement. Le depart est dans
 * apfs_newkey.h. *done : fini. HFSP_E_NOSPACE : pas assez de place pour continuer, rien de perdu.
 * stream nul : tout peut changer de place. Sinon, seules les donnees du flux *stream le peuvent ; *stream devient celui de l'appel suivant :
 * qui garde des cartes (apfs_map_file) de ce flux doit alors les relire. */
int  apfs_convert_step(struct apfs_ct *c, struct apfs_fs *f, uint64_t *stream, int *done);
/* En octets, a peu pres ; phase : 0 donnees et catalogue, 1 effacement de l'espace libre. total nul : pas encore commence depuis le montage. */
void apfs_convert_progress(const struct apfs_ct *c, const struct apfs_fs *f, int *phase, uint64_t *done, uint64_t *total);
void apfs_convert_drop(struct apfs_ct *c, struct apfs_fs *f);
/* Indice laisse par le proprietaire, en UTF-8. HFSP_E_NOTFOUND : aucun. */
int  apfs_hint(struct apfs_ct *c, const struct apfs_fs *f, uint8_t *out, uint32_t max, uint32_t *len);

/* ---- ecriture ---------------------------------------------------------
 *
 * Rien n'est modifie sur place : les blocs changes sont ecrits ailleurs, puis un
 * nouveau point de controle les rend visibles d'un coup (apfs_sync, ou de lui-meme
 * quand il y a assez de modifications). Une coupure laisse le point precedent.
 * Une operation qui echoue ne change rien. Donnees : memes regles que dans hfsp.h.
 * Heures en ns depuis 1970.
 */
int  apfs_rw_begin(struct apfs_ct *c, uint32_t sector, int64_t now);
int  apfs_rw_end(struct apfs_ct *c);
void apfs_now(struct apfs_ct *c, int64_t now);
int  apfs_sync(struct apfs_ct *c);
int  apfs_is_dirty(const struct apfs_ct *c);
int  apfs_unchanged(struct apfs_ct *c);
uint64_t apfs_free(const struct apfs_ct *c);     /* blocs libres pour des donnees */
int  apfs_create(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len, int dir,
                 struct apfs_info *out);
int  apfs_gather(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, struct hfsp_gather *g);
int  apfs_trim(struct apfs_ct *c, uint64_t *bytes);
int  apfs_link(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
               uint64_t to, const uint16_t *nname, uint32_t nlen);
/* Comme hfsp_swap. */
int  apfs_swap(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len, int dir,
               const uint8_t *text, uint32_t size, struct apfs_info *out);
int  apfs_remove(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len);
int  apfs_rename(struct apfs_ct *c, struct apfs_fs *f, uint64_t parent, const uint16_t *name, uint32_t len,
                 uint64_t to, const uint16_t *nname, uint32_t nlen, int replace);
int  apfs_reserve(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t bytes, struct apfs_info *out);
/* Ajoute au bout du fichier ces blocs precis, deja notes occupes mais a personne : voir fs_guard_make. */
int  apfs_place(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t start, uint64_t count, struct apfs_info *out);
int  apfs_set_size(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, struct apfs_info *out);
int  apfs_set_used(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, struct apfs_info *out);
/* Donne au fichier ses propres blocs entre from et to : trous remplis de zeros, blocs
 * partages copies. A faire avant d'ecrire si split ; les plages sont a relire ensuite. */
/* Fichier compresse : entre apfs_unpack(c, 1) et apfs_unpack(c, 0), apfs_reserve et apfs_set_size l'acceptent pour
 * preparer ses blocs ; il reste compresse jusqu'a apfs_unpacked, qui fait tout d'un coup. */
void apfs_unpack(struct apfs_ct *c, int on);
int  apfs_unpacked(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, int rsrc, struct apfs_info *out);
/* L'inverse. apfs_part donne au moins bytes octets a un flux a part, ou ecrire le contenu compresse ; apfs_packed en fait la branche de
 * ressources, pose l'attribut (attr : quatre octets libres, puis len octets) et rend les blocs du fichier, d'un coup. packed : octets
 * ecrits dans ce flux, 0 : tout est dans l'attribut. HFSP_E_UNSUPPORTED : fichier trop morcele. */
int  apfs_part(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t bytes, uint64_t *stream);
int  apfs_part_drop(struct apfs_ct *c, struct apfs_fs *f, uint64_t id);
int  apfs_packed(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t size, uint8_t *attr, uint32_t len, uint64_t packed,
                 struct apfs_info *out);
/* Pose ou retire un attribut qui n'est qu'une marque. */
int  apfs_mark(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, const char *name, int on);
int  apfs_own(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint64_t from, uint64_t to, struct apfs_info *out);
int  apfs_set_info(struct apfs_ct *c, struct apfs_fs *f, uint64_t id, uint32_t mask, const struct apfs_info *i);
int  apfs_set_label(struct apfs_ct *c, struct apfs_fs *f, const uint16_t *name, uint32_t len);
#endif
