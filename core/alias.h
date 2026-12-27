/* SPDX-License-Identifier: GPL-2.0-only */
/* Contenu d'un alias du Finder. Lecture seule : un alias n'est jamais modifie. */
#ifndef ALIAS_H
#define ALIAS_H
#include <stdint.h>

#define ALIAS_PATH_MAX 1024u
struct alias {
    uint64_t id, parent;            /* cible et son dossier ; 0 : inconnus */
    uint32_t len;                   /* chemin UTF-8 depuis la racine de son volume, separe par des "/" ; "/" dans un nom : ":" */
    uint32_t volume_len, last_len;  /* nom du volume, et dernier nom du chemin */
    uint8_t path[ALIAS_PATH_MAX], volume[256], last[256];
    uint8_t uuid[16], has_uuid;
};
/* 0 si le texte est compris. b : contenu du fichier (signet), ou d'une ressource "alis". */
int alias_bookmark(const uint8_t *b, uint32_t len, struct alias *a);
int alias_record(const uint8_t *b, uint32_t len, struct alias *a);
/* Position et longueur de la premiere ressource "alis". Le debut de la branche de ressources designe sa carte :
 * alias_map la situe, alias_find y cherche la ressource, dont les donnees commencent par leur longueur (4 octets). */
int alias_map(const uint8_t head[16], uint64_t size, uint32_t *data, uint32_t *map, uint32_t *map_len);
int alias_find(const uint8_t *map, uint32_t len, uint32_t *at);
#endif
