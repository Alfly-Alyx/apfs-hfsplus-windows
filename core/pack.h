/* SPDX-License-Identifier: GPL-2.0-only */
/* Fichiers compresses par macOS : decompression d'un morceau de 64 Kio, sans acces au disque. */
#ifndef PACK_H
#define PACK_H
#include <stddef.h>
#include <stdint.h>
#define PACK_CHUNK 65536u
#define PACK_MAX   (1ull << 40) /* contenu ; compresse, il tient toujours en moins de 4 Go : positions sur 32 bits */
#define PACK_HEAD  16u          /* "fpmc", methode, taille du contenu : debut de l'attribut com.apple.decmpfs */
/* Methode connue ? *inside : contenu dans l'attribut, sinon dans la branche de ressources. */
int    pack_known(uint32_t method, int *inside);
size_t pack_scratch(void);      /* memoire de travail a fournir */
/* Rend exactement out_len octets, ou autre chose que 0. */
int    pack_chunk(uint32_t method, const uint8_t *in, uint32_t len, uint8_t *out, uint32_t out_len, void *scratch);
/* Le meme, longueur inconnue : octets produits (max au plus), ou -1. *used : octets lus dans in. */
int64_t pack_unfold(uint32_t method, const uint8_t *in, uint32_t len, uint8_t *out, uint32_t max, void *scratch, uint32_t *used);
/* L'inverse, pour les methodes 3 et 4 : enveloppe zlib. deflate_chunk rend le nombre d'octets, ou 0 s'il en faut plus de max. */
size_t   deflate_scratch(void);
uint32_t deflate_chunk(const uint8_t *in, uint32_t len, uint8_t *out, uint32_t max, void *scratch);
#endif
