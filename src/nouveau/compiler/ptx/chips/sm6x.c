/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * chips/sm6x.c: the SMs of the SM 6.x family that nvptx-compile knows
 * (CloudBSD fork, Track #2426).
 */

#include "ptx_chips.h"

static const struct ptx_chip ptx_chips_sm6x[] = {
   { .sm = PTX_SM(6, 0), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(6, 1), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
   { .sm = PTX_SM(6, 2), .max_warps_per_sm = PTX_RESIDENT_WARPS_64 },
};

const struct ptx_chip_family ptx_chip_family_sm6x = {
   .chips = ptx_chips_sm6x,
   .nchips = PTX_CHIPS_COUNT(ptx_chips_sm6x),
};
