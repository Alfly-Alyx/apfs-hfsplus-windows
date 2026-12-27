#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fabrique des fichiers compresses comme ceux de macOS (decmpfs), pour tests/compresse.c :
   compresser.py DOSSIER [liblzfse.so [libzbitmap.so]]
Les bibliotheques, facultatives, sont les compresseurs publics lzfse et libzbitmap. PETIT=1 : contenus plus courts."""
import ctypes, hashlib, random, struct, sys, zlib, os
PETIT = os.environ.get('PETIT'); D = sys.argv[1]; os.makedirs(D, exist_ok=True)
lz = ctypes.CDLL(sys.argv[2]) if len(sys.argv) > 2 else None
zb = ctypes.CDLL(sys.argv[3]) if len(sys.argv) > 3 else None
def lzfse(b):
    lz.lzfse_encode_buffer.restype = ctypes.c_size_t
    o = ctypes.create_string_buffer(len(b) * 2 + 4096)
    n = lz.lzfse_encode_buffer(o, ctypes.c_size_t(len(o)), b, ctypes.c_size_t(len(b)), None)
    return o.raw[:n] if n else b
def lzvn(b):
    lz.lzvn_encode_buffer.restype = ctypes.c_size_t
    o = ctypes.create_string_buffer(len(b) * 2 + 4096); w = ctypes.create_string_buffer(1 << 21)
    n = lz.lzvn_encode_buffer(o, ctypes.c_size_t(len(o)), b, ctypes.c_size_t(len(b)), w)
    return o.raw[:n] if n else b
def lzb(b):
    o = ctypes.create_string_buffer(len(b) * 2 + 65536); n = ctypes.c_size_t()
    return b if zb.zbm_compress(o, ctypes.c_size_t(len(o)), b, ctypes.c_size_t(len(b)), ctypes.byref(n)) else o.raw[:n.value]
METHODES = {3: (lambda b: zlib.compress(b, 9), b'\xff'), 9: (lambda b: b, b'\xcc')}
if lz: METHODES.update({7: (lzvn, b'\x06'), 11: (lzfse, b'\xff')})
if zb: METHODES[13] = (lzb, b'\xff')
def morceau(m, b):
    f, brut = METHODES[m]; c = f(b)
    return c if len(c) < len(b) and m != 9 else brut + b
random.seed(5)
mots = [bytes(random.choices(b'abcdefghijklmnopqrstuvwxyz', k=random.randint(2, 11))) for _ in range(900)]
def texte(n):
    o = bytearray()
    while len(o) < n: o += random.choice(mots) + random.choice([b' ', b' ', b'\n', b', '])
    return bytes(o[:n])
def melange(n): return b''.join(texte(20000) + random.randbytes(9000) + bytes(30000) for _ in range(n // 59000 + 1))[:n]
sommes = []
def ecrire(nom, clair, attr, rsrc=None):
    open(f'{D}/{nom}.attr', 'wb').write(attr)
    if rsrc is not None: open(f'{D}/{nom}.rsrc', 'wb').write(rsrc)
    open(f'{D}/{nom}.clair', 'wb').write(clair); sommes.append(f'{hashlib.sha256(clair).hexdigest().upper()} {len(clair)} {nom}')
def tete(m, n): return b'fpmc' + struct.pack('<IQ', m, n)
for m in METHODES:
    for nom, b in ('petit', b'bonjour, bonjour, bonjour, bonjour\n' * 4), ('page', texte(2900)), ('hasard', random.randbytes(1500)):
        ecrire(f'{m}-{nom}', b, tete(m, len(b)) + morceau(m, b))
    for nom, b in ('grand', texte(150001 if PETIT else 700001)), ('juste', melange(131072)), ('melange', melange(100000 if PETIT else 400000)):
        c = [morceau(m, b[i:i + 65536]) for i in range(0, len(b), 65536)]
        if m in (3, 9):
            at = 4 + 8 * len(c); table = struct.pack('<I', len(c)); 
            for x in c: table += struct.pack('<II', at, len(x)); at += len(x)
            d = table + b''.join(c)
            r = struct.pack('>IIII', 256, 256 + 4 + len(d), 4 + len(d), 50) + bytes(240) + struct.pack('>I', len(d)) + d
            r += bytes(24) + struct.pack('>HHH', 28, 50, 0) + b'cmpf' + struct.pack('>HHHHII', 0, 10, 1, 0xffff, 0, 0)
        else:
            at = 4 * len(c) + 4; r = struct.pack('<I', at)
            for x in c: at += len(x); r += struct.pack('<I', at)
            r += b''.join(c)
        ecrire(f'{m + 1}-{nom}', b, tete(m + 1, len(b)), r)
ecrire('1-brut', b'tel quel', tete(1, 8) + b'tel quel')
open(f'{D}/sommes.txt', 'w').write('\n'.join(sommes) + '\n')
