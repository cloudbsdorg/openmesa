/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * chips/sm8x.c: the SMs of the SM 8.x family that nvptx-compile knows
 * (CloudBSD fork, Track #2426).
 */

#include "ptx_chips.h"

static const struct ptx_chip ptx_chips_sm8x[] = {
   { .sm = PTX_SM(8, 0), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(8, 6), .max_warps_per_sm = PTX_RESIDENT_WARPS_48 },
   { .sm = PTX_SM(8, 7), .max_warps_per_sm = PTX_RESIDENT_WARPS_48 },
   { .sm = PTX_SM(8, 9), .max_warps_per_sm = PTX_RESIDENT_WARPS_48 },
};

const struct ptx_chip_family ptx_chip_family_sm8x = {
   .chips = ptx_chips_sm8x,
   .nchips = PTX_CHIPS_COUNT(ptx_chips_sm8x),
};
