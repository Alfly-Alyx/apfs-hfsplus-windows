/* SPDX-License-Identifier: GPL-2.0-only */
/* Chiffre un volume APFS qui vient d'etre cree. Pour le formatage seulement : le driver ne s'en sert pas. */
#ifndef APFS_NEWKEY_H
#define APFS_NEWKEY_H
#include "apfs.h"

#define APFS_ROUNDS 200000u         /* tours de PBKDF2 */

/* Octets aleatoires fournis par l'appelant, qui les efface. */
struct apfs_seed { uint8_t vek[32], kek[32], salt[16], mac[2][8]; };

/* c : ouvert, apfs_rw_begin fait, rien d'autre n'y a ete ecrit ; f : volume vide, en clair. Tout est ecrit par un seul point de
 * controle, avec les cles. Le volume reste ouvert et deverrouille ; ensuite, apfs_rw_end. Apres une erreur, le conteneur
 * ne doit pas servir : il peut etre reste en clair. HFSP_E_INVAL : volume qui n'est pas vide, ou conteneur qui a deja des cles. */
int apfs_encrypt_new(struct apfs_ct *c, struct apfs_fs *f, const uint8_t *pass, uint32_t plen, const struct apfs_seed *seed);
#endif
