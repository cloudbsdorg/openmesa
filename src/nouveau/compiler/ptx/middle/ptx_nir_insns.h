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

/*
 * The cluster of one block (cluster.c): barrier.cluster, mapa and
 * getctarank, with the cluster registers of operand.c.
 */
bool
ptx_nir_lower_barrier_cluster(struct ptx_nir_ctx *ctx,
                              const struct ptx_insn *insn);

bool
ptx_nir_lower_mapa(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_getctarank(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/*
 * The .v2 and .v4 forms of ld and st (memvec.c), and the helpers of mem.c
 * they share: the map of the spaces of spilled values and the value a store
 * writes.
 */
unsigned
ptx_nir_vector_width(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                     bool *ok);

bool
ptx_nir_check_vector_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                          const struct ptx_operand *vec,
                          const struct ptx_nir_ty *ty, unsigned n);

bool
ptx_nir_lower_load_vec(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                       enum ptx_nir_space space, nir_def *addr,
                       const void *base, uint64_t offset,
                       const struct ptx_nir_ty *ty, unsigned n);

bool
ptx_nir_lower_store_vec(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                        enum ptx_nir_space space, nir_def *addr,
                        const void *base, uint64_t offset,
                        const struct ptx_nir_ty *ty, unsigned n);

void
ptx_nir_spill_record(struct ptx_nir_ctx *ctx, const void *base,
                     uint64_t offset, unsigned bytes,
                     enum ptx_nir_space space);

enum ptx_nir_space
ptx_nir_spill_lookup(struct ptx_nir_ctx *ctx, const void *base,
                     uint64_t offset, unsigned bytes);

nir_def *
ptx_nir_store_value(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    const struct ptx_operand *op, const struct ptx_nir_ty *ty);

/* The dereference of an address as a vector of ncomp elements (ncomp 1: scalar). */
nir_deref_instr *
ptx_nir_deref_of_address_vec(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
                             nir_def *addr, const struct ptx_nir_ty *ty,
                             unsigned ncomp);

/* abs: the absolute value of an integer or a float (abs.c). */
bool
ptx_nir_lower_abs(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/*
 * The conversions to and from bf16 in integer arithmetic (bf16.c): NAK has
 * no f2bf and no bf2f.
 */
nir_def *
ptx_nir_bf16_to_f32(nir_builder *b, nir_def *bf16);

nir_def *
ptx_nir_f32_to_bf16(nir_builder *b, nir_def *f32);

nir_def *
ptx_nir_f64_to_bf16(nir_builder *b, nir_def *f64);

/* match.any.sync and match.all.sync (match.c). */
bool
ptx_nir_lower_match(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* nanosleep.u32 (nanosleep.c). */
bool
ptx_nir_lower_nanosleep(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/*
 * The flush of the denormals of a float of a type (given as bits), each to
 * the zero of its sign; f32, f16 and the two halves of f16x2 have the form.
 */
nir_def *
ptx_nir_flush_denormal(struct ptx_nir_ctx *ctx, nir_def *x,
                       const struct ptx_nir_ty *ty);

bool
ptx_nir_has_ftz_form(const struct ptx_nir_ty *ty);

/*
 * The bits of the floats the flush, abs and neg work on: the sign, the
 * magnitude and the smallest normal magnitude of an f16 and of an f32, and the
 * same of the two halves of an f16x2.
 */
#define PTX_NIR_F16_SIGN 0x8000u
#define PTX_NIR_F16_MAGNITUDE 0x7fffu
#define PTX_NIR_F16_MIN_NORMAL 0x0400u
#define PTX_NIR_F32_SIGN 0x80000000u
#define PTX_NIR_F32_MAGNITUDE 0x7fffffffu
#define PTX_NIR_F32_MIN_NORMAL 0x00800000u
#define PTX_NIR_F16X2_SIGNS (PTX_NIR_F16_SIGN * 0x10001u)
#define PTX_NIR_F16X2_MAGNITUDES (PTX_NIR_F16_MAGNITUDE * 0x10001u)

/* The arithmetic table: the result of one operation (arith.c). */
nir_def *
ptx_nir_arith_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
                     const struct ptx_nir_ty *ty, bool hi, nir_def *a,
                     nir_def *b, nir_def *c);

/* The float forms of the arithmetic (float_arith.c). */
bool
ptx_nir_check_minmax_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                          const struct ptx_nir_ty *ty);

nir_def *
ptx_nir_div_f32(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                nir_def *a, nir_def *b);

bool
ptx_nir_check_fmad_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                        const struct ptx_nir_ty *ty);

nir_def *
ptx_nir_mad_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   const struct ptx_nir_op *op, const struct ptx_nir_ty *ty,
                   const struct ptx_nir_ty *dst_ty, nir_def *a, nir_def *b,
                   nir_def *c);

bool
ptx_nir_lower_mul_f16x2(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                        const struct ptx_nir_ty *ty);

/* The value of a special register such as "%tid.x" (special.c). */
nir_def *
ptx_nir_sreg_value(struct ptx_nir_ctx *ctx, const char *name, unsigned line);

#endif
