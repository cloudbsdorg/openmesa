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
   uint32_t in[8]; /* the words of constant buffer 0 the NIR reads */
   unsigned lane;
   bool bad;
   /* The values computed so far: the NIR is a graph, not a tree. */
   const nir_def *key[1024];
   uint64_t val[1024];
   unsigned n;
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

/* One row of a table of refusals: the check, the instruction and the message. */
struct ptx_refusal {
   const char *name;
   const char *insn;
   const char *msg;
};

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

/* ---- the math forms (mathutil.c) ---------------------------------------- */

/* The width of a register that holds a 64-bit value. */
#define MATH_WIDE 64

/* The tally of a group of cases: how many, how many wrong, how many shown. */
struct tally {
   unsigned n, bad, shown;
};

void
tally_fail(struct tally *t, const char *fmt, ...);

/*
 * Run the one instruction "<opcode> d, a[, b];" in a kernel whose registers
 * have the given widths (32 or MATH_WIDE) and read the value it stores.  The
 * operands are the bits a and b.  False when the kernel is refused or cannot
 * be computed; the reason goes to why.
 */
struct math_op {
   const char *opcode;
   unsigned in_bits, out_bits; /* 32 or MATH_WIDE */
   unsigned nargs;             /* 1 or 2 */
};

bool
eval_op(const struct math_op *op, uint64_t a, uint64_t b, uint64_t *out,
        char *why, size_t why_len);

/*
 * The refusals of a group: each row is "instruction|message the diagnostic
 * holds"; the instruction uses the registers of refused_insn.
 */
void
refuse_rows(const char *what, const char *const *rows, unsigned nrows);

/* The same for text of several instructions that use %r1 %r2 %q1 %q2 %p1 and write %r3 or %q3. */
bool
eval_insns(const char *insns, unsigned in_bits, unsigned out_bits, uint64_t a,
           uint64_t b, uint64_t *out, char *why, size_t why_len);

double
f32_to_double(uint32_t bits);

double
f64_to_double(uint64_t bits);

uint64_t
double_to_f64(double d);

/* The next value of a fixed-seed generator: the same cases on every run. */
uint64_t
lcg_next(uint64_t *state);

uint32_t
f2u(float f);

float
u2f(uint32_t u);

void
run_sync(void);

void
run_bits_div(void);

void
run_fma(void);

void
run_calls(void);

void
run_select_neg(void);

void
run_dot(void);

void
run_bitfield(void);

void
run_rcp(void);

void
run_mem(void);

void
run_vote(void);

void
run_brx(void);

void
run_video(void);

void
run_half(void);

void
run_minmax(void);

void
run_matrix(void);

void
run_trap(void);

void
run_bitops(void);

void
run_sqrt(void);

void
run_fmath(void);

#endif
