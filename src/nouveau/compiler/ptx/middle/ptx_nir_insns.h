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

/*
 * May the register hold the result of an instruction?  The rule is the one
 * the operands follow (middle/operand.c): a register of an untyped bit type
 * (.b8, .b16, .b32, .b64) holds a value of any kind of that width, a
 * register of a float type holds a float and nothing else, and a register of
 * an integer type holds an integer.  The result of an instruction of an
 * untyped type (prmt, whose type is .b32) may go into a register of any
 * type of that width; the result of an instruction of an integer type (clz,
 * popc and bfind, whose count is .u32) needs a register of an integer type.
 * The width of the register is not checked here: the result takes the width
 * of the register it goes into.
 */
static inline bool
ptx_nir_reg_takes_result(const struct ptx_nir_reg *reg,
                         const struct ptx_nir_ty *result)
{
   switch (result->type) {
   case PTX_TYPE_B8:
   case PTX_TYPE_B16:
   case PTX_TYPE_B32:
   case PTX_TYPE_B64:
      return true;
   default:
      break;
   }

   switch (reg->type) {
   case PTX_TYPE_B8:
   case PTX_TYPE_B16:
   case PTX_TYPE_B32:
   case PTX_TYPE_B64:
      return true;
   default:
      return reg->ty.is_float == result->is_float;
   }
}

/*
 * The same rule for the destination of an instruction, with the diagnostic
 * the refusal needs: the destination and its type, the instruction, and the
 * type of the result it writes.
 */
static inline bool
ptx_nir_dest_takes_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                          const struct ptx_nir_reg *reg,
                          const struct ptx_nir_ty *result)
{
   if (ptx_nir_reg_takes_result(reg, result))
      return true;

   ptx_nir_fail(ctx, insn->line, "the destination %s is a %s: the instruction %s "
                 "writes a %s: declare it an integer register",
                 insn->operands[0].name, ptx_type_name(reg->type),
                 insn->opcode, ptx_type_name(result->type));
   return false;
}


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

/* cp.async and its group instructions (cpasync.c); the mask of the bytes src-size covers in a word. */
bool
ptx_nir_lower_cp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

nir_def *
ptx_nir_cp_zfill_mask(nir_builder *b, nir_def *src_size, unsigned word);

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

/* copysign: the sign of one float on the value of another (copysign.c). */
bool
ptx_nir_lower_copysign(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* The value of a special register such as "%tid.x" (special.c). */
nir_def *
ptx_nir_sreg_value(struct ptx_nir_ctx *ctx, const char *name, unsigned line);

/* The memory semantic of an access: ld.acquire.SCOPE and st.release.SCOPE. */
struct ptx_nir_access_sem {
   bool acquire, release, have_scope;
   mesa_scope scope;
};

/* .shared::cluster: the window of a cluster of one block, from sm_90 (memsem.c). */
bool
ptx_nir_cluster_space_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_parse_access_sem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                         struct ptx_nir_access_sem *a);

/* The half-precision forms of arithmetic: refused, or built by their own lowering; the plain forms go on. */
enum arith_form {
   ARITH_FORM_PLAIN,
   ARITH_FORM_DONE,
   ARITH_FORM_FAILED,
};

enum arith_form
ptx_nir_lower_half_forms(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, struct ptx_nir_ty *ty);

/* CloudBSD fork: is the form named in CUDA_NATIVE_PTX_UNVERIFIED (a comma list; see util.c)? */
bool
ptx_nir_unverified(const char *name);

/* An access with no state space through a pointer of no known origin took the global space: count the instruction (assumed.c). */
void ptx_nir_note_assumed_global(const struct ptx_insn *insn);

/* The number of bar.warp.sync of the shader that are not provably executed with the whole warp together (warpdiv.c). */
unsigned ptx_nir_divergent_warp_syncs(nir_shader *shader);

/* Is this shared object of the module left out of the layout of the kernel being built, because the kernel and its callees do not mention it (shared_refs.c)? */
bool ptx_nir_decl_unused_by_kernel(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_decl *decl);

#endif
