// SPDX-License-Identifier: GPL-2.0-only
/*
 * Volumes APFS chiffres par mot de passe (FileVault, sans puce de securite).
 *
 * Le conteneur et chaque volume chiffre ont un trousseau, chiffre par leur propre identifiant.
 * Celui du conteneur donne la cle du volume, emballee par une cle intermediaire ; celui du volume
 * donne la cle intermediaire, emballee par ce que PBKDF2 tire du mot de passe, une fois par personne
 * ou cle de secours. Rien n'est ecrit ici, et rien n'est garde en dehors de la cle du volume.
 *
 * Format : Apple File System Reference pour les trousseaux ; le contenu des cles emballees n'y est pas decrit.
 */
#include "apfs_int.h"

#define T_BAG_CT    0x6b657973u         /* "keys" */
#define T_BAG_FS    0x72656373u         /* "recs" */
#define TAG_KEY     2u                  /* trousseau du conteneur : cle du volume */
#define TAG_UNLOCK  3u                  /* du conteneur : ou est le trousseau du volume ; du volume : cle intermediaire */
#define TAG_HINT    4u
#define BAG_MAX     (1u << 20)
#define ROUNDS_MAX  20000000u           /* un nombre absurde bloquerait la machine */

struct der { const uint8_t *p, *end; };

/* Champ suivant s'il porte ce numero. all : en-tete compris. */
static int der_get(struct der *d, uint8_t tag, struct der *in, const uint8_t **all)
{
    const uint8_t *p = d->p;
    size_t left = (size_t)(d->end - p), n, k;
    if (left < 2 || p[0] != tag) return HFSP_E_CORRUPT;
    n = p[1]; k = 2;
    if (n & 0x80) {
        uint32_t b = n & 0x7f;
        if (!b || b > 2 || left < 2 + b) return HFSP_E_CORRUPT;
        for (n = 0; b--; k++) n = n << 8 | p[k];
    }
    if (n > left - k) return HFSP_E_CORRUPT;
    if (all) *all = p;
    in->p = p + k; in->end = in->p + n;
    d->p = in->end;
    return HFSP_OK;
}
static size_t der_len(const struct der *d) { return (size_t)(d->end - d->p); }

struct blob {
    uint8_t uuid[16];
    uint32_t flags;
    const uint8_t *key, *salt;          /* cle emballee ; sel de PBKDF2, s'il y en a un */
    uint32_t klen, slen;
    uint64_t rounds;
};

/* Une cle emballee : { version, HMAC, sel du HMAC, { version, identifiant, drapeaux, cle [, tours, sel] } } */
static int blob_read(const uint8_t *p, size_t len, struct blob *b)
{
    static const uint8_t magic[6] = { 1, 0x16, 0x20, 0x17, 0x15, 5 };
    struct der d = { p, p + len }, o, mac, salt, in, x;
    const uint8_t *all;
    uint8_t k[32], h[32];
    struct sha256 s;
    memset(b, 0, sizeof(*b));
    if (der_get(&d, 0x30, &o, NULL) || der_get(&o, 0x80, &x, NULL) || der_get(&o, 0x81, &mac, NULL) ||
        der_get(&o, 0x82, &salt, NULL) || der_get(&o, 0xa3, &in, &all) || der_len(&mac) != 32) return HFSP_E_CORRUPT;
    sha256_begin(&s); sha256_add(&s, magic, sizeof(magic)); sha256_add(&s, salt.p, der_len(&salt)); sha256_end(&s, k);
    hmac_sha256(k, 32, all, (size_t)(in.end - all), h);
    if (!crypt_same(h, mac.p, 32)) return HFSP_E_CORRUPT;
    if (der_get(&in, 0x80, &x, NULL) || der_get(&in, 0x81, &x, NULL) || der_len(&x) != 16) return HFSP_E_CORRUPT;
    memcpy(b->uuid, x.p, 16);
    if (der_get(&in, 0x82, &x, NULL) || der_len(&x) < 4) return HFSP_E_CORRUPT;
    b->flags = le32(x.p);
    if (der_get(&in, 0x83, &x, NULL)) return HFSP_E_CORRUPT;
    b->key = x.p; b->klen = (uint32_t)der_len(&x);
    if (!der_get(&in, 0x84, &x, NULL)) {
        if (der_len(&x) > 8) return HFSP_E_CORRUPT;
        for (; x.p < x.end; x.p++) b->rounds = b->rounds << 8 | *x.p;
        if (der_get(&in, 0x85, &x, NULL) || der_len(&x) > 64) return HFSP_E_CORRUPT;
        b->salt = x.p; b->slen = (uint32_t)der_len(&x);
    }
    return HFSP_OK;
}

/* Lit un trousseau et le dechiffre avec l'identifiant de son proprietaire. */
static int bag_read(struct apfs_ct *c, uint64_t at, uint64_t blocks, const uint8_t *uuid, uint32_t type, uint8_t **out, uint32_t *len)
{
    struct xts_key *x;
    uint8_t k[32], *b;
    uint32_t n;
    int e;
    *out = NULL;
    if (!at || !blocks || at >= c->blocks || blocks > c->blocks - at || blocks > BAG_MAX / c->block_size) return HFSP_E_CORRUPT;
    n = (uint32_t)blocks * c->block_size;
    b = c->ops->alloc(c->ctx, n);
    if (!b) return HFSP_E_NOMEM;
    x = c->ops->alloc(c->ctx, sizeof(*x));
    e = x ? c->ops->read(c->ctx, at * c->block_size, b, n) : HFSP_E_NOMEM;
    if (!e) {
        memcpy(k, uuid, 16); memcpy(k + 16, uuid, 16);
        xts_init(x, k);
        xts_decrypt(x, at * (c->block_size / XTS_SECTOR), b, n);
        if (le32(b + 24) != type || le64(b) != ap_checksum(b, n) || le16(b + 32) != 2 || le32(b + 36) > n - 48) e = HFSP_E_CORRUPT;
    }
    if (x) c->ops->free(c->ctx, x);
    if (e) { crypt_wipe(b, n); c->ops->free(c->ctx, b); return e; }
    *out = b; *len = le32(b + 36);
    return HFSP_OK;
}

static void bag_free(struct apfs_ct *c, uint8_t *b, uint32_t len)
{
    if (b) { crypt_wipe(b, 48 + (size_t)len); c->ops->free(c->ctx, b); }
}

/* Entree suivante de ce genre ; uuid nul : de n'importe qui. *at : 0 au depart. */
static int bag_next(const uint8_t *bag, uint32_t len, uint32_t *at, const uint8_t *uuid, uint32_t tag, const uint8_t **data, uint32_t *n)
{
    const uint8_t *p = bag + 48;
    while (*at <= len && len - *at >= 24) {
        const uint8_t *q = p + *at;
        uint32_t size = le16(q + 18);
        if (size > len - *at - 24) return HFSP_E_CORRUPT;
        *at += (24 + size + 15) & ~15u;
        if (le16(q + 16) != tag || (uuid && memcmp(q, uuid, 16))) continue;
        *data = q + 24; *n = size;
        return HFSP_OK;
    }
    return HFSP_E_NOTFOUND;
}

struct bags { uint8_t *ct, *fs; uint32_t nct, nfs; };

static void bags_free(struct apfs_ct *c, struct bags *b) { bag_free(c, b->ct, b->nct); bag_free(c, b->fs, b->nfs); }

static int bags_open(struct apfs_ct *c, const struct apfs_fs *f, struct bags *b)
{
    const uint8_t *d;
    uint32_t at = 0, n;
    int e;
    memset(b, 0, sizeof(*b));
    e = bag_read(c, le64(c->sb + 1296), le64(c->sb + 1304), c->uuid, T_BAG_CT, &b->ct, &b->nct);
    if (!e) e = bag_next(b->ct, b->nct, &at, f->uuid, TAG_UNLOCK, &d, &n);
    if (!e && n != 16) e = HFSP_E_CORRUPT;
    if (!e) e = bag_read(c, le64(d), le64(d + 8), f->uuid, T_BAG_FS, &b->fs, &b->nfs);
    if (e) bags_free(c, b);
    return e;
}

int ap_bag_load(struct apfs_ct *c, uint8_t **out, uint32_t *len)
{ return bag_read(c, le64(c->sb + 1296), le64(c->sb + 1304), c->uuid, T_BAG_CT, out, len); }

int ap_bag_runs(struct apfs_ct *c, uint64_t (*runs)[2], uint32_t max, uint32_t *n)
{
    const uint8_t *d;
    uint8_t *b;
    uint32_t len, at = 0, size;
    int e = bag_read(c, le64(c->sb + 1296), le64(c->sb + 1304), c->uuid, T_BAG_CT, &b, &len);
    *n = 0;
    if (e) return e;
    while (!(e = bag_next(b, len, &at, NULL, TAG_UNLOCK, &d, &size))) {
        if (size != 16 || *n == max) { e = HFSP_E_CORRUPT; break; }
        runs[*n][0] = le64(d); runs[(*n)++][1] = le64(d + 8);
    }
    bag_free(c, b, len);
    return e == HFSP_E_NOTFOUND ? HFSP_OK : e;
}

int apfs_hint(struct apfs_ct *c, const struct apfs_fs *f, uint8_t *out, uint32_t max, uint32_t *len)
{
    struct bags b;
    const uint8_t *d;
    uint32_t at = 0, n = 0;
    int e = bags_open(c, f, &b);
    *len = 0;
    if (e) return e;
    e = bag_next(b.fs, b.nfs, &at, NULL, TAG_HINT, &d, &n);
    if (!e) { if (n > max) n = max; memcpy(out, d, n); while (n && !out[n - 1]) n--; *len = n; }
    bags_free(c, &b);
    return e;
}

int apfs_find_key(struct apfs_ct *c, const struct apfs_fs *f, const uint8_t *pass, uint32_t plen, uint8_t key[32])
{
    struct bags b;
    struct blob v, k;
    struct aes_key a;
    const uint8_t *d;
    uint8_t kek[32], h[32];
    uint32_t at = 0, n, tried = 0;
    int e = f->err != HFSP_E_LOCKED ? HFSP_E_INVAL : bags_open(c, f, &b);
    if (e) return e;
    e = bag_next(b.ct, b.nct, &at, f->uuid, TAG_KEY, &d, &n);
    if (!e) e = n == 40 ? HFSP_E_UNSUPPORTED : blob_read(d, n, &v);     /* 40 : cle liee a la puce du Mac */
    if (!e && v.klen != (v.flags & 2 ? 24u : 40u)) e = HFSP_E_UNSUPPORTED;
    for (at = 0; !e; ) {
        uint32_t size;
        e = bag_next(b.fs, b.nfs, &at, NULL, TAG_UNLOCK, &d, &n);
        if (e == HFSP_E_NOTFOUND) e = tried ? HFSP_E_PASSWORD : HFSP_E_UNSUPPORTED;
        if (e) break;
        if (blob_read(d, n, &k)) continue;
        size = k.flags & 2 ? 16 : 32;
        if (k.klen != size + 8 || !k.salt || !k.rounds || k.rounds > ROUNDS_MAX) continue;
        tried = 1;
        pbkdf2_sha256(pass, plen, k.salt, k.slen, (uint32_t)k.rounds, h);
        aes_init(&a, h, size * 8);
        if (key_unwrap(&a, k.key, kek, size)) continue;
        aes_init(&a, kek, size * 8);
        if (key_unwrap(&a, v.key, key, v.klen - 8)) continue;
        if (v.flags & 2) {              /* volume venu de Core Storage : la cle de position se deduit de l'autre */
            struct sha256 s;
            sha256_begin(&s); sha256_add(&s, key, 16); sha256_add(&s, v.uuid, 16); sha256_end(&s, h);
            memcpy(key + 16, h, 16);
        }
        break;
    }
    crypt_wipe(&a, sizeof(a)); crypt_wipe(kek, sizeof(kek)); crypt_wipe(h, sizeof(h));
    bags_free(c, &b);
    return e;
}

int apfs_unlock(struct apfs_ct *c, struct apfs_fs *f, const uint8_t *pass, uint32_t plen)
{
    uint8_t key[32];
    int e = apfs_find_key(c, f, pass, plen, key);
    if (!e) e = apfs_set_key(c, f, key);
    crypt_wipe(key, sizeof(key));
    return e;
}

int apfs_set_key(struct apfs_ct *c, struct apfs_fs *f, const uint8_t key[32])
{
    int e;
    if (f->err != HFSP_E_LOCKED) return HFSP_E_INVAL;
    f->key = c->ops->alloc(c->ctx, sizeof(*f->key));
    if (!f->key) return HFSP_E_NOMEM;
    xts_init(f->key, key);
    e = ap_fs_open(c, f, f->oid);
    f->err = e;
    /* La cle se verifie d'elle-meme : le premier noeud lu porte une somme de controle. */
    if (e == HFSP_E_NOMEM || e == HFSP_E_IO) { ap_key_drop(c, f); f->err = HFSP_E_LOCKED; }
    return e;
}

void ap_key_drop(struct apfs_ct *c, struct apfs_fs *f)
{
    if (!f->key) return;
    crypt_wipe(f->key, sizeof(*f->key));
    c->ops->free(c->ctx, f->key);
    f->key = NULL;
}
