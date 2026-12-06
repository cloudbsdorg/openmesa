/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_chips_fixture.h: a made-up SM family for the registry test (CloudBSD
 * fork).  No real SM is involved: the family registers through the same
 * mechanism as the real ones (a struct ptx_chip_family in a
 * struct ptx_chip_registry), and the test shows that it is found without a
 * line of any real family file.
 */

#ifndef PTX_CHIPS_FIXTURE_H
#define PTX_CHIPS_FIXTURE_H

#include "chips/ptx_chips.h"

/* The made-up SMs: no real GPU has them. */
#define PTX_FIXTURE_SM_FIRST PTX_SM(98, 1)
#define PTX_FIXTURE_SM_SECOND PTX_SM(98, 2)

/* A family of two made-up SMs. */
extern const struct ptx_chip_family ptx_chip_family_fixture;

/* A family with no SM at all. */
extern const struct ptx_chip_family ptx_chip_family_fixture_empty;

/* The real SM that the shadow family repeats: it is in the real sm12x family. */
#define PTX_FIXTURE_SM_SHADOWED PTX_SM(12, 1)

/* A family that names that SM with another warp count. */
extern const struct ptx_chip_family ptx_chip_family_fixture_shadow;

/* The warp count the shadow row gives SM 12.1, which is not the real one. */
#define PTX_FIXTURE_SHADOW_WARPS PTX_RESIDENT_WARPS_32

#endif
