#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Abime une image APFS : abimer_apfs.py ENTREE SORTIE GRAINE NOMBRE
Un degat sur trois casse un bloc de structure ; les autres changent une valeur dans un catalogue, un arbre ou un
en-tete, puis refont la somme de controle, comme le ferait une erreur de programme."""
import random, struct, sys
import numpy as np

src, dst, seed, count = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
rnd = random.Random(seed)
d = bytearray(open(src, 'rb').read())
B = struct.unpack_from('<I', d, 36)[0]
M = 0xffffffff

def somme(b):
    w = np.frombuffer(bytes(b[8:]), '<u4').astype(object)
    n = len(w)
    s1 = int(sum(int(x) for x in w)) % M
    s2 = sum((n - i) * int(x) for i, x in enumerate(w)) % M
    c1 = M - (s1 + s2) % M
    return (M - (s1 + c1) % M) << 32 | c1

blocs = {}
for b in range(1, len(d) // B):
    t, s = struct.unpack_from('<II', d, b * B + 24)
    if not any(d[b * B:b * B + 8]) or t & 0xffff not in (1, 2, 3, 5, 7, 9, 11, 13) or struct.unpack_from('<Q', d, b * B)[0] != somme(d[b * B:b * B + B]):
        continue
    x, = struct.unpack_from('<Q', d, b * B + 16)
    o, = struct.unpack_from('<Q', d, b * B + 8)
    k = (t & 0xffff if t & 0xffff != 3 else 2, s, o if not t >> 30 else b)
    if k not in blocs or blocs[k][0] < x:
        blocs[k] = (x, b)               # la version la plus recente de chaque objet
blocs = [(k, b) for k, (x, b) in blocs.items()]

def enregistrements(b):
    p = b * B
    fl, lv, n, to, tl = struct.unpack_from('<HHIHH', d, p + 32)
    toc = p + 56 + to; keys = toc + tl; end = p + B - (40 if fl & 1 else 0)
    r = []
    for i in range(n):
        if fl & 4:
            ko, vo = struct.unpack_from('<HH', d, toc + 4 * i); r.append((keys + ko, 16, end - vo, 16 if not lv else 8))
        else:
            ko, kl, vo, vl = struct.unpack_from('<4H', d, toc + 8 * i); r.append((keys + ko, kl, end - vo, vl))
    return lv, r

for _ in range(count):
    (t, s, _o), b = rnd.choice(blocs)
    p = b * B
    mode = rnd.randrange(3)
    if mode == 0 or t not in (2, 13):
        q = p + rnd.randrange(B); d[q] ^= 1 << rnd.randrange(8)
        print(f'bloc {b} type {t}/{s} casse')
        continue
    if t == 13:
        q = p + rnd.choice([88, 176, 184, 192, 200, 232])
        struct.pack_into('<Q', d, q, rnd.randrange(1 << 20))
        print(f'en-tete de volume {b} champ {q - p}')
    else:
        lv, r = enregistrements(b)
        if not r or lv or s == 9: continue
        k, kl, v, vl = rnd.choice(r)
        if s == 14 and rnd.randrange(3) == 0:      # un type entier de cles, plutot que la plus frequente
            types = {}
            for x in r: types.setdefault(d[x[0] + 7] >> 4, []).append(x)
            k, kl, v, vl = rnd.choice(types[rnd.choice(sorted(types))])
        what = rnd.randrange(4)
        if what == 0 and vl: q = v + rnd.randrange(vl); d[q] = rnd.randrange(256)
        elif what == 1 and vl >= 8: q = v + 8 * rnd.randrange(vl // 8); struct.pack_into('<Q', d, q, rnd.choice([0, 1, 2, 17, 25, rnd.randrange(1 << 12), rnd.getrandbits(64)]))
        elif what == 2: q = k + rnd.randrange(kl); d[q] ^= 1 << rnd.randrange(8)
        else:                                      # l'enregistrement disparait
            q = p + 36; n = len(r); i = r.index((k, kl, v, vl)); toc = p + 56
            e = 4 if d[p + 32] & 4 else 8
            d[toc + e * i:toc + e * (n - 1)] = d[toc + e * (i + 1):toc + e * n]; struct.pack_into('<I', d, q, n - 1)
        print(f'noeud {b} sous-type {s} type de cle {d[k + 7] >> 4} mode {what} octet {q - p}')
    struct.pack_into('<Q', d, p, somme(d[p:p + B]))
open(dst, 'wb').write(d)
