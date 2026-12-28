// SPDX-License-Identifier: GPL-2.0-only
/* core/crypt.c compare a OpenSSL sur des donnees au hasard. cc -Icore tests/crypt.c core/crypt.c -lcrypto */
#include "crypt.h"
#include <openssl/aes.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("echec ligne %d\n", __LINE__); bad = 1; } } while (0)

static void ossl(const uint8_t *key, int enc, uint64_t unit, uint8_t *p, size_t len)
{
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int n;
    for (; len; len -= 512, p += 512, unit++) {
        uint8_t iv[16] = { 0 };
        memcpy(iv, &unit, 8);
        EVP_CipherInit_ex(c, EVP_aes_128_xts(), NULL, key, iv, enc);
        EVP_CipherUpdate(c, p, &n, p, 512);
    }
    EVP_CIPHER_CTX_free(c);
}

int main(void)
{
    static uint8_t a[65536], b[65536], big[1 << 26];
    uint8_t k[100], s[100], x[72], y[72];
    unsigned i, j;
    clock_t t;
    struct xts_key xk;
    for (i = 0; i < 400; i++) {
        struct sha256 h;
        unsigned n = i * 7 % 1000, kl = i % 100;
        RAND_bytes(a, 4096); RAND_bytes(k, 100); RAND_bytes(s, 100);
        sha256_begin(&h); sha256_add(&h, a, n / 3); sha256_add(&h, a + n / 3, n - n / 3); sha256_end(&h, x);
        SHA256(a, n, y); CHECK(!memcmp(x, y, 32));
        hmac_sha256(k, kl, a, n, x); HMAC(EVP_sha256(), k, (int)kl, a, n, y, NULL); CHECK(!memcmp(x, y, 32));
        pbkdf2_sha256(k, kl, s, i % 40, 1 + i % 50, x);
        PKCS5_PBKDF2_HMAC((char *)k, (int)kl, s, (int)(i % 40), (int)(1 + i % 50), EVP_sha256(), 32, y); CHECK(!memcmp(x, y, 32));
        for (j = 128; j <= 256; j += 128) {
            struct aes_key ak;
            AES_KEY ok;
            uint8_t w[72], p[72];
            uint32_t len = 16 + 16 * (i & 1);
            aes_init(&ak, k, j);
            memcpy(x, a, 16); aes_encrypt(&ak, x); AES_set_encrypt_key(k, (int)j, &ok); AES_encrypt(a, y, &ok); CHECK(!memcmp(x, y, 16));
            aes_decrypt(&ak, x); CHECK(!memcmp(x, a, 16));
            AES_wrap_key(&ok, NULL, w, a, len);
            CHECK(!key_unwrap(&ak, w, p, len) && !memcmp(p, a, len));
            w[i % (len + 8)] ^= 1; CHECK(key_unwrap(&ak, w, p, len));
        }
        xts_init(&xk, k);
        if (i & 2) xk.fast = 0;
        RAND_bytes(a, sizeof(a)); memcpy(b, a, sizeof(a));
        xts_encrypt(&xk, i * 0x123456789ull, a, 512 * (1 + i % 128)); ossl(k, 1, i * 0x123456789ull, b, 512 * (1 + i % 128));
        CHECK(!memcmp(a, b, sizeof(a)));
        xts_decrypt(&xk, i, a, 4096); ossl(k, 0, i, b, 4096); CHECK(!memcmp(a, b, sizeof(a)));
    }
    for (i = 0; i < 2; i++) {
        t = clock();
        for (j = 0; j < (i ? 1 : 8); j++) xts_decrypt(&xk, 0, big, sizeof(big));
        printf("%s : %.0f Mo/s\n", xk.fast ? "instructions AES" : "sans", (i ? 1 : 8) * 67.1 / ((double)(clock() - t) / CLOCKS_PER_SEC));
        xk.fast = !xk.fast;
    }
    t = clock(); pbkdf2_sha256(k, 12, s, 16, 100000, x); printf("100000 tours : %.0f ms\n", 1000.0 * (double)(clock() - t) / CLOCKS_PER_SEC);
    puts(bad ? "ECHEC" : "crypt : tout est egal a OpenSSL");
    return bad;
}
