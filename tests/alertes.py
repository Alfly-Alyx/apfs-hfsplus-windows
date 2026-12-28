#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Images pour l'essai du signalement a Windows : alertes.py JOURNAL.img SANS.img HFS.img APFS.img DOSSIER
JOURNAL.img : HFS+ journalise ; HFS.img : HFS simple ; APFS.img. Il en sort refuse.img, refuse-hfs.img et refuse-apfs.img, dont la
racine est illisible. SANS.img : HFS+ sans journal ; maldemonte.img en sort, note comme non ferme.
Ajouter une coupure de ecrire_image (BRUT=1), au journal encore plein, puis assembler avec disque.py :
disque.py alertes.vhdx hfs:refuse.img hfs:maldemonte.img hfs:coupe.img hfs:refuse-hfs.img apfs:refuse-apfs.img
Dans le kit : alertes.tgz."""
import struct, sys
u32 = lambda d, o: struct.unpack_from('>I', d, o)[0]
d = bytearray(open(sys.argv[1], 'rb').read())
d[u32(d, 1024 + 272 + 16) * u32(d, 1064) + 8] = 0       # type du noeud d'en-tete du catalogue
open(sys.argv[5] + '/refuse.img', 'wb').write(d)
d = bytearray(open(sys.argv[2], 'rb').read())
struct.pack_into('>I', d, 1028, u32(d, 1028) & ~0x100)
open(sys.argv[5] + '/maldemonte.img', 'wb').write(d)
d = bytearray(open(sys.argv[3], 'rb').read())
u16 = lambda o: struct.unpack_from('>H', d, o)[0]
d[u16(1024 + 0x1c) * 512 + u16(1024 + 0x96) * u32(d, 1024 + 0x14) + 8] = 0      # de meme, en HFS simple
open(sys.argv[5] + '/refuse-hfs.img', 'wb').write(d)
d = bytearray(open(sys.argv[4], 'rb').read())
bs, = struct.unpack_from('<I', d, 36)
for b in range(1, len(d) // bs):                        # tables des objets du conteneur : leur somme de controle devient fausse
    if any(d[b * bs:b * bs + 8]) and struct.unpack_from('<I', d, b * bs + 24)[0] & 0xffff == 11: d[b * bs + 100] ^= 0xff
open(sys.argv[5] + '/refuse-apfs.img', 'wb').write(d)
