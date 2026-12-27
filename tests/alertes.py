#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Images pour l'essai du signalement a Windows : alertes.py JOURNAL.img SANS.img DOSSIER
JOURNAL.img : HFS+ journalise ; refuse.img en sort, avec un catalogue illisible (montage refuse).
SANS.img : HFS+ sans journal ; maldemonte.img en sort, note comme non ferme.
Ajouter une coupure de ecrire_image (BRUT=1), au journal encore plein, puis assembler avec disque.py :
disque.py alertes.vhdx hfs:refuse.img hfs:maldemonte.img hfs:coupe.img ; dans le kit : alertes.tgz."""
import struct, sys
u32 = lambda d, o: struct.unpack_from('>I', d, o)[0]
d = bytearray(open(sys.argv[1], 'rb').read())
d[u32(d, 1024 + 272 + 16) * u32(d, 1064) + 8] = 0       # type du noeud d'en-tete du catalogue
open(sys.argv[3] + '/refuse.img', 'wb').write(d)
d = bytearray(open(sys.argv[2], 'rb').read())
struct.pack_into('>I', d, 1028, u32(d, 1028) & ~0x100)
open(sys.argv[3] + '/maldemonte.img', 'wb').write(d)
