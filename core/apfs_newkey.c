// SPDX-License-Identifier: GPL-2.0-only
/*
 * Chiffrement d'un volume APFS neuf par un mot de passe. Voir apfs_crypt.c pour les trousseaux.
 *
 * Le volume est encore vide : son arbre de fichiers tient dans une racine, que cette transaction reecrit de toute facon.
 * Elle est donc ecrite chiffree, sans etape ou le volume serait a moitie converti.
 */
#include "apfs_int.h"
#include "apfs_newkey.h"

#define T_BAG_CT    0x6b657973u         /* "keys" */
#define T_BAG_FS    0x72656373u         /* "recs" */
#define NX_CRYPTO   4ull                /* conteneur : chiffrement fait par logiciel */

/* RFC 3394, 32 octets vers 40. */
static void key_wrap(struct aes_key *k, const uint8_t kek[32], const uint8_t in[32], uint8_t out[40])
{
    uint8_t b[16];
    uint32_t i, j;
    aes_init(k, kek, 256);
    memset(out, 0xa6, 8); memcpy(out + 8, in, 32);
    for (j = 0; j < 6; j++)
        for (i = 1; i <= 4; i++) {
            memcpy(b, out, 8); memcpy(b + 8, out + 8 * i, 8);
            aes_encrypt(k, b);
            b[7] ^= (uint8_t)(4 * j + i);
            memcpy(out, b, 8); memcpy(out + 8 * i, b + 8, 8);
        }
    crypt_wipe(b, sizeof(b)); crypt_wipe(k, sizeof(*k));
}

static uint32_t der(uint8_t *o, uint8_t tag, const void *p, uint32_t n)
{
    uint32_t h = 2;
    o[0] = tag;
    if (n < 128) o[1] = (uint8_t)n;
    else { o[1] = 0x81; o[2] = (uint8_t)n; h = 3; }     /* toujours moins de 256 octets ici */
    memcpy(o + h, p, n);
    return h + n;
}

/* Cle emballee, avec sa somme de controle ; salt nul : pas de mot de passe. Rend sa longueur, moins de 200 octets. */
static uint32_t blob(uint8_t *o, const uint8_t *uuid, const uint8_t wrapped[40], const uint8_t *salt, const uint8_t mac[8])
{
    static const uint8_t magic[6] = { 1, 0x16, 0x20, 0x17, 0x15, 5 }, zero[8];
    const uint8_t rounds[3] = { (uint8_t)(APFS_ROUNDS >> 16), (uint8_t)(APFS_ROUNDS >> 8), (uint8_t)APFS_ROUNDS };
    uint8_t in[160], a3[164], body[230], k[32], h[32];
    struct sha256 s;
    uint32_t n, m;
    n = der(in, 0x80, zero, 1);
    n += der(in + n, 0x81, uuid, 16);
    n += der(in + n, 0x82, zero, 8);
    n += der(in + n, 0x83, wrapped, 40);
    if (salt) { n += der(in + n, 0x84, rounds, 3); n += der(in + n, 0x85, salt, 16); }
    n = der(a3, 0xa3, in, n);
    sha256_begin(&s); sha256_add(&s, magic, sizeof(magic)); sha256_add(&s, mac, 8); sha256_end(&s, k);
    hmac_sha256(k, 32, a3, n, h);
    m = der(body, 0x80, zero, 1);
    m += der(body + m, 0x81, h, 32);
    m += der(body + m, 0x82, mac, 8);
    memcpy(body + m, a3, n);
    return der(o, 0x30, body, m + n);
}

static void bag_add(uint8_t *b, const uint8_t *uuid, uint32_t tag, const void *p, uint32_t n)
{
    uint8_t *q = b + 48 + le32(b + 36);
    memcpy(q, uuid, 16); put16(q + 16, tag); put16(q + 18, n); memcpy(q + 24, p, n);
    put16(b + 34, le16(b + 34) + 1u);
    put32(b + 36, le32(b + 36) + ((24 + n + 15) & ~15u));
}

static void bag_seal(const struct apfs_ct *c, struct xts_key *x, struct ap_page *p, uint32_t type, const uint8_t *uuid)
{
    uint8_t k[32], *b = p->data;
    put64(b + 16, c->xid); put32(b + 24, type); put16(b + 32, 2);
    put32(b + 36, le32(b + 36) + 16);       /* l'en-tete du trousseau compte dans sa longueur */
    put64(b, ap_checksum(b, c->block_size));
    memcpy(k, uuid, 16); memcpy(k + 16, uuid, 16);
    xts_init(x, k);
    xts_encrypt(x, p->block * (c->block_size / XTS_SECTOR), b, c->block_size);
}

static int new_page(struct apfs_ct *c, struct ap_page **p)
{
    uint64_t block, got;
    int e = ap_alloc(c, NULL, 1, 0, 0, &block, &got);
    return e ? e : ap_page_new(c, block, 1, p);
}

/* Reprend les cles des volumes deja chiffres du conteneur. HFSP_E_UNSUPPORTED : ce volume y est deja, ou il n'y a plus de place. */
static int old_bag(struct apfs_ct *c, const struct apfs_fs *f, struct ap_page *ct)
{
    uint64_t at = le64(c->sb + 1296), blocks = le64(c->sb + 1304);
    uint8_t *b;
    uint32_t n, i;
    int e;
    if (!at) return HFSP_OK;
    e = ap_bag_load(c, &b, &n);
    if (e) return e;
    if (n < 16 || n + 48 + 512 > c->block_size) e = HFSP_E_UNSUPPORTED;         /* 512 : ce que make_bags ajoute, au plus */
    for (i = 0; !e && i + 24 <= n - 16; i += (24 + le16(b + 48 + i + 18) + 15) & ~15u) if (!memcmp(b + 48 + i, f->uuid, 16)) e = HFSP_E_UNSUPPORTED;
    if (!e) {
        memcpy(ct->data + 48, b + 48, n - 16);
        put16(ct->data + 34, le16(b + 34)); put32(ct->data + 36, n - 16);
        e = ap_free(c, NULL, at, blocks);
    }
    crypt_wipe(b, 48 + (size_t)n);
    c->ops->free(c->ctx, b);
    return e;
}

static int make_bags(struct apfs_ct *c, const struct apfs_fs *f, const uint8_t *pass, uint32_t plen, const struct apfs_seed *seed)
{
    struct { struct aes_key a; struct xts_key x; } *t;
    struct ap_page *ct, *fs;
    uint8_t w[40], h[32], b[240], at[16];
    int e = new_page(c, &ct);
    if (!e) e = new_page(c, &fs);
    if (!e) e = old_bag(c, f, ct);
    if (e) return e;
    t = c->ops->alloc(c->ctx, sizeof(*t));
    if (!t) return HFSP_E_NOMEM;
    key_wrap(&t->a, seed->kek, seed->vek, w);
    bag_add(ct->data, f->uuid, 2, b, blob(b, f->uuid, w, NULL, seed->mac[0]));
    put64(at, fs->block); put64(at + 8, 1);
    bag_add(ct->data, f->uuid, 3, at, 16);
    bag_seal(c, &t->x, ct, T_BAG_CT, c->uuid);

    pbkdf2_sha256(pass, plen, seed->salt, 16, APFS_ROUNDS, h);
    key_wrap(&t->a, h, seed->kek, w);
    crypt_wipe(h, sizeof(h));
    bag_add(fs->data, f->uuid, 3, b, blob(b, f->uuid, w, seed->salt, seed->mac[1]));
    bag_seal(c, &t->x, fs, T_BAG_FS, f->uuid);
    c->ops->free(c->ctx, t);

    put64(c->sb + 1296, ct->block); put64(c->sb + 1304, 1);
    put64(c->sb + 1264, le64(c->sb + 1264) | NX_CRYPTO);
    return HFSP_OK;
}

/* L'etat de chiffrement du volume, tel que macOS l'ecrit, puis la racine passe chiffree. */
static int turn_on(struct apfs_ct *c, struct apfs_fs *f, const uint8_t vek[32])
{
    static const uint8_t state[24] = { 1, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0x87, 1, 0x41, 0x12, 1, 0, 0, 0 };
    struct ap_tree t = ap_cat(f), m = ap_omap(c, f);
    struct ap_page *p, *o;
    struct ap_rec r;
    uint64_t block, xid;
    uint8_t k[8];
    int e;
    put64(k, CRYPTO_SOFT | (uint64_t)K_CRYPTO << 60);
    e = ap_put(c, &t, k, 8, state, sizeof(state));
    if (!e) e = ap_omap_find(c, f, f->root, &block, &xid);
    if (e) return e;
    /* Cette ecriture les a deja deplaces tous les deux : ils n'ont qu'un noeud, et la table des objets qu'une entree. */
    p = ap_page_find(c->w, block);
    o = ap_page_find(c->w, f->s.omap);
    if (!p || !o || !(le16(p->data + 32) & N_LEAF) || !(le16(o->data + 32) & N_LEAF) || le32(o->data + 36) != 1) return HFSP_E_INVAL;
    e = ap_node_rec(c, &m, o->data, 0, &r);
    if (e) return e;
    f->key = c->ops->alloc(c->ctx, sizeof(*f->key));
    if (!f->key) return HFSP_E_NOMEM;
    xts_init(f->key, vek);
    p->key = f->key;
    put32(p->data + 24, le32(p->data + 24) | O_CRYPT);
    put32((uint8_t *)r.v, le32(r.v) | 4);           /* 4 : chiffre */
    return HFSP_OK;
}

int apfs_encrypt_new(struct apfs_ct *c, struct apfs_fs *f, const uint8_t *pass, uint32_t plen, const struct apfs_seed *seed)
{
    int e;
    if (!c->w || f->err || f->ro || f->key || f->nsnap || f->s.files || f->s.dirs || !plen || le64(c->sb + 1296)) return HFSP_E_INVAL;
    e = ap_begin(c);
    if (!e) e = make_bags(c, f, pass, plen, seed);
    if (!e) e = turn_on(c, f, seed->vek);
    e = ap_end(c, e);
    return e ? e : ap_commit(c);
}

int apfs_convert_start(struct apfs_ct *c, struct apfs_fs *f, const uint8_t *pass, uint32_t plen, const struct apfs_seed *seed)
{
    static const uint8_t state[24] = { 1, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0x87, 1, 0x41, 0x12, 1, 0, 0, 0 };
    struct ap_tree t = ap_cat(f);
    uint8_t k[8], *sb;
    int e;
    if (!c->w || f->err || f->ro || f->key || !plen) return HFSP_E_INVAL;
    if (f->nsnap || f->snap || f->strange) return HFSP_E_UNSUPPORTED;
    e = ap_commit(c);           /* plus aucune page en attente : celles d'avant seraient ecrites en clair */
    if (e) return e;
    sb = c->ops->alloc(c->ctx, c->block_size);
    if (!sb) return HFSP_E_NOMEM;
    memcpy(sb, c->sb, c->block_size);
    e = ap_begin(c);
    if (!e) e = make_bags(c, f, pass, plen, seed);
    if (!e && !(f->key = c->ops->alloc(c->ctx, sizeof(*f->key)))) e = HFSP_E_NOMEM;
    if (!e) {
        xts_init(f->key, seed->vek);
        f->mixed = c->mixed = 1;
        put64(k, CRYPTO_SOFT | (uint64_t)K_CRYPTO << 60);
        e = ap_put(c, &t, k, 8, state, sizeof(state));
        f->dirty = 1;
    }
    e = ap_end(c, e);
    if (!e) e = ap_commit(c);
    if (e) {
        memcpy(c->sb, sb, c->block_size);
        ap_key_drop(c, f);
        f->mixed = c->mixed = 0;
    }
    c->ops->free(c->ctx, sb);
    return e;
}
