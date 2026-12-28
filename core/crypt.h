/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Ce qu'il faut pour lire et ecrire un volume chiffre : SHA-256, HMAC, PBKDF2, AES, XTS et
 * l'emballage de cles de la RFC 3394. Aucun appel au systeme ; aucune cle n'est gardee ici.
 */
#ifndef CRYPT_H
#define CRYPT_H
#include <stddef.h>
#include <stdint.h>

/* Efface des secrets : le compilateur ne peut pas retirer ces ecritures. */
void crypt_wipe(void *p, size_t len);
/* Memes octets ? Duree independante du contenu. */
int  crypt_same(const void *a, const void *b, size_t len);

struct sha256 { uint32_t h[8]; uint64_t total; uint8_t buf[64]; };
void sha256_begin(struct sha256 *s);
void sha256_add(struct sha256 *s, const void *p, size_t len);
void sha256_end(struct sha256 *s, uint8_t out[32]);
void hmac_sha256(const uint8_t *key, size_t klen, const void *p, size_t len, uint8_t out[32]);
/* Une seule tranche de 32 octets. */
void pbkdf2_sha256(const uint8_t *pass, size_t plen, const uint8_t *salt, size_t slen, uint32_t rounds, uint8_t out[32]);

struct aes_key { uint32_t enc[60], dec[60]; uint32_t rounds; };
void aes_init(struct aes_key *k, const uint8_t *key, uint32_t bits);        /* 128 ou 256 */
void aes_encrypt(const struct aes_key *k, uint8_t block[16]);
void aes_decrypt(const struct aes_key *k, uint8_t block[16]);

/* RFC 3394 : in fait len + 8 octets, out len (multiple de 8, 64 au plus). Rend 0 si la cle est la bonne. */
int  key_unwrap(const struct aes_key *k, const uint8_t *in, uint8_t *out, uint32_t len);

/* XTS-AES-128 par secteurs de 512 octets : les 16 premiers octets de key chiffrent, les 16 autres font la position. */
#define XTS_SECTOR 512u
struct xts_key { struct aes_key data, tweak; int fast; };
void xts_init(struct xts_key *x, const uint8_t key[32]);
/* La cle donnee a xts_init. */
void xts_raw(const struct xts_key *x, uint8_t key[32]);
/* p : len octets, multiple de 512, dont le premier secteur porte le numero unit. */
void xts_encrypt(const struct xts_key *x, uint64_t unit, uint8_t *p, size_t len);
void xts_decrypt(const struct xts_key *x, uint64_t unit, uint8_t *p, size_t len);
/* p forme une seule unite, plus grande qu'un secteur (metadonnees de CoreStorage). */
void xts_decrypt_unit(const struct xts_key *x, uint64_t unit, uint8_t *p, size_t len);
#endif
