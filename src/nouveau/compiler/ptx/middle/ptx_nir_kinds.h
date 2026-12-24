/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ptx_nir_kinds.h: the NIR builder of libnvptx (CloudBSD fork): the
 * kind of an address (constmark.c, constaddr.c).
 *
 * The address of an initialized object of the module (a table: constant
 * buffer 1) and the address of a parameter of the kernel (constant buffer 0)
 * are offsets into a constant buffer of the launch, and no global access can
 * read them.  Each register has a KIND found for the whole function, from all
 * its definitions: NONE (data, or a pointer the builder does not follow),
 * TABLE, PARAM, LOCAL and LOCALX (the address of a local object, at its start
 * and moved), or MIXED (the definitions disagree).  A value carries a kind
 * only along the instructions of the carry list (constmark.c); every other
 * instruction that takes a TABLE, PARAM or MIXED input gives MIXED, and MIXED
 * is refused as an address and as a stored value.
 */

#ifndef PTX_NIR_KINDS_H_
#define PTX_NIR_KINDS_H_

#include <stdbool.h>
#include <stdint.h>

struct ptx_nir_ctx;
struct ptx_nir_symbol;

struct ptx_insn;
struct ptx_operand;
struct ptx_stmt;

enum ptx_nir_kind {
   PTX_KIND_UNSET,  /* no definition seen yet */
   PTX_KIND_NONE,
   PTX_KIND_TABLE,
   PTX_KIND_PARAM,
   PTX_KIND_LOCAL,  /* the address of a local object, at its start */
   PTX_KIND_LOCALX, /* an address inside a local object */
   PTX_KIND_MIXED,
};

struct ptx_nir_kval {
   enum ptx_nir_kind kind;
   const struct ptx_nir_symbol *obj; /* the local object, for LOCAL and LOCALX */
};

struct ptx_nir_slot {
   const struct ptx_nir_symbol *obj;
   int64_t offset;
   unsigned bytes;
   struct ptx_nir_kval value;
};

struct ptx_nir_kstate {
   struct ptx_nir_ctx *ctx;
   struct ptx_nir_slot *slots;
   unsigned nslots, cap;
   bool kinded_slot; /* some slot holds such a value */
   bool escaped;     /* the address of a local object is used other than as a base */
   unsigned escape_line; /* the line of the first escape */
   bool changed;
};

struct ptx_nir_kval ptx_nir_kv(enum ptx_nir_kind kind, const struct ptx_nir_symbol *obj);
struct ptx_nir_kval ptx_nir_kjoin(struct ptx_nir_kval a, struct ptx_nir_kval b);
bool ptx_nir_is_op(const struct ptx_insn *insn, const char *name);
void ptx_nir_note_flag(struct ptx_nir_kstate *ks, bool *flag);
struct ptx_nir_kval ptx_nir_def_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);
bool ptx_nir_store_slot(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);

#endif
