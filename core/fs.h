/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Facade commune aux moteurs HFS, HFS+ et APFS : le pilote ne connait qu'elle.
 *
 * Un conteneur APFS avec un seul volume lisible montre directement ce volume.
 * Sinon, la racine contient un dossier par volume.
 */
#ifndef FS_H
#define FS_H
#include "hfsp.h"
#include "apfs.h"
#include "cs.h"
#include "recognize.h"
#include "bitlocker.h"

#define FS_NAME_MAX HFSP_NAME_MAX
#define FS_HOLE     APFS_HOLE

enum { FS_LINK_FILE = 1, FS_LINK_DIR = 2 };
#define FS_LINK_MAX 1024    /* octets sur le disque, zero final compris */

enum fs_type { FS_HFSP, FS_APFS };

struct fs_info {
    uint32_t vol;               /* APFS : volume du conteneur + 1, 0 pour la racine commune */
    uint32_t links;
    uint64_t id, parent, stream;
    uint8_t kind, compressed, invisible, locked, root;
    uint8_t link;               /* lien symbolique lisible : FS_LINK_FILE ou FS_LINK_DIR ; sinon 0 */
    uint8_t alias;              /* alias du Finder ; suivi (link) si sa cible est dans ce volume, jamais modifiable */
    uint8_t marked;             /* FS_MARK_* : dossiers ; fichiers trouves par fs_lookup */
    uint8_t split;              /* APFS : appeler fs_own avant d'ecrire des donnees */
    uint64_t create, modify, access;    /* heures Windows */
    uint64_t size, alloc;
    struct hfsp_fork data, rsrc;        /* HFS et HFS+ ; rsrc : alias et fichiers compresses */
};

struct fs_pos { union { struct hfsp_dirpos h; struct apfs_dirpos a; uint32_t vol; } u; };
struct fs_map { union { struct hfsp_map h; struct apfs_map a; } u; };

struct fs_vol {
    enum fs_type type;
    union { struct hfsp_vol h; struct apfs_ct a; } u;
    struct cs_vol *cs;          /* couche CoreStorage sous u.h ; nul en general */
    const uint16_t *fsname;     /* "HFS+", "HFS", "APFS" ; fini par un zero */
    uint16_t label[HFSP_NAME_MAX];
    uint16_t label_len;
    uint32_t block_size;
    uint64_t total_blocks, free_blocks, create;
    uint64_t stamp;             /* change a chaque modification du volume */
    uint8_t uuid[8];
    uint8_t case_sensitive;
    uint8_t unclean;            /* mal demonte, sans journal pour le remettre d'aplomb : a verifier avant d'y ecrire */
    uint8_t damaged;            /* abime, vu au montage ou a fs_rw_begin. Une coupure rattrapee par un journal ou un point de
                                 * controle ne compte pas, ni un volume chiffre, scelle ou inconnu. */
    uint8_t broken;             /* reconnu mais illisible : racine sans contenu, toute lecture rend HFSP_E_CORRUPT. Sert a annoncer le
                                 * volume a Windows, qui propose alors de le reparer. */
    uint8_t hands_off;          /* unclean et damaged ne doivent rien annoncer : fonction inconnue, reparation impossible, ou partition
                                 * d'un autre type. La reparation serait inutile, ou detruirait des donnees. */
    uint8_t other_part;         /* partition d'un autre type */
    int8_t shut;                /* CoreStorage pas ouvert : racine sans contenu, toute lecture rend cette erreur. Voir cs.h. */
    uint8_t writable;           /* fs_rw_begin a reussi */
    int32_t tz;                 /* HFS simple : heure locale - GMT, en secondes */
    uint64_t guard;             /* fichier qui occupe les zones de BitLocker, 0 : aucun ; son volume, comme dans fs_info */
    uint32_t guard_vol;
    struct fs_info root;
};

/* HFSP_E_NOTHFS : pas a nous, ou plus a nous, ou trop peu de signes pour l'affirmer (voir recognize.h). */
int  fs_mount_part(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size, enum part_type type);
int  fs_mount(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size);     /* PART_UNKNOWN */
void fs_unmount(struct fs_vol *v);
int  fs_lookup(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
               struct fs_info *out, uint16_t *real, uint16_t *real_len);
int  fs_readdir(struct fs_vol *v, const struct fs_info *dir, struct fs_pos *pos,
                uint16_t *name, uint16_t *len, struct fs_info *out);
/* Cible d'un lien symbolique, ecrite pour Windows. FS_TO_HERE : "..\\a\\b", ou "\\a\\b" depuis la racine du
 * volume. Un lien fait par Windows vers un autre volume est garde tel quel sur le disque, sans effet sur
 * un Mac : FS_TO_LINK et FS_TO_JUNCTION rendent alors "\\??\\C:\\a". target : FS_LINK_MAX unites. */
enum { FS_TO_HERE, FS_TO_LINK, FS_TO_JUNCTION };
/* Un alias du Finder se lit de meme : sa cible est donnee depuis la racine. */
int  fs_read_link(struct fs_vol *v, const struct fs_info *i, uint16_t *target, uint32_t *len, int *form);
/* Remplace l'element vide ou le lien de ce nom par un lien. dir : la cible est un dossier. */
int  fs_make_link(struct fs_vol *v, const struct fs_info *in, const uint16_t *name, uint32_t nlen, int dir,
                  const uint16_t *target, uint32_t len, int form, struct fs_info *out);
/* Remplace un lien par un fichier ou un dossier vide. */
int  fs_drop_link(struct fs_vol *v, const struct fs_info *in, const uint16_t *name, uint32_t nlen, int dir, struct fs_info *out);
int  fs_map_file(struct fs_vol *v, const struct fs_info *i, struct fs_map *m);
/* Fichier compresse par macOS (compressed) : se lit ainsi ; fs_unpack avant d'y ecrire. Une fois ouvert, la lecture ne touche ni aux
 * arbres ni a leur memoire ; un seul appel a la fois. HFSP_E_UNSUPPORTED : methode inconnue. */
struct fs_pack;
int  fs_pack_open(struct fs_vol *v, const struct fs_info *i, struct fs_pack **p);
int  fs_pack_read(struct fs_vol *v, struct fs_pack *p, uint64_t off, uint8_t *buf, uint32_t len);
void fs_pack_close(struct fs_vol *v, struct fs_pack *p);
/* En fait un fichier ordinaire de meme contenu, comme macOS a l'ouverture en ecriture. Coupe en route, le fichier
 * reste compresse et lisible ; sa date ne change pas. */
int  fs_unpack(struct fs_vol *v, struct fs_info *i);
/* L'inverse : compresse un fichier ordinaire, dont personne ne change le contenu entre temps, comme le fait macOS (zlib, methodes 3 et 4).
 * Rien ne change avant fs_press_end, qui fait tout d'un coup et rend le nouvel etat dans *i ; i nul : abandonner. fs_press_end est a
 * appeler des que fs_press_begin a reussi, meme apres une erreur. FS_NO_GAIN : le fichier n'y gagnerait aucun bloc. HFSP_E_UNSUPPORTED :
 * trop grand, trop morcele, branche de ressources deja prise, ou volume sans attributs. */
#define FS_NO_GAIN 1
struct fs_press;
int  fs_can_press(const struct fs_vol *v);
int  fs_press_begin(struct fs_vol *v, const struct fs_info *i, struct fs_press **p);
int  fs_press_step(struct fs_vol *v, struct fs_press *p, uint32_t chunks, int *done);     /* morceaux de 64 Kio */
int  fs_press_end(struct fs_vol *v, struct fs_press *p, struct fs_info *i);
/* Marque a nous, sans effet pour macOS. Dossier : ses nouveaux fichiers sont a compresser. Fichier ordinaire : a compresser
 * (FS_MARK_WANTED), ou il n'y gagnerait rien tant qu'il ne change pas (FS_MARK_TRIED). 0 : aucune. */
void fs_press_follow(struct fs_press *p, const struct fs_info *i);      /* le fichier a change de dossier */
enum { FS_MARK_WANTED = 1, FS_MARK_TRIED };
int  fs_marked(struct fs_vol *v, const struct fs_info *i);
int  fs_mark(struct fs_vol *v, struct fs_info *i, int mark);
void fs_map_free(struct fs_vol *v, struct fs_map *m);
/* *disk = FS_HOLE : ces octets sont des zeros. */
int  fs_map_offset(const struct fs_vol *v, const struct fs_map *m, uint64_t off, uint64_t *disk, uint64_t *run);
/* Volume chiffre : cle des donnees, et numero XTS du secteur de 512 octets qui contient off ; les suivants se suivent jusqu'au bout de la
 * plage. Nul : donnees en clair, ou trou. */
const struct xts_key *fs_map_key(const struct fs_vol *v, const struct fs_map *m, uint64_t off, uint64_t *unit);

/* ---- volumes chiffres ---------------------------------------------------
 * Un conteneur dont un volume est chiffre se monte comme un autre ; ce volume rend HFSP_E_LOCKED jusqu'a fs_unlock. La racine montree
 * garde son numero et ses noms : ce qui etait ouvert peut le rester. vol : numero du volume dans le conteneur, a partir de 1.
 * De meme pour un volume HFS+ sous CoreStorage, seul de son genre : numero 1.
 * pass : UTF-8. Refuse entre fs_rw_begin et fs_rw_end. */
int  fs_unlock(struct fs_vol *v, uint32_t vol, const uint8_t *pass, uint32_t len);
/* Les deux temps de fs_unlock : voir apfs_find_key. */
int  fs_find_key(struct fs_vol *v, uint32_t vol, const uint8_t *pass, uint32_t len, uint8_t key[32]);
int  fs_set_key(struct fs_vol *v, uint32_t vol, const uint8_t key[32]);
/* Nombre de volumes du conteneur ; 0 pour un volume qui ne se verrouille pas. */
uint32_t fs_volumes(const struct fs_vol *v);
int  fs_locked(const struct fs_vol *v, uint32_t vol);
int  fs_coded(const struct fs_vol *v, uint32_t vol);                    /* chiffre, verrouille ou non */
const uint8_t *fs_uuid(const struct fs_vol *v, uint32_t vol);           /* 16 octets */
/* Cle d'un volume deverrouille, pour fs_set_key. HFSP_E_NOTFOUND : verrouille, ou en clair. */
int  fs_get_key(const struct fs_vol *v, uint32_t vol, uint8_t key[32]);

/* Chiffre un volume APFS qui a deja un contenu, pendant qu'il sert : voir apfs_convert_step et apfs_newkey.h. Demande fs_rw_begin.
 * stream : flux dont les donnees peuvent changer de place a cet appel, puis au suivant (fs_info.stream, fs_pack_stream) ; 0 au depart. */
struct apfs_seed;
int  fs_convert_start(struct fs_vol *v, uint32_t vol, const uint8_t *pass, uint32_t len, const struct apfs_seed *seed);
int  fs_convert_step(struct fs_vol *v, uint32_t vol, uint64_t *stream, int *done);
/* Volume du conteneur en cours de chiffrement et deverrouille ; 0 : aucun. */
uint32_t fs_converting(const struct fs_vol *v);
void fs_convert_progress(const struct fs_vol *v, uint32_t vol, int *phase, uint64_t *done, uint64_t *total);
/* Flux dont un fichier compresse ouvert lit les morceaux ; 0 : aucun. */
uint64_t fs_pack_stream(const struct fs_pack *p);

/* ---- ecriture : memes regles que dans hfsp.h --------------------------- */
/* gmt : heure Windows ; tz : secondes a lui ajouter pour l'heure locale. */
int  fs_rw_begin(struct fs_vol *v, uint32_t sector, uint64_t gmt, int32_t tz);
int  fs_rw_end(struct fs_vol *v);
/* Vrai si cet element peut changer : dans un conteneur APFS, un volume peut rester en lecture seule. */
int  fs_can_write(const struct fs_vol *v, const struct fs_info *i);
/* Racine montree, ou racine d'un volume du conteneur : ni suppression ni changement de nom. */
int  fs_is_top(const struct fs_vol *v, const struct fs_info *i);
void fs_now(struct fs_vol *v, uint64_t gmt, int32_t tz);
int  fs_sync(struct fs_vol *v);
int  fs_is_dirty(const struct fs_vol *v);
int  fs_unchanged(struct fs_vol *v);
int  fs_create(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len, int isdir, struct fs_info *out);
int  fs_remove(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len);
int  fs_rename(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
               const struct fs_info *to, const uint16_t *nname, uint32_t nlen, int replace);
/* Signale au disque tout l'espace libre (TRIM) ; HFSP_E_UNSUPPORTED si le disque ne connait pas cette demande. */
int  fs_trim(struct fs_vol *v, uint64_t *bytes);
/* Defragmentation, un morceau a la fois : voir hfsp_gather. Met *i a jour ;
 * les plages sont a relire, meme apres un echec. */
int  fs_gather(struct fs_vol *v, struct fs_info *i, struct hfsp_gather *g);
/* Lien physique : un nom de plus pour ce fichier, dans le meme volume. */
int  fs_link(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
             const struct fs_info *to, const uint16_t *nname, uint32_t nlen);
/* Mettent *i a jour ; les plages (fs_map_file) sont a relire ensuite. */
int  fs_reserve(struct fs_vol *v, struct fs_info *i, uint64_t bytes);
int  fs_set_size(struct fs_vol *v, struct fs_info *i, uint64_t size, int keep_blocks);
/* Donne au fichier ses propres blocs entre from et to (trous et blocs partages d'APFS), dans
 * la limite des blocs reserves. Peut deplacer des donnees : le cache doit etre ecrit avant. */
int  fs_own(struct fs_vol *v, struct fs_info *i, uint64_t from, uint64_t to);
/* mask : HFSP_SET_* ; prend create, modify, access, locked, invisible dans *i. */
int  fs_set_info(struct fs_vol *v, const struct fs_info *i, uint32_t mask);
/* ---- zones de BitLocker (bitlocker.h) ----------------------------------
 * Le formateur les a notees occupees ; ce fichier les prend, dans la racine. A faire sitot le volume cree, entre fs_rw_begin et fs_rw_end. */
int  fs_guard_make(struct fs_vol *v, const struct fs_zone *z, uint32_t n);
/* Chaque zone est-elle dans ce fichier ? A demander avant fs_rw_begin et apres chaque fs_unlock ; HFSP_OK : le volume peut etre ecrit, et le
 * fichier ne peut plus changer jusqu'au demontage. */
int  fs_guard_check(struct fs_vol *v, const struct fs_zone *z, uint32_t n);
int  fs_set_label(struct fs_vol *v, const uint16_t *name, uint32_t len);
#endif
