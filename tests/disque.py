#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble des images (4 au plus en MBR) en un disque virtuel : disque.py sortie.vhd a.img [b.img ...]
sortie.vhd : MBR, partitions de type 07. sortie.vhdx : GPT ; "hfs:a.img" ou "apfs:a.img" donne le type d'Apple, "cs:a.img" celui de CoreStorage, "raid:a.img" celui des RAID de Linux."""
import os, struct, subprocess, sys, uuid, zlib

TYPES = {"apfs": "7C3457EF-0000-11AA-AA11-00306543ECAC", "hfs": "48465300-0000-11AA-AA11-00306543ECAC",
         "cs": "53746F72-6167-11AA-AA11-00306543ECAC", "raid": "A19D880F-05FC-4D3B-A006-743F0F84911E", "": "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"}
out, imgs = sys.argv[1], sys.argv[2:]
gpt = out.endswith(".vhdx")
kinds = [i.split(":", 1)[0] if ":" in i else "" for i in imgs]
imgs = [i.split(":", 1)[-1] for i in imgs]
pos, parts = 2048, []
for i in imgs:
    n = os.path.getsize(i) // 512
    parts.append((pos, n, i))
    pos = (pos + n + 2047) // 2048 * 2048
raw = out + ".raw"
total = pos + 2048
def gpt_write(f):
    e = b"".join(uuid.UUID(TYPES[k]).bytes_le + uuid.uuid4().bytes_le + struct.pack("<QQQ", s, s + n - 1, 0) + bytes(72)
                 for (s, n, _), k in zip(parts, kinds)).ljust(128 * 128, b"\0")
    disk = uuid.uuid4().bytes_le
    for here, there, table in ((1, total - 1, 2), (total - 1, 1, total - 33)):
        def head(crc):
            return struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, crc, 0, here, there, 34, total - 34, disk, table, 128, 128, zlib.crc32(e))
        f.seek(here * 512); f.write(head(zlib.crc32(head(0))))
        f.seek(table * 512); f.write(e)
with open(raw, "wb") as f:
    mbr = bytearray(512)
    struct.pack_into("<I", mbr, 440, 0x48465331)
    if gpt:
        struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\0\2\0", 0xEE, b"\xff\xff\xff", 1, total - 1)
    for k, (s, n, _) in enumerate(parts if not gpt else []):
        # Type 07 : Windows donne alors une lettre lui-meme.
        struct.pack_into("<B3sB3sII", mbr, 446 + 16 * k, 0, b"\xfe\xff\xff", 7, b"\xfe\xff\xff", s, n)
    mbr[510:] = b"\x55\xaa"
    f.write(mbr)
    for s, _, i in parts:
        f.seek(s * 512)
        with open(i, "rb") as g:
            f.write(g.read())
    f.truncate(total * 512)
    if gpt:
        gpt_write(f)
fmt = ["-O", "vhdx", "-o", "subformat=dynamic"] if gpt else ["-O", "vpc", "-o", "subformat=fixed,force_size=on"]
subprocess.check_call(["qemu-img", "convert", "-f", "raw"] + fmt + [raw, out])
os.remove(raw)
