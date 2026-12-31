// SPDX-License-Identifier: GPL-2.0-only
/* Facade commune aux moteurs HFS, HFS+ et APFS. */
#include "fs.h"
#include "apfs_newkey.h"
#include "apfs_int.h"
#include "hfsp_int.h"
#include "alias.h"
#include "pack.h"
#include "fs_int.h"
#include <string.h>

static uint64_t ns_to_nt(int64_t t)
{
    /* 1601 -> 1970 en unites de 100 ns ; 0 : heure inconnue */
    if (!t) return 0;
    t = t / 100 + 116444736000000000ll;
    return t > 0 ? (uint64_t)t : 0;
}

static int64_t nt_to_ns(uint64_t t) { return t ? ((int64_t)t - 116444736000000000ll) * 100 : 0; }

/* HFS simple garde l'heure locale. */
static uint64_t from_mac(const struct fs_vol *v, uint32_t t)
{
    uint64_t n = hfsp_time_to_nt(t);
    if (v->u.h.plain && n) n -= (uint64_t)((int64_t)v->tz * 10000000);
    return n;
}
static uint32_t to_mac(const struct fs_vol *v, uint64_t t)
{
    uint64_t s = t / 10000000;
    if (v->u.h.plain) s += (uint64_t)(int64_t)v->tz;
    return s <= 9561628800ull ? 0 : s - 9561628800ull > 0xffffffffu ? 0xffffffffu : (uint32_t)(s - 9561628800ull);
}

static void from_hfsp(const struct fs_vol *v, const struct hfsp_info *i, struct fs_info *o)
{
    memset(o, 0, sizeof(*o));
    o->id = i->cnid; o->parent = i->parent; o->links = i->links;
    o->kind = i->kind; o->compressed = i->compressed; o->invisible = i->invisible; o->locked = i->locked;
    o->root = i->cnid == HFSP_ROOT_CNID;
    o->create = from_mac(v, i->create);
    o->modify = from_mac(v, i->modify);
    o->access = from_mac(v, i->access);
    o->size = i->data.size; o->alloc = (uint64_t)i->data.blocks * v->block_size;
    o->data = i->data;
    o->alias = i->alias; o->rsrc = i->rsrc;
}

static void from_apfs(const struct fs_vol *v, uint32_t vol, const struct apfs_info *i, struct fs_info *o)
{
    memset(o, 0, sizeof(*o));
    o->vol = vol;
    o->id = i->id; o->parent = i->parent; o->stream = i->stream; o->links = i->links;
    o->kind = i->kind; o->compressed = i->compressed; o->invisible = i->invisible; o->locked = i->locked;
    o->split = i->split; o->alias = i->alias;
    o->root = v->root.vol == vol && i->id == APFS_ROOT_ID;
    o->create = ns_to_nt(i->create); o->modify = ns_to_nt(i->modify); o->access = ns_to_nt(i->access);
    o->size = i->size; o->alloc = i->alloc;
}

static struct apfs_fs *vol_of(struct fs_vol *v, const struct fs_info *i) { return &v->u.a.fs[i->vol - 1]; }

/* ---- dossier des volumes d'un conteneur APFS --------------------------- */

/* Nom du volume i ; un nom vide ou deja pris recoit son numero. name : FS_NAME_MAX. */
static void vol_name(struct apfs_ct *c, uint32_t i, uint16_t *name, uint16_t *len)
{
    const struct apfs_fs *f = &c->fs[i];
    uint32_t n = f->label_len, k, num = i + 1;
    memcpy(name, f->label, n * sizeof(*name));
    for (k = 0; k < i; k++) if (apfs_same_name(c, c->fs[k].label, c->fs[k].label_len, f->label, n)) break;
    if (!n || k < i) {
        if (n) name[n++] = ' ';
        name[n++] = '(';
        if (num >= 100) name[n++] = (uint16_t)('0' + num / 100);
        if (num >= 10) name[n++] = (uint16_t)('0' + num / 10 % 10);
        name[n++] = (uint16_t)('0' + num % 10);
        name[n++] = ')';
    }
    *len = (uint16_t)n;
}

static int vol_info(struct fs_vol *v, uint32_t i, struct fs_info *o)
{
    struct apfs_info a;
    int e = apfs_get(&v->u.a, &v->u.a.fs[i], APFS_ROOT_ID, &a);
    if (e == HFSP_E_IO || e == HFSP_E_NOMEM) return e;
    if (e) {                    /* illisible : liste, mais son contenu rendra l'erreur */
        if (e == HFSP_E_CORRUPT || e == HFSP_E_NOTFOUND) v->damaged = 1;
        memset(&a, 0, sizeof(a));
        a.id = APFS_ROOT_ID; a.kind = HFSP_DIR; a.links = 1;
    }
    from_apfs(v, i + 1, &a, o);
    if (v->root.vol != o->vol) o->parent = v->root.id;
    if (!e) o->marked = (uint8_t)fs_marked(v, o);
    return HFSP_OK;
}

/* ---- facade ----------------------------------------------------------- */

static int mount_apfs(struct fs_vol *v)
{
    static const uint16_t name[] = { 'A', 'P', 'F', 'S', 0 };
    struct apfs_ct *c = &v->u.a;
    const struct apfs_fs *f = &c->fs[0];
    uint32_t i, open = 0;
    v->type = FS_APFS;
    v->fsname = name;
    v->block_size = c->block_size; v->total_blocks = c->blocks; v->free_blocks = c->free_blocks;
    v->stamp = c->xid;
    v->damaged = c->older;
    for (i = 0; i < c->nfs; i++) if (c->fs[i].err == HFSP_E_CORRUPT) v->damaged = 1;
    memcpy(v->uuid, c->uuid, 8);
    memcpy(v->label, f->label, f->label_len * sizeof(*v->label));
    v->label_len = f->label_len;
    memset(&v->root, 0, sizeof(v->root));
    v->create = 0;
    if (c->nfs == 1 && (!f->err || f->err == HFSP_E_LOCKED || f->key)) {
        int e;
        v->case_sensitive = !f->fold;
        v->root.vol = 1;
        e = vol_info(v, 0, &v->root);
        v->root.root = 1;
        v->root.parent = v->root.id;
        v->create = v->root.create;
        return e;
    }
    v->root.id = v->root.parent = APFS_ROOT_ID;
    v->root.kind = HFSP_DIR; v->root.links = 1; v->root.root = 1;
    for (i = 0; i < c->nfs; i++) {
        struct fs_info t;
        int e = vol_info(v, i, &t);
        if (e) return e;
        if (!c->fs[i].err && (!open++ || !t.marked)) v->root.marked = t.marked;     /* tous les volumes ouverts, ou aucun */
        if (t.create && (!v->create || t.create < v->create)) v->create = t.create;
        if (t.modify > v->root.modify) v->root.modify = v->root.access = t.modify;
    }
    v->root.create = v->create;
    return HFSP_OK;
}

static int mount_hfsp(struct fs_vol *v)
{
    static const uint16_t plus[] = { 'H', 'F', 'S', '+', 0 }, plain[] = { 'H', 'F', 'S', 0 };
    struct hfsp_vol *h = &v->u.h;
    struct hfsp_info i;
    int e;
    v->type = FS_HFSP;
    v->fsname = h->plain ? plain : plus;
    v->block_size = h->block_size; v->total_blocks = h->total_blocks; v->free_blocks = h->free_blocks;
    v->create = hfsp_time_to_nt(h->create_date);
    v->stamp = ((uint64_t)h->free_blocks << 32) + ((uint64_t)h->folder_count << 16) + h->file_count;
    v->case_sensitive = h->cat.binary_compare;
    v->damaged = h->damaged;
    v->unclean = h->unclean && !h->damaged;
    memcpy(v->uuid, h->uuid, 8);
    memcpy(v->label, h->label, h->label_len * sizeof(*v->label));
    v->label_len = h->label_len;
    e = hfsp_get(h, HFSP_ROOT_CNID, &i);
    if (e) return e;
    from_hfsp(v, &i, &v->root);
    v->root.parent = v->root.id;
    v->root.marked = (uint8_t)fs_marked(v, &v->root);
    return HFSP_OK;
}

/* Le montage a echoue. Seulement si la reparation sait ouvrir ce volume, et si plus d'un signe le dit a nous : un en-tete juste et sa
 * copie, ou un en-tete et le type de la partition. */
static int mount_broken(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size, int kind, enum part_type type)
{
    static const uint16_t names[3][5] = { { 'A', 'P', 'F', 'S', 0 }, { 'H', 'F', 'S', '+', 0 }, { 'H', 'F', 'S', 0 } };
    uint8_t *b;
    uint32_t k;
    int e, strange = v->type == FS_HFSP && v->u.h.strange;
    memset(v, 0, sizeof(*v));
    if (type == PART_OTHER || strange || part_size < 4096) return HFSP_E_NOTHFS;
    b = ops->alloc(ctx, 1024);
    if (!b) return HFSP_E_NOMEM;
    memset(b, 0, 1024);
    if (kind == KIND_APFS) {
        e = apfs_plausible(ops, ctx, part_size, type == PART_OURS, b);
        memcpy(v->uuid, b, 8);
        if (!e) e = ops->read(ctx, 0, b, 512);
    } else {
        int main_ok, copy_ok, same;
        e = ops->read(ctx, 1024, b, 512);
        if (!e) e = ops->read(ctx, part_size - 1024, b + 512, 512);
        main_ok = hfs_head_ok(b, part_size); copy_ok = hfs_head_ok(b + 512, part_size);
        /* Date de creation, taille et nombre des blocs : ils ne changent pas. */
        same = kind == KIND_HFS ? !memcmp(b + 2, b + 514, 4) && !memcmp(b + 18, b + 530, 6)
                                : !memcmp(b, b + 512, 4) && !memcmp(b + 16, b + 528, 4) && !memcmp(b + 40, b + 552, 8);
        if (!e && (kind == KIND_WRAPPED || (type == PART_OURS ? !main_ok && !copy_ok : !main_ok || !copy_ok || !same))) e = HFSP_E_NOTHFS;
        if (!e && kind == KIND_HFSP) {
            if (be32(b + 4) & HFSP_ATTR_UNKNOWN) e = HFSP_E_NOTHFS;
            memcpy(v->uuid, b + 104, 8);
        }
    }
    v->type = kind == KIND_APFS ? FS_APFS : FS_HFSP;
    v->u.h.plain = kind == KIND_HFS;
    v->fsname = names[kind == KIND_APFS ? 0 : kind == KIND_HFSP ? 1 : 2];
    v->block_size = 4096; v->total_blocks = part_size / 4096;
    for (k = 0; k < 512; k++) v->stamp = (v->stamp ^ b[k]) * 0x100000001b3ull;
    v->broken = v->damaged = 1;
    v->root.id = v->root.parent = kind == KIND_APFS ? APFS_ROOT_ID : HFSP_ROOT_CNID;
    v->root.kind = HFSP_DIR; v->root.links = 1; v->root.root = 1;
    ops->free(ctx, b);
    return e;
}

static void unmount(struct fs_vol *v)
{
    if (v->broken || v->shut) return;
    if (v->type == FS_APFS) apfs_unmount(&v->u.a); else hfsp_unmount(&v->u.h);
}

static int mount_any(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size, int kind)
{
    int e;
    v->type = kind == KIND_APFS ? FS_APFS : FS_HFSP;
    e = kind == KIND_APFS ? apfs_mount(&v->u.a, ops, ctx, part_size) : hfsp_mount(&v->u.h, ops, ctx, part_size);
    if (e) return e;
    e = kind == KIND_APFS ? mount_apfs(v) : mount_hfsp(v);
    if (e) unmount(v);
    return e;
}

/* ---- CoreStorage -------------------------------------------------------- */

static void clear(struct fs_vol *v)
{
    struct cs_vol *cs = v->cs;
    memset(v, 0, sizeof(*v));
    v->cs = cs;
}

/* Rien ne se lit : le volume se montre quand meme, avec son nom et sa taille, pour que Windows ne propose pas de le formater. */
static void show_shut(struct fs_vol *v)
{
    static const uint16_t name[] = { 'H', 'F', 'S', '+', 0 };
    clear(v);
    v->type = FS_HFSP;
    v->fsname = name;
    v->shut = v->cs->shut;
    v->hands_off = 1;
    v->block_size = 4096; v->total_blocks = v->cs->size / 4096;
    v->stamp = v->cs->stamp;
    memcpy(v->uuid, v->cs->uuid, 8);
    memcpy(v->label, v->cs->label, v->cs->label_len * sizeof(*v->label));
    v->label_len = v->cs->label_len;
    v->root.id = v->root.parent = HFSP_ROOT_CNID;
    v->root.kind = HFSP_DIR; v->root.links = 1; v->root.root = 1;
}

/* Le volume HFS+ range dans CoreStorage. HFSP_E_UNSUPPORTED : il contient autre chose. */
static int mount_inside(struct fs_vol *v)
{
    struct cs_vol *cs = v->cs;
    int kind, e;
    clear(v);
    e = recognize(&cs_ops, cs, cs->size, &kind);
    if (!e && kind != KIND_HFSP) e = HFSP_E_UNSUPPORTED;
    if (!e) e = mount_any(v, &cs_ops, cs, cs->size, kind);
    if (e == HFSP_E_CORRUPT || e == HFSP_E_NOTFOUND) {
        e = mount_broken(v, &cs_ops, cs, cs->size, kind, PART_OURS);
        v->cs = cs;
        if (e == HFSP_E_NOTHFS) e = HFSP_E_UNSUPPORTED;
    }
    if (e) return e;
    memcpy(v->uuid, cs->uuid, 8);       /* le meme avant et apres le deverrouillage */
    v->hands_off = !cs->writable || (!v->broken && v->u.h.strange);
    return HFSP_OK;
}

static int mount_cs(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size)
{
    int e;
    v->cs = ops->alloc(ctx, sizeof(*v->cs));
    if (!v->cs) return HFSP_E_NOMEM;
    e = cs_open(v->cs, ops, ctx, part_size);
    if (!e && !v->cs->shut) {
        e = mount_inside(v);
        if (e == HFSP_E_UNSUPPORTED) { v->cs->shut = HFSP_E_UNSUPPORTED; e = HFSP_OK; }
    }
    if (!e && v->cs->shut) show_shut(v);
    if (e) { ops->free(ctx, v->cs); v->cs = NULL; }
    return e;
}

int fs_mount_part(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size, enum part_type type)
{
    int kind, e;
    memset(v, 0, sizeof(*v));
    if (type == PART_FOREIGN) return HFSP_E_NOTHFS;
    e = recognize(ops, ctx, part_size, &kind);
    if (e) return e;
    if (is_storage(type, kind)) return mount_cs(v, ops, ctx, part_size);
    if (kind == KIND_NONE || kind == KIND_CS) return HFSP_E_NOTHFS;
    e = mount_any(v, ops, ctx, part_size, kind);
    if (e == HFSP_E_CORRUPT || e == HFSP_E_NOTFOUND) return mount_broken(v, ops, ctx, part_size, kind, type);
    if (e) return e;
    /* HFS+ dans une enveloppe : la reparation ne sait pas la corriger. */
    v->other_part = type == PART_OTHER;
    v->hands_off = v->other_part || kind == KIND_WRAPPED || (v->type == FS_APFS ? apfs_hands_off(&v->u.a) : v->u.h.strange);
    return HFSP_OK;
}

int fs_mount(struct fs_vol *v, const struct hfsp_ops *ops, void *ctx, uint64_t part_size)
{ return fs_mount_part(v, ops, ctx, part_size, PART_UNKNOWN); }

void fs_unmount(struct fs_vol *v)
{
    unmount(v);
    if (!v->cs) return;
    cs_close(v->cs);
    v->cs->ops->free(v->cs->ctx, v->cs);
    v->cs = NULL;
}

static int lookup(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
              struct fs_info *out, uint16_t *real, uint16_t *real_len)
{
    int e;
    if (v->type == FS_HFSP) {
        struct hfsp_info i;
        e = hfsp_lookup(&v->u.h, (uint32_t)dir->id, name, len, &i, real, real_len);
        if (!e) from_hfsp(v, &i, out);
    } else if (dir->vol) {
        struct apfs_info i;
        uint32_t vol = dir->vol;
        e = apfs_lookup(&v->u.a, &v->u.a.fs[vol - 1], dir->id, name, len, &i, real, real_len);
        if (!e) from_apfs(v, vol, &i, out);
    } else {
        uint32_t i;
        for (i = 0; i < v->u.a.nfs; i++) {
            vol_name(&v->u.a, i, real, real_len);
            if (apfs_same_name(&v->u.a, name, len, real, *real_len)) return vol_info(v, i, out);
        }
        e = HFSP_E_NOTFOUND;
    }
    return e;
}

static int next_entry(struct fs_vol *v, const struct fs_info *dir, struct fs_pos *pos,
               uint16_t *name, uint16_t *len, struct fs_info *out)
{
    int e;
    if (v->type == FS_HFSP) {
        struct hfsp_info i;
        e = hfsp_readdir(&v->u.h, (uint32_t)dir->id, &pos->u.h, name, len, &i);
        if (!e) from_hfsp(v, &i, out);
    } else if (dir->vol) {
        struct apfs_info i;
        e = apfs_readdir(&v->u.a, &v->u.a.fs[dir->vol - 1], dir->id, &pos->u.a, name, len, &i);
        if (!e) from_apfs(v, dir->vol, &i, out);
    } else {
        if (pos->u.vol >= v->u.a.nfs) return HFSP_E_END;
        vol_name(&v->u.a, pos->u.vol, name, len);
        e = vol_info(v, pos->u.vol, out);
        if (!e) pos->u.vol++;
    }
    return e;
}

/* ---- liens symboliques ------------------------------------------------- */

static const uint8_t foreign[2][5] = { "\\\\?\\", "\\??\\" };       /* lien, puis jonction */

/* Cible notee sur le disque ; "\\a" part de la racine du volume, meme dans un conteneur qui en a plusieurs. */
static int read_link(struct fs_vol *v, const struct fs_info *i, uint16_t *t, uint32_t *len, int *form)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    uint32_t size = 0, at = 0, n = 0;
    uint8_t *text;
    int e;
    if (i->kind != HFSP_SYMLINK) return HFSP_E_INVAL;
    text = ops->alloc(ctx, FS_LINK_MAX);
    if (!text) return HFSP_E_NOMEM;
    if (v->type == FS_APFS) e = apfs_read_link(&v->u.a, vol_of(v, i), i->id, text, FS_LINK_MAX, &size);
    else if (i->data.size > FS_LINK_MAX) e = HFSP_E_UNSUPPORTED;
    else {
        struct hfsp_map m;
        size = (uint32_t)i->data.size;
        e = hfsp_map_fork(&v->u.h, (uint32_t)i->id, 0, &i->data, &m);
        if (!e) { e = hi_read_mapped(&v->u.h, &m, 0, text, size); hfsp_map_free(&v->u.h, &m); }
        while (size && !text[size - 1]) size--;
        for (at = 0; at < size; at++) if (text[at] == ':') text[at] = 1;        /* se note "/" sur le disque */
    }
    if (!e && !size) e = HFSP_E_UNSUPPORTED;      /* lien vide : le volume, lui, n'est pas abime */
    *form = FS_TO_HERE;
    if (!e && size > 5 && (!memcmp(text, foreign[0], 4) || !memcmp(text, foreign[1], 4))) {
        *form = text[1] == '?' ? FS_TO_JUNCTION : FS_TO_LINK;
        for (at = 0; !e && at < size; ) {
            uint32_t c;
            uint32_t k = ap_utf8_get(text + at, size - at, &c);
            if (!k || (c < 32 && c != 1)) { e = HFSP_E_UNSUPPORTED; break; }
            if (c == 1) c = ':';
            if (c > 0xffff) { t[n++] = (uint16_t)(0xd7c0 + (c >> 10)); t[n++] = (uint16_t)(0xdc00 | (c & 0x3ff)); }
            else t[n++] = (uint16_t)c;
            at += k;
        }
        ops->free(ctx, text);
        if (n > 1) t[1] = '?';
        *len = n;
        return e;
    }
    if (!e && text[0] == '/') t[n++] = '\\';
    for (at = 0; !e && at < size; ) {
        uint32_t b = at, k;
        uint16_t got;
        while (at < size && text[at] != '/') at++;
        k = at - b;
        while (at < size && text[at] == '/') at++;
        if (!k) continue;
        if (n && t[n - 1] != '\\') t[n++] = '\\';
        if (n + k + 2 > FS_LINK_MAX) { e = HFSP_E_UNSUPPORTED; break; }
        if (text[b] == '.' && (k == 1 || (k == 2 && text[b + 1] == '.'))) {
            while (k--) t[n++] = '.';
            continue;
        }
        if (ap_to_utf16(text + b, k, FS_LINK_MAX - n - 2, t + n, &got)) { e = HFSP_E_UNSUPPORTED; break; }
        for (k = 0; k < got; k++) if (t[n + k] == 0xf001 || t[n + k] == 1) t[n + k] = hfsp_to_win('/', 0);
        n += got;
    }
    if (!e && text[size - 1] == '/' && n && t[n - 1] != '\\' && n < FS_LINK_MAX) t[n++] = '\\';
    ops->free(ctx, text);
    *len = n;
    return e ? e : n ? HFSP_OK : HFSP_E_UNSUPPORTED;
}

static int by_id(struct fs_vol *v, uint32_t vol, uint64_t id, struct fs_info *o)
{
    int e;
    if (v->type == FS_APFS) {
        struct apfs_info a;
        e = apfs_get(&v->u.a, &v->u.a.fs[vol - 1], id, &a);
        if (!e) from_apfs(v, vol, &a, o);
    } else {
        struct hfsp_info h;
        e = hfsp_get(&v->u.h, (uint32_t)id, &h);
        if (!e) from_hfsp(v, &h, o);
    }
    return e;
}

#define LINK_STEPS 16

/* Le lien mene-t-il a un dossier ? Windows veut le savoir avant de le suivre. */
static int alias_target(struct fs_vol *v, const struct fs_info *i, uint16_t *t, uint32_t *len, int *dir);
static int set_link(struct fs_vol *v, struct fs_info *i);

static int leads_to_dir(struct fs_vol *v, uint32_t vol, uint64_t parent, const uint16_t *target, uint32_t len)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    uint64_t top = v->type == FS_APFS ? APFS_ROOT_ID : HFSP_ROOT_CNID;
    struct work { struct fs_info cur, hit; uint16_t rest[2 * FS_LINK_MAX], next[2 * FS_LINK_MAX], real[HFSP_NAME_MAX]; } *w;
    uint32_t at = 0, steps = 0;
    uint16_t n;
    int e, form;
    w = ops->alloc(ctx, sizeof(*w));
    if (!w) return 0;
    memcpy(w->rest, target, len * sizeof(*target));
    e = by_id(v, vol, parent, &w->cur);
    while (!e) {
        uint32_t b, k;
        if (!at && len && w->rest[0] == '\\') { e = by_id(v, vol, top, &w->cur); if (e) break; }
        while (at < len && w->rest[at] == '\\') at++;
        for (b = at; at < len && w->rest[at] != '\\'; at++) {}
        k = at - b;
        if (!k) break;
        if (w->cur.kind != HFSP_DIR) { e = HFSP_E_NOTFOUND; break; }
        if (k == 1 && w->rest[b] == '.') continue;
        if (k == 2 && w->rest[b] == '.' && w->rest[b + 1] == '.') {
            if (w->cur.id != top) e = by_id(v, vol, w->cur.parent, &w->cur);
            continue;
        }
        e = k > HFSP_NAME_MAX ? HFSP_E_NOTFOUND : lookup(v, &w->cur, w->rest + b, k, &w->hit, w->real, &n);
        if (e) break;
        if (w->hit.kind != HFSP_SYMLINK) { w->cur = w->hit; continue; }
        e = ++steps > LINK_STEPS ? HFSP_E_NOTFOUND : read_link(v, &w->hit, w->next, &k, &form);
        if (!e && form != FS_TO_HERE) e = HFSP_E_NOTFOUND;
        if (e) break;
        if (k + len - at > 2 * FS_LINK_MAX) { e = HFSP_E_NOTFOUND; break; }
        memcpy(w->next + k, w->rest + at, (len - at) * sizeof(*w->rest));
        len = k + len - at; at = 0;
        memcpy(w->rest, w->next, len * sizeof(*w->rest));
    }
    e = !e && w->cur.kind == HFSP_DIR;
    ops->free(ctx, w);
    return e;
}

/* ---- contenu range hors des donnees -------------------------------------- */

/* Plages de la branche de ressources. HFSP_E_NOTFOUND : pas de branche, ou (*data) rangee dans l'attribut lui-meme. */
int fs_rsrc_map(struct fs_vol *v, const struct fs_info *i, struct fs_map *m, uint64_t *size, const uint8_t **data)
{
    struct apfs_info a;
    int e;
    *data = NULL;
    if (v->type == FS_HFSP) {
        *size = i->rsrc.size;
        return *size ? hfsp_map_fork(&v->u.h, (uint32_t)i->id, 0xff, &i->rsrc, &m->u.h) : HFSP_E_NOTFOUND;
    }
    memset(&a, 0, sizeof(a));
    e = apfs_xattr(&v->u.a, vol_of(v, i), i->id, "com.apple.ResourceFork", data, size, &a.stream);
    if (e) return e;
    if (!a.stream) return *size ? HFSP_E_NOTFOUND : HFSP_E_CORRUPT;
    *data = NULL;
    a.size = *size;
    return apfs_map_file(&v->u.a, vol_of(v, i), &a, &m->u.a);
}

/* Place vue par le moteur : pour un volume sous CoreStorage, celle du volume logique. */
static int map_at(const struct fs_vol *v, const struct fs_map *m, uint64_t off, uint64_t *disk, uint64_t *run)
{
    uint64_t tweak;
    return v->type == FS_APFS ? apfs_map_offset(&m->u.a, off, disk, run, &tweak) : hfsp_map_offset(&v->u.h, &m->u.h, off, disk, run);
}

static const struct xts_key *map_key(const struct fs_vol *v, const struct fs_map *m, uint64_t off, uint64_t *unit)
{
    uint64_t disk, run, tweak;
    if (v->type != FS_APFS || !m->u.a.key || apfs_map_offset(&m->u.a, off, &disk, &run, &tweak) || disk == APFS_HOLE || tweak == ~0ull) return NULL;      /* ~0 : encore en clair */
    *unit = tweak * (v->block_size / XTS_SECTOR) + off % v->block_size / XTS_SECTOR;
    return m->u.a.key;
}

int fs_map_read(struct fs_vol *v, const struct fs_map *m, uint64_t off, uint8_t *b, uint32_t len)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    const struct xts_key *key;
    uint8_t sector[XTS_SECTOR];
    while (len) {
        uint64_t disk, run, unit;
        uint32_t n = len;
        int e = map_at(v, m, off, &disk, &run);
        if (e) return e;
        if (run < n) n = (uint32_t)run;
        if (n > 1u << 20) n = 1u << 20;
        if (disk == FS_HOLE) memset(b, 0, n);
        else if ((key = map_key(v, m, off, &unit)) != NULL) {        /* par secteurs entiers */
            uint32_t skip = (uint32_t)(off % XTS_SECTOR);
            if (!skip && n >= XTS_SECTOR) {
                n &= ~(XTS_SECTOR - 1);
                e = ops->read(ctx, disk, b, n);
                if (!e) xts_decrypt(key, unit, b, n);
            } else {
                if (n > XTS_SECTOR - skip) n = XTS_SECTOR - skip;
                e = ops->read(ctx, disk - skip, sector, XTS_SECTOR);
                if (!e) { xts_decrypt(key, unit, sector, XTS_SECTOR); memcpy(b, sector + skip, n); }
            }
        } else e = ops->read(ctx, disk, b, n);
        if (e) return e;
        off += n; b += n; len -= n;
    }
    return HFSP_OK;
}

/* ---- fichiers compresses -------------------------------------------------- */

uint64_t fs_pack_stream(const struct fs_pack *p) { return p->mapped ? p->stream : 0; }

/* Attribut com.apple.decmpfs. buf nul : l'en-tete seulement. */
int fs_pack_attr(struct fs_vol *v, const struct fs_info *i, uint8_t *buf, uint32_t max, uint32_t *len)
{
    const uint8_t *d;
    uint64_t size, stream;
    int e;
    if (v->type == FS_HFSP) return hfsp_xattr(&v->u.h, (uint32_t)i->id, "com.apple.decmpfs", buf, max, len);
    e = apfs_xattr(&v->u.a, vol_of(v, i), i->id, "com.apple.decmpfs", &d, &size, &stream);
    if (e) return e;
    if (stream) {
        struct apfs_info a;
        struct fs_map m;
        if (size > max) return HFSP_E_UNSUPPORTED;
        memset(&a, 0, sizeof(a));
        a.stream = stream; a.size = size;
        e = apfs_map_file(&v->u.a, vol_of(v, i), &a, &m.u.a);
        if (e) return e;
        e = fs_map_read(v, &m, 0, buf, (uint32_t)size);
        apfs_map_free(&v->u.a, &m.u.a);
    } else {
        if (size > max) return HFSP_E_UNSUPPORTED;
        memcpy(buf, d, (size_t)size);
    }
    *len = (uint32_t)size;
    return e;
}

int fs_pack_head(const uint8_t *b, uint32_t len, uint32_t *method, uint64_t *size)
{
    if (len < PACK_HEAD || memcmp(b, "fpmc", 4)) return HFSP_E_CORRUPT;
    *method = le32(b + 4); *size = le64(b + 8);
    return *size >> 56 ? HFSP_E_CORRUPT : HFSP_OK;
}

/* Taille du contenu : celle des donnees est nulle. */
static int pack_size(struct fs_vol *v, struct fs_info *i)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    const uint8_t *d;
    uint8_t *b;
    uint32_t len, method;
    uint64_t size, bytes = 0, stream;
    int e;
    if (v->type == FS_HFSP) bytes = (uint64_t)i->rsrc.blocks * v->block_size;
    else if (!apfs_xattr(&v->u.a, vol_of(v, i), i->id, "com.apple.ResourceFork", &d, &size, &stream))
        bytes = (size + v->block_size - 1) / v->block_size * v->block_size;
    i->alloc = bytes;
    if (i->size && bytes) return HFSP_OK;
    b = ops->alloc(ctx, PACK_INSIDE_MAX);
    if (!b) return HFSP_E_NOMEM;
    e = fs_pack_attr(v, i, b, PACK_INSIDE_MAX, &len);
    if (!e && !fs_pack_head(b, len, &method, &size)) {
        if (!i->size) i->size = size;
        if (!bytes) i->alloc = (len + 7) & ~7u;
    }
    ops->free(ctx, b);
    return e == HFSP_E_NOMEM ? e : HFSP_OK;             /* sinon, c'est la lecture du contenu qui dira l'erreur */
}

/* Position des morceaux dans la branche de ressources. */
static int pack_table(struct fs_vol *v, struct fs_pack *p)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    uint32_t i, base = 0, at = 0;
    int e, pairs = p->method == 4 || p->method == 10;
    uint8_t h[24];
    if (pairs) {                /* ressource "cmpf" : longueur, nombre, puis position et longueur de chaque morceau */
        e = p->packed < sizeof(h) ? HFSP_E_CORRUPT : fs_map_read(v, &p->map, 0, h, 16);
        if (e) return e;
        base = be32(h);
        if (base > p->packed - 8) return HFSP_E_CORRUPT;
        e = fs_map_read(v, &p->map, base, h, 8);
        if (e) return e;
        if (le32(h + 4) < p->chunks) return HFSP_E_CORRUPT;
        base += 4; at = base + 4;
    }
    if (at + (uint64_t)p->chunks * (pairs ? 8 : 4) + (pairs ? 0 : 4) > p->packed) return HFSP_E_CORRUPT;
    p->table = ops->alloc(ctx, (size_t)p->chunks * 8 + 8);
    if (!p->table) return HFSP_E_NOMEM;
    e = fs_map_read(v, &p->map, at, p->table, pairs ? p->chunks * 8 : p->chunks * 4 + 4);
    if (e) return e;
    if (!pairs) for (i = p->chunks; i--; ) {            /* debuts, le dernier suivi de la fin : vers position et longueur */
        uint32_t a = le32(p->table + 4 * i), b = i + 1 == p->chunks ? le32(p->table + 4 * i + 4) : le32(p->table + 8 * i + 8);
        if (b < a) return HFSP_E_CORRUPT;
        put32(p->table + 8 * i, a);
        put32(p->table + 8 * i + 4, b - a);
    }
    for (i = 0; i < p->chunks; i++) {
        uint32_t a = le32(p->table + 8 * i), n = le32(p->table + 8 * i + 4);
        if ((uint64_t)base + a + n > p->packed || !n || n > 2 * PACK_CHUNK) return HFSP_E_CORRUPT;
        put32(p->table + 8 * i, base + a);
    }
    return HFSP_OK;
}

void fs_pack_close(struct fs_vol *v, struct fs_pack *p)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    if (!p) return;
    if (p->mapped) fs_map_free(v, &p->map);
    if (p->inside) ops->free(ctx, p->inside);
    if (p->table) ops->free(ctx, p->table);
    if (p->out) ops->free(ctx, p->out);
    ops->free(ctx, p);
}

int fs_pack_open(struct fs_vol *v, const struct fs_info *i, struct fs_pack **out)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    struct fs_pack *p = ops->alloc(ctx, sizeof(*p));
    const uint8_t *data;
    uint8_t *t;
    uint64_t rsize;
    int e, inside = 0;
    if (!p) return HFSP_E_NOMEM;
    memset(p, 0, sizeof(*p));
    p->have = ~0u;
    p->inside = ops->alloc(ctx, PACK_INSIDE_MAX);
    p->out = ops->alloc(ctx, PACK_CHUNK);
    e = p->inside && p->out ? fs_pack_attr(v, i, p->inside, PACK_INSIDE_MAX, &p->inside_len) : HFSP_E_NOMEM;
    if (e == HFSP_E_NOTFOUND) e = HFSP_E_CORRUPT;
    if (!e) e = fs_pack_head(p->inside, p->inside_len, &p->method, &p->size);
    if (!e && (!pack_known(p->method, &inside) || p->size != i->size || p->size > PACK_MAX)) e = HFSP_E_UNSUPPORTED;
    if (e) goto fail;
    p->chunks = (uint32_t)((p->size + PACK_CHUNK - 1) / PACK_CHUNK);
    if (inside) {
        if (p->chunks > 1) { e = HFSP_E_UNSUPPORTED; goto fail; }
        t = ops->alloc(ctx, p->inside_len);             /* garder juste ce qu'il faut */
        if (!t) { e = HFSP_E_NOMEM; goto fail; }
        memcpy(t, p->inside, p->inside_len);
        ops->free(ctx, p->inside);
        p->inside = t;
    } else {
        ops->free(ctx, p->inside);
        p->inside = NULL;
        if (p->chunks) {
            e = fs_rsrc_map(v, i, &p->map, &p->packed, &data);
            if (!e) { p->mapped = 1; e = pack_table(v, p); }
            if (!e && v->type == FS_APFS) e = apfs_xattr(&v->u.a, vol_of(v, i), i->id, "com.apple.ResourceFork", &data, &rsize, &p->stream);
            else if (e == HFSP_E_NOTFOUND) e = HFSP_E_CORRUPT;
            if (e) goto fail;
        }
    }
    *out = p;
    return HFSP_OK;
fail:
    fs_pack_close(v, p);
    return e;
}

static int pack_load(struct fs_vol *v, struct fs_pack *p, uint32_t chunk)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    uint64_t left = p->size - (uint64_t)chunk * PACK_CHUNK;
    uint32_t n = left < PACK_CHUNK ? (uint32_t)left : PACK_CHUNK, len;
    uint32_t room = (uint32_t)pack_scratch();
    uint8_t *work;
    int e = HFSP_OK;
    p->have = ~0u;
    len = p->inside ? p->inside_len - PACK_HEAD : le32(p->table + 8 * chunk + 4);
    if (p->loose && !len) { memset(p->out, 0, n); p->have = chunk; return HFSP_OK; }
    work = ops->alloc(ctx, room + (p->inside ? 0 : len));
    if (!work) return HFSP_E_NOMEM;
    if (!p->inside) e = fs_map_read(v, &p->map, le32(p->table + 8 * chunk), work + room, len);
    if (!e && pack_chunk(p->method, p->inside ? p->inside + PACK_HEAD : work + room, len, p->out, n, work)) e = HFSP_E_CORRUPT;
    ops->free(ctx, work);
    if (!e) p->have = chunk;
    return e;
}

int fs_pack_read(struct fs_vol *v, struct fs_pack *p, uint64_t off, uint8_t *b, uint32_t len)
{
    if (off > p->size || len > p->size - off) return HFSP_E_INVAL;
    while (len) {
        uint32_t chunk = (uint32_t)(off / PACK_CHUNK), at = (uint32_t)(off % PACK_CHUNK), n = PACK_CHUNK - at;
        int e = p->have == chunk ? HFSP_OK : pack_load(v, p, chunk);
        if (e) return e;
        if (n > len) n = len;
        memcpy(b, p->out + at, n);
        off += n; b += n; len -= n;
    }
    return HFSP_OK;
}

/* ---- alias du Finder ----------------------------------------------------- */

#define ALIAS_READ 65536u

/* Lit le debut du contenu d'un alias, ou sa branche de ressources a partir de from. *n : octets lus ; *all : taille entiere. */
static int alias_read(struct fs_vol *v, const struct fs_info *i, int rsrc, uint64_t from, uint8_t *b, uint32_t max, uint32_t *n,
                      uint64_t *all)
{
    int e;
    struct fs_map m;
    const uint8_t *data = NULL;
    *n = 0;
    if (rsrc) e = fs_rsrc_map(v, i, &m, all, &data);
    else if (v->type == FS_HFSP) { *all = i->data.size; e = hfsp_map_fork(&v->u.h, (uint32_t)i->id, 0, &i->data, &m.u.h); }
    else {
        struct apfs_info a;
        e = apfs_get(&v->u.a, vol_of(v, i), i->id, &a);
        *all = a.size;
        if (!e) e = apfs_map_file(&v->u.a, vol_of(v, i), &a, &m.u.a);
    }
    if (e && !data) return e;
    if (from < *all) *n = *all - from < max ? (uint32_t)(*all - from) : max;
    e = from >= *all ? HFSP_E_NOTFOUND : HFSP_OK;
    if (data) { if (!e) memcpy(b, data + from, *n); return e; }
    if (!e) e = fs_map_read(v, &m, from, b, *n);
    fs_map_free(v, &m);
    return e;
}

struct alias_work {
    struct alias a;
    struct fs_info cur, hit;
    uint32_t n;                                 /* chemin trouve, noms tels que sur le disque */
    uint16_t path[FS_LINK_MAX + HFSP_NAME_MAX], want[2 * FS_LINK_MAX], a1[HFSP_NAME_MAX + 3], b1[HFSP_NAME_MAX + 3], real[HFSP_NAME_MAX];
    uint8_t data[ALIAS_READ];
};

/* Nom UTF-8 d'un alias vers un nom Windows ; HFS et HFS+ gardent "/" la ou l'alias a note ":". */
static int alias_name(const struct fs_vol *v, uint8_t *s, uint32_t len, uint16_t *o, uint16_t *n)
{
    uint32_t i;
    int e;
    if (v->type == FS_HFSP) for (i = 0; i < len; i++) if (s[i] == ':') s[i] = 1;
    e = ap_to_utf16(s, len, HFSP_NAME_MAX, o, n);
    for (i = 0; !e && i < *n; i++) if (o[i] == 1) o[i] = hfsp_to_win('/', 0);
    return e;
}

static int alias_same(struct fs_vol *v, struct alias_work *w, const uint16_t *a, uint32_t la, const uint16_t *b, uint32_t lb)
{
    uint32_t x = la, y = lb;
    if (v->type == FS_APFS) return apfs_same_name(&v->u.a, a, la, b, lb);
    if (la > HFSP_NAME_MAX || lb > HFSP_NAME_MAX) return 0;
    if (v->u.h.plain ? hi_plain_to_disk(a, la, w->a1) || hi_plain_to_disk(b, lb, w->b1)
                     : hfsp_name_to_disk(a, la, w->a1, &x) || hfsp_name_to_disk(b, lb, w->b1, &y)) return 0;
    return x == y && !memcmp(w->a1, w->b1, x * sizeof(*w->a1));
}

/* Suit want ("a\\b", depuis la racine du volume) sans traverser de lien. Laisse la cible dans hit et ses vrais noms dans path. */
static int alias_walk(struct fs_vol *v, uint32_t vol, struct alias_work *w, uint32_t len)
{
    uint32_t at = 0;
    int e = by_id(v, vol, v->type == FS_APFS ? APFS_ROOT_ID : HFSP_ROOT_CNID, &w->hit);
    w->n = 0;
    while (!e && at < len) {
        uint32_t b = at;
        uint16_t n;
        while (at < len && w->want[at] != '\\') at++;
        if (w->hit.kind != HFSP_DIR) return HFSP_E_NOTFOUND;
        w->cur = w->hit;
        e = at - b > HFSP_NAME_MAX ? HFSP_E_NOTFOUND : lookup(v, &w->cur, w->want + b, at - b, &w->hit, w->real, &n);
        if (e) break;
        if (w->n + n + 1u >= FS_LINK_MAX) return HFSP_E_UNSUPPORTED;
        w->path[w->n++] = '\\';
        memcpy(w->path + w->n, w->real, n * sizeof(*w->real));
        w->n += n;
        at++;
    }
    if (!w->n) w->path[w->n++] = '\\';
    return e;
}

static int alias_by_path(struct fs_vol *v, uint32_t vol, struct alias_work *w)
{
    uint32_t at = 0, n = 0;
    if (!w->a.len) return HFSP_E_NOTFOUND;
    while (at < w->a.len) {
        uint32_t b = at;
        uint16_t got;
        while (at < w->a.len && w->a.path[at] != '/') at++;
        if (n) w->want[n++] = '\\';
        if (n + HFSP_NAME_MAX + 1 > 2 * FS_LINK_MAX || alias_name(v, w->a.path + b, at - b, w->want + n, &got)) return HFSP_E_NOTFOUND;
        n += got;
        at++;
    }
    return alias_walk(v, vol, w, n);
}

/* La cible a change de place ou de nom : son numero la retrouve. */
static int alias_by_id(struct fs_vol *v, uint32_t vol, struct alias_work *w, int sure)
{
    const uint64_t top = v->type == FS_APFS ? APFS_ROOT_ID : HFSP_ROOT_CNID, target = w->a.id;
    const uint32_t cap = 2 * FS_LINK_MAX;
    uint64_t id = target, parent = 0;
    uint32_t at = cap, pass;
    uint16_t last = 0, n = 0;
    int e;
    if (!id) return HFSP_E_NOTFOUND;
    if (id == top && sure) return alias_walk(v, vol, w, 0);
    if (w->a.last_len && alias_name(v, w->a.last, w->a.last_len, w->want, &last)) last = 0;
    if (!sure) {                /* volume non reconnu a son nom : numero, dossier et nom doivent tous concorder */
        if (!last || !w->a.parent || by_id(v, vol, w->a.parent, &w->cur) || w->cur.kind != HFSP_DIR ||
            lookup(v, &w->cur, w->want, last, &w->hit, w->real, &n) || w->hit.id != target) return HFSP_E_NOTFOUND;
    }
    for (pass = 0; id != top; pass++) {
        if (pass > FS_LINK_MAX / 2) return HFSP_E_CORRUPT;
        if (v->type == FS_APFS) e = apfs_name(&v->u.a, &v->u.a.fs[vol - 1], id, &parent, w->real, &n);
        else {
            uint32_t p32 = 0;
            e = id >> 32 ? HFSP_E_NOTFOUND : hfsp_name(&v->u.h, (uint32_t)id, &p32, w->real, &n);
            parent = p32;
            if (e == HFSP_E_NOTFOUND && !pass && last && w->a.parent) {     /* HFS : la plupart des fichiers n'ont pas de fil */
                memcpy(w->real, w->want, last * sizeof(*w->real));
                n = last; parent = w->a.parent; e = HFSP_OK;
            }
        }
        if (e) return e;
        if (!n || at < n + 1u + HFSP_NAME_MAX) return HFSP_E_UNSUPPORTED;
        if (at < cap) w->want[--at] = '\\';
        at -= n;
        memcpy(w->want + at, w->real, n * sizeof(*w->real));
        id = parent;
    }
    memmove(w->want, w->want + at, (cap - at) * sizeof(*w->want));
    e = alias_walk(v, vol, w, cap - at);
    return e ? e : w->hit.id == target ? HFSP_OK : HFSP_E_NOTFOUND;
}

/* Cible d'un alias, si elle est dans son propre volume. t nul : seulement savoir s'il y en a une. */
static int alias_target(struct fs_vol *v, const struct fs_info *i, uint16_t *t, uint32_t *len, int *dir)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    struct alias_work *w = ops->alloc(ctx, sizeof(*w));
    const uint16_t *label = v->type == FS_APFS ? vol_of(v, i)->label : v->u.h.label;
    uint32_t n, m, at, label_len = v->type == FS_APFS ? vol_of(v, i)->label_len : v->u.h.label_len;
    uint64_t all;
    uint16_t got;
    int e, sure;
    if (!w) return HFSP_E_NOMEM;
    e = alias_read(v, i, 0, 0, w->data, ALIAS_READ, &n, &all);
    if (!e && alias_bookmark(w->data, n, &w->a)) e = HFSP_E_NOTFOUND;
    if (e == HFSP_E_NOTFOUND) {
        e = alias_read(v, i, 1, 0, w->data, 16, &n, &all);
        if (!e && (n < 16 || alias_map(w->data, all, &n, &m, &at) || at > ALIAS_READ)) e = HFSP_E_NOTFOUND;
        if (!e) {
            uint32_t data = n;
            e = alias_read(v, i, 1, m, w->data, at, &n, &all);
            if (!e && alias_find(w->data, n, &at)) e = HFSP_E_NOTFOUND;
            if (!e) e = alias_read(v, i, 1, (uint64_t)data + at, w->data, ALIAS_READ, &n, &all);
            if (!e && (n < 4 || alias_record(w->data + 4, n - 4, &w->a))) e = HFSP_E_NOTFOUND;
        }
    }
    if (e) goto out;
    if (v->type == FS_APFS && w->a.has_uuid) {
        if (memcmp(w->a.uuid, vol_of(v, i)->uuid, 16)) { e = HFSP_E_NOTFOUND; goto out; }
        sure = 1;
    } else sure = w->a.volume_len && !alias_name(v, w->a.volume, w->a.volume_len, w->real, &got) &&
                  alias_same(v, w, w->real, got, label, label_len);
    e = sure ? alias_by_path(v, i->vol, w) : HFSP_E_NOTFOUND;
    if (e == HFSP_E_NOTFOUND) e = alias_by_id(v, i->vol, w, sure);
    if (!e && w->hit.id == i->id) e = HFSP_E_NOTFOUND;
    if (e) goto out;
    *len = w->n;
    if (t) memcpy(t, w->path, w->n * sizeof(*t));
    w->cur = w->hit;
    if (w->cur.kind == HFSP_SYMLINK) (void)set_link(v, &w->cur);
    *dir = w->cur.kind == HFSP_DIR || w->cur.link == FS_LINK_DIR;
out:
    ops->free(ctx, w);
    return e;
}

/* Chemin depuis la racine montree : dans un conteneur a plusieurs volumes, celui du lien est un dossier. */
int fs_read_link(struct fs_vol *v, const struct fs_info *i, uint16_t *t, uint32_t *len, int *form)
{
    uint16_t name[FS_NAME_MAX], n;
    int e, dir;
    *form = FS_TO_HERE;
    e = i->alias ? alias_target(v, i, t, len, &dir) : read_link(v, i, t, len, form);
    if (e || *form != FS_TO_HERE || t[0] != '\\' || v->type != FS_APFS || v->root.vol) return e;
    vol_name(&v->u.a, i->vol - 1, name, &n);
    if (*len + n + 1u > FS_LINK_MAX) return HFSP_E_UNSUPPORTED;
    memmove(t + n + 1, t, *len * sizeof(*t));
    memcpy(t + 1, name, n * sizeof(*t));
    *len += n + 1u;
    if (t[*len - 1] == '\\') --*len;
    return HFSP_OK;
}

/* Seul le manque de memoire est une erreur : le reste laisse un fichier ordinaire. */
static int set_link(struct fs_vol *v, struct fs_info *i)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    uint16_t *t;
    uint32_t n;
    int form;
    if (i->kind == HFSP_DIR) { i->marked = (uint8_t)fs_marked(v, i); return HFSP_OK; }
    if (i->compressed && i->kind == HFSP_FILE) return pack_size(v, i);
    if (i->alias && i->kind == HFSP_FILE) {
        int dir;
        if (alias_target(v, i, NULL, &n, &dir)) return HFSP_OK;         /* cible ailleurs ou perdue : fichier ordinaire */
        i->kind = HFSP_SYMLINK; i->link = dir ? FS_LINK_DIR : FS_LINK_FILE;
        i->size = i->alloc = 0;
        return HFSP_OK;
    }
    if (i->kind == HFSP_FILE) i->marked = (uint8_t)fs_marked(v, i);
    if (i->kind != HFSP_SYMLINK) return HFSP_OK;
    t = ops->alloc(ctx, FS_LINK_MAX * sizeof(*t));
    if (!t) return HFSP_E_NOMEM;
    if (!read_link(v, i, t, &n, &form)) {
        /* Une barre finale dit qu'il s'agit d'un dossier, meme si la cible manque. */
        i->link = form == FS_TO_JUNCTION || t[n - 1] == '\\' || (form == FS_TO_HERE && leads_to_dir(v, i->vol, i->parent, t, n))
                  ? FS_LINK_DIR : FS_LINK_FILE;
        i->size = i->alloc = 0;
    }
    ops->free(ctx, t);
    return HFSP_OK;
}

int fs_lookup(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
              struct fs_info *out, uint16_t *real, uint16_t *real_len)
{
    int e = v->broken ? HFSP_E_CORRUPT : v->shut ? v->shut : lookup(v, dir, name, len, out, real, real_len);
    if (!e) e = set_link(v, out);
    return e;
}

int fs_readdir(struct fs_vol *v, const struct fs_info *dir, struct fs_pos *pos,
               uint16_t *name, uint16_t *len, struct fs_info *out)
{
    int e = v->broken ? HFSP_E_CORRUPT : v->shut ? v->shut : next_entry(v, dir, pos, name, len, out);
    if (!e) e = set_link(v, out);
    return e;
}

int fs_map_file(struct fs_vol *v, const struct fs_info *i, struct fs_map *m)
{
    struct apfs_info a;
    if (v->type == FS_HFSP) return hfsp_map_fork(&v->u.h, (uint32_t)i->id, 0, &i->data, &m->u.h);
    memset(&a, 0, sizeof(a));
    a.stream = i->stream; a.size = i->size; a.alloc = i->alloc;
    return apfs_map_file(&v->u.a, &v->u.a.fs[i->vol - 1], &a, &m->u.a);
}

void fs_map_free(struct fs_vol *v, struct fs_map *m)
{
    if (v->type == FS_APFS) apfs_map_free(&v->u.a, &m->u.a); else hfsp_map_free(&v->u.h, &m->u.h);
}

int fs_map_offset(const struct fs_vol *v, const struct fs_map *m, uint64_t off, uint64_t *disk, uint64_t *run)
{
    uint64_t left;
    int e = map_at(v, m, off, disk, run);
    if (e || !v->cs || *disk == FS_HOLE) return e;
    e = cs_map(v->cs, *disk, disk, &left);
    if (*run > left) *run = left;
    return e;
}

const struct xts_key *fs_map_key(const struct fs_vol *v, const struct fs_map *m, uint64_t off, uint64_t *unit)
{
    uint64_t disk, run;
    if (!v->cs) return map_key(v, m, off, unit);
    if (!v->cs->key || map_at(v, m, off, &disk, &run) || disk == FS_HOLE) return NULL;
    *unit = disk / XTS_SECTOR;
    return v->cs->key;
}

uint32_t fs_volumes(const struct fs_vol *v)
{ return v->cs ? v->cs->encrypted || v->shut : v->type == FS_APFS && !v->broken ? v->u.a.nfs : 0; }

int fs_locked(const struct fs_vol *v, uint32_t vol)
{ return vol && vol <= fs_volumes(v) && (v->cs ? v->shut != 0 : v->u.a.fs[vol - 1].err == HFSP_E_LOCKED); }

int fs_coded(const struct fs_vol *v, uint32_t vol)
{ return fs_locked(v, vol) || (vol && vol <= fs_volumes(v) && (v->cs ? v->cs->key : v->u.a.fs[vol - 1].key) != NULL); }

const uint8_t *fs_uuid(const struct fs_vol *v, uint32_t vol) { return v->cs ? v->cs->uuid : v->u.a.fs[vol - 1].uuid; }

int fs_get_key(const struct fs_vol *v, uint32_t vol, uint8_t key[32])
{
    const struct xts_key *k = !vol || vol > fs_volumes(v) ? NULL : v->cs ? v->cs->key : v->u.a.fs[vol - 1].key;
    if (!k) return HFSP_E_NOTFOUND;
    xts_raw(k, key);
    return HFSP_OK;
}

int fs_find_key(struct fs_vol *v, uint32_t vol, const uint8_t *pass, uint32_t len, uint8_t key[32])
{
    if (!vol || vol > fs_volumes(v)) return HFSP_E_INVAL;
    return v->cs ? cs_find_key(v->cs, pass, len, key) : apfs_find_key(&v->u.a, &v->u.a.fs[vol - 1], pass, len, key);
}

int fs_set_key(struct fs_vol *v, uint32_t vol, const uint8_t key[32])
{
    int e, was;
    if (!vol || vol > fs_volumes(v) || v->writable) return HFSP_E_INVAL;
    if (v->cs) {
        e = cs_set_key(v->cs, key);
        if (e) return e;
        e = mount_inside(v);
        if (e) { cs_lock(v->cs); show_shut(v); }
        return e;
    }
    e = apfs_set_key(&v->u.a, &v->u.a.fs[vol - 1], key);
    if (e && !v->u.a.fs[vol - 1].key) return e;     /* sinon le volume est ouvert, mais abime */
    was = mount_apfs(v);
    v->hands_off = v->other_part || apfs_hands_off(&v->u.a);
    return e ? e : was;
}

int fs_unlock(struct fs_vol *v, uint32_t vol, const uint8_t *pass, uint32_t len)
{
    uint8_t key[32];
    int e = fs_find_key(v, vol, pass, len, key);
    if (!e) e = fs_set_key(v, vol, key);
    crypt_wipe(key, sizeof(key));
    return e;
}

/* ---- ecriture --------------------------------------------------------- */

static void refresh(struct fs_vol *v);
int fs_convert_start(struct fs_vol *v, uint32_t vol, const uint8_t *pass, uint32_t len, const struct apfs_seed *seed)
{
    int e;
    if (v->type != FS_APFS || !vol || vol > fs_volumes(v)) return HFSP_E_INVAL;
    if (!v->writable) return HFSP_E_READONLY;
    e = apfs_convert_start(&v->u.a, &v->u.a.fs[vol - 1], pass, len, seed);
    refresh(v);
    return e;
}

int fs_convert_step(struct fs_vol *v, uint32_t vol, uint64_t *stream, int *done)
{
    int e;
    if (v->type != FS_APFS || !vol || vol > fs_volumes(v)) return HFSP_E_INVAL;
    if (!v->writable) return HFSP_E_READONLY;
    e = apfs_convert_step(&v->u.a, &v->u.a.fs[vol - 1], stream, done);
    refresh(v);
    return e;
}

uint32_t fs_converting(const struct fs_vol *v)
{
    uint32_t i;
    for (i = 0; v->type == FS_APFS && i < v->u.a.nfs; i++) if (v->u.a.fs[i].mixed && v->u.a.fs[i].key && !v->u.a.fs[i].err) return i + 1;
    return 0;
}

void fs_convert_progress(const struct fs_vol *v, uint32_t vol, int *phase, uint64_t *done, uint64_t *total)
{ apfs_convert_progress(&v->u.a, &v->u.a.fs[vol - 1], phase, done, total); }

static void refresh(struct fs_vol *v)
{
    v->free_blocks = v->type == FS_APFS ? apfs_free(&v->u.a) : v->u.h.free_blocks;
    v->stamp++;
}

/* La racine commune des volumes d'un conteneur APFS n'existe pas sur le disque. */
static int is_guard(const struct fs_vol *v, const struct fs_info *i) { return v->guard && i->id == v->guard && i->vol == v->guard_vol; }

static int can_write(const struct fs_vol *v, const struct fs_info *i)
{ return !v->writable || (v->type == FS_APFS && !i->vol) || is_guard(v, i) ? HFSP_E_READONLY : HFSP_OK; }

/* L'element de ce nom peut-il etre retire ou remplace ? */
static int can_drop(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len)
{
    struct fs_info i;
    int e = can_write(v, dir);
    return e || !v->guard || lookup(v, dir, name, len, &i, NULL, NULL) || !is_guard(v, &i) ? e : HFSP_E_READONLY;
}

int fs_can_write(const struct fs_vol *v, const struct fs_info *i)
{ return !can_write(v, i) && (v->type != FS_APFS || !v->u.a.fs[i->vol - 1].ro); }

int fs_is_top(const struct fs_vol *v, const struct fs_info *i)
{ return i->root || (v->type == FS_APFS && i->id == APFS_ROOT_ID); }

static uint32_t mac_now(uint64_t gmt, int32_t tz)
{ return (uint32_t)(gmt / 10000000 - 9561628800ull + (uint64_t)(int64_t)tz); }

int fs_rw_begin(struct fs_vol *v, uint32_t sector, uint64_t gmt, int32_t tz)
{
    uint32_t i;
    int e;
    v->tz = tz;
    if (v->broken) return HFSP_E_CORRUPT;
    if (v->shut) return v->shut;
    if (v->cs && !v->cs->writable) return HFSP_E_READONLY;
    if (v->type == FS_APFS) {
        e = apfs_rw_begin(&v->u.a, sector, nt_to_ns(gmt));
        if (!e && v->root.vol && vol_of(v, &v->root)->ro) {     /* seul volume montre, et pas modifiable */
            e = vol_of(v, &v->root)->ro;
            apfs_rw_end(&v->u.a);
        }
    } else e = hfsp_rw_begin(&v->u.h, sector, mac_now(gmt, 0), mac_now(gmt, tz));
    v->writable = !e;
    if (e == HFSP_E_CORRUPT) v->damaged = 1;
    if (v->type == FS_APFS) for (i = 0; i < v->u.a.nfs; i++) if (v->u.a.fs[i].ro == HFSP_E_CORRUPT) v->damaged = 1;
    if (!e) refresh(v);
    return e;
}

int fs_rw_end(struct fs_vol *v)
{
    int e = !v->writable ? HFSP_OK : v->type == FS_APFS ? apfs_rw_end(&v->u.a) : hfsp_rw_end(&v->u.h);
    v->writable = 0;
    return e;
}

void fs_now(struct fs_vol *v, uint64_t gmt, int32_t tz)
{
    v->tz = tz;
    if (!v->writable) return;
    if (v->type == FS_APFS) apfs_now(&v->u.a, nt_to_ns(gmt)); else hfsp_now(&v->u.h, mac_now(gmt, 0), mac_now(gmt, tz));
}

int fs_sync(struct fs_vol *v)
{ return !v->writable ? HFSP_OK : v->type == FS_APFS ? apfs_sync(&v->u.a) : hfsp_sync(&v->u.h); }

int fs_is_dirty(const struct fs_vol *v)
{ return v->writable && (v->type == FS_APFS ? apfs_is_dirty(&v->u.a) : hfsp_is_dirty(&v->u.h)); }

int fs_unchanged(struct fs_vol *v) { return v->type == FS_APFS ? apfs_unchanged(&v->u.a) : hfsp_unchanged(&v->u.h); }

int fs_create(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len, int isdir, struct fs_info *out)
{
    int e = can_write(v, dir);
    if (e) return e;
    if (v->type == FS_APFS) {
        struct apfs_info i;
        uint32_t vol = dir->vol;
        e = apfs_create(&v->u.a, vol_of(v, dir), dir->id, name, len, isdir, &i);
        if (!e) from_apfs(v, vol, &i, out);
    } else {
        struct hfsp_info i;
        e = hfsp_create(&v->u.h, (uint32_t)dir->id, name, len, isdir, &i);
        if (!e) from_hfsp(v, &i, out);
    }
    refresh(v);
    return e;
}

int fs_remove(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len)
{
    int e = can_drop(v, dir, name, len);
    if (e) return e;
    e = v->type == FS_APFS ? apfs_remove(&v->u.a, vol_of(v, dir), dir->id, name, len)
                           : hfsp_remove(&v->u.h, (uint32_t)dir->id, name, len);
    refresh(v);
    return e;
}

int fs_rename(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
              const struct fs_info *to, const uint16_t *nname, uint32_t nlen, int replace)
{
    int e = can_drop(v, dir, name, len);
    if (!e) e = can_drop(v, to, nname, nlen);
    if (e) return e;
    if (dir->vol != to->vol) return HFSP_E_UNSUPPORTED;     /* autre volume du conteneur : c'est une copie */
    e = v->type == FS_APFS ? apfs_rename(&v->u.a, vol_of(v, dir), dir->id, name, len, to->id, nname, nlen, replace)
                           : hfsp_rename(&v->u.h, (uint32_t)dir->id, name, len, (uint32_t)to->id, nname, nlen, replace);
    refresh(v);
    return e;
}

int fs_trim(struct fs_vol *v, uint64_t *bytes)
{ return !v->writable ? HFSP_E_READONLY : v->type == FS_APFS ? apfs_trim(&v->u.a, bytes) : hfsp_trim(&v->u.h, bytes); }

int fs_link(struct fs_vol *v, const struct fs_info *dir, const uint16_t *name, uint32_t len,
            const struct fs_info *to, const uint16_t *nname, uint32_t nlen)
{
    int e = can_drop(v, dir, name, len);
    if (!e) e = can_write(v, to);
    if (e) return e;
    if (dir->vol != to->vol) return HFSP_E_UNSUPPORTED;
    e = v->type == FS_APFS ? apfs_link(&v->u.a, vol_of(v, dir), dir->id, name, len, to->id, nname, nlen)
                           : hfsp_link(&v->u.h, (uint32_t)dir->id, name, len, (uint32_t)to->id, nname, nlen);
    refresh(v);
    return e;
}

static int resized(struct fs_vol *v, struct fs_info *i, const struct hfsp_info *h, int e)
{
    refresh(v);
    if (e) return e;
    i->data = h->data;
    i->size = h->data.size;
    i->alloc = (uint64_t)h->data.blocks * v->block_size;
    return HFSP_OK;
}

int fs_gather(struct fs_vol *v, struct fs_info *i, struct hfsp_gather *g)
{
    struct hfsp_info h;
    int e = can_write(v, i);
    if (e) return e;
    if (v->type != FS_APFS) return resized(v, i, &h, hfsp_gather(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, g, &h));
    e = apfs_gather(&v->u.a, vol_of(v, i), i->id, g);
    refresh(v);
    return e;
}

static int resized_apfs(struct fs_vol *v, struct fs_info *i, const struct apfs_info *a, int e)
{
    refresh(v);
    if (e) return e;
    i->stream = a->stream; i->size = a->size; i->alloc = a->alloc; i->split = a->split;
    return HFSP_OK;
}

int fs_reserve(struct fs_vol *v, struct fs_info *i, uint64_t bytes)
{
    struct hfsp_info h;
    struct apfs_info a;
    int e = can_write(v, i);
    if (e) return e;
    if (v->type == FS_APFS) return resized_apfs(v, i, &a, apfs_reserve(&v->u.a, vol_of(v, i), i->id, bytes, &a));
    return resized(v, i, &h, hfsp_reserve(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, bytes, &h));
}

int fs_set_size(struct fs_vol *v, struct fs_info *i, uint64_t size, int keep_blocks)
{
    struct hfsp_info h;
    struct apfs_info a;
    int e = can_write(v, i);
    if (e) return e;
    if (v->type == FS_APFS)
        return resized_apfs(v, i, &a, keep_blocks ? apfs_set_used(&v->u.a, vol_of(v, i), i->id, size, &a)
                                                  : apfs_set_size(&v->u.a, vol_of(v, i), i->id, size, &a));
    return resized(v, i, &h, keep_blocks ? hfsp_set_used(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, size, &h)
                                         : hfsp_set_size(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, size, &h));
}

static void unpacking(struct fs_vol *v, int on)
{ if (v->type == FS_APFS) apfs_unpack(&v->u.a, on); else hfsp_unpack(&v->u.h, on); }

int fs_unpack(struct fs_vol *v, struct fs_info *i)
{
    struct fs_pack *p = NULL;
    int e = can_write(v, i);
    if (e) return e;
    if (!i->compressed || i->kind != HFSP_FILE) return HFSP_E_INVAL;
    e = fs_pack_open(v, i, &p);
    if (!e) e = fs_unpack_from(v, i, p);
    fs_pack_close(v, p);
    return e;
}

int fs_unflag(struct fs_vol *v, struct fs_info *i)
{
    int e = can_write(v, i);
    if (e) return e;
    unpacking(v, 1);
    if (v->type == FS_APFS) {
        struct apfs_info a;
        e = resized_apfs(v, i, &a, apfs_unpacked(&v->u.a, vol_of(v, i), i->id, ~0ull, 0, &a));
    } else {
        struct hfsp_info h;
        e = resized(v, i, &h, hfsp_unpacked(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, ~0ull, 0, &h));
    }
    unpacking(v, 0);
    if (!e) i->compressed = 0;
    return e;
}

int fs_unpack_from(struct fs_vol *v, struct fs_info *i, struct fs_pack *p)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    struct fs_info t = *i;
    struct fs_map m;
    uint64_t at, size = p->size;
    uint32_t step = v->block_size > 4 * PACK_CHUNK ? v->block_size : 4 * PACK_CHUNK;
    uint8_t *buf = NULL;
    int e = can_write(v, i), mapped = 0, rsrc = p->mapped;
    if (e) return e;
    unpacking(v, 1);
    e = fs_set_size(v, &t, 0, 0);       /* blocs laisses par une conversion coupee */
    if (!e && size) {
        buf = ops->alloc(ctx, step);
        e = buf ? fs_reserve(v, &t, size) : HFSP_E_NOMEM;
        if (!e) { e = fs_map_file(v, &t, &m); mapped = !e; }
        for (at = 0; !e && at < size; at += step) {
            uint32_t n = size - at < step ? (uint32_t)(size - at) : step, k = 0, whole;
            whole = (n + v->block_size - 1) & ~(v->block_size - 1);
            memset(buf + n, 0, whole - n);
            e = fs_pack_read(v, p, at, buf, n);
            while (!e && k < whole) {
                const struct xts_key *key;
                uint64_t disk, run, unit;
                e = map_at(v, &m, at + k, &disk, &run);
                if (!e && (disk == FS_HOLE || !run)) e = HFSP_E_CORRUPT;
                if (e) break;
                if (run > whole - k) run = whole - k;
                if ((key = map_key(v, &m, at + k, &unit)) != NULL) xts_encrypt(key, unit, buf + k, (uint32_t)run);
                e = ops->write(ctx, disk, buf + k, (uint32_t)run);
                k += (uint32_t)run;
            }
        }
    }
    if (e) (void)fs_set_size(v, &t, 0, 0);
    else if (v->type == FS_APFS) {
        struct apfs_info a;
        e = resized_apfs(v, &t, &a, apfs_unpacked(&v->u.a, vol_of(v, i), i->id, size, rsrc, &a));
    } else {
        struct hfsp_info h;
        e = resized(v, &t, &h, hfsp_unpacked(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, size, rsrc, &h));
    }
    unpacking(v, 0);
    if (mapped) fs_map_free(v, &m);
    if (buf) ops->free(ctx, buf);
    if (e) return e;
    t.compressed = 0;
    memset(&t.rsrc, 0, sizeof(t.rsrc));
    *i = t;
    return HFSP_OK;
}

/* ---- compression, dans un format que tout macOS depuis 10.6 lit ------------- */

#define PRESS_STEP   (1u << 20)     /* place demandee a la fois */
#define PRESS_INSIDE 3802u          /* attribut entier : limite de macOS */
#define PRESS_TAIL   50u            /* fin de la branche de ressources : son repertoire */

struct fs_press {
    struct fs_info i;
    struct fs_map src, dst;
    uint8_t src_on, dst_on, inside;
    uint32_t chunks, next, inside_len, head_len, held;      /* held : octets en attente dans tail */
    uint64_t at, room, limit;                               /* at : octets deja places ; tail commence a at - held */
    uint8_t *in, *out, *head, *tail, *attr;
    void *work, *check;
};

static void press_free(struct fs_vol *v, struct fs_press *p)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx, *b[7];
    int k;
    if (p->src_on) fs_map_free(v, &p->src);
    if (p->dst_on) fs_map_free(v, &p->dst);
    b[0] = p->in; b[1] = p->out; b[2] = p->head; b[3] = p->tail; b[4] = p->attr; b[5] = p->work; b[6] = p->check;
    for (k = 0; k < 7; k++) if (b[k]) ops->free(ctx, b[k]);
    ops->free(ctx, p);
}

static int part_drop(struct fs_vol *v, const struct fs_info *i)
{
    int e = v->type == FS_APFS ? apfs_part_drop(&v->u.a, vol_of(v, i), i->id) : hfsp_part_drop(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id);
    refresh(v);
    return e;
}

int fs_press_begin(struct fs_vol *v, const struct fs_info *i, struct fs_press **out)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    struct fs_press *p;
    uint32_t bs = v->block_size, max = PRESS_INSIDE;
    int e = can_write(v, i);
    if (e) return e;
    if (i->kind != HFSP_FILE || i->compressed || i->alias || i->link || i->locked) return HFSP_E_INVAL;
    if (!i->size) return FS_NO_GAIN;
    if (i->size > PACK_MAX) return HFSP_E_UNSUPPORTED;
    if (v->type == FS_APFS) {
        const uint8_t *d;
        uint64_t size, stream;
        e = apfs_xattr(&v->u.a, vol_of(v, i), i->id, "com.apple.ResourceFork", &d, &size, &stream);
        if (e == HFSP_E_NOTFOUND) e = apfs_xattr(&v->u.a, vol_of(v, i), i->id, "com.apple.decmpfs", &d, &size, &stream);
        if (e != HFSP_E_NOTFOUND) return e ? e : HFSP_E_UNSUPPORTED;            /* la place est prise */
        e = part_drop(v, i);
    } else {
        struct hfsp_fork f;
        uint32_t room = hfsp_attr_max(&v->u.h, "com.apple.decmpfs");
        if (room < PACK_HEAD) return HFSP_E_UNSUPPORTED;
        if (room < max) max = room;
        e = hfsp_part(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, 0, &f);
        if (!e && f.size) return HFSP_E_UNSUPPORTED;
        if (!e && f.blocks) e = part_drop(v, i);
    }
    if (e) return e;
    p = ops->alloc(ctx, sizeof(*p));
    if (!p) return HFSP_E_NOMEM;
    memset(p, 0, sizeof(*p));
    p->i = *i;
    p->chunks = (uint32_t)((i->size + PACK_CHUNK - 1) / PACK_CHUNK);
    p->inside_len = max;
    p->at = 0x104 + 4 + 8ull * p->chunks;
    p->head_len = (uint32_t)((p->at + bs - 1) / bs * bs);
    p->limit = (i->size + bs - 1) / bs * bs;
    p->in = ops->alloc(ctx, PACK_CHUNK); p->out = ops->alloc(ctx, PACK_CHUNK + 1);
    p->head = ops->alloc(ctx, p->head_len); p->tail = ops->alloc(ctx, bs + PACK_CHUNK + 1 + PRESS_TAIL + bs);
    p->attr = ops->alloc(ctx, 4 + PRESS_INSIDE); p->work = ops->alloc(ctx, deflate_scratch()); p->check = ops->alloc(ctx, pack_scratch());
    e = p->in && p->out && p->head && p->tail && p->attr && p->work && p->check ? fs_map_file(v, i, &p->src) : HFSP_E_NOMEM;
    p->src_on = !e;
    if (e) { press_free(v, p); return e; }
    memset(p->head, 0, p->head_len);
    *out = p;
    return HFSP_OK;
}

/* Blocs entiers. b est chiffre sur place, si le volume l'est. */
static int press_write(struct fs_vol *v, struct fs_press *p, uint64_t at, uint8_t *b, uint32_t len)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    int e = HFSP_OK;
    if (at + len > p->limit - v->block_size) return FS_NO_GAIN;
    if (at + len > 0xfffff000u) return HFSP_E_UNSUPPORTED;      /* positions sur 32 bits dans ce format */
    if (at + len > p->room) {
        uint64_t want = at + len + PRESS_STEP;
        if (want > p->limit - v->block_size) want = p->limit - v->block_size;
        if (want > 0xfffff000u) want = 0xfffff000u / v->block_size * v->block_size;
        if (p->dst_on) { fs_map_free(v, &p->dst); p->dst_on = 0; }
        if (v->type == FS_APFS) {
            struct apfs_info a;
            memset(&a, 0, sizeof(a));
            e = apfs_part(&v->u.a, vol_of(v, &p->i), p->i.id, want, &a.stream);
            a.size = a.alloc = want;
            if (!e) e = apfs_map_file(&v->u.a, vol_of(v, &p->i), &a, &p->dst.u.a);
        } else {
            struct hfsp_fork f;
            e = hfsp_part(&v->u.h, (uint32_t)p->i.parent, (uint32_t)p->i.id, want, &f);
            f.size = want;
            if (!e) e = hfsp_map_fork(&v->u.h, (uint32_t)p->i.id, 0xff, &f, &p->dst.u.h);
        }
        refresh(v);
        if (e) return e;
        p->dst_on = 1; p->room = want;
    }
    while (!e && len) {
        const struct xts_key *key;
        uint64_t disk, run, unit;
        e = map_at(v, &p->dst, at, &disk, &run);
        if (!e && (disk == FS_HOLE || !run)) e = HFSP_E_CORRUPT;
        if (e) break;
        if (run > len) run = len;
        if (run > 1u << 20) run = 1u << 20;
        if ((key = map_key(v, &p->dst, at, &unit)) != NULL) xts_encrypt(key, unit, b, (uint32_t)run);
        e = ops->write(ctx, disk, b, (uint32_t)run);
        at += run; b += run; len -= (uint32_t)run;
    }
    return e;
}

/* A la suite. Le premier bloc entame est dans head, ecrit a la fin. */
static int press_add(struct fs_vol *v, struct fs_press *p, const uint8_t *b, uint32_t len)
{
    uint32_t bs = v->block_size, n;
    int e = HFSP_OK;
    if (p->at < p->head_len) {
        n = p->head_len - (uint32_t)p->at;
        if (n > len) n = len;
        memcpy(p->head + p->at, b, n);
        p->at += n; b += n; len -= n;
    }
    memcpy(p->tail + p->held, b, len);
    p->at += len; p->held += len;
    n = p->held / bs * bs;
    if (n) {
        uint32_t rest = p->held - n;
        e = press_write(v, p, p->at - p->held, p->tail, n);
        memmove(p->tail, p->tail + n, rest);
        p->held = rest;
    }
    return e;
}

/* Le debut ne gagne rien : quelques morceaux pris dans tout le fichier disent s'il faut continuer. */
static int press_sample(struct fs_vol *v, struct fs_press *p)
{
    uint32_t k;
    for (k = 0; k < 32; k++) {
        uint64_t off = ((uint64_t)(p->chunks - 65) * k / 31 + 64) * PACK_CHUNK;
        uint32_t len;
        int e;
        if (off + PACK_CHUNK > p->i.size) off -= PACK_CHUNK;
        e = fs_map_read(v, &p->src, off, p->in, PACK_CHUNK);
        if (e) return e;
        len = deflate_chunk(p->in, PACK_CHUNK, p->out, PACK_CHUNK, p->work);
        if (len && len < PACK_CHUNK / 16 * 15) return HFSP_OK;
    }
    return FS_NO_GAIN;
}

int fs_press_step(struct fs_vol *v, struct fs_press *p, uint32_t chunks, int *done)
{
    int e = HFSP_OK;
    for (; !e && chunks && p->next < p->chunks; chunks--, p->next++) {
        uint64_t off = (uint64_t)p->next * PACK_CHUNK;
        uint32_t n = p->i.size - off < PACK_CHUNK ? (uint32_t)(p->i.size - off) : PACK_CHUNK, len;
        uint8_t *slot;
        e = fs_map_read(v, &p->src, off, p->in, n);
        if (e) return e;
        len = deflate_chunk(p->in, n, p->out, n, p->work);
        if (!len) { p->out[0] = 0xff; memcpy(p->out + 1, p->in, n); len = n + 1; }     /* tel quel */
        if (p->chunks == 1 && PACK_HEAD + len <= p->inside_len) { p->inside = 1; p->inside_len = PACK_HEAD + len; memcpy(p->attr + 4 + PACK_HEAD, p->out, len); }
        else {
            slot = p->head + 0x108 + 8 * p->next;
            put32(slot, (uint32_t)(p->at - 0x104)); put32(slot + 4, len);
            e = press_add(v, p, p->out, len);
        }
        /* Ce qui vient d'etre fait se relit-il ? Avant de toucher au contenu d'origine. */
        if (!e && p->out[0] == 0x78) {
            uint8_t *b = p->tail + v->block_size;           /* libre : il y reste moins d'un bloc */
            if (pack_chunk(4, p->out, len, b, n, p->check) || memcmp(b, p->in, n)) return HFSP_E_CORRUPT;
        }
        if (!e && p->next == 63 && p->chunks > 64 && p->at - (0x108 + 8ull * p->chunks) > 61ull * PACK_CHUNK) e = press_sample(v, p);
    }
    *done = !e && p->next == p->chunks;
    return e;
}

static void big32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* La branche de ressources : en-tete, une ressource "cmpf", repertoire. */
static int press_finish(struct fs_vol *v, struct fs_press *p)
{
    static const uint8_t map[PRESS_TAIL] = { [25] = 28, [27] = 50, [30] = 'c', 'm', 'p', 'f', [37] = 10, [39] = 1, [40] = 0xff, 0xff };
    uint32_t bs = v->block_size, data = (uint32_t)(p->at - 0x100), n;
    int e;
    put32(p->head + 0x104, p->chunks);
    big32(p->head, 0x100); big32(p->head + 4, (uint32_t)p->at); big32(p->head + 8, data); big32(p->head + 12, PRESS_TAIL);
    big32(p->head + 0x100, data - 4);
    e = press_add(v, p, map, PRESS_TAIL);
    if (e) return e;
    n = p->held;
    if (n) { memset(p->tail + n, 0, bs - n); e = press_write(v, p, p->at - n, p->tail, bs); }
    return e ? e : press_write(v, p, 0, p->head, p->head_len);
}

void fs_press_follow(struct fs_press *p, const struct fs_info *i) { p->i.parent = i->parent; }

int fs_press_end(struct fs_vol *v, struct fs_press *p, struct fs_info *i)
{
    uint32_t vol = p->i.vol, len = PACK_HEAD;
    struct fs_info t = p->i;
    uint8_t *a = p->attr + 4;
    int e = i ? p->next < p->chunks ? HFSP_E_INVAL : HFSP_OK : FS_NO_GAIN;
    if (!e && !p->inside) e = press_finish(v, p);
    if (!e) {
        memcpy(a, "fpmc", 4); put32(a + 4, p->inside ? 3 : 4); put64(a + 8, t.size);
        if (p->inside) len = p->inside_len;
        if (v->type == FS_APFS) {
            struct apfs_info o;
            e = apfs_packed(&v->u.a, vol_of(v, &t), t.id, t.size, p->attr, len, p->inside ? 0 : p->at, &o);
            if (!e) from_apfs(v, vol, &o, i);
        } else {
            struct hfsp_info o;
            e = hfsp_packed(&v->u.h, (uint32_t)t.parent, (uint32_t)t.id, t.size, a, len, p->inside ? 0 : p->at, &o);
            if (!e) from_hfsp(v, &o, i);
        }
        refresh(v);
        if (!e) { i->size = t.size; (void)set_link(v, i); }
    }
    if (e && p->room) (void)part_drop(v, &t);
    press_free(v, p);
    return e;
}

/* ---- marque : dossier dont les nouveaux fichiers sont a compresser, ou fichier a compresser quand il sera ferme */

static const char mark_name[] = "apfshfs.compress";

int fs_marked(struct fs_vol *v, const struct fs_info *i)
{
    const uint8_t *d;
    uint8_t b[16];
    uint64_t size, stream;
    uint32_t len;
    int e;
    if ((i->kind != HFSP_DIR && i->kind != HFSP_FILE) || v->broken || v->shut) return 0;
    if (v->type == FS_APFS && !i->vol) return v->root.marked;
    e = v->type == FS_APFS ? apfs_xattr(&v->u.a, vol_of(v, i), i->id, mark_name, &d, &size, &stream)
                           : hfsp_xattr(&v->u.h, (uint32_t)i->id, mark_name, b, sizeof(b), &len);
    if (e) return 0;
    if (v->type != FS_APFS) { d = b; size = len; stream = 0; }
    return !stream && size == 1 && *d == '2' ? FS_MARK_TRIED : FS_MARK_WANTED;
}

int fs_mark(struct fs_vol *v, struct fs_info *i, int mark)
{
    int e;
    if (v->type == FS_APFS && !i->vol) {        /* dossier des volumes : chacun d'eux */
        uint32_t k, n = 0;
        if (!v->writable) return HFSP_E_READONLY;
        for (k = 0, e = HFSP_OK; !e && k < v->u.a.nfs; k++) {
            struct fs_info t;
            memset(&t, 0, sizeof(t));
            t.vol = k + 1; t.id = APFS_ROOT_ID; t.kind = HFSP_DIR;
            if (v->u.a.fs[k].err || !fs_can_write(v, &t)) continue;     /* verrouille, abime ou scelle : laisse tel quel */
            n++;
            e = fs_mark(v, &t, mark);
        }
        if (!e && !n) e = HFSP_E_READONLY;
        if (!e) i->marked = v->root.marked = (uint8_t)mark;
        return e;
    }
    e = can_write(v, i);
    if (e) return e;
    if ((i->kind != HFSP_DIR && i->kind != HFSP_FILE) || mark < 0 || mark > FS_MARK_TRIED) return HFSP_E_INVAL;
    if (mark != fs_marked(v, i))
        e = v->type == FS_APFS ? apfs_mark(&v->u.a, vol_of(v, i), i->id, mark_name, mark)
                               : hfsp_mark(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, mark_name, mark);
    refresh(v);
    if (e) return e;
    i->marked = (uint8_t)mark;
    if (i->root) v->root.marked = i->marked;
    return HFSP_OK;
}

int fs_can_press(const struct fs_vol *v)
{ return v->writable && !v->shut && !v->broken && (v->type == FS_APFS || hfsp_attr_max(&v->u.h, "com.apple.decmpfs") >= PACK_HEAD); }

int fs_own(struct fs_vol *v, struct fs_info *i, uint64_t from, uint64_t to)
{
    struct apfs_info a;
    int e = can_write(v, i);
    if (e || !i->split) return e;
    return resized_apfs(v, i, &a, apfs_own(&v->u.a, vol_of(v, i), i->id, from, to, &a));
}

static int swap(struct fs_vol *v, const struct fs_info *in, const uint16_t *name, uint32_t nlen, int dir,
                const uint8_t *text, uint32_t size, struct fs_info *out)
{
    int e = can_write(v, in);
    if (e) return e;
    e = lookup(v, in, name, nlen, out, NULL, NULL);
    if (!e) e = can_write(v, out);
    if (e) return e;
    if (out->alias || out->compressed) return HFSP_E_NOTEMPTY;  /* contenu ailleurs que dans les donnees */
    if (v->type == FS_APFS) {
        struct apfs_info i;
        e = apfs_swap(&v->u.a, vol_of(v, in), in->id, name, nlen, dir, text, size, &i);
        if (!e) from_apfs(v, in->vol, &i, out);
    } else {
        struct hfsp_info i;
        e = hfsp_swap(&v->u.h, (uint32_t)in->id, name, nlen, dir, text, size, &i);
        if (!e) from_hfsp(v, &i, out);
    }
    refresh(v);
    if (!e) (void)set_link(v, out);
    return e;
}

int fs_make_link(struct fs_vol *v, const struct fs_info *in, const uint16_t *name, uint32_t nlen, int dir,
                 const uint16_t *t, uint32_t len, int form, struct fs_info *out)
{
    const struct hfsp_ops *ops = v->type == FS_APFS ? v->u.a.ops : v->u.h.ops;
    void *ctx = v->type == FS_APFS ? v->u.a.ctx : v->u.h.ctx;
    uint32_t n = 0, at = 0, k;
    uint8_t *text;
    int e = HFSP_OK;
    if (!len) return HFSP_E_INVAL;
    if (form == FS_TO_HERE && t[0] == '\\' && v->type == FS_APFS && !v->root.vol) {     /* "\\Volume\\a" : retirer le volume */
        uint16_t own[FS_NAME_MAX], n1;
        for (k = 1; k < len && t[k] != '\\'; k++) {}
        vol_name(&v->u.a, in->vol - 1, own, &n1);
        if (!apfs_same_name(&v->u.a, t + 1, k - 1, own, n1)) return HFSP_E_UNSUPPORTED;    /* autre volume : impossible sur un Mac */
        t = k < len ? t + k : t; len = k < len ? len - k : 1;
    }
    text = ops->alloc(ctx, FS_LINK_MAX);
    if (!text) return HFSP_E_NOMEM;
    if (form != FS_TO_HERE) {
        if (len < 5 || t[0] != '\\' || t[1] != '?' || t[2] != '?' || t[3] != '\\') e = HFSP_E_INVAL;
        for (; !e && at < len; at++) {
            uint32_t c = t[at];
            if (c < 32 || (c & 0xfc00) == 0xdc00) { e = HFSP_E_INVAL; break; }
            if ((c & 0xfc00) == 0xd800) {
                if (at + 1 >= len || (t[at + 1] & 0xfc00) != 0xdc00) { e = HFSP_E_INVAL; break; }
                c = 0x10000 + ((c & 0x3ff) << 10) + (t[++at] & 0x3ff);
            }
            if (n + 6 > FS_LINK_MAX) { e = HFSP_E_UNSUPPORTED; break; }
            n += ap_utf8_put(text + n, c);
        }
        if (!e) memcpy(text, foreign[form == FS_TO_JUNCTION], 4);
        if (!e && dir && text[n - 1] != '\\') text[n++] = '\\';
    } else {
        if (t[0] == '\\' || t[0] == '/') text[n++] = '/';
        while (!e && at < len) {
            uint32_t b = at;
            while (at < len && t[at] != '\\' && t[at] != '/') at++;
            k = at - b;
            while (at < len && (t[at] == '\\' || t[at] == '/')) at++;
            if (!k) continue;
            if (n && text[n - 1] != '/') text[n++] = '/';
            if (n + 2 >= FS_LINK_MAX) { e = HFSP_E_UNSUPPORTED; break; }
            if (ap_to_utf8(t + b, k, text + n, FS_LINK_MAX - n - 2, &k)) { e = HFSP_E_UNSUPPORTED; break; }
            n += k - 1;             /* k compte le zero final */
        }
        if (!e && dir && !leads_to_dir(v, in->vol, in->id, t, len) && text[n - 1] != '/') text[n++] = '/';
    }
    if (!e) e = swap(v, in, name, nlen, 0, text, n, out);
    ops->free(ctx, text);
    return e;
}

int fs_drop_link(struct fs_vol *v, const struct fs_info *in, const uint16_t *name, uint32_t nlen, int dir, struct fs_info *out)
{ return swap(v, in, name, nlen, dir, NULL, 0, out); }

int fs_set_info(struct fs_vol *v, const struct fs_info *i, uint32_t mask)
{
    int e = can_write(v, i);
    if (e) return e;
    if (v->type == FS_APFS) {
        struct apfs_info a;
        memset(&a, 0, sizeof(a));
        a.create = nt_to_ns(i->create); a.modify = nt_to_ns(i->modify); a.access = nt_to_ns(i->access);
        a.locked = i->locked; a.invisible = i->invisible;
        return apfs_set_info(&v->u.a, vol_of(v, i), i->id, mask, &a);
    } else {
        struct hfsp_info h;
        memset(&h, 0, sizeof(h));
        h.create = to_mac(v, i->create); h.modify = to_mac(v, i->modify); h.access = to_mac(v, i->access);
        h.locked = i->locked; h.invisible = i->invisible;
        return hfsp_set_info(&v->u.h, (uint32_t)i->parent, (uint32_t)i->id, mask, &h);
    }
}

int fs_set_label(struct fs_vol *v, const uint16_t *name, uint32_t len)
{
    int e = can_write(v, &v->root);
    if (e) return e;
    e = v->type == FS_APFS ? apfs_set_label(&v->u.a, vol_of(v, &v->root), name, len) : hfsp_set_label(&v->u.h, name, len);
    if (!e) { memcpy(v->label, name, len * sizeof(*name)); v->label_len = (uint16_t)len; }
    return e;
}

/* ---- zones de BitLocker ------------------------------------------------- */

static const uint16_t guard_name[] = { '.','b','i','t','l','o','c','k','e','r','-','r','e','s','e','r','v','e' };
#define GUARD_LEN (sizeof(guard_name) / sizeof(*guard_name))

int fs_guard_make(struct fs_vol *v, const struct fs_zone *z, uint32_t n)
{
    struct fs_zone r[BITLOCKER_ZONES];
    struct fs_info i;
    uint64_t base = v->type == FS_APFS ? 0 : v->u.h.base;
    uint32_t k, count = v->cs ? 0 : zones_blocks(z, n, base, v->block_size, v->total_blocks, r);
    int e;
    if (!count) return HFSP_E_UNSUPPORTED;
    e = fs_create(v, &v->root, guard_name, GUARD_LEN, 0, &i);
    for (k = 0; !e && k < count; k++) {
        if (v->type == FS_APFS) {
            struct apfs_info a;
            e = resized_apfs(v, &i, &a, apfs_place(&v->u.a, vol_of(v, &i), i.id, r[k].off, r[k].len, &a));
        } else {
            struct hfsp_info h;
            e = resized(v, &i, &h, hfsp_place(&v->u.h, (uint32_t)i.parent, (uint32_t)i.id, (uint32_t)r[k].off, (uint32_t)r[k].len, &h));
        }
    }
    if (!e) e = fs_set_size(v, &i, i.alloc, 1);
    i.locked = i.invisible = 1;
    if (!e) e = fs_set_info(v, &i, HFSP_SET_LOCKED | HFSP_SET_HIDDEN);
    return e ? e : fs_sync(v);
}

/* Les plages de ce fichier couvrent-elles toute la zone ? Elles sont peu nombreuses. */
static int covers(struct fs_vol *v, const struct fs_map *m, uint64_t alloc, const struct fs_zone *z)
{
    uint64_t at = z->off, end = z->off + z->len, off, disk, run;
    int more = 1;
    while (at < end && more)
        for (off = 0, more = 0; off < alloc; off += run) {
            if (fs_map_offset(v, m, off, &disk, &run) || !run) return 0;
            if (disk == FS_HOLE || at < disk || at - disk >= run) continue;
            at = disk + run; more = 1;
        }
    return at >= end;
}

int fs_guard_check(struct fs_vol *v, const struct fs_zone *z, uint32_t n)
{
    struct fs_info dir = v->root, i;
    struct fs_map m;
    uint32_t k, vol = 0;
    int e = HFSP_E_NOTFOUND, many = v->type == FS_APFS && !v->root.vol;     /* un conteneur APFS a pu recevoir d'autres volumes */
    v->guard = 0;
    if (v->broken || v->shut || v->cs || !n) return HFSP_E_UNSUPPORTED;
    do {
        if (many && vol >= v->u.a.nfs) return e;
        if (many && vol_info(v, vol, &dir)) continue;
        e = lookup(v, &dir, guard_name, GUARD_LEN, &i, NULL, NULL);
        if (e) continue;
        if (i.kind != HFSP_FILE || i.compressed || i.links > 1 || i.size != i.alloc) return HFSP_E_UNSUPPORTED;
        e = fs_map_file(v, &i, &m);
        if (e) return e;
        for (k = 0; k < n && covers(v, &m, i.alloc, &z[k]); k++) {}
        fs_map_free(v, &m);
        if (k < n) return HFSP_E_UNSUPPORTED;
        v->guard = i.id; v->guard_vol = i.vol;
        return HFSP_OK;
    } while (many && ++vol);
    return e;
}
