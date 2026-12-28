// SPDX-License-Identifier: GPL-2.0-only
/* Remplace mkapfs.c : sans processus a quitter, sans descripteur de fichier. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mkapfs.h"
#include "super.h"
#include "apfs_format.h"

int fd_main = -1, fd_tier2 = -1;    /* pas de Fusion Drive */
struct parameters *param;

static jmp_buf out;
static int err;
static const struct hfsfmt_ops *io;
static void *io_ctx;
static u64 now;
static void *first;                 /* superbloc du bloc 0, garde pour la fin */
#define KEEP 64
static void *live[KEEP];

static __attribute__((noreturn)) void stop(int e) { err = e; longjmp(out, 1); }
void system_error(void) { stop(HFSP_E_NOMEM); }
void fatal(const char *message) { (void)message; stop(HFSP_E_UNSUPPORTED); }
u64 get_timestamp(void) { return now; }

void *get_zeroed_blocks(u64 count)
{
    int i;
    void *p = NULL;
    for (i = 0; i < KEEP && live[i]; i++) {}
    if (i < KEEP) p = calloc((size_t)count, (size_t)param->blocksize);
    if (!p) stop(HFSP_E_NOMEM);
    return live[i] = p;
}

static void release(void *p)
{
    int i;
    for (i = 0; i < KEEP; i++) if (live[i] == p) live[i] = NULL;
    free(p);
}

static int put(const void *buf, u64 off, u64 len)
{
    const char *p = buf;
    int e = 0;
    while (len && !e) {
        u32 n = len > (1u << 20) ? 1u << 20 : (u32)len;
        e = io->write(io_ctx, off, p, n);
        off += n; p += n; len -= n;
    }
    return e;
}

void apfs_writeall(void *buf, u64 blkcnt, u64 bno)
{
    int e;
    if (bno == APFS_NX_BLOCK_NUM && blkcnt == 1 && !first) { first = buf; return; }
    if (bno + blkcnt > param->block_count) stop(HFSP_E_UNSUPPORTED);
    e = put(buf, bno * param->blocksize, blkcnt * param->blocksize);
    if (e) stop(e);
    release(buf);
}

static void uuid_text(char *s, const uint8_t *in)
{
    uint8_t u[16];
    memcpy(u, in, 16);
    u[6] = (uint8_t)((u[6] & 15) | 0x40);
    u[8] = (uint8_t)((u[8] & 0x3f) | 0x80);
    sprintf(s, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[0], u[1], u[2], u[3],
            u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

int apfs_format(const struct hfsfmt_ops *ops, void *ctx, const struct apfsfmt_opts *o)
{
    static struct parameters pr;
    static struct fs_zone avoid[BITLOCKER_ZONES];
    static char id[2][37], label[APFS_VOLNAME_LEN];
    u64 end, n, off;
    void *z;
    int i;

    if (!o->sector || o->sector > 4096 || (o->sector & (o->sector - 1)) || o->size % o->sector) return HFSP_E_INVAL;
    if (strlen(o->label) >= sizeof(label)) return HFSP_E_INVAL;
    strcpy(label, *o->label ? o->label : "Sans titre");
    memset(&pr, 0, sizeof(pr));
    memset(&eph_info, 0, sizeof(eph_info));
    memset(live, 0, sizeof(live));
    first = NULL; err = 0;
    io = ops; io_ctx = ctx; now = o->now_ns; param = &pr;
    pr.blocksize = APFS_NX_DEFAULT_BLOCK_SIZE;
    pr.main_blkcnt = pr.block_count = o->size / pr.blocksize;
    pr.label = label;
    pr.case_sensitive = o->case_sensitive;
    uuid_text(id[0], o->uuid[0]); pr.main_uuid = id[0];
    uuid_text(id[1], o->uuid[1]); pr.vol_uuid = id[1];
    if (o->size < 1024 * 1024) return HFSP_E_UNSUPPORTED;
    if (o->navoid && (!(pr.avoid_count = zones_blocks(o->avoid, o->navoid, 0, (uint32_t)pr.blocksize, pr.main_blkcnt, avoid)) || !avoid[0].off))
        return HFSP_E_UNSUPPORTED;
    pr.avoid = avoid;

    if (!setjmp(out)) {
        /* Efface les anciennes signatures au debut et a la fin. */
        z = get_zeroed_blocks(256);
        end = o->size / o->sector * o->sector;
        n = 256 * pr.blocksize;
        off = end - n;
        if ((err = put(z, 0, n)) != 0 || (err = put(z, off, n)) != 0) stop(err);
        release(z);
        if ((err = io->flush(io_ctx)) != 0) stop(err);
        make_container();
        if ((err = io->flush(io_ctx)) != 0 || !first) stop(err ? err : HFSP_E_INVAL);
        if ((err = put(first, 0, pr.blocksize)) != 0 || (err = io->flush(io_ctx)) != 0) stop(err);
    }
    for (i = 0; i < KEEP; i++) { free(live[i]); live[i] = NULL; }
    return err;
}
