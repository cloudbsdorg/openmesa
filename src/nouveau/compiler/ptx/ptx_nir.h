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

/* One .global object of the module data region (ptx_launch.h). */
struct ptx_nir_modvar {
   const char *name;
   uint64_t offset;      /* in the module data region */
   uint64_t size;
   unsigned align;
   const uint8_t *init;  /* size bytes, or NULL when the object holds zeros */
};

/*
 * An address inside the values of a .global object: the 8 bytes at `at` of
 * the object `var` (an index of the modvars) hold the offset of another
 * object in the region, and the launch adds the base of the region to them
 * when it fills the region.
 */
struct ptx_nir_modreloc {
   unsigned var;
   uint64_t at;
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
   unsigned const_bytes;           /* the constant data (ptx_launch.h) */

   /*
    * The module data region (ptx_launch.h): every .global object of the
    * module, in the order of their offsets.  The pointers are owned by the
    * memory context of the build.
    */
   const struct ptx_nir_modvar *modvars;
   unsigned nmodvars;
   const struct ptx_nir_modreloc *modrelocs;
   unsigned nmodrelocs;
   uint64_t module_bytes;
   unsigned module_align;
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

/*
 * sqrt.rn.f32 as NIR (middle/sqrtrn.c): the square root of x (the bits of an f32),
 * correctly rounded to nearest even for every input.  rsq is the approximation of
 * 1/sqrt of a value in [1, 4) (the unit of the hardware); NULL takes nir_frsq.
 */
nir_def *
ptx_nir_sqrt_rn_f32(nir_builder *b, nir_def *x, ptx_rcp_fn rsq, void *data);

/*
 * How many copies of one function may be built one inside the other (a recursion): a call that would be one more is the
 * mark of a recursion that the arguments have not ended (middle/recursion.c), and a mark left after the constants are
 * folded makes the kernel refused.
 */
#define PTX_NIR_RECURSION_INSTANCES 3

/* The call of a mark that is left: its line, the function it is in and the function it calls. */
struct ptx_nir_mark_left {
   bool unconditional; /* nothing the program computes at run time stands between the entry and the mark */
   unsigned line;
   const char *caller;
   const char *callee;
};

bool
ptx_nir_recursion_mark_left(nir_shader *shader, const struct ptx_module *module, struct ptx_nir_mark_left *left);

/* The approximation of the reciprocal that NIR has (nir_frcp), for a callback. */
nir_def *
ptx_nir_default_rcp(nir_builder *b, nir_def *x, void *data);

/*
 * rcp.rn.f64 as NIR: the reciprocal of x (the bits of an f64), correctly
 * rounded to nearest even for every input.  rcp is the approximation of the
 * reciprocal of a value in [1, 2); NULL takes nir_frcp.
 */
nir_def *
ptx_nir_rcp_rn_f64(nir_builder *b, nir_def *x, ptx_rcp_fn rcp, void *data);

/* The pieces of the f64 sequences (middle/rcp64.c): a positive finite or zero value as a mantissa in [1, 2) and an exponent (a denormal is
 * scaled by 2^54 first, which is exact), and the correctly rounded reciprocal of a mantissa. */
struct ptx_nir_f64_parts {
   nir_def *mant; /* the double in [1, 2) */
   nir_def *ea;   /* the unbiased exponent, as a 32-bit integer */
};

struct ptx_nir_f64_parts
ptx_nir_f64_split(nir_builder *b, nir_def *a);

nir_def *
ptx_nir_rcp_mantissa_f64(nir_builder *b, nir_def *m, ptx_rcp_fn rcp, void *data);

/* The four roundings of the ISA (the floating point ones). */
enum ptx_round {
   PTX_ROUND_RN,
   PTX_ROUND_RZ,
   PTX_ROUND_RM,
   PTX_ROUND_RP,
};

/*
 * The two paths of div, rcp and sqrt of f64 (middle/fast64.c).  An operand whose exponent lies well inside the range of the normal
 * numbers (ptx_nir_f64_window: 2^-480 to 2^480) and whose result then lies inside it too needs no scaling of denormals, no special case
 * and no correctly rounded reciprocal: the short path.  Every other operand takes the long path, behind a branch on the exponent, so
 * that only the lanes that need it run it.  Both give the same bits.  The compiler always builds both; nothing in the
 * environment changes that.  A test or measurement program can build one path alone with ptx_nir_test_force_f64_path (a value that is not in
 * the window is wrong on the short path alone), and puts the choice back to both paths after it.
 */
/* The half range of the window: the exponents of 2^-N to 2^N (the test reads this line to put its cases on the edges). */
#define PTX_F64_WINDOW_HALF_RANGE 480

enum ptx_f64_path {
   PTX_F64_PATH_BOTH,
   PTX_F64_PATH_SHORT,
   PTX_F64_PATH_LONG,
};

enum ptx_f64_path
ptx_nir_f64_path(void);

/* The seam of the test programs: build one path alone, or both (PTX_F64_PATH_BOTH, the default).  Not used by the compiler itself. */
void
ptx_nir_test_force_f64_path(enum ptx_f64_path path);

/* The two arms of a branch on the window (middle/fast64.c): straight-line code that builds the result of one path. */
typedef nir_def *(*ptx_f64_arm)(nir_builder *b, const void *args);

nir_def *
ptx_nir_f64_branch(nir_builder *b, nir_def *cond, ptx_f64_arm short_arm, ptx_f64_arm long_arm, const void *args);

/* Whether the high word of a double (the sign cleared for a quotient, a negative root is outside) has an exponent in the window. */
nir_def *
ptx_nir_f64_window(nir_builder *b, nir_def *hi);

/* The approximations of the short path: the reciprocal of a value in [1, 2) and the inverse root of a value in [1, 4), from single precision. */
nir_def *
ptx_nir_short_rcp(nir_builder *b, nir_def *x, void *data);

nir_def *
ptx_nir_short_rsq(nir_builder *b, nir_def *x, void *data);

/*
 * div.rnd.f64 as NIR (middle/div64.c): the IEEE quotient of a and d (the bits of f64 values) rounded as the mode says, for every input:
 * the denormals, the zeros, the infinities and the NaN included.  rcp is the approximation of the reciprocal of a value in [1, 2); NULL
 * takes nir_frcp.  rcp.rnd.f64 of the modes other than .rn is div.rnd.f64 of 1.0.
 */
nir_def *
ptx_nir_div_f64(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, ptx_rcp_fn rcp, void *data);

/* The short path of the quotient (middle/fast64.c): a and d inside the window, the result as bits; nothing else is checked. */
nir_def *
ptx_nir_div_f64_short(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, ptx_rcp_fn rcp, void *data);

/*
 * div, rcp and sqrt of f32 rounded as the mode says (middle/dirf32.c): .rz, .rm and .rp (the result to nearest, moved by the sign of an
 * exact remainder computed in f64).  The operands and the results are the bits of f32 values; ftz flushes denormals before and after.
 */
nir_def *
ptx_nir_div_f32_directed(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, bool ftz);

nir_def *
ptx_nir_rcp_f32_directed(nir_builder *b, nir_def *x, enum ptx_round mode, bool ftz);

nir_def *
ptx_nir_sqrt_f32_directed(nir_builder *b, nir_def *x, enum ptx_round mode, bool ftz);

/* Whether a mode rounds the magnitude of a result of this sign up (away from zero) or down (toward it); .rn does neither. */
void
ptx_nir_round_dirs(nir_builder *b, enum ptx_round mode, nir_def *neg, nir_def **up, nir_def **down);

/*
 * sqrt.rnd.f64 as NIR (middle/sqrt64.c): the square root of x (the bits of an f64) rounded as the mode says.  rsq is the approximation of
 * 1/sqrt of a value in [1, 4); NULL takes nir_frsq.
 */
nir_def *
ptx_nir_sqrt_f64(nir_builder *b, nir_def *x, enum ptx_round mode, ptx_rcp_fn rsq, void *data);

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

/* The first device with the trap: NAK encodes BPT.TRAP from SM 7.0. */
#define PTX_NIR_DEVICE_SM_TRAP 70

/* The number of instructions whose pointer has no known space and that took the global space (assumed.c), for the warning of the compiler. */
unsigned ptx_nir_assumed_global_count(void);
/* Start the count again for the next compile: the set is process-wide and not for concurrent compiles. */
void ptx_nir_assumed_global_reset(void);

/* The deepest chain of calls the link follows. */
#define PTX_NIR_LINK_MAX_DEPTH 64

/*
 * The calls of a module that neither it nor the libdevice defines, in the
 * order they are read.  *cut is set when a chain of calls was deeper than
 * PTX_NIR_LINK_MAX_DEPTH: the list is then not complete.
 */
const char **
ptx_nir_unresolved_calls(void *mem_ctx, const struct ptx_module *m,
                         const struct ptx_module *lib, unsigned *count,
                         bool *cut);

/*
 * The forms whose first target is in the one table of middle/forms.c: a form
 * a generation lacks is refused with the form and the first target, never
 * handed to an encoder that asserts it.
 */
enum ptx_nir_isa_form {
   PTX_NIR_ISA_FORM_MMA_F16_K16,
   PTX_NIR_ISA_FORM_MMA_S8_K32,
   PTX_NIR_ISA_FORM_LDMATRIX,
   PTX_NIR_ISA_FORM_CP_ASYNC,
   PTX_NIR_ISA_FORM_GRIDDEPCONTROL,
   PTX_NIR_ISA_FORM_MATCH_SYNC,
   PTX_NIR_ISA_FORM_REDUX_SYNC,
   PTX_NIR_ISA_FORM_DP4A,
   PTX_NIR_ISA_FORM_FENCE,
   PTX_NIR_ISA_FORM_MUL_F16,
   PTX_NIR_ISA_FORM_COUNT
};

/* The first target of a form, and the section of the ISA that says so. */
unsigned
ptx_nir_isa_form_first_sm(enum ptx_nir_isa_form form);

const char *
ptx_nir_isa_form_source(enum ptx_nir_isa_form form);

#ifdef __cplusplus
}
#endif

#endif
