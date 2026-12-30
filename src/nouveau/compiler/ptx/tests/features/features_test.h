/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features_test.h: what the files of the the feature test of libnvptx share.
 *
 * CloudBSD fork, Track #2426.
 */

#ifndef PTX_FEATURES_TEST_H
#define PTX_FEATURES_TEST_H

#include "ptx.h"
#include "ptx_nir.h"
#include "ptx_test_util.h"

#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "nir.h"
#include "nir_builder.h"
#include "nir_constant_expressions.h"
#include "util/macros.h"
#include "util/ralloc.h"

extern const char test_header[46];

/* ---- the evaluator ------------------------------------------------------ */

struct ev {
   uint32_t in[16]; /* the words of constant buffer 0 the NIR reads (the parameters start at word 8) */
   unsigned lane;
   const uint8_t *cdata; /* the constant data of the shader */
   unsigned csize;
   bool bad;
   /* The values computed so far: the NIR is a graph, not a tree. */
   const nir_def *key[1024];
   uint64_t val[1024];
   unsigned n;
   unsigned phi_then, phi_else; /* the branches a phi took: the short path of div64 and the long one */
   const nir_shader *shader; /* the shader the values are of: the model of the scratch reads its stores */
};

nir_shader *
lower_full(void *ctx, const char *body, const char *entry,
           struct ptx_nir_out *out, struct ptx_diag *diag);

void
refused(const char *name, const char *body, const char *entry, const char *msg);

/*
 * A refusal of a kernel of one instruction, with the registers the tests
 * use: a 64-bit address, a 32-bit value, a predicate, a float and a 64-bit
 * value.
 */
void
refused_insn(const char *name, const char *insn, const char *msg);

/* The same in a module that also names the target (".target sm_90"). */
void
refused_insn_on(const char *target, const char *name, const char *insn, const char *msg);

/* The same rows in a module that also names the target. */
void
refused_rows_on(const char *target, const char *const *rows, unsigned n);

/* The same for rows of whole kernels: "name<TAB>body<TAB>message", the wrap builds the kernel of a body. */
void
refused_kernel_rows(char *(*wrap)(void *ctx, const char *body), const char *const *rows, unsigned n);

/* One row of a table of refusals: the check, the instruction and the message. */
struct ptx_refusal {
   const char *name;
   const char *insn;
   const char *msg;
};

void
refused_table(const struct ptx_refusal *cases, unsigned n);

/* The same with rows of text "name<TAB>instruction<TAB>message". */
void
refused_rows(const char *const *rows, unsigned n);

nir_shader *
accepted(void *ctx, const char *name, const char *body, const char *entry);

nir_intrinsic_instr *
find_intr(nir_shader *shader, nir_intrinsic_op op, unsigned nth);

unsigned
count_intr(nir_shader *shader, nir_intrinsic_op op);

unsigned
count_functions(nir_shader *shader);

uint64_t
ev_def(struct ev *e, nir_def *d);

/*
 * The value a kernel stores to the address of its parameter, or false when
 * the kernel is refused or the value cannot be computed.
 */
bool
eval_stored(void *ctx, const char *body, const char *entry,
            struct ptx_diag *diag, uint64_t *value);

/* The same for a whole module: the text names its own version and targets. */
bool
eval_stored_text(void *ctx, const char *text, const char *entry,
                 struct ptx_diag *diag, uint64_t *value);

/* The value of a load of the scratch: the bytes the stores before it wrote (scratch_model.c). */
uint64_t
ev_scratch_load(struct ev *e, const nir_intrinsic_instr *load);

/* The folding of the constants and of the branches they decide (cpasync.c). */
void
fold_all(nir_shader *s);

/* True while a test models the unit of exp2 and log2 as one that flushes denormals (fixtures.c). */
extern bool ev_mufu_flushes;

/* The most failure diagnostics one test group prints. */
#define PTX_TEST_MAX_FAILURES 5

/*
 * One case of a feature test: build the kernel of the body, evaluate the
 * 32-bit value it stores, compare it with the reference and print a wrong one
 * (the first PTX_TEST_MAX_FAILURES of the group, counted in shown).  The body
 * belongs to the caller's context.  Returns true when the value is right.
 */
bool
eval_case(const char *body, const char *entry, uint64_t want,
          unsigned *shown, const char *what, ...);

/* The same for a 64-bit value: the whole of it is compared. */
bool
eval_case64(const char *body, const char *entry, uint64_t want,
            unsigned *shown, const char *what, ...);

uint32_t
f2u(float f);

float
u2f(uint32_t u);

/* The groups of checks: one function each, called by ptx_features_test.c. */
typedef void feature_group(void);

feature_group
   run_sync, run_bits_div, run_fma, run_calls, run_select_neg, run_dot,
   run_bitfield, run_counts, run_sqrt, run_cvt, run_wide, run_copysign,
   run_rcp, run_mem, run_constdata, run_moddata, run_localinit, run_joins, run_spills,
   run_ftzforms, run_vote, run_brx, run_video, run_half, run_minmax,
   run_matrix, run_trap, run_prototypes, run_vecmov, run_cluster, run_vecmem,
   run_absval, run_unordered, run_bf16, run_match, run_fence, run_nanosleep, run_forms, run_griddep, run_splitaddr, run_minmax3, run_f32x2, run_exp_log,
   run_cvt_pack, run_cvt_f8, run_cpasync, run_gates, run_sqrtrn, run_div64, run_dirf32, run_formcheck, run_recursion, run_recursion_safety, run_recursion_gen, run_paramwidth;

#endif
