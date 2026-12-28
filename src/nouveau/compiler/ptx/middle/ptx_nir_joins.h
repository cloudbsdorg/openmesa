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
struct ptx_nir_flat;
struct ptx_insn;
struct ptx_nir_reg;

/*
 * The registers that are live at the labels of a function (live.c): a
 * register is live at a label when some way from the label reads it before
 * it is surely written.  Returns the rounds the solution took (no more than
 * the blocks, or one when there are none; the blocks go to *blocks unless it
 * is NULL), or 0 when the function is not analysed (a target that is not
 * known): every register is then live everywhere.
 */
unsigned
ptx_nir_live(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat,
             unsigned *blocks);

/* The selp of two addresses and the accesses through its result (splitaddr.c). */
void
ptx_nir_find_split_regs(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat);
void
ptx_nir_split_note(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);
void
ptx_nir_split_forget(struct ptx_nir_ctx *ctx);
bool
ptx_nir_split_access(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool *handled,
                     bool (*lower)(struct ptx_nir_ctx *, const struct ptx_insn *));

/* Which registers of the function are used as an address (addruse.c); nregs is their number. */
void
ptx_nir_mark_address_use(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat,
                         unsigned nregs);

bool
ptx_nir_live_at(struct ptx_nir_ctx *ctx, const char *label,
                const struct ptx_nir_reg *reg);

/*
 * The name of a register the instruction reads that a label forgot (it is
 * not live there) and that nothing has written since, or NULL.  It reads the
 * operands as the analysis does.
 */
const char *
ptx_nir_forgotten_read(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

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
