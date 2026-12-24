/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ptx_nir_joins.h: the NIR builder of libnvptx (CloudBSD fork): the
 * slot map of the joins (joins.c).
 */

#ifndef PTX_NIR_JOINS_H_
#define PTX_NIR_JOINS_H_

#include <stdbool.h>
#include <stdint.h>

struct ptx_nir_ctx;
struct ptx_nir_spill_set;

/*
 * The map of the spaces of spilled values at the joins of the control flow
 * (joins.c): a copy of it, the join of a copy with the map now, and the map
 * set to a copy.  A slot on which two ways disagree holds a conflict.
 */
void
ptx_nir_spills_save(struct ptx_nir_ctx *ctx, struct ptx_nir_spill_set *out);

void
ptx_nir_spills_join(struct ptx_nir_ctx *ctx, struct ptx_nir_spill_set *into);

void
ptx_nir_spills_free(struct ptx_nir_spill_set *set);

void
ptx_nir_spills_restore(struct ptx_nir_ctx *ctx,
                       const struct ptx_nir_spill_set *from);

/* A store of a value whose space two ways gave differently: the slot holds a conflict. */
void
ptx_nir_spill_record_conflict(struct ptx_nir_ctx *ctx, const void *base,
                              uint64_t offset, unsigned bytes);

/* Does a slot hold a value whose space two ways gave differently? */
bool
ptx_nir_spill_conflicts(struct ptx_nir_ctx *ctx, const void *base,
                        uint64_t offset, unsigned bytes);

/* Forget the pointers spilled through the address based on a variable. */
void
ptx_nir_spill_forget(struct ptx_nir_ctx *ctx, const void *base);

#endif
