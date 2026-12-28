/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/bf16.c: the NIR builder of libnvptx (CloudBSD fork): the conversions
 * to and from bf16 in integer arithmetic.
 *
 * NAK has no operation for f2bf and bf2f ("Unsupported ALU instruction:
 * f2bf" stopped the compile), so the builder makes them from the bits.  A
 * bf16 is the high half of an f32: the read is a shift, and the write is the
 * round to nearest even of the low half, with a NaN kept a NaN.
 *
 * cvt.rn.bf16.f64 must round once.  The round to f32 and the round to bf16
 * would round twice, and a value just above (or below) the midpoint of two
 * bf16 can land on the midpoint after the first.  The f64 goes to f32 with
 * the round to odd (the result has an odd last bit whenever it is not
 * exact), which keeps the information of the half bit and the sticky bits for
 * the second round: f32 has 24 bits and bf16 8, more than the two extra bits
 * the technique needs.
 */

#include "ptx_nir_insns.h"

#define BF16_SHIFT 16
#define F32_ABS_MASK 0x7fffffffu
#define F32_EXP_MASK 0x7f800000u
#define BF16_QUIET_BIT 0x0040u
#define BF16_ROUND_HALF 0x7fffu

/* The f32 whose high half is a bf16 (the low half is zero). */
nir_def *
ptx_nir_bf16_to_f32(nir_builder *b, nir_def *bf16)
{
   return nir_ishl_imm(b, nir_u2u32(b, bf16), BF16_SHIFT);
}

/* The bf16 nearest to an f32, ties to even; a NaN stays a quiet NaN. */
nir_def *
ptx_nir_f32_to_bf16(nir_builder *b, nir_def *f32)
{
   nir_def *high = nir_ushr_imm(b, f32, BF16_SHIFT);
   nir_def *lsb = nir_iand_imm(b, high, 1);
   nir_def *bias = nir_iadd_imm(b, lsb, BF16_ROUND_HALF);
   nir_def *rounded = nir_ushr_imm(b, nir_iadd(b, f32, bias), BF16_SHIFT);
   nir_def *is_nan = nir_ugt_imm(b, nir_iand_imm(b, f32, F32_ABS_MASK),
                                 F32_EXP_MASK);
   nir_def *quiet = nir_ior_imm(b, high, BF16_QUIET_BIT);

   return nir_u2u16(b, nir_bcsel(b, is_nan, quiet, rounded));
}

/* The bf16 nearest to an f64, rounded once. */
nir_def *
ptx_nir_f64_to_bf16(nir_builder *b, nir_def *f64)
{
   nir_def *near = nir_f2f32(b, f64);
   nir_def *back = nir_f2f64(b, near);
   nir_def *inexact = nir_fneu(b, back, f64);
   nir_def *is_even = nir_ieq_imm(b, nir_iand_imm(b, near, 1), 0);
   /* The magnitude went up: the odd neighbour is one step down, else up. */
   nir_def *went_up = nir_flt(b, nir_fabs(b, f64), nir_fabs(b, back));
   nir_def *odd = nir_bcsel(b, went_up, nir_iadd_imm(b, near, -1),
                            nir_iadd_imm(b, near, 1));
   nir_def *to_odd = nir_bcsel(b, nir_iand(b, inexact, is_even), odd, near);

   /* A NaN stays a NaN under the step of the odd neighbour: one round says so. */
   return ptx_nir_f32_to_bf16(b, to_odd);
}
