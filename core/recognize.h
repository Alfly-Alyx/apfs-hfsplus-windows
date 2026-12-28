/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * A qui est ce volume ? Partage par le montage, la reparation et chkdsk.
 *
 * Un ancien en-tete HFS, HFS+ ou APFS peut survivre a un formatage, un chiffrement ou un RAID faits par un autre systeme : mdadm 1.2
 * ne touche pas aux 4 premiers Kio. Le croire a nous ferait proposer une reparation qui detruirait les donnees du nouveau
 * proprietaire. Au moindre doute, le volume n'est ni monte ni repare.
 */
#ifndef RECOGNIZE_H
#define RECOGNIZE_H
#include "hfsp.h"

/* KIND_WRAPPED : HFS+ dans une enveloppe HFS. KIND_CS : CoreStorage, dont le contenu reste a reconnaitre (core/cs.h). */
enum { KIND_NONE, KIND_APFS, KIND_HFSP, KIND_HFS, KIND_WRAPPED, KIND_CS };

/* *kind : ce que dit l'en-tete, KIND_NONE si un autre systeme a laisse sa marque ailleurs. Rend HFSP_OK, HFSP_E_IO ou HFSP_E_NOMEM. */
int  recognize(const struct hfsp_ops *ops, void *ctx, uint64_t size, int *kind);

/* Un en-tete HFS, HFS+ ou HFSX de 512 octets decrit-il un volume possible, qui tient dans size ? */
int  hfs_head_ok(const uint8_t *h, uint64_t size);

/* Ce que dit la table des partitions. OTHER : type qui n'est pas le notre, sans exclure un volume a nous. FOREIGN : RAID, LVM,
 * chiffrement... : jamais a nous, quoi que dise l'en-tete. CS : CoreStorage, et rien d'autre. */
enum part_type { PART_UNKNOWN, PART_OURS, PART_OTHER, PART_FOREIGN, PART_CS };
enum part_type part_type_gpt(const uint8_t guid[16]);
enum part_type part_type_mbr(uint8_t type);
/* Ce volume est-il a ouvrir par cs_open ? kind : voir recognize. */
int  is_storage(enum part_type type, int kind);
#endif
