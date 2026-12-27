#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Donne a une image APFS saine l'air d'un volume non pris en charge : reserves.py ENTREE SORTIE chiffre|scelle|fusion
Le driver et les outils ne doivent alors rien y ecrire."""
import struct, sys
src, dst, what = sys.argv[1:4]
d = bytearray(open(src, 'rb').read())
B = struct.unpack_from('<I', d, 36)[0]
M = 0xffffffff

def somme(b):
    s1 = s2 = 0
    for x in struct.unpack(f'<{(B - 8) // 4}I', b[8:]):
        s1 = (s1 + x) % M; s2 = (s2 + s1) % M
    c1 = M - (s1 + s2) % M
    return (M - (s1 + c1) % M) << 32 | c1

n = 0
for b in range(len(d) // B):
    p = b * B
    magic = d[p + 32:p + 36]
    if what == 'fusion' and magic == b'NXSB':
        struct.pack_into('<Q', d, p + 64, struct.unpack_from('<Q', d, p + 64)[0] | 0x100)
    elif what == 'chiffre' and magic == b'APSB':
        struct.pack_into('<Q', d, p + 264, struct.unpack_from('<Q', d, p + 264)[0] & ~1)
    elif what == 'scelle' and magic == b'APSB':
        struct.pack_into('<Q', d, p + 56, struct.unpack_from('<Q', d, p + 56)[0] | 0x20)
    else:
        continue
    struct.pack_into('<Q', d, p, somme(d[p:p + B])); n += 1
open(dst, 'wb').write(d)
print(n, 'blocs changes')
