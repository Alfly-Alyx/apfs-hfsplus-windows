/* SPDX-License-Identifier: GPL-2.0-only */
/* Ce que ces sources, prises dans linux-apfs-rw (commit 9b5630a), attendent du noyau Linux. */
#ifndef LZFSE_PORT_H
#define LZFSE_PORT_H
#pragma GCC diagnostic ignored "-Wsign-compare"
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#undef __always_inline
#undef __packed
#undef __aligned
#define __always_inline inline __attribute__((always_inline))
#define __packed __attribute__((packed))
#define __aligned(n) __attribute__((aligned(n)))
#define __annotate_jump_table
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ERANGE
#define ERANGE 34
#endif
#endif
