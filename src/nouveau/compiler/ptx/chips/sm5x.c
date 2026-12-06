/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * chips/sm5x.c: the SMs of the SM 5.x family that nvptx-compile knows
 * (CloudBSD fork, Track #2426).
 */

#include "ptx_chips.h"

static const struct ptx_chip ptx_chips_sm5x[] = {
   { .sm = PTX_SM(5, 0), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(5, 2), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(5, 3), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
};

const struct ptx_chip_family ptx_chip_family_sm5x = {
   .chips = ptx_chips_sm5x,
   .nchips = PTX_CHIPS_COUNT(ptx_chips_sm5x),
};
