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

/* One instruction of the tests and the words of the reason it is refused. */
struct ptx_insn_refusal {
   const char *insn;
   const char *msg;
};

/* Each instruction of the list is refused with its reason, named by itself. */
void
refused_insns(const struct ptx_insn_refusal *r, unsigned n);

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

/* The value of one component of a def (evmem.c reads a vector load with it). */
uint64_t
ev_def_component(struct ev *e, nir_def *d, unsigned comp);

/*
 * The memory the evaluator reads (evmem.c): one image of bytes.  A global
 * address is EV_GLOBAL_BASE plus an index of the image, the kernel's first
 * parameter is EV_GLOBAL_BASE, and a shared or a scratch offset is an index
 * of the image.
 */
#define EV_GLOBAL_BASE 0x10000u

/* A 32-bit word of a parameter other than the first reads this plus its offset. */
#define EV_PARAM_BASE 0xa0000000u

void
ev_mem_set(const uint8_t *bytes, unsigned n);

/* The load a memory intrinsic makes of the component, or false. */
bool
ev_mem_intrinsic(struct ev *e, nir_intrinsic_instr *i, unsigned comp,
                 uint64_t *val);

/* The warp the evaluator runs, one lane at a time (evwarp.c). */
#define EV_WARP_LANES 32

/* The lane that the next evaluation runs as (0 by default). */
void
ev_set_lane(unsigned lane);

unsigned
ev_get_lane(void);

/* The value of the def in another lane of the warp. */
uint64_t
ev_lane(struct ev *e, nir_def *d, unsigned lane);

/* The warp intrinsic the lane of a test decides, or false. */
bool
ev_warp_intrinsic(struct ev *e, nir_intrinsic_instr *i, uint64_t *val);

/* What eval_store_vec found: the address, the elements and the write mask. */
struct ev_store {
   uint64_t addr;
   uint64_t vals[NIR_MAX_VEC_COMPONENTS];
   unsigned ncomp;
   unsigned mask;
   unsigned align_mul;
};

/*
 * The nth store of the kind a kernel makes, evaluated; false when the kernel
 * is refused or the store is not there.
 */
bool
eval_store_vec(void *ctx, const char *body, const char *entry,
               nir_intrinsic_op op, unsigned nth, struct ptx_diag *diag,
               struct ev_store *out);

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
run_vec(void);

void
run_vecred(void);

void
run_bits(void);

void
run_warp(void);

#endif
