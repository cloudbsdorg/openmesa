/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ptx_nir_insns.h: the lowerings of the instruction gaps of #2433
 * (CloudBSD fork), the helpers they share.
 */

#ifndef PTX_NIR_INSNS_H
#define PTX_NIR_INSNS_H

#include "ptx_nir_private.h"

/* The mov with a vector on one side: pack and unpack, with the sink "_". */
bool
ptx_nir_lower_mov_vector(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

#endif
