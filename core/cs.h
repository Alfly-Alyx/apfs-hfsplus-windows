/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * CoreStorage : la couche que macOS glisse sous un volume HFS+ chiffre (FileVault 2, disques externes a mot de passe).
 *
 * Le volume logique se lit et s'ecrit par cs_ops, comme une partition ordinaire. Les metadonnees de CoreStorage ne sont jamais
 * modifiees. Un seul volume logique, sur un seul disque ; tout le reste demeure verrouille : Fusion Drive, conversion en cours,
 * disque de demarrage (sa cle est dans une autre partition).
 */
#ifndef CS_H
#define CS_H
#include "hfsp.h"
#include "crypt.h"

#define CS_SEGMENTS 200u        /* ce que contient un bloc de metadonnees */
#define CS_USERS    16u
#define CS_KEYS     8u
#define CS_HOLE     (~0ull)

struct cs_segment { uint64_t at, len, phys; };          /* octets */
struct cs_user { uint8_t salt[16], kek[24]; uint32_t rounds; };

struct cs_vol {
    const struct hfsp_ops *ops;     /* la partition */
    void *ctx;
    uint64_t part_size, size;       /* size : le volume logique */
    uint64_t stamp;                 /* transaction lue */
    uint32_t block_size, nseg, nusers, nkeys;
    uint8_t group[16], uuid[16], family[16];        /* famille : entre dans la cle de position */
    uint16_t label[HFSP_NAME_MAX], label_len;
    uint8_t encrypted;
    uint8_t writable;               /* carte complete, confirmee par la table des zones, sans rien toucher des metadonnees */
    int8_t shut;                    /* rien n'est lisible : HFSP_E_LOCKED, ou la raison pour laquelle aucun mot de passe n'y fera rien */
    struct xts_key *key;            /* nul : verrouille, ou en clair */
    uint8_t *buf;                   /* pour chiffrer avant d'ecrire */
    struct cs_segment seg[CS_SEGMENTS];
    struct cs_user users[CS_USERS];
    uint8_t wrapped[CS_KEYS][24];
};

/* Les 512 premiers octets de la partition sont-ils un en-tete CoreStorage intact ? */
int  cs_head_ok(const uint8_t *h);
/* Reussit aussi pour un volume qu'on ne saura pas ouvrir : voir shut. HFSP_E_NOTHFS : pas du CoreStorage, ou illisible. */
int  cs_open(struct cs_vol *c, const struct hfsp_ops *ops, void *ctx, uint64_t part_size);
void cs_close(struct cs_vol *c);
/* pass : UTF-8, ou la cle de secours, avec ou sans ses tirets. key : a donner a cs_set_key. Ne change rien. */
int  cs_find_key(const struct cs_vol *c, const uint8_t *pass, uint32_t len, uint8_t key[32]);
int  cs_set_key(struct cs_vol *c, const uint8_t key[32]);
void cs_lock(struct cs_vol *c);         /* oublie la cle */
/* Place d'un octet du volume logique dans la partition ; *run : jusqu'ou cela se suit. CS_HOLE : jamais ecrit. */
int  cs_map(const struct cs_vol *c, uint64_t off, uint64_t *phys, uint64_t *run);
/* ctx : la struct cs_vol. read : aucun tampon partage. */
extern const struct hfsp_ops cs_ops;
#endif
