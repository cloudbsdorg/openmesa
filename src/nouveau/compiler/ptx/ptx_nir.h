/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir.h: libnvptx, the PTX front end of native CUDA (CloudBSD fork).
 *
 * The NIR builder: it turns the syntax tree of a PTX module into NIR.
 * This header is the whole public surface of the builder.
 */

#ifndef PTX_NIR_H
#define PTX_NIR_H

#include <stddef.h>

#include "nir.h"
#include "nir_builder.h"
#include "ptx.h"
#include "ptx_launch.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Build the NIR of a PTX module.
 *
 * The module is read into the shader of a compute stage: every function of
 * the module becomes a NIR function and the entry functions of the module
 * become the entry points of the shader.
 *
 * The builder lowers the module far enough that nir_validate passes: the
 * registers of a function are NIR variables of the mode
 * nir_var_function_temp, not SSA values yet, and the control flow graph of
 * a function is unstructured.  The pass that turns the registers into SSA
 * values (nir_lower_vars_to_ssa) needs a structured function.
 *
 * Everything the shader needs is allocated under mem_ctx.  On success the
 * shader is returned and diag is cleared; on failure NULL is returned and
 * diag holds the line, the column and the message of the first error.  diag
 * may be NULL, in which case the error is only reported by the NULL return.
 * The module may be NULL as well: the builder refuses it and returns NULL.
 */
struct nir_shader *
ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
           struct ptx_diag *diag);

/*
 * CloudBSD fork: the choices of a compiler.
 *
 * entry names the one kernel to build: the shader then holds that kernel and
 * its own objects alone, so its shared and local sizes are the kernel's.  It
 * is NULL to build every function of the module.  options is the options of
 * the shader of the back end that is to take it (nak_nir_options for NAK),
 * or NULL for the options of the builder.  The shader keeps the pointer.
 */
struct ptx_nir_out;

struct ptx_nir_params {
   const char *entry;
   const struct nir_shader_compiler_options *options;
   struct ptx_nir_out *out; /* what the build tells the caller, or NULL */
};

/*
 * What the build tells the caller about the kernel it built.  The static
 * shared memory of the kernel (shader->info.shared_size) is padded up to the
 * alignment of the "extern .shared" arrays of the module, which start right
 * after it: a launch adds its dynamic shared bytes to shared_size and the
 * arrays have them (ptx_launch.h).
 */
struct ptx_nir_out {
   bool dynamic_shared;            /* the kernel has "extern .shared" arrays */
   unsigned dynamic_shared_offset; /* where they start (= shared_size) */
   unsigned dynamic_shared_align;  /* their alignment, 1 when there are none */
};

struct nir_shader *
ptx_to_nir_ex(void *mem_ctx, const struct ptx_module *module,
              const struct ptx_nir_params *params, struct ptx_diag *diag);

/* The ABI of the constant buffer of a launch is in ptx_launch.h. */

/*
 * Does the builder have a lowering of this opcode?  The answer is about
 * the opcode, not about the form: a form of an opcode the builder lowers
 * may still be refused (a state space a load does not name, a type the
 * builder has no value for).
 */
bool
ptx_nir_op_lowered(const char *opcode);

/*
 * div.rn.f32 as NIR: the IEEE quotient of a and d (32-bit values), correctly
 * rounded to nearest even for every input, from fused multiply-adds and one
 * reciprocal.  The result is the bits of the quotient.  rcp makes the
 * reciprocal of a value in [1, 2) (the hardware approximation: any result
 * within a few ulps of 1/x gives the same quotient); NULL takes nir_frcp.
 * The builder uses it for div.rn.f32, and the test runs it with a reciprocal
 * that is exact, high and low.
 */
typedef nir_def *(*ptx_rcp_fn)(nir_builder *b, nir_def *x, void *data);

nir_def *
ptx_nir_div_rn_f32(nir_builder *b, nir_def *a, nir_def *d, ptx_rcp_fn rcp,
                   void *data);

/* The IEEE rounding modes of the PTX instructions that name one. */
enum ptx_nir_round {
   PTX_NIR_ROUND_RN, /* to nearest, ties to even */
   PTX_NIR_ROUND_RZ, /* toward zero */
   PTX_NIR_ROUND_RM, /* toward minus infinity */
   PTX_NIR_ROUND_RP, /* toward plus infinity */
};

/*
 * The approximation of the square root of x that sqrt starts from (x is a
 * normal positive float): the result is any value within a few ulps, even up to
 * 2^-16 (f32) or 2^-24 (f64), of the root; the rounded root does not depend
 * on it inside that bound (the hardware's is far closer).
 */
typedef nir_def *(*ptx_sqrt_fn)(nir_builder *b, nir_def *x, void *data);

/*
 * sqrt as NIR: the IEEE square root of x (the bits of an f32 or f64, as
 * bits says), correctly rounded as rnd says, for every input: zeros,
 * denormals, infinities and NaN included.  A negative operand gives NaN.
 * approx makes the first approximation of the root; NULL takes nir_fsqrt.
 * The builder uses it for sqrt.rn, .rz, .rm and .rp, and the test runs it
 * with an approximation that is exact, high and low.
 */
nir_def *
ptx_nir_sqrt(nir_builder *b, nir_def *x, unsigned bits, enum ptx_nir_round rnd,
             ptx_sqrt_fn approx, void *data);

/*
 * Lower the NIR of the builder so that NAK can take it: the memory spaces
 * become explicit memory operations (global, shared, scratch and constant
 * buffer reads), the control flow is structured, the registers are SSA
 * values and the launch system values come from the constant buffer.  The
 * shader holds one kernel at the end (build it with ptx_nir_params.entry).
 * shared_size and scratch_size of the shader are set to the bytes the
 * kernel takes.
 *
 * module is the module the shader was built from; the lowering needs it
 * for the line of the kernel its diagnostics are about, because the NIR
 * does not carry the line of the statement it came from.  It may be NULL.
 *
 * Returns true; on failure returns false and fills diag (the line of the
 * statement the error is about, the column 1, and a message): a store to
 * the parameter space, parameters beyond PTX_CBUF_MAX_PARAM_BYTES, a shader
 * of more or less than one kernel.
 */
bool ptx_nir_lower(struct nir_shader *shader, const struct ptx_module *module,
                   struct ptx_diag *diag);

/* Build one kernel of a module and lower it: ptx_to_nir_ex, ptx_nir_lower.
 * out may be NULL. */
struct nir_shader *
ptx_to_nak_nir(void *mem_ctx, const struct ptx_module *module,
               const char *entry,
               const struct nir_shader_compiler_options *options,
               struct ptx_nir_out *out, struct ptx_diag *diag);

/*
 * Link a module against our libdevice (a PTX module): the functions its
 * calls reach, and the declarations they name, are copied into it, so the
 * callgraph inlines them.
 */
bool
ptx_nir_link_module(void *mem_ctx, struct ptx_module *m,
                    const struct ptx_module *lib, struct ptx_diag *diag);

/*
 * The calls of a module that neither it nor the libdevice defines, in the
 * order they are read.
 */
const char **
ptx_nir_unresolved_calls(void *mem_ctx, const struct ptx_module *m,
                         const struct ptx_module *lib, unsigned *count);

#ifdef __cplusplus
}
#endif

#endif
