/* SPDX-License-Identifier: GPL-2.0-only */
/* Fichiers compresses par macOS : decompression d'un morceau de 64 Kio, sans acces au disque. */
#ifndef PACK_H
#define PACK_H
#include <stddef.h>
#include <stdint.h>
#define PACK_CHUNK 65536u
#define PACK_HEAD  16u          /* "fpmc", methode, taille du contenu : debut de l'attribut com.apple.decmpfs */
/* Methode connue ? *inside : contenu dans l'attribut, sinon dans la branche de ressources. */
int    pack_known(uint32_t method, int *inside);
size_t pack_scratch(void);      /* memoire de travail a fournir */
/* Rend exactement out_len octets, ou autre chose que 0. */
int    pack_chunk(uint32_t method, const uint8_t *in, uint32_t len, uint8_t *out, uint32_t out_len, void *scratch);
#endif
