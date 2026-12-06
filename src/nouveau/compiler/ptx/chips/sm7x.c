/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * chips/sm7x.c: the SMs of the SM 7.x family that nvptx-compile knows
 * (CloudBSD fork, Track #2426).
 */

#include "ptx_chips.h"

static const struct ptx_chip ptx_chips_sm7x[] = {
   { .sm = PTX_SM(7, 0), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(7, 2), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(7, 5), .max_warps_per_sm = PTX_RESIDENT_WARPS_32 },
};

const struct ptx_chip_family ptx_chip_family_sm7x = {
   .chips = ptx_chips_sm7x,
   .nchips = PTX_CHIPS_COUNT(ptx_chips_sm7x),
};
