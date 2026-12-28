/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */


/*
 * ptx_slot_oracle.h: what the files of the oracle of the frame memory share
 * (the model of the bytes, the programs, the analysis driver and the main).
 */

#ifndef PTX_SLOT_ORACLE_H
#define PTX_SLOT_ORACLE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ptx.h"
#include "ptx_test_util.h"

#include "ptx_nir_private.h"

#include "util/hash_table.h"
#include "util/ralloc.h"

/* The frame: sixteen bytes. */
#define FRAME_BYTES 16

/* The address of the shared object X: eight bytes. */
#define ADDR_BYTES 8

/* The largest number of stores before the load. */
#define MAX_STORES 3

/* The depth of the enumeration when the environment does not set one. */
#define DEFAULT_DEPTH 2

/*
 * What a byte of the frame may hold, over all the runs of a program: plain
 * data, or byte k of the address of X.  The bits of a mask are the values the
 * byte may take; the mask of a byte that may be data and byte 3 of the
 * address holds both.
 */
#define BYTE_DATA 0x0001u
#define BYTE_ADDR(k) (0x0002u << (k))
#define BYTE_ANY_ADDR 0x01feu

/* The operations of a program. */
enum op_kind {
   OP_STORE,
   OP_LOAD,
};

/* How the address of an access is known. */
enum op_addr {
   OP_EXACT,    /* the offset is known */
   OP_IN_FRAME, /* an address inside the frame, at an unknown offset */
   OP_LOST,     /* an address that is lost: the value went anywhere */
};

/* One operation of a program. */
struct op {
   enum op_kind kind;
   enum op_addr how;
   unsigned bytes;   /* the width of the access: 1, 2, 4 or 8 */
   int offset;       /* the offset in the frame, when it is known */
   bool is_addr;     /* the value stored: the address of X, or plain data */
   struct ptx_operand base; /* the base of the address the analysis sees */
   struct ptx_insn insn;    /* the instruction the analysis sees */
};

/* The state the analysis keeps, and the module it works on. */
struct oracle {
   void *mem_ctx;
   struct ptx_nir_ctx ctx;
   struct ptx_nir_kstate ks;
   struct ptx_nir_symbol frame;  /* the frame: a local object */
   struct ptx_nir_symbol shared; /* the object X: a shared object */
   struct ptx_nir_scope *scope;
   struct hash_table *regs;
   struct ptx_nir_reg *value; /* the register a store takes its value from */
};

/* The operations of the programs the oracle walks: the stores they are made of
 * and the loads they are tried with. */
struct program_ops {
   const struct op *stores;
   unsigned nstores;
   const struct op *loads;
   unsigned nloads;
};

struct ptx_nir_reg *
add_reg(struct oracle *o, const char *name, enum ptx_nir_kind kind);

void
oracle_init(struct oracle *o);

void
oracle_reset(struct oracle *o);

void
make_store(struct op *op, enum op_addr how, unsigned bytes, int offset,
           bool is_addr);

void
make_load(struct op *op, enum op_addr how, unsigned bytes, int offset);

void
make_ops(struct program_ops *ops);

void
frame_init(uint16_t *frame);

void
frame_store(uint16_t *frame, const struct op *op);

const char *
kind_name(enum ptx_nir_kind kind);

void
print_op(char *buf, size_t len, const struct op *op);

void
print_program(char *buf, size_t len, const struct op *prefix,
              const struct op *stores, unsigned nstores, const struct op *load);

enum ptx_nir_kind
truth_kind(const uint16_t *frame, const struct op *load);

bool
answer_holds(const uint16_t *frame, const struct op *load,
             enum ptx_nir_kind kind, char *why, size_t whylen);

bool
exact_sequence(const struct op *sel, unsigned nstores);

#endif
