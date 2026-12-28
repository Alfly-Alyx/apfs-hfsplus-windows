// SPDX-License-Identifier: GPL-2.0-only
/*
 * Images CoreStorage d'essai, faites autour d'un volume HFS+ existant.
 *   stockage -c VOLUME IMAGE MOTDEPASSE [MORCEAUX [VARIANTE]]    met VOLUME dans une image chiffree ; MOTDEPASSE vide : en clair
 *   stockage -x IMAGE VOLUME MOTDEPASSE                          ressort le volume en clair, pour fsck ou pour l'abimer
 *   stockage -i VOLUME IMAGE MOTDEPASSE                          l'y remet
 *   stockage -m IMAGE AVANT                                      tout ce qui n'est pas au volume est-il reste tel quel ?
 *   stockage -f IMAGE MOTDEPASSE TOURS GRAINE                   metadonnees changees au hasard, sommes refaites : rien ne doit deborder
 * Variantes : fusion, demarrage, conversion, comprime, sanstable, trou, double, nouvelle (transaction non fermee), copie (la plus
 * recente abimee), zone1 (premier journal abime), tete (en-tete abime), secours (cle de secours), aucune.
 * NEUF=1 : l'espace libre du volume reste a zero sur le disque, comme s'il n'avait jamais servi ; l'image se compresse alors bien.
 * Seulement pour les essais : les cles viennent d'une graine fixe.
 */
#include "../core/apfs_int.h"
#include "../core/cs.h"
#include "../core/hfsp_int.h"
#include <stdio.h>
#include <stdlib.h>
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
#define BS 4096u
#define META 16u            /* blocs par copie */
#define AREA 512u           /* blocs par journal */
#define UNIT 8192u

static uint8_t *d; static uint64_t size;
static int rd(void *c, uint64_t o, void *b, uint32_t n) { (void)c; if (o > size || n > size - o) return HFSP_E_IO; memcpy(b, d + o, n); return 0; }
static int wt(void *c, uint64_t o, const void *b, uint32_t n) { (void)c; if (o > size || n > size - o || o % 512 || n % 512) return HFSP_E_IO; memcpy(d + o, b, n); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }
static const struct hfsp_ops ops = { rd, al, fr, wt, fl, NULL };

static void any(uint8_t *p, uint32_t n) { static uint32_t s = 2027; while (n--) { s = s * 1103515245 + 12345; *p++ = (uint8_t)(s >> 16); } }
static uint8_t *load(const char *name, uint64_t *n)
{
    FILE *f = fopen(name, "rb"); uint8_t *b;
    if (!f) DIE("%s", name);
    fseeko(f, 0, SEEK_END); *n = (uint64_t)ftello(f); rewind(f); b = malloc(*n + 1);
    if (!b || fread(b, 1, *n, f) != *n) DIE("lecture de %s", name);
    fclose(f); return b;
}
static void save(const char *name, const uint8_t *b, uint64_t n) { FILE *f = fopen(name, "wb"); if (!f || fwrite(b, 1, n, f) != n || fclose(f)) DIE("ecriture de %s", name); }

static void seal(uint8_t *b, uint32_t n)
{
    uint32_t c = ~0u, i, k;
    put32(b + 4, ~0u);
    for (i = 8; i < n; i++) for (c ^= b[i], k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0x82f63b78u : 0);
    put32(b, c);
}
static void head(uint8_t *b, uint32_t type, uint64_t tx, uint64_t oid, uint64_t num)
{ put16(b + 8, 1); put16(b + 10, type); put64(b + 16, tx); put64(b + 24, oid); put64(b + 32, num); put32(b + 48, UNIT); }

static void wrap(const uint8_t *kek, const uint8_t *in, uint8_t *out)           /* RFC 3394, 16 octets */
{
    struct aes_key k; uint8_t b[16]; uint32_t j, i;
    aes_init(&k, kek, 128); memset(out, 0xa6, 8); memcpy(out + 8, in, 16);
    for (j = 0; j < 6; j++) for (i = 1; i <= 2; i++) {
        memcpy(b, out, 8); memcpy(b + 8, out + 8 * i, 8); aes_encrypt(&k, b);
        b[7] ^= (uint8_t)(2 * j + i); memcpy(out, b, 8); memcpy(out + 8 * i, b + 8, 8);
    }
}
static char *b64(const uint8_t *p, uint32_t n)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static char o[600]; uint32_t i, k = 0;
    for (i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? p[i + 1] : 0) << 8 | (i + 2 < n ? p[i + 2] : 0);
        if (i && !(i % 45)) o[k++] = '\n';
        o[k++] = a[v >> 18]; o[k++] = a[v >> 12 & 63]; o[k++] = i + 1 < n ? a[v >> 6 & 63] : '='; o[k++] = i + 2 < n ? a[v & 63] : '=';
    }
    o[k] = 0; return o;
}
static char *id(const uint8_t *u)
{
    static char o[40];
    sprintf(o, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    return o;
}

static uint8_t pv[16], vg[16], lv[16], family[16], hkey[16], master[16], kek[16];
static struct xts_key mk;
static uint32_t used;       /* blocs du journal deja ecrits */
static uint64_t area[2];
static uint8_t *slot(uint32_t type, uint64_t tx, uint64_t oid) { static uint8_t b[UNIT]; memset(b, 0, UNIT); head(b, type, tx, oid, used); return b; }
/* Le journal est chiffre par unites de 8 Kio : l'inverse de xts_decrypt_unit. */
static void hide(uint64_t unit, uint8_t *b)
{
    uint64_t t[2] = { unit, 0 }; uint32_t i;
    aes_encrypt(&mk.tweak, (uint8_t *)t);
    for (i = 0; i < UNIT; i += 16) {
        uint64_t x[2]; memcpy(x, b + i, 16); x[0] ^= t[0]; x[1] ^= t[1]; aes_encrypt(&mk.data, (uint8_t *)x); x[0] ^= t[0]; x[1] ^= t[1]; memcpy(b + i, x, 16);
        { uint64_t c = t[1] >> 63; t[1] = t[1] << 1 | t[0] >> 63; t[0] = t[0] << 1 ^ c * 0x87; }
    }
}
static void push(uint8_t *b, int sealed)
{
    uint32_t i;
    if (sealed) seal(b, UNIT);
    hide(used, b);
    for (i = 0; i < 2; i++) memcpy(d + area[i] * BS + (uint64_t)used * UNIT, b, UNIT);
    used++;
}

static uint32_t user(char *o, const char *pass, uint32_t rounds, int first)
{
    uint8_t s[284], h[32];
    memset(s, 0, sizeof(s)); put32(s, 3); put32(s + 4, 16); any(s + 8, 16); put32(s + 24, 16); put32(s + 28, 24); put32(s + 168, rounds);
    pbkdf2_sha256((const uint8_t *)pass, (uint32_t)strlen(pass), s + 8, 16, rounds, h); wrap(h, kek, s + 32);
    return (uint32_t)sprintf(o, "<dict><key>PassphraseWrappedKEKStruct</key><data>%s</data><key>UserType</key>%s</dict>", b64(s, 284),
                             first ? "<integer size=\"32\" ID=\"6\">0x10000001</integer>" : "<reference IDREF=\"6\"/>");
}

struct seg { uint64_t at, len, phys; };
static void objects(uint64_t tx, const struct seg *s, uint32_t n, uint64_t lvsize, uint64_t total, uint64_t data, const char *pass, const char *what, int bad)
{
    uint8_t *b, w[40]; uint32_t i, k, m; char *x;
#define IS(v) (!strcmp(what, v))
    b = slot(0x105, tx, 2); put32(b + 64, 1); put64(b + 72, 10); push(b, 1);
    b = slot(0x1a, tx, 11); put64(b + 64, 10); put64(b + 72, 8); if (IS("demarrage")) put64(b + 112, 12);
    x = (char *)b + 192;
    k = (uint32_t)sprintf(x, "<dict ID=\"0\"><key>com.apple.corestorage.lv.familyUUID</key><string ID=\"1\">%s</string>", id(family));
    k += (uint32_t)sprintf(x + k, "<key>com.apple.corestorage.lv.uuid</key><string>%s</string><key>com.apple.corestorage.lv.size</key>"
         "<integer size=\"64\" ID=\"8\">0x%llx</integer><key>com.apple.corestorage.lv.name</key><string>Coffre &amp; \xc3\xa9t\xc3\xa9</string></dict>",
         id(lv), (unsigned long long)(bad ? lvsize / 2 : lvsize));
    put32(b + 128, 192); put32(b + 132, k + 1); push(b, 1);
    b = slot(0x305, tx, 8); put32(b + 64, n);
    for (i = 0; i < n; i++) {
        uint8_t *q = b + 72 + 40 * i; uint64_t phys = s[bad ? n - 1 - i : i].phys;
        put64(q + 8, s[i].at + (IS("trou") && i ? 1 : 0)); put32(q + 16, (uint32_t)s[i].len); put64(q + 32, phys);
    }
    if (IS("double") && n > 1) put64(b + 72 + 40 + 32, s[0].phys);
    push(b, 1);
    b = slot(0x405, tx, 7); k = 0;
#define ROW(at, len, who, copy) do { uint8_t *q = b + 72 + 48 * k++; put64(q, at); put64(q + 8, len); put64(q + 16, who); put64(q + 24, copy); } while (0)
    ROW(0, 1, -4ll, 0); ROW(1, META, -5ll, 0); ROW(1 + META, META, -5ll, 1); ROW(area[0], AREA, -3ll, 0); ROW(area[1], AREA, -3ll, 1);
    for (i = 0; i < n; i++) ROW(s[i].phys, s[i].len, 10, 0);
    ROW(total - 1 - 2 * META, META, -5ll, 2); ROW(total - 1 - META, META, -5ll, 3); ROW(total - 1, 1, -4ll, 1);
    put32(b + 64, k); if (!IS("sanstable")) push(b, 1);
    if (IS("demarrage")) { b = slot(0x19, tx, 10); memcpy(b, "LVFwiped", 8); push(b, 0); return; }
    b = slot(0x19, tx, 10); x = (char *)b + 192;
    k = (uint32_t)sprintf(x, "<dict ID=\"0\"><key>com.apple.corestorage.lvf.encryption.context</key><dict ID=\"1\"><key>CryptoUsers</key><array ID=\"2\">");
    if (*pass) {
        k += user(x + k, "un autre", 1000, 1); k += user(x + k, pass, 5000, 0);
        if (IS("secours")) k += user(x + k, "AB2C-DE3F-GH4J-KL5M-NP6Q-RS7T", 1000, 0);
    }
    k += (uint32_t)sprintf(x + k, "</array><key>WrappedVolumeKeys</key><array ID=\"12\"><dict><key>VolumeKeyIndex</key><integer>0x0</integer>"
         "<key>BlockAlgorithm</key><string ID=\"17\">None</string><key>KEKWrappedVolumeKeyStruct</key><data ID=\"18\"></data></dict>");
    if (*pass) {
        uint8_t v[256]; memset(v, 0, sizeof(v)); put32(v, 2); put32(v + 4, 24); wrap(kek, master, w); memcpy(v + 8, w, 24);
        k += (uint32_t)sprintf(x + k, "<dict><key>BlockAlgorithm</key><string ID=\"21\">AES-XTS</string><key>KEKWrappedVolumeKeyStruct</key><data>%s</data></dict>", b64(v, 256));
    }
    k += (uint32_t)sprintf(x + k, "</array><key>ConversionInfo</key><dict><key>ConversionStatus</key><string>%s</string></dict></dict></dict>", IS("conversion") ? "Converting" : "Complete");
    m = 192 + k + 1; if (m > UNIT) DIE("contexte trop long");
    put32(b + 104, k + 1); put32(b + 108, IS("comprime") ? 3 * k : k + 1); put32(b + 112, 192); put32(b + 116, k + 1); push(b, 1);
    (void)data;
}

static int create(const char *in, const char *out, const char *pass, uint32_t n, const char *what)
{
    uint64_t lvsize, blocks, total, at, data = 1 + 2 * META + AREA, pos, copy[4]; uint8_t *v = load(in, &lvsize), *b, *idle, k[32]; struct seg *s; struct xts_key x; uint32_t i;
    struct sha256 h; uint8_t dig[32];
    if (lvsize % BS || !n || n > 100) DIE("volume a un nombre entier de blocs, 100 morceaux au plus");
    blocks = lvsize / BS; idle = calloc(1, blocks + 1);
    if (getenv("NEUF") && be32(v + 1064) == BS) for (at = 0; at < be32(v + 1068); at++) idle[at] = !(v[(uint64_t)be32(v + 1024 + 128) * BS + (at >> 3)] >> (7 - (at & 7)) & 1);
    total = data + blocks + n + AREA + 2 * META + 1; size = total * BS;
    d = calloc(1, size); s = calloc(n, sizeof(*s)); if (!d || !s) DIE("memoire");
    any(d, (uint32_t)(size > 1u << 20 ? 1u << 20 : size)); memset(d, 0, BS);         /* reste d'un ancien contenu */
    any(pv, 16); any(vg, 16); any(lv, 16); any(family, 16); any(hkey, 16); any(master, 16); any(kek, 16);
    memcpy(k, hkey, 16); memcpy(k + 16, pv, 16); xts_init(&mk, k);
    copy[0] = 1; copy[1] = 1 + META; copy[2] = total - 1 - 2 * META; copy[3] = total - 1 - META;
    area[0] = 1 + 2 * META; area[1] = data + blocks + n;
    memset(d + BS, 0, (2 * META + AREA) * (size_t)BS);
    for (at = 0, i = 0; i < n; i++) { s[i].at = at; s[i].len = i + 1 == n ? blocks - at : blocks / n; at += s[i].len; }
    for (pos = data, i = n; i--; pos += s[i].len + 1) s[i].phys = pos;              /* a l'envers, un bloc libre entre deux */
    objects(3, s, n, lvsize, total, data, pass, strcmp(what, "sanstable") ? "aucune" : what, 1);                        /* ancienne version : fausse, a ne pas croire */
    push(slot(0x11, 3, 0), 1);
    objects(6, s, n, lvsize, total, data, pass, what, 0);
    push(slot(0x13, 6, 0), 1); push(slot(0x11, 6, 0), 1);
    if (!strcmp(what, "nouvelle")) objects(7, s, n, lvsize, total, data, "autre", "conversion", 1);
    if (!strcmp(what, "zone1")) any(d + area[0] * BS, 20 * UNIT);
    for (i = 0; i < 4; i++) {
        uint8_t *c = d + copy[i] * BS; char *t = (char *)c + UNIT + 64; int m;
        head(c, 0x11, i ? 2 + i : 6, 0, 0); put32(c + 64, META * BS); put32(c + 220, UNIT); put32(c + 224, UNIT + 64);
        if (i == 1 && strcmp(what, "copie")) put64(c + 16, 3);
        else if (i == 1) put64(c + 16, 6);
        put64(c + UNIT + 8, AREA); put64(c + UNIT + 24, 2); put64(c + UNIT + 32, area[0]); put64(c + UNIT + 40, area[1]);
        m = sprintf(t, "<dict><key>com.apple.corestorage.lvg.physicalVolumes</key><array><string>%s</string>", id(pv));
        if (!strcmp(what, "fusion")) m += sprintf(t + m, "<string>%s</string>", id(vg));
        m += sprintf(t + m, "</array></dict>"); put32(c + 228, (uint32_t)m + 1);
        seal(c, UNIT);
        if (!i && !strcmp(what, "copie")) c[100] ^= 1;
    }
    b = d; put16(b + 8, 1); put16(b + 10, 0x10); put32(b + 48, 512); put64(b + 64, size); memcpy(b + 88, "CS", 2); put32(b + 90, 1); put16(b + 94, 4);
    put32(b + 96, BS); put32(b + 100, META * BS); for (i = 0; i < 4; i++) put64(b + 104 + 8 * i, copy[i]);
    put32(b + 168, 16); put32(b + 172, 2); memcpy(b + 176, hkey, 16); memcpy(b + 304, pv, 16); memcpy(b + 320, vg, 16);
    seal(b, 512); memcpy(d + (total - 1) * BS, b, 512);
    if (!strcmp(what, "tete")) b[70] ^= 1;
    if (*pass) {
        sha256_begin(&h); sha256_add(&h, master, 16); sha256_add(&h, family, 16); sha256_end(&h, dig);
        memcpy(k, master, 16); memcpy(k + 16, dig, 16); xts_init(&x, k); xts_encrypt(&x, 0, v, lvsize);
    }
    for (i = 0; i < n; i++) memcpy(d + s[i].phys * BS, v + s[i].at * BS, s[i].len * BS);
    if (getenv("NEUF")) for (i = 0; i < n; i++) for (at = 0; at < s[i].len; at++) if (idle[s[i].at + at]) memset(d + (s[i].phys + at) * BS, 0, BS);
    save(out, d, size); printf("%s : %llu octets, volume de %llu en %u morceaux\n", out, (unsigned long long)size, (unsigned long long)lvsize, n);
    return 0;
}

static struct cs_vol c;
static void open_(const char *image, const char *pass)
{
    uint8_t key[32]; int e; d = load(image, &size);
    if ((e = cs_open(&c, &ops, NULL, size))) DIE("ouverture %d", e);
    if (c.shut == HFSP_E_LOCKED && pass && ((e = cs_find_key(&c, (const uint8_t *)pass, (uint32_t)strlen(pass), key)) || (e = cs_set_key(&c, key)))) DIE("mot de passe %d", e);
}

static uint32_t rs_; static uint32_t rnd(uint32_t n) { rs_ = rs_ * 1103515245 + 12345; return (rs_ >> 12) % n; }
static void harm(uint8_t *b, uint32_t n, uint32_t from)
{
    static const uint32_t odd[] = { 0, 1, 0x7fffffff, 0x80000000, ~0u, 0xffff, 8192, 8191, 200, 201 };
    uint32_t at = from + rnd(rnd(3) ? 200 : n - from - 8);
    if (rnd(2)) put32(b + (at & ~3u), odd[rnd(10)]); else b[at] = (uint8_t)rnd(256);
}
static int fuzz(const char *image, const char *pass, uint32_t turns, uint32_t seed)
{
    uint8_t *was, k[32], *u, key[32], buf[4096]; uint32_t t, i, seen[4] = { 0 }; uint64_t phys, run, at;
    d = load(image, &size); was = malloc(size); memcpy(was, d, size); rs_ = seed;
    memcpy(k, d + 176, 16); memcpy(k + 16, d + 304, 16); xts_init(&mk, k); area[0] = 1 + 2 * META;
    for (t = 0; t < turns; t++) {
        memcpy(d, was, (area[0] + AREA) * BS);
        for (i = 1 + rnd(3); i--; ) switch (rnd(5)) {
        case 0: harm(d, 512, 48); seal(d, 512); break;
        case 1: u = d + (rnd(2) ? 1 : 1 + META) * BS; harm(u, UNIT, 48); seal(u, UNIT); break;
        case 2: u = d + (rnd(2) ? 1 : 1 + META) * BS + UNIT; harm(u, 400, 0); break;
        default: at = rnd(15); u = d + area[0] * BS + at * UNIT; xts_decrypt_unit(&mk, at, u, UNIT); harm(u, UNIT, 8); seal(u, UNIT); hide(at, u);
        }
        { int e = cs_open(&c, &ops, NULL, size); if (e) { seen[0]++; continue; } }
        if (c.shut == HFSP_E_LOCKED && !cs_find_key(&c, (const uint8_t *)pass, (uint32_t)strlen(pass), key)) cs_set_key(&c, key);
        seen[c.shut ? 1 : c.writable ? 3 : 2]++;
        if (!c.shut) for (i = 0; i < 40; i++) {
            at = c.size > 4096 ? (uint64_t)rnd(1u << 20) * rnd(1u << 20) % (c.size - 4096) : 0;
            (void)cs_map(&c, at, &phys, &run); (void)cs_ops.read(&c, at, buf, 1 + rnd(4095));
        }
        cs_close(&c);
    }
    printf("%u tours : %u refus, %u fermes, %u en lecture seule, %u en ecriture\n", turns, seen[0], seen[1], seen[2], seen[3]);
    return 0;
}

int main(int n, char **a)
{
    uint64_t at, len, was, phys, run; uint8_t *b; uint32_t i; uint64_t other = 0, bad = 0;
    if (n >= 5 && !strcmp(a[1], "-c")) return create(a[2], a[3], a[4], n > 5 ? (uint32_t)atoi(a[5]) : 1, n > 6 ? a[6] : "aucune");
    if (n == 5 && !strcmp(a[1], "-x")) {
        open_(a[2], a[4]); if (c.shut) DIE("ferme %d", c.shut);
        b = malloc(c.size); for (at = 0; at < c.size; at += len) { len = c.size - at < 65536 ? c.size - at : 65536; if (cs_ops.read(&c, at, b + at, (uint32_t)len)) DIE("lecture"); }
        save(a[3], b, c.size); return 0;
    }
    if (n == 5 && !strcmp(a[1], "-i")) {
        b = load(a[2], &was); open_(a[3], a[4]); if (c.shut || was != c.size) DIE("ferme %d, ou taille", c.shut);
        for (at = 0; at < was; at += len) { len = was - at < 300032 ? was - at : 300032; if (cs_ops.write(&c, at, b + at, (uint32_t)len)) DIE("ecriture"); }
        save(a[3], d, size); return 0;
    }
    if (n == 4 && !strcmp(a[1], "-m")) {
        uint8_t *mine;
        b = load(a[3], &was); open_(a[2], NULL); if (was != size) DIE("tailles");
        mine = calloc(1, size / 512 + 1);
        for (at = 0; !cs_map(&c, at, &phys, &run); at += run) if (phys != CS_HOLE) memset(mine + phys / 512, 1, run / 512);
        for (at = 0; at < size; at += 512) if (!mine[at / 512]) { other++; if (memcmp(b + at, d + at, 512)) bad++; }
        for (at = 0, i = 0; at < size; at += 512) if (mine[at / 512]) i++;
        printf("%llu secteurs hors du volume, %llu changes ; %u du volume\n", (unsigned long long)other, (unsigned long long)bad, i);
        return bad != 0;
    }
    if (n == 6 && !strcmp(a[1], "-f")) return fuzz(a[2], a[3], (uint32_t)atoi(a[4]), (uint32_t)atoi(a[5]));
    DIE("voir en tete du fichier");
}
