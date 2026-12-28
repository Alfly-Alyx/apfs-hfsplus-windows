/*
 * Copyright (C) 2019 Ernesto A. Fernández <ernesto.mnd.fernandez@gmail.com>
 */

#ifndef _MKAPFS_H
#define _MKAPFS_H

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <apfs/raw.h>
#include "../../core/bitlocker.h"

/* Filesystem parameters */
struct parameters {
	u64		blocksize;	/* Block size */
	u64		block_count;	/* Number of blocks in the container */
	u64		main_blkcnt;	/* Number of blocks in the main device */
	u64		tier2_blkcnt;	/* Number of blocks in the tier 2 device */
	char		*label;		/* Volume label */
	char		*main_uuid;	/* Container UUID in standard format */
	char		*vol_uuid;	/* Volume UUID in standard format */
	char		*fusion_uuid;	/* Fusion drive UUID in standard format */
	bool		case_sensitive;	/* Is the filesystem case-sensitive? */
	bool		norm_sensitive;	/* Is it normalization-sensitive? */

	/* Areas to keep away from, in blocks: sorted, and never adjacent */
	const struct fs_zone *avoid;
	u32		avoid_count;

	/* Where the areas go; one after the other when there is nothing to avoid */
	u64		cpoint_desc_base;
	u64		cpoint_data_base;
	u64		objects_base;
	u64		ip_bmap_base;
};

/* Declarations for global variables */
extern struct parameters *param;	/* Filesystem parameters */
extern int fd_main;			/* File descriptor for the main device */
extern int fd_tier2;			/* File descriptor for the tier 2 device, if any */

/* Hardcoded transaction ids */
#define MKFS_XID	1

/* Hardcoded object ids */
#define	SPACEMAN_OID		APFS_OID_RESERVED_COUNT
#define REAPER_OID		(SPACEMAN_OID + 1)
#define FIRST_VOL_OID		(REAPER_OID + 1)
#define FIRST_VOL_CAT_ROOT_OID	(FIRST_VOL_OID + 1)
#define	IP_FREE_QUEUE_OID	(FIRST_VOL_CAT_ROOT_OID + 1)
#define MAIN_FREE_QUEUE_OID	(IP_FREE_QUEUE_OID + 1)
#define TIER2_FREE_QUEUE_OID	(MAIN_FREE_QUEUE_OID + 1)
#define FUSION_WBC_OID		(TIER2_FREE_QUEUE_OID + 1)

/**
 * cpoint_desc_blocks - Calculate the number of checkpoint descriptor blocks
 *
 * TODO: what if the tier 2 device is much bigger than the main one?
 */
static inline u32 cpoint_desc_blocks(void)
{
	/*
	 * These numbers are a rough approximation of what I learned from
	 * testing newfs_apfs. I don't think the exact block counts matter.
	 */
	if (param->block_count < 512 * 1024 / 4) /* Up to 512M */
		return 8;
	if (param->block_count < 1024 * 1024 / 4) /* Up to 1G */
		return 12;
	if (param->block_count < 50 * 1024 * 1024 / 4) { /* Up to 50G */
		u32 off_512M = (param->block_count - 1024 * 1024 / 4) / (512 * 1024 / 4);
		return 20 + 60 * off_512M / 23;
	}

	/*
	 * From here on, newfs_apfs increases the number very slowly. I don't
	 * think it matters...
	 */
	return 280;
}

/**
 * cpoint_data_blocks - Calculate the number of checkpoint data blocks
 *
 * TODO: what if the tier 2 device is much bigger than the main one?
 */
static inline u32 cpoint_data_blocks(void)
{
	/* I got these numbers from testing newfs_apfs */
	if (param->block_count < 4545)
		return 52;
	if (param->block_count < 13633)
		return 124;
	if (param->block_count < 36353)
		return 160 + 36 * ((param->block_count - 13633) / 4544);
	if (param->block_count < 131777)
		return 308 + 4 * ((param->block_count - 36353) / 4544);
	if (param->block_count < 262144)
		return 648 + 4 * ((param->block_count - 131777) / 4544);
	if (param->block_count == 262144) /* 1G is a special case, odd */
		return 992;

	/*
	 * At this point I got bored and the sizes stop matching exactly. The
	 * official fsck doesn't care. TODO?
	 */
	if (param->block_count < 1048576) { /* Up to 4G */
		u32 off_512M = (param->block_count - 262144) / 131072;
		return 1248 + 488 * off_512M + 4 * (((long long)param->block_count - (261280 + off_512M * 131776)) / 2272);
	}
	if (param->block_count < 4063232) { /* Up to 10G */
		u32 off_512M = (param->block_count - 1048576) / 131072;
		return 4112 + 256 * off_512M;
	}
	if (param->block_count < 13107200) { /* Up to 50G */
		u32 off_512M = (param->block_count - 4063232) / 131072;
		return 10000 + 256 * off_512M;
	}

	/*
	 * From here on, newfs_apfs increases the number very slowly. I don't
	 * think it matters...
	 */
	return 27672;
}

/* Description of the checkpoint areas */
#define CPOINT_DESC_BASE	(param->cpoint_desc_base)
#define CPOINT_DESC_BLOCKS	cpoint_desc_blocks()
#define CPOINT_DATA_BASE	(param->cpoint_data_base)
#define CPOINT_DATA_BLOCKS	cpoint_data_blocks()

/*
 * Some block numbers for ephemeral objects will need to be calculated on
 * runtime, so that they can all be kept consecutive and in the right order.
 */
extern struct ephemeral_info {
	u64 reaper_bno;
	u64 spaceman_bno;
	u32 spaceman_sz;
	u32 spaceman_blkcnt;
	u64 ip_free_queue_bno;
	u64 main_free_queue_bno;
	u64 tier2_free_queue_bno;
	u64 fusion_wbc_bno;
	u32 total_blkcnt;
} eph_info;

/* Hardcoded block numbers, right after the checkpoint areas */
#define OBJECTS_BLOCKS			10
#define CPOINT_MAP_BNO			CPOINT_DESC_BASE
#define CPOINT_SB_BNO			(CPOINT_DESC_BASE + 1)
#define MAIN_OMAP_BNO			(param->objects_base)
#define MAIN_OMAP_ROOT_BNO		(param->objects_base + 1)
#define FIRST_VOL_BNO			(param->objects_base + 2)
#define FIRST_VOL_OMAP_BNO		(param->objects_base + 3)
#define FIRST_VOL_OMAP_ROOT_BNO		(param->objects_base + 4)
#define FIRST_VOL_CAT_ROOT_BNO		(param->objects_base + 5)
#define FIRST_VOL_EXTREF_ROOT_BNO	(param->objects_base + 6)
#define FIRST_VOL_SNAP_ROOT_BNO		(param->objects_base + 7)
#define FUSION_MT_BNO			(param->objects_base + 8)
/* Just a single block for now (TODO) */
#define FUSION_WBC_FIRST_BNO		(param->objects_base + 9)
/* First ip bitmap comes last because the size is not hardcoded */
#define IP_BMAP_BASE			(param->ip_bmap_base)

extern __attribute__((noreturn)) void system_error(void);
extern __attribute__((noreturn)) void fatal(const char *message);

/* Defini dans format.c : ecrit puis libere buf. Le superbloc du bloc 0 est ecrit en dernier. */
extern void apfs_writeall(void *buf, u64 blkcnt, u64 bno);
/* calloc suivi par format.c, pour tout liberer si le formatage echoue. */
extern void *get_zeroed_blocks(u64 count);

/**
 * get_zeroed_block - Return a zeroed block
 * @bno: block number
 */
static inline void *get_zeroed_block(void)
{
	return get_zeroed_blocks(1);
}

/* First block, from the given one on, where length blocks avoid every forbidden area */
static inline u64 place_blocks(u64 from, u64 length)
{
	u32 i;

	for (i = 0; i < param->avoid_count; ++i) {
		const struct fs_zone *z = &param->avoid[i];

		if (from < z->off + z->len && z->off < from + length)
			from = z->off + z->len;
	}
	return from;
}

/* Nanosecondes depuis 1970, fournies par l'appelant. */
extern u64 get_timestamp(void);

#endif	/* _MKAPFS_H */
