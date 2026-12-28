/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ptx_nir_kinds.h: the NIR builder of libnvptx (CloudBSD fork): the
 * kind of an address (constmark.c, constaddr.c).
 *
 * The space of an access: the address of an initialized object of the module
 * (a table: constant buffer 1), of a parameter of the kernel (constant buffer
 * 0), of a shared object and of a local object are offsets into a space, and a
 * pointer read as another space is a silent wrong read.  Each register has a
 * KIND found for the whole unit, from all its definitions: NONE (data, or a
 * plain pointer: global), TABLE, PARAM, SHARED, LOCAL and LOCALX (the address
 * of a local object, at its start and inside it), MIXED (an address that was
 * made into something else, or that the definitions give differently) and
 * UNKNOWN (a value loaded after an address was stored to memory).  A value
 * carries a kind only along the instructions of the carry list (constslot.c);
 * every other instruction that takes an address gives MIXED.  MIXED and UNKNOWN
 * are refused as an address, MIXED also as a stored value (constaddr.c).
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
   PTX_KIND_SHARED, /* the address of a shared object (or an offset given as shared) */
   PTX_KIND_LOCAL,  /* the address of a local object, at its start */
   PTX_KIND_LOCALX, /* an address inside a local object */
   PTX_KIND_UNKNOWN, /* loaded from memory after an address was stored there: it may hold any address */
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

/* The width of an address: eight bytes. */
enum { ADDR_BYTES = 8 };

/* The offset of a slot that an access through an address inside the frame may
 * have touched: the access is at any offset (constbytes.c). */
enum { WILD_OFFSET = -1 };

struct ptx_nir_kstate {
   struct ptx_nir_ctx *ctx;
   struct ptx_nir_slot *slots;
   unsigned nslots, cap;
   bool kinded_slot; /* some slot holds such a value */
   bool empty_is_data; /* a slot nothing stored in holds data (the last pass) */
   bool mem_escape;  /* an address was stored through an address that is not a slot named directly */
   /* the frames whose address is used as a value that nothing follows, and where (the frame rule) */
   struct { const struct ptx_nir_symbol *obj; unsigned line; } *esc;
   unsigned nesc, esc_cap;
   bool esc_any; /* an address of some frame, not known which, is so used */
   unsigned esc_any_line;
   bool changed;
};

struct ptx_nir_kval ptx_nir_kv(enum ptx_nir_kind kind, const struct ptx_nir_symbol *obj);
struct ptx_nir_kval ptx_nir_kjoin(struct ptx_nir_kval a, struct ptx_nir_kval b);
bool ptx_nir_is_op(const struct ptx_insn *insn, const char *name);
bool ptx_nir_note_flag(struct ptx_nir_kstate *ks, bool *flag);
/* The kind of the result of an instruction that is on no other list (constcarry.c): mad.lo, cvt, and the rest. */
struct ptx_nir_kval ptx_nir_other_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);
struct ptx_nir_kval ptx_nir_def_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);
struct ptx_nir_kval ptx_nir_load_elem_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn, unsigned i);
bool ptx_nir_store_slot(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);

void ptx_nir_note_local_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);
void ptx_nir_note_atomic_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn);
unsigned ptx_nir_frame_refusal(const struct ptx_nir_kstate *ks);

/* The bytes of a frame (constbytes.c). */
bool ptx_nir_kind_may_hold_address(enum ptx_nir_kind kind);
bool ptx_nir_unit_holds_address(const struct ptx_nir_kstate *ks);
bool ptx_nir_note_unknown_store(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj);
bool ptx_nir_note_lost_store(struct ptx_nir_kstate *ks, struct ptx_nir_kval val);
bool ptx_nir_slot_write(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj,
                        int64_t off, unsigned bytes, struct ptx_nir_kval val);

#endif
