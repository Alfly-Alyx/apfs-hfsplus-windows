#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Volumes qui ne sont plus a nous, ou qui utilisent une fonction inconnue : etrangers.py IMAGE.img DOSSIER [CAS...]
IMAGE.img : APFS, HFS+ ou HFS sain. Ecrit DOSSIER/CAS.img ; sans CAS, tous ceux de ce format. Aucun ne doit etre annonce abime, et une
reparation ne doit pas en changer un octet. Le suffixe -use : le nouveau proprietaire a deja ecrit par-dessus le reste de l'ancien volume.
Verification independante des marques : blkid -p."""
import random, struct, sys, zlib
ask = sys.argv[1] == '--liste'      # --liste IMAGE.img : seulement les noms des cas
if ask: del sys.argv[1]
src = open(sys.argv[1], 'rb').read()
size = len(src)
apfs, h = src[32:36] == b'NXSB', src[1024:1026]
kind = 'apfs' if apfs else 'hfsp' if h in (b'H+', b'HX') else 'hfs'

def csum(b):
    lo = hi = 0
    for i in range(8, len(b), 4):
        lo = (lo + struct.unpack_from('<I', b, i)[0]) % 0xffffffff
        hi = (hi + lo) % 0xffffffff
    c = 0xffffffff - (lo + hi) % 0xffffffff
    return struct.pack('<II', c, 0xffffffff - (lo + c) % 0xffffffff)

def md(at, major, minor):
    """Un RAID de Linux, au format de mdadm."""
    def f(d):
        if major == 0:
            sb = bytearray(4096)
            struct.pack_into('<7I', sb, 0, 0xa92b4efc, 0, 90, 0, 0, 0x11111111, 1700000000)
            struct.pack_into('<5I', sb, 28, 1, size // 1024, 2, 2, 0)
            struct.pack_into('<3I', sb, 52, 0x22222222, 0x33333333, 0x44444444)
            struct.pack_into('<I', sb, 152, sum(struct.unpack('<1024I', sb)) & 0xffffffff)
        else:
            sb = bytearray(1024)
            struct.pack_into('<4I', sb, 0, 0xa92b4efc, 1, 0, 0)
            sb[16:32] = bytes(range(1, 17)); sb[32:39] = b'essai:0'
            struct.pack_into('<QIIQII', sb, 64, 1700000000, 1, 0, size // 512 - 2048, 0, 2)
            struct.pack_into('<QQQ', sb, 128, 2048, size // 512 - 2048, at // 512)
            struct.pack_into('<I', sb, 220, 2)
            head = sb[:256 + 4]
            t = sum(struct.unpack('<%dI' % (len(head) // 4), head)); t = (t & 0xffffffff) + (t >> 32)
            struct.pack_into('<I', sb, 216, t & 0xffffffff)
        d[at:at + len(sb)] = sb
    return f

def lvm(sector):
    def f(d):
        l = bytearray(512)
        l[:8] = b'LABELONE'; struct.pack_into('<Q', l, 8, sector); struct.pack_into('<I', l, 20, 32); l[24:32] = b'LVM2 001'
        l[32:64] = b'abcdefghijklmnopqrstuvwxyz012345'; struct.pack_into('<Q', l, 64, size)
        crc = 0xf597a6cf
        for b in l[20:]:
            crc ^= b
            for _ in range(8): crc = crc >> 1 ^ (0xedb88320 if crc & 1 else 0)
        struct.pack_into('<I', l, 16, crc)
        d[sector * 512:sector * 512 + 512] = l
    return f

def put(*what):
    def f(d):
        for at, b in what: d[at:at + len(b)] = b
    return f

def fat(d):
    b = bytearray(512); b[:11] = b'\xeb\x52\x90NTFS    '; b[510:] = b'\x55\xaa'; d[:512] = b
def zfs(d):
    for i in range(8): d[131072 + 1024 * i:131072 + 1024 * i + 8] = struct.pack('<Q', 0x00bab10c)
def ext4(d):
    s = bytearray(1024)
    struct.pack_into('<7I', s, 0, 2560, 10240, 512, 9000, 2549, 0, 2)
    struct.pack_into('<H', s, 56, 0xef53); struct.pack_into('<I', s, 76, 1); struct.pack_into('<H', s, 88, 256)
    d[1024:2048] = s

# marque, puis -use
foreign = {
    'md12': md(4096, 1, 2), 'md10': md(((size // 512 - 16) & ~7) * 512, 1, 0), 'md11': md(0, 1, 1), 'md090': md((size & ~65535) - 65536, 0, 90),
    'lvm': lvm(1), 'luks': put((0, b'LUKS\xba\xbe\0\2' + bytes(504))), 'bitlocker': put((0, b'\xeb\x58\x90-FVE-FS-' + bytes(499) + b'\x55\xaa')),
    'ntfs': fat, 'xfs': put((0, b'XFSB' + struct.pack('>I', 4096) + bytes(504))),
    'btrfs': put((65536 + 64, b'_BHRfS_M')), 'bcache': put((4096 + 24, bytes.fromhex('c68573f64e1a45ca8265f57f48ba6d81'))),
    'swap': put((4086, b'SWAPSPACE2')), 'zfs': zfs, 'raid-apple': put(((size // 4096 - 1) * 4096, b'AppleRAIDHeader\0')),
}
if apfs:
    foreign['ext4'] = ext4
    foreign['f2fs'] = put((1024, b'\x10\x20\xf5\xf2' + bytes(1020)))

def used(f):
    def g(d):
        # Des donnees du nouveau proprietaire partout, sauf aux deux bouts, puis sa marque.
        random.seed(1)
        d[1 << 20:size - (1 << 18)] = random.Random(1).randbytes(size - (1 << 20) - (1 << 18))
        f(d)
    return g

unknown = {}
if apfs:
    bs, = struct.unpack_from('<I', src, 36)
    def blocks(d, magic, types):
        for b in range(size // bs):
            if d[b * bs + 32:b * bs + 36] == magic and struct.unpack_from('<I', d, b * bs + 24)[0] & 0xffff in types: yield b * bs
    def field(magic, types, at, val):
        def f(d):
            for b in blocks(d, magic, types):
                for a, v in zip(at, val): struct.pack_into('<Q', d, b + a, v)
                d[b:b + 8] = csum(d[b:b + bs])
        return f
    def older(f):
        """Et le dernier point de controle est illisible."""
        def g(d):
            f(d)
            last = max((b for b in blocks(d, b'NXSB', (1,)) if b), key=lambda b: struct.unpack_from('<Q', d, b + 16)[0])
            d[last + 200] ^= 0xff
        return g
    nx, fs = (b'NXSB', (1,)), (b'APSB', (13,))
    vol = {'chiffre': ([264], [0]), 'scelle': ([56], [1 | 0x20]), 'volume-inconnu': ([56], [1 | 0x8000]),
           'volume-lecture': ([48], [0x4000]), 'rechiffrement': ([976], [1234]), 'plages-a-part': ([1032, 1024], [99, 98])}
    for n, (a, v) in vol.items():
        unknown[n] = field(*fs, a, v); unknown[n + '-vieux'] = older(field(*fs, a, v))
    unknown['fusion'] = field(*nx, [64, 40], [0x102, size // bs * 9])
    unknown['fusion-petit'] = field(*nx, [64], [0x102])
    unknown['conteneur-inconnu'] = field(*nx, [64], [0x4002])
    unknown['conteneur-lecture'] = field(*nx, [56], [0x10]); unknown['conteneur-lecture-vieux'] = older(unknown['conteneur-lecture'])
    unknown['conteneur-reduit'] = field(*nx, [1240, 1248], [1000, 10])
elif kind == 'hfsp':
    def attr(d, v, clean=True):
        for at in (1024, size - 1024):
            a, = struct.unpack_from('>I', d, at + 4)
            struct.pack_into('>I', d, at + 4, (a | v) if clean else (a | v) & ~0x100)
    jib = struct.unpack_from('>I', src, 1024 + 12)[0] * struct.unpack_from('>I', src, 1064)[0]
    unknown['contenu-chiffre'] = lambda d: attr(d, 1 << 30, False)
    unknown['dates-etendues'] = lambda d: attr(d, 1 << 29, False)
    unknown['attribut-inconnu'] = lambda d: attr(d, 1 << 20, False)
    if struct.unpack_from('>I', src, 1028)[0] & 0x2000 and jib:
        def journal(fl):
            def f(d): attr(d, 0, False); struct.pack_into('>I', d, jib, fl); d[1032:1036] = b'HFSJ'
            return f
        unknown['journal-dehors'] = journal(2); unknown['journal-dehors-neuf'] = journal(6); unknown['journal-inconnu'] = journal(0x11)

want = [] if ask else sys.argv[3:]
for n, f in list(foreign.items()) + [(n + '-use', used(f)) for n, f in foreign.items()] + list(unknown.items()):
    if want and n not in want: continue
    if ask: print(n); continue
    d = bytearray(src); f(d); assert len(d) == size
    open('%s/%s.img' % (sys.argv[2], n), 'wb').write(d)
    print(n)
