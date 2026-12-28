// SPDX-License-Identifier: GPL-2.0-only
/*
 * Chiffre sur place un volume d'une image APFS d'essai, sans instantane, comme le ferait FileVault :
 *   chiffrer IMAGE MOTDEPASSE [VOLUME [INDICE]]
 *   chiffrer -d IMAGE MOTDEPASSE [VOLUME]         le remet en clair, pour le donner a apfsck
 *   chiffrer -v IMAGE MOTDEPASSE [VOLUME]         dechiffre les blocs sans rien changer d'autre, et en note la liste dans IMAGE.blocs,
 *   chiffrer -r IMAGE MOTDEPASSE [VOLUME]         puis rechiffre les memes : entre les deux, abimer_apfs.py peut y travailler
 * Seulement pour les essais : les cles viennent d'une graine fixe.
 */
#include "../core/apfs_int.h"
#include <stdio.h>
#include <stdlib.h>
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)

static uint8_t *d; static uint64_t size; static uint32_t bs;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(b, d + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(d + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, NULL };

static uint8_t *blk(uint64_t b) { return d + b * bs; }
static void seal(uint8_t *b, uint32_t n) { put64(b, ap_checksum(b, n)); }
static void any(uint8_t *p, uint32_t n) { static uint32_t s = 2026; while (n--) { s = s * 1103515245 + 12345; *p++ = (uint8_t)(s >> 16); } }

static void wrap(const uint8_t kek[32], const uint8_t *in, uint8_t *out)       /* RFC 3394, 32 octets */
{
    struct aes_key k; uint8_t b[16]; uint32_t j, i;
    aes_init(&k, kek, 256);
    memset(out, 0xa6, 8); memcpy(out + 8, in, 32);
    for (j = 0; j < 6; j++) for (i = 1; i <= 4; i++) {
        memcpy(b, out, 8); memcpy(b + 8, out + 8 * i, 8); aes_encrypt(&k, b);
        b[7] ^= (uint8_t)(4 * j + i); memcpy(out, b, 8); memcpy(out + 8 * i, b + 8, 8);
    }
}
static uint32_t put_der(uint8_t *o, uint8_t tag, const void *p, uint32_t n) { o[0] = tag; o[1] = (uint8_t)n; memcpy(o + 2, p, n); return n + 2; }
static uint32_t blob(uint8_t *o, const uint8_t *uuid, const uint8_t kek[32], const uint8_t *key, uint32_t rounds, const uint8_t *salt)
{
    static const uint8_t magic[6] = { 1, 0x16, 0x20, 0x17, 0x15, 5 }, zero[8];
    uint8_t in[200], w[40], s[14], k[32], h[32], r[4], body[200], a3[200];
    uint32_t n = 0, m;
    wrap(kek, key, w);
    n += put_der(in + n, 0x80, zero, 1); n += put_der(in + n, 0x81, uuid, 16); n += put_der(in + n, 0x82, zero, 8);
    n += put_der(in + n, 0x83, w, 40);
    if (salt) {
        r[0] = (uint8_t)(rounds >> 24); r[1] = (uint8_t)(rounds >> 16); r[2] = (uint8_t)(rounds >> 8); r[3] = (uint8_t)rounds;
        n += put_der(in + n, 0x84, r + 1, 3); n += put_der(in + n, 0x85, salt, 16);
    }
    n = put_der(a3, 0xa3, in, n);
    memcpy(s, magic, 6); any(s + 6, 8);
    { struct sha256 x; sha256_begin(&x); sha256_add(&x, s, 14); sha256_end(&x, k); }
    hmac_sha256(k, 32, a3, n, h);
    m = put_der(body, 0x80, zero, 1); m += put_der(body + m, 0x81, h, 32); m += put_der(body + m, 0x82, s + 6, 8);
    memcpy(body + m, a3, n); m += n;
    if (m < 128) return put_der(o, 0x30, body, m);
    o[0] = 0x30; o[1] = 0x81; o[2] = (uint8_t)m; memcpy(o + 3, body, m);
    return m + 3;
}
static uint32_t entry(uint8_t *bag, uint32_t at, const uint8_t *uuid, uint32_t tag, const void *p, uint32_t n)
{
    uint8_t *q = bag + 48 + at;
    memcpy(q, uuid, 16); put16(q + 16, tag); put16(q + 18, n); memcpy(q + 24, p, n);
    put16(bag + 34, le16(bag + 34) + 1u);
    return at + ((24 + n + 15) & ~15u);
}
static void bag_end(uint64_t block, uint32_t type, uint32_t len, const uint8_t *uuid, uint64_t xid)
{
    uint8_t *b = blk(block), k[32]; struct xts_key x;
    put64(b + 16, xid); put32(b + 24, type); put16(b + 32, 2); put32(b + 36, len + 16);
    seal(b, bs);
    memcpy(k, uuid, 16); memcpy(k + 16, uuid, 16); xts_init(&x, k); xts_encrypt(&x, block * (bs / 512), b, bs);
}

static FILE *list;          /* -v : trois nombres par suite de blocs, dans l'ordre : place, longueur, position de chiffrement */
static void note(uint64_t phys, uint64_t len, uint64_t tweak) { uint64_t x[3] = { phys, len, tweak }; if (fwrite(x, sizeof(x), 1, list) != 1) DIE("liste"); }
static int clear; static struct xts_key vk; static struct apfs_ct c; static uint32_t nodes, runs;
static uint8_t *seen;       /* -v : plages partagees par des clones, a ne dechiffrer qu'une fois */
static int getbit(const uint8_t *m, uint64_t b) { return m[b >> 3] >> (b & 7) & 1; }
static void catalog(uint64_t block)                 /* un noeud : position des plages, donnees, puis le noeud lui-meme */
{
    uint8_t *b = blk(block);
    uint32_t i, toc, keys, end;
    if (clear) { xts_decrypt(&vk, block * (bs / 512), b, bs); if (le64(b) != ap_checksum(b, bs)) DIE("noeud %llu illisible", (unsigned long long)block); }
    toc = NODE_HEAD + le16(b + 40); keys = toc + le16(b + 42); end = bs - (le16(b + 32) & 1 ? 40u : 0u);
    for (i = 0; (le16(b + 32) & 2) && i < le32(b + 36); i++) {
        uint8_t *t = b + toc + 8 * i, *k = b + keys + le16(t), *v = b + end - le16(t + 4);
        uint64_t phys, len;
        if (!list && le64(k) >> 60 == K_INODE && le16(t + 6) > IN_FIELDS) {
            uint8_t *x = v + IN_FIELDS; uint32_t j, at = 4u + 4u * le16(x);
            for (j = 0; j < le16(x); at += (le16(x + 6 + 4 * j) + 7u) & ~7u, j++) if (x[4 + 4 * j] == X_DSTREAM) put64(x + at + 16, clear ? 0 : CRYPTO_SOFT);
        }
        if (le64(k) >> 60 != K_EXTENT || !(phys = le64(v + 8))) continue;
        len = le64(v) & LEN_MASK;
        if (list) { if (getbit(seen, phys)) continue; seen[phys >> 3] |= (uint8_t)(1 << (phys & 7)); note(phys, len, le64(v + 16)); xts_decrypt(&vk, le64(v + 16) * (bs / 512), blk(phys), len); }
        else if (clear) { xts_decrypt(&vk, le64(v + 16) * (bs / 512), blk(phys), len); put64(v + 16, 0); put64(v, le64(v) & ~EXT_TWEAK); }
        else { put64(v + 16, phys); put64(v, le64(v) | EXT_TWEAK); xts_encrypt(&vk, phys * (bs / 512), blk(phys), len); }
        runs++;
    }
    if (list) { note(block, bs, block); nodes++; return; }
    put32(b + 24, le32(b + 24) ^ O_CRYPT);
    seal(b, bs); if (!clear) xts_encrypt(&vk, block * (bs / 512), b, bs);
    nodes++;
}
static void omap(uint64_t block)
{
    uint8_t *b = blk(block);
    uint32_t i, toc = NODE_HEAD + le16(b + 40), end = bs - (le16(b + 32) & 1 ? 40u : 0u);
    for (i = 0; i < le32(b + 36); i++) {
        uint8_t *v = b + end - le16(b + toc + 4 * i + 2);
        if (le16(b + 34)) omap(le64(v));
        else if (!(le32(v) & 1)) { if (!(le32(v) & 4) != !clear) DIE("drapeau de l'omap"); if (!list) put32(v, le32(v) ^ 4); catalog(le64(v + 8)); }
    }
    if (!list) seal(b, bs);
}

/* L'etat de chiffrement du volume, tel que macOS l'ecrit. */
static void state(struct apfs_fs *f, int on)
{
    static const uint8_t v[24] = { 1, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0x87, 1, 0x41, 0x12, 1, 0, 0, 0 };
    struct ap_tree t = ap_cat(f); uint8_t k[8]; int e;
    put64(k, CRYPTO_SOFT | (uint64_t)K_CRYPTO << 60);
    e = ap_begin(&c); if (!e) e = on ? ap_put(&c, &t, k, 8, v, 24) : ap_del(&c, &t, k, 8);
    e = ap_end(&c, e); if (e && (on || e != HFSP_E_NOTFOUND)) DIE("etat de chiffrement %d", e);
}

int main(int n, char **a)
{
    FILE *f; struct apfs_fs *fs; uint64_t bag[2], got, xid, i; uint32_t vol = n > 3 ? (uint32_t)atoi(a[3]) - 1 : 0, at, len; int e;
    uint8_t vek[32], kek[32], salt[16], pk[32], b[300], r[16], ctu[16], *s; uint64_t lock[2];
    int back = n > 1 && !strcmp(a[1], "-r"), view = n > 1 && !strcmp(a[1], "-v");
    char name[600];
    if (n > 1 && (back || view || !strcmp(a[1], "-d"))) { clear = 1; a++; n--; vol = n > 3 ? (uint32_t)atoi(a[3]) - 1 : 0; }
    if (n < 3 || !(f = fopen(a[1], "r+b"))) return 2;
    fseeko(f, 0, SEEK_END); size = (uint64_t)ftello(f); rewind(f); d = malloc(size);
    if (fread(d, 1, size, f) != size) return 2;
    if (clear) {
        const uint8_t *q; uint8_t *cb;
        snprintf(name, sizeof(name), "%s.blocs", a[1]);
        if (back) {         /* l'image est abimee : la cle vient de la liste, pas du volume */
            uint64_t x[3]; uint8_t raw[32];
            if (!(list = fopen(name, "rb")) || fread(raw, 32, 1, list) != 1 || fread(&bs, 4, 1, list) != 1) DIE("%s", name);
            xts_init(&vk, raw);
            while (fread(x, sizeof(x), 1, list) == 1) { xts_encrypt(&vk, x[2] * (bs / 512), blk(x[0]), x[1]); runs++; }
            goto end;
        }
        if ((e = apfs_mount(&c, &ops, NULL, size)) || vol >= c.nfs || (e = apfs_unlock(&c, &c.fs[vol], (uint8_t *)a[2], (uint32_t)strlen(a[2])))) DIE("ouverture %d", e);
        bs = c.block_size; fs = &c.fs[vol]; vk = *fs->key; xid = c.xid; bag[0] = le64(c.sb + 1296);
        if (view) {
            uint8_t raw[32];
            xts_raw(&vk, raw);
            seen = calloc(1, size / bs / 8 + 1);
            if (!(list = fopen(name, "wb")) || fwrite(raw, 32, 1, list) != 1 || fwrite(&bs, 4, 1, list) != 1) DIE("%s", name);
            omap(fs->s.omap);
            fclose(list);
            goto end;
        }
        cb = blk(bag[0]);
        { struct xts_key x; uint8_t k[32]; memcpy(k, c.uuid, 16); memcpy(k + 16, c.uuid, 16); xts_init(&x, k); xts_decrypt(&x, bag[0] * (bs / 512), cb, bs); }
        for (at = 0, bag[1] = 0; at < le32(cb + 36); at += (24u + le16(q + 18) + 15) & ~15u) { q = cb + 48 + at; if (le16(q + 16) == 3 && !memcmp(q, fs->uuid, 16)) bag[1] = le64(q + 24); }
        omap(fs->s.omap);
        s = blk(fs->s.sblock); put64(s + 264, (le64(s + 264) & ~8ull) | 1); seal(s, bs);
        for (i = 0; i <= le32(c.sb + 104); i++) {
            s = blk(i ? le64(c.sb + 112) + i - 1 : 0);
            if (!ap_is_nxsb(s, bs)) continue;
            put64(s + 1296, 0); put64(s + 1304, 0); put64(s + 1264, le64(s + 1264) & ~4ull); seal(s, bs);     /* 4 : chiffre par logiciel */
        }
        apfs_unmount(&c);
        if ((e = apfs_mount(&c, &ops, NULL, size)) || (e = apfs_rw_begin(&c, 512, 1700000000000000000ll))) DIE("remontage %d", e);
        for (i = 0; i < 2; i++) { if ((e = ap_begin(&c)) || (e = ap_free(&c, NULL, bag[i], 1)) || (e = ap_end(&c, 0))) DIE("rendu %d", e); c.w->dirty = 1; }
        state(&c.fs[vol], 0);
        if ((e = apfs_rw_end(&c))) DIE("validation %d", e);
        apfs_unmount(&c);
        goto end;
    }
    if ((e = apfs_mount(&c, &ops, NULL, size)) || (e = apfs_rw_begin(&c, 512, 1700000000000000000ll))) DIE("montage %d", e);
    if (vol >= c.nfs || c.fs[vol].err || c.fs[vol].nsnap) DIE("volume non chiffrable");
    bs = c.block_size; lock[0] = le64(c.sb + 1296); lock[1] = 1;
    memcpy(ctu, c.uuid, 16);
    if (lock[0]) DIE("ce conteneur a deja des cles");
    for (i = 0; i < 2; i++) { if ((e = ap_begin(&c)) || (e = ap_alloc(&c, NULL, 1, 1, 0, &bag[i], &got)) || (e = ap_end(&c, 0))) DIE("place %d", e); c.w->dirty = 1; }
    state(&c.fs[vol], 1);
    if ((e = apfs_rw_end(&c))) DIE("validation %d", e);
    apfs_unmount(&c);
    if ((e = apfs_mount(&c, &ops, NULL, size))) DIE("remontage %d", e);
    fs = &c.fs[vol]; xid = c.xid;
    any(vek, 32); any(kek, 32); any(salt, 16); xts_init(&vk, vek);
    memset(blk(bag[0]), 0, bs); memset(blk(bag[1]), 0, bs);
    len = blob(b, fs->uuid, kek, vek, 0, NULL); at = entry(blk(bag[0]), 0, fs->uuid, 2, b, len);
    put64(r, bag[1]); put64(r + 8, 1); at = entry(blk(bag[0]), at, fs->uuid, 3, r, 16);
    bag_end(bag[0], 0x6b657973, at, ctu, xid);
    pbkdf2_sha256((const uint8_t *)a[2], strlen(a[2]), salt, 16, 1000, pk);
    len = blob(b, fs->uuid, pk, kek, 1000, salt); at = entry(blk(bag[1]), 0, fs->uuid, 3, b, len);
    if (n > 4) at = entry(blk(bag[1]), at, fs->uuid, 4, a[4], (uint32_t)strlen(a[4]));
    bag_end(bag[1], 0x72656373, at, fs->uuid, xid);
    omap(fs->s.omap);
    s = blk(fs->s.sblock); put64(s + 264, (le64(s + 264) & ~1ull) | 8); seal(s, bs);
    /* L'en-tete courant et sa copie du bloc 0. Les points precedents ne sont plus lisibles. */
    for (i = 0; i <= le32(c.sb + 104); i++) {
        s = blk(i ? le64(c.sb + 112) + i - 1 : 0);
        if (!ap_is_nxsb(s, bs)) continue;
        if (le64(s + 16) < xid) { memset(s, 0, bs); continue; }
        put64(s + 1296, bag[0]); put64(s + 1304, 1); seal(s, bs);
    }
    apfs_unmount(&c);
end:
    rewind(f); if (fwrite(d, 1, size, f) != size || fclose(f)) DIE("ecriture");
    printf("%u noeuds et %u plages %s\n", nodes, runs, clear ? "remis en clair" : "chiffres");
    return 0;
}
