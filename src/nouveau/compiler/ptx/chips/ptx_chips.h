/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_chips.h: the SMs nvptx-compile compiles for, one file per family
 * (CloudBSD fork, Track #2426).
 *
 * The tool holds no SM of its own: a family file (chips/sm5x.c ...) holds
 * the rows of one family, and chips/chips.c lists the family files.  A new
 * SM adds a row to its family file; a new family adds a file, an extern
 * declaration and a list entry in chips/chips.c, and one line in
 * meson.build.
 */

#ifndef PTX_CHIPS_H
#define PTX_CHIPS_H

#include <stddef.h>

/*
 * --sm takes the SM version as major * PTX_SM_MAJOR_SCALE + minor: SM 12.1 is
 * 121 (nvptx-compile(1)).
 */
#define PTX_SM_MAJOR_SCALE 10
#define PTX_SM(major, minor) ((major) * PTX_SM_MAJOR_SCALE + (minor))

/*
 * The most warps of one SM that can be resident at once: what NAK takes as
 * max_warps_per_mp of the device it compiles for.
 */
enum ptx_resident_warps {
   PTX_RESIDENT_WARPS_32 = 32,
   PTX_RESIDENT_WARPS_48 = 48,
   PTX_RESIDENT_WARPS_64 = 64,
};

/* One SM the compiler is asked for: NAK knows them all. */
struct ptx_chip {
   unsigned sm;                  /* PTX_SM(major, minor) */
   unsigned max_warps_per_sm;    /* an enum ptx_resident_warps value */
};

/* The SMs of one family, in ascending order of sm. */
struct ptx_chip_family {
   const struct ptx_chip *chips;
   unsigned nchips;
};

#define PTX_CHIPS_COUNT(rows) (sizeof(rows) / sizeof((rows)[0]))

/* A list of families, the SMs of every family in the order of the list. */
struct ptx_chip_registry {
   const struct ptx_chip_family *const *families;
   unsigned nfamilies;
};

/* The families the tool ships with (chips/chips.c). */
extern const struct ptx_chip_registry ptx_chip_registry_default;

/* The chip of an SM, or NULL when the registry does not know it. */
const struct ptx_chip *
ptx_chip_find(const struct ptx_chip_registry *registry, unsigned sm);

/*
 * The index-th chip of the registry in listing order (family by family), or
 * NULL past the last one.
 */
const struct ptx_chip *
ptx_chip_at(const struct ptx_chip_registry *registry, unsigned index);

#endif
