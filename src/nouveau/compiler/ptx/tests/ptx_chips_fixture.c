/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_chips_fixture.c: the made-up SM families of the registry test
 * (CloudBSD fork); see ptx_chips_fixture.h.
 */

#include "ptx_chips_fixture.h"

static const struct ptx_chip ptx_chips_fixture[] = {
   { .sm = PTX_FIXTURE_SM_FIRST, .max_warps_per_sm = PTX_RESIDENT_WARPS_48 },
   { .sm = PTX_FIXTURE_SM_SECOND, .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
};

const struct ptx_chip_family ptx_chip_family_fixture = {
   .chips = ptx_chips_fixture,
   .nchips = PTX_CHIPS_COUNT(ptx_chips_fixture),
};

const struct ptx_chip_family ptx_chip_family_fixture_empty = {
   .chips = NULL,
   .nchips = 0,
};

static const struct ptx_chip ptx_chips_fixture_shadow[] = {
   { .sm = PTX_FIXTURE_SM_SHADOWED, .max_warps_per_sm = PTX_FIXTURE_SHADOW_WARPS },
};

const struct ptx_chip_family ptx_chip_family_fixture_shadow = {
   .chips = ptx_chips_fixture_shadow,
   .nchips = PTX_CHIPS_COUNT(ptx_chips_fixture_shadow),
};
