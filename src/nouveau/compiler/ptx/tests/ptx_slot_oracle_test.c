/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_slot_oracle_test: the oracle of the frame memory of libnvptx (CloudBSD
 * fork, Track #2433).
 *
 * The analysis of the frame memory (middle/constslot.c, middle/constbytes.c)
 * is flow-insensitive: it is asked what a load gives, after every operation of
 * a program has been given to it.  This test is the oracle of that analysis:
 * it runs every small program of stores and loads on a frame of real bytes,
 * and it holds the analysis to what the bytes say.
 *
 * The frame.
 *
 * The frame is sixteen bytes.  Every byte of it is either plain data, or byte
 * k of the address of a shared object X.  A program is a sequence of at most
 * three stores, and then a load: the load is the one the analysis is asked
 * about.  Before the program, the frame holds nothing, or the address of X at
 * [0, 8).
 *
 * A store is one of:
 *
 *   - a store of 1, 2, 4 or 8 bytes at an offset that fits in the frame, of
 *     plain data or of the address of X;
 *   - a store of the same widths at an unknown offset of the frame ("@?"):
 *     an address inside the frame whose offset the analysis does not know, so
 *     the run may have put it at any offset that fits;
 *   - a store through an address that is lost ("@!"): the analysis does not
 *     know where the value went, so it may have gone to any address at all,
 *     inside the frame or outside it.
 *
 * A load is of 1, 2, 4 or 8 bytes, at an offset that fits in the frame, or at
 * an unknown offset of it.
 *
 * A load in the middle of a program changes neither the slots of the
 * analysis nor the bytes of the frame, and its result is never stored (the
 * stores hold plain data or the address of X), so it adds no case: the
 * operations before the last load are stores.
 *
 * The truth.
 *
 * A run of a program is a choice of the offsets of the stores whose offset is
 * not known; the frame of a run holds the bytes that program writes.  The
 * analysis does not know the choice, so its answer must hold for every run.
 * The test keeps, for every byte of the frame, the set of the values it has
 * over the runs: the byte may be plain data, and it may be byte k of the
 * address of X for every k a run may have put there.  A byte of the address
 * keeps its own number, so that a read of the whole address is told from a
 * read of a part of one.
 *
 * The analysis is flow-insensitive: it does not know in which order the
 * stores of a program happen, so a byte that two stores wrote may hold the
 * value of either of them.  The truth of the analysis is that set of the
 * values of every byte, and a byte that no store wrote holds what the frame
 * held: plain data.  The truth of a load is the kind those bytes give:
 * plain data, the address of X, or a mix of the two (MIXED).
 *
 * The rules the analysis must keep:
 *
 *   - if it says "the address of X", then the bytes the load reads are exactly
 *     the eight bytes of the address, in every run;
 *   - if it says "plain data", then in no run is any byte the load reads a
 *     byte of an address;
 *   - a load at an unknown offset may not say "the address of X" at all: it
 *     reads bytes that are not known, and it says plain data only when no
 *     byte of the frame is a byte of an address;
 *   - MIXED and UNKNOWN are always allowed.
 *
 * An address is eight bytes wide.  A load narrower than that reads a part of
 * an address, and a part of an address is no address: the truth of such a
 * load is a mix, and the analysis may not say "the address of X" for it.  A
 * store of the address of X of a width below eight writes the low bytes of
 * the address: a load of that width reads a part of an address too, and its
 * truth is a mix as well.
 *
 * The exactness check, a check of its own: for every sequence of at most two
 * stores without an unknown offset, the answer of the analysis must be the
 * kind the bytes give, and not MIXED.  An analysis that answers MIXED to
 * everything has no counterexample either and is worth nothing.
 *
 * The fixed point, a check of its own: the analysis is given the stores until
 * nothing changes, and giving them again must change nothing (a function that
 * changes a value says so in its result).
 *
 * The depth (the number of stores before the load) is 2 by default; the
 * environment variable PTX_SLOT_ORACLE_DEPTH sets it to 1, 2 or 3.
 */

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

/* The counts of the run. */
static unsigned long sequences_run;
static unsigned long counterexamples;
static unsigned long imprecise;
static unsigned long not_converged;
static unsigned long answers_address;
static unsigned long answers_data;
static unsigned long answers_mixed;
static unsigned long answers_unknown;
static unsigned long answers_other;
static unsigned long print_limit = 10;

/* The type modifier of an access of the given width. */
static const char *
type_modifier(unsigned bytes)
{
   switch (bytes) {
   case 1:
      return "b8";
   case 2:
      return "b16";
   case 4:
      return "b32";
   default:
      return "b64";
   }
}

/* A register of the module, with the kind of value it holds. */
static struct ptx_nir_reg *
add_reg(struct oracle *o, const char *name, enum ptx_nir_kind kind)
{
   struct ptx_nir_reg *reg = rzalloc(o->mem_ctx, struct ptx_nir_reg);

   reg->type = PTX_TYPE_B64;
   reg->kval = ptx_nir_kv(kind, NULL);
   _mesa_hash_table_insert(o->regs, name, reg);
   return reg;
}

/* The module the analysis works on: a frame, an object X, and the registers
 * the instructions of the programs name. */
static void
oracle_init(struct oracle *o)
{
   memset(o, 0, sizeof(*o));
   o->mem_ctx = ralloc_context(NULL);
   o->ctx.mem_ctx = o->mem_ctx;
   o->frame = (struct ptx_nir_symbol){ 0, FRAME_BYTES, false, PTX_NIR_LOCAL };
   o->shared = (struct ptx_nir_symbol){ 0, ADDR_BYTES, false, PTX_NIR_SHARED };
   o->scope = ptx_nir_scope_create(&o->ctx, NULL);
   o->ctx.scope = o->scope;
   _mesa_hash_table_insert(o->scope->symbols, "frame", &o->frame);
   _mesa_hash_table_insert(o->scope->symbols, "x", &o->shared);
   o->regs = _mesa_string_hash_table_create(o->mem_ctx);
   o->ctx.regs = o->regs;
   o->value = add_reg(o, "%v", PTX_KIND_NONE);
   /* an address inside the frame, at an offset that is not known */
   add_reg(o, "%p", PTX_KIND_LOCALX)->kval =
      ptx_nir_kv(PTX_KIND_LOCALX, &o->frame);
   /* an address that is lost */
   add_reg(o, "%q", PTX_KIND_MIXED);
   o->ks.ctx = &o->ctx;
}

/* The state the analysis starts from, before every program. */
static void
oracle_reset(struct oracle *o)
{
   o->ks.nslots = 0;
   o->ks.changed = false;
   o->ks.kinded_slot = false;
   o->ks.empty_is_data = false;
   o->ks.mem_escape = false;
   o->ks.nesc = 0;
   o->ks.esc_any = false;
   o->ks.esc_any_line = 0;
}

/* The base the analysis sees for an operation. */
static void
build_base(struct op *op)
{
   op->base.kind = PTX_OPERAND_REG;
   switch (op->how) {
   case OP_EXACT:
      op->base.kind = PTX_OPERAND_SYMBOL;
      op->base.name = "frame";
      break;
   case OP_IN_FRAME:
      op->base.name = "%p";
      break;
   default:
      op->base.name = "%q";
      break;
   }
}

/* The instruction the analysis sees for one operation. */
static void
build_insn(struct op *op)
{
   struct ptx_operand *addr = &op->insn.operands[1];

   memset(&op->insn, 0, sizeof(op->insn));
   op->insn.opcode = (op->kind == OP_STORE) ? "st" : "ld";
   op->insn.modifiers[0] = "local";
   op->insn.modifiers[1] = type_modifier(op->bytes);
   op->insn.nmodifiers = 2;
   op->insn.noperands = 2;

   if (op->kind == OP_STORE) {
      op->insn.operands[0].kind = PTX_OPERAND_ADDRESS;
      op->insn.operands[0].base = &op->base;
      op->insn.operands[0].offset = op->offset;
      op->insn.operands[1].kind = PTX_OPERAND_REG;
      op->insn.operands[1].name = "%v";
   } else {
      op->insn.operands[0].kind = PTX_OPERAND_REG;
      op->insn.operands[0].name = "%r";
      addr->kind = PTX_OPERAND_ADDRESS;
      addr->base = &op->base;
      addr->offset = op->offset;
   }
}

/* One operation: the store of the given width, at the given offset. */
static void
make_store(struct op *op, enum op_addr how, unsigned bytes, int offset,
           bool is_addr)
{
   op->kind = OP_STORE;
   op->how = how;
   op->bytes = bytes;
   op->offset = offset;
   op->is_addr = is_addr;
   build_base(op);
   build_insn(op);
}

/* One operation: the load of the given width, at the given offset. */
static void
make_load(struct op *op, enum op_addr how, unsigned bytes, int offset)
{
   op->kind = OP_LOAD;
   op->how = how;
   op->bytes = bytes;
   op->offset = offset;
   op->is_addr = false;
   build_base(op);
   build_insn(op);
}

/* The operations of the programs the oracle walks: the stores they are made of
 * and the loads they are tried with. */
struct program_ops {
   const struct op *stores;
   unsigned nstores;
   const struct op *loads;
   unsigned nloads;
};

/* The stores of a program: every width, at every offset that fits, at an
 * unknown offset, and through a lost address; of plain data and of the
 * address of X.  The loads of a program: every width, at every offset that
 * fits, and at an unknown offset.  One function for both: they are built the
 * same way, and the stores have two more forms. */
static void
make_ops(struct program_ops *ops)
{
   static const unsigned widths[] = { 1, 2, 4, 8 };
   struct op *stores = ralloc_array(NULL, struct op, 256);
   struct op *loads = ralloc_array(NULL, struct op, 128);
   unsigned ns = 0, nl = 0, w, i, nw = sizeof(widths) / sizeof(widths[0]);

   for (w = 0; w < nw; w++) {
      for (i = 0; i + widths[w] <= FRAME_BYTES; i++) {
         make_store(&stores[ns++], OP_EXACT, widths[w], (int)i, false);
         make_store(&stores[ns++], OP_EXACT, widths[w], (int)i, true);
         make_load(&loads[nl++], OP_EXACT, widths[w], (int)i);
      }
      make_store(&stores[ns++], OP_IN_FRAME, widths[w], 0, false);
      make_store(&stores[ns++], OP_IN_FRAME, widths[w], 0, true);
      make_store(&stores[ns++], OP_LOST, widths[w], 0, false);
      make_store(&stores[ns++], OP_LOST, widths[w], 0, true);
      make_load(&loads[nl++], OP_IN_FRAME, widths[w], 0);
   }
   ops->stores = stores;
   ops->nstores = ns;
   ops->loads = loads;
   ops->nloads = nl;
}

/* The frame of a run: no byte has a value yet (a byte no store wrote holds
 * what the frame held: plain data). */
static void
frame_init(uint16_t *frame)
{
   memset(frame, 0, FRAME_BYTES * sizeof(frame[0]));
}

/* The bytes a store of the address of X or of plain data writes. */
static uint16_t
stored_byte(const struct op *op, unsigned k)
{
   return op->is_addr ? BYTE_ADDR(k) : BYTE_DATA;
}

/* The frame after a store whose offset is known: the bytes it writes, and
 * nothing else.  The analysis is flow-insensitive: it does not know in which
 * order the stores happen, so the bytes keep the value of every store that
 * wrote them. */
static void
frame_store_exact(uint16_t *frame, const struct op *op)
{
   unsigned i;

   for (i = 0; i < op->bytes; i++)
      frame[op->offset + (int)i] |= stored_byte(op, i);
}

/*
 * The frame after a store whose offset is not known: the bytes of every run.
 * A byte the store may have written takes the value the store writes in the
 * runs where it did, and keeps the value it had in the runs where the store
 * went elsewhere.
 */
static void
frame_store_unknown(uint16_t *frame, const struct op *op)
{
   uint16_t before[FRAME_BYTES];
   int i, p, start;

   memcpy(before, frame, sizeof(before));
   for (i = 0; i < (int)op->bytes; i++) {
      for (p = 0; p < FRAME_BYTES; p++) {
         /* the offset the store went to, for the run that put byte i of the
          * value in byte p of the frame */
         start = p - i;
         /* a store inside the frame goes to an offset that fits */
         if (op->how == OP_IN_FRAME &&
             (start < 0 || start + (int)op->bytes > (int)FRAME_BYTES))
            continue;
         frame[p] |= stored_byte(op, (unsigned)i);
      }
   }
   /* the runs where the store went elsewhere keep the old value */
   for (p = 0; p < FRAME_BYTES; p++)
      frame[p] |= before[p];
}

/* The frame after one store of a program. */
static void
frame_store(uint16_t *frame, const struct op *op)
{
   if (op->how == OP_EXACT)
      frame_store_exact(frame, op);
   else
      frame_store_unknown(frame, op);
}

/* The name of a kind of value. */
static const char *
kind_name(enum ptx_nir_kind kind)
{
   switch (kind) {
   case PTX_KIND_UNSET:
      return "unset";
   case PTX_KIND_NONE:
      return "data";
   case PTX_KIND_TABLE:
      return "table";
   case PTX_KIND_PARAM:
      return "param";
   case PTX_KIND_SHARED:
      return "X";
   case PTX_KIND_LOCAL:
      return "local";
   case PTX_KIND_LOCALX:
      return "localx";
   case PTX_KIND_UNKNOWN:
      return "unknown";
   default:
      return "mixed";
   }
}

/* One operation, as a short sequence element. */
static void
print_op(char *buf, size_t len, const struct op *op)
{
   const char *value = op->is_addr ? "X" : "data";

   if (op->kind == OP_LOAD) {
      switch (op->how) {
      case OP_EXACT:
         snprintf(buf, len, "load%u@%d", op->bytes, op->offset);
         break;
      case OP_IN_FRAME:
         snprintf(buf, len, "load%u@?", op->bytes);
         break;
      default:
         snprintf(buf, len, "load%u@!", op->bytes);
         break;
      }
      return;
   }

   switch (op->how) {
   case OP_EXACT:
      snprintf(buf, len, "store%u %s@%d", op->bytes, value, op->offset);
      break;
   case OP_IN_FRAME:
      snprintf(buf, len, "store%u %s@?", op->bytes, value);
      break;
   default:
      snprintf(buf, len, "store%u %s@!", op->bytes, value);
      break;
   }
}

/* The program, as a short sequence. */
static void
print_program(char *buf, size_t len, const struct op *prefix,
              const struct op *stores, unsigned nstores, const struct op *load)
{
   char one[64];
   size_t used = 0;
   unsigned i;

   buf[0] = '\0';
   if (prefix) {
      print_op(one, sizeof(one), prefix);
      snprintf(buf + used, len - used, "%s", one);
      used = strlen(buf);
   }
   for (i = 0; i < nstores; i++) {
      print_op(one, sizeof(one), &stores[i]);
      snprintf(buf + used, len - used, "%s%s", used ? "; " : "", one);
      used = strlen(buf);
   }
   print_op(one, sizeof(one), load);
   snprintf(buf + used, len - used, "; %s", one);
}

/* The kind of the value a store writes: the address of X, or plain data. */
static struct ptx_nir_kval
stored_kind(const struct op *op)
{
   return op->is_addr ? ptx_nir_kv(PTX_KIND_SHARED, NULL)
                       : ptx_nir_kv(PTX_KIND_NONE, NULL);
}

/* The stores of a program, given to the analysis. */
static void
apply_stores(struct oracle *o, const struct op *prefix, const struct op *stores,
             unsigned nstores)
{
   unsigned i;

   if (prefix) {
      o->value->kval = stored_kind(prefix);
      o->ks.changed |= ptx_nir_store_slot(&o->ks, &prefix->insn);
   }
   for (i = 0; i < nstores; i++) {
      o->value->kval = stored_kind(&stores[i]);
      o->ks.changed |= ptx_nir_store_slot(&o->ks, &stores[i].insn);
   }
}

/* The analysis of the stores of a program: the stores, until nothing
 * changes. */
static void
analyse_stores(struct oracle *o, const struct op *prefix,
               const struct op *stores, unsigned nstores)
{
   unsigned pass, iter;

   oracle_reset(o);
   for (pass = 0; pass < 2; pass++) {
      /* the first pass waits for a store, the second one takes a slot that
       * nothing wrote as data */
      o->ks.empty_is_data = (pass == 1);
      o->ks.changed = true;
      iter = 0;
      while (o->ks.changed) {
         o->ks.changed = false;
         apply_stores(o, prefix, stores, nstores);
         /* an analysis that does not reach a fixed point is a failure of its
          * own: the stores are given again and again and the state changes */
         if (++iter > 100) {
            not_converged++;
            break;
         }
      }
   }
   /* the analysis has reached its fixed point: giving the stores again changes
    * nothing (a function that changes a value says so in its result) */
   o->ks.changed = false;
   apply_stores(o, prefix, stores, nstores);
   if (o->ks.changed)
      not_converged++;
}

/* The value a byte of the frame holds over the runs: what the stores wrote in
 * it, or plain data when no store wrote it. */
static uint16_t
byte_value(const uint16_t *frame, int p)
{
   return frame[p] ? frame[p] : BYTE_DATA;
}

/*
 * The kind the bytes of the frame give the load: NONE (plain data), SHARED
 * (the address of X) or MIXED (the bytes may be an address and data).  The
 * truth of the analysis is flow-insensitive: a byte that two stores wrote may
 * hold the value of either of them.
 */
static enum ptx_nir_kind
truth_kind(const uint16_t *frame, const struct op *load)
{
   bool address = false, data = true;
   int i, p;

   /* a load at an unknown offset reads bytes that are not known */
   if (load->how != OP_EXACT) {
      for (p = 0; p < FRAME_BYTES; p++)
         if (byte_value(frame, p) & BYTE_ANY_ADDR)
            return PTX_KIND_MIXED;
      return PTX_KIND_NONE;
   }

   for (i = 0; i < (int)load->bytes; i++) {
      uint16_t v = byte_value(frame, load->offset + i);

      if (v & BYTE_ANY_ADDR)
         address = true;
      if (!(v & BYTE_DATA))
         data = false;
   }
   if (!address)
      return PTX_KIND_NONE;
   /* an address is eight bytes wide: a load narrower than that reads a part
    * of an address, and a part of an address is no address */
   if (data || load->bytes != ADDR_BYTES)
      return PTX_KIND_MIXED;
   for (i = 0; i < (int)load->bytes; i++)
      if (byte_value(frame, load->offset + i) != BYTE_ADDR((unsigned)i))
         return PTX_KIND_MIXED;
   return PTX_KIND_SHARED;
}

/* The first and the last byte of the frame the load reads that may be a byte
 * of an address. */
static void
address_bytes(const uint16_t *frame, const struct op *load, int *first, int *last)
{
   int i, p;

   *first = -1;
   *last = -1;
   if (load->how == OP_EXACT) {
      for (i = 0; i < (int)load->bytes; i++) {
         if (byte_value(frame, load->offset + i) & BYTE_ANY_ADDR) {
            *first = load->offset + i;
            *last = *first;
            break;
         }
      }
      if (*first < 0)
         return;
      for (i = *first + 1; i < load->offset + (int)load->bytes; i++) {
         if (!(byte_value(frame, i) & BYTE_ANY_ADDR))
            break;
         *last = i;
      }
      return;
   }
   for (p = 0; p < FRAME_BYTES; p++) {
      if (!(byte_value(frame, p) & BYTE_ANY_ADDR))
         continue;
      *first = p;
      *last = p;
      while (*last + 1 < FRAME_BYTES &&
             (byte_value(frame, *last + 1) & BYTE_ANY_ADDR))
         (*last)++;
      return;
   }
}

/*
 * Whether the answer of the analysis holds for every run of the program.  The
 * reason is written into why when it does not.
 */
static bool
answer_holds(const uint16_t *frame, const struct op *load,
             enum ptx_nir_kind kind, char *why, size_t whylen)
{
   enum ptx_nir_kind truth = truth_kind(frame, load);
   int first, last;

   if (kind == PTX_KIND_SHARED || kind == PTX_KIND_LOCAL ||
       kind == PTX_KIND_LOCALX || kind == PTX_KIND_TABLE ||
       kind == PTX_KIND_PARAM) {
      /* the bytes read must be the address of X, in every run */
      if (truth == PTX_KIND_SHARED)
         return true;
      if (load->how != OP_EXACT) {
         snprintf(why, whylen, "the offset of the load is not known");
         return false;
      }
      if (load->bytes != ADDR_BYTES) {
         snprintf(why, whylen, "the load reads %u bytes of the address, and a "
                  "part of an address is no address", load->bytes);
         return false;
      }
      address_bytes(frame, load, &first, &last);
      if (first < 0)
         snprintf(why, whylen, "bytes %d..%d are data", load->offset,
                  load->offset + (int)load->bytes - 1);
      else
         snprintf(why, whylen, "bytes %d..%d are not the address", first, last);
      return false;
   }

   if (kind == PTX_KIND_NONE) {
      /* no byte read may be a byte of an address */
      if (truth == PTX_KIND_NONE)
         return true;
      address_bytes(frame, load, &first, &last);
      if (first < 0)
         snprintf(why, whylen, "the bytes read are data");
      else
         snprintf(why, whylen, "bytes %d..%d are the address of X", first, last);
      return false;
   }

   /* MIXED and UNKNOWN are always allowed */
   return true;
}

/* Is the sequence one the exactness check covers: at most two stores, and
 * none of them at an unknown offset. */
static bool
exact_sequence(const struct op *sel, unsigned nstores)
{
   unsigned i;

   if (nstores > 2)
      return false;
   for (i = 0; i < nstores; i++)
      if (sel[i].how != OP_EXACT)
         return false;
   return true;
}

/* One load of a program: the answer of the analysis, and whether the bytes of
 * every run hold it.  exact says the sequence is one the exactness check
 * covers: at most two stores, none at an unknown offset. */
static void
check_load(struct oracle *o, const struct op *prefix, const struct op *stores,
           unsigned nstores, const uint16_t *frame, const struct op *load, bool exact)
{
   enum ptx_nir_kind kind = ptx_nir_def_kval(&o->ks, &load->insn).kind;
   char why[128] = "";

   switch (kind) {
   case PTX_KIND_SHARED:
      answers_address++;
      break;
   case PTX_KIND_NONE:
      answers_data++;
      break;
   case PTX_KIND_MIXED:
      answers_mixed++;
      break;
   case PTX_KIND_UNKNOWN:
      answers_unknown++;
      break;
   default:
      answers_other++;
      break;
   }

   sequences_run++;
   if (!answer_holds(frame, load, kind, why, sizeof(why))) {
      counterexamples++;
      if (counterexamples <= print_limit) {
         char seq[512];

         print_program(seq, sizeof(seq), prefix, stores, nstores, load);
         printf("not ok - %s -> says %s, %s\n", seq, kind_name(kind), why);
         bad_count++;
      }
      return;
   }

   /* the exactness check: the answer must be the kind the bytes give, and not
    * MIXED */
   if (exact && kind != truth_kind(frame, load)) {
      imprecise++;
      if (imprecise <= print_limit) {
         char seq[512];

         print_program(seq, sizeof(seq), prefix, stores, nstores, load);
         printf("not exact - %s -> says %s, the bytes give %s\n", seq,
                kind_name(kind), kind_name(truth_kind(frame, load)));
         bad_count++;
      }
   }
}

/* Every program of the given number of stores, and every load. */
static void
walk(struct oracle *o, const struct op *prefix, const struct program_ops *ops,
     struct op *sel, unsigned depth, unsigned maxdepth)
{
   uint16_t frame[FRAME_BYTES];
   unsigned i, l;

   if (depth == maxdepth) {
      /* the analysis of the stores is the same for every load */
      analyse_stores(o, prefix, sel, maxdepth);
      frame_init(frame);
      if (prefix)
         frame_store(frame, prefix);
      for (i = 0; i < maxdepth; i++)
         frame_store(frame, &sel[i]);
      for (l = 0; l < ops->nloads; l++)
         check_load(o, prefix, sel, maxdepth, frame, &ops->loads[l],
                    exact_sequence(sel, maxdepth));
      return;
   }

   for (i = 0; i < ops->nstores; i++) {
      sel[depth] = ops->stores[i];
      walk(o, prefix, ops, sel, depth + 1, maxdepth);
   }
}

int
main(int argc, char **argv)
{
   struct oracle oracle;
   struct program_ops ops;
   struct op *prefixes;
   struct op sel[MAX_STORES];
   unsigned nprefixes, depth, p;
   const char *env;
   (void)argc;
   (void)argv;

   env = getenv("PTX_SLOT_ORACLE_DEPTH");
   depth = env ? (unsigned)atoi(env) : DEFAULT_DEPTH;
   if (depth > MAX_STORES)
      depth = MAX_STORES;

   env = getenv("PTX_SLOT_ORACLE_PRINT");
   if (env)
      print_limit = (unsigned)atoi(env);

   oracle_init(&oracle);
   make_ops(&ops);

   /* the state before a program: nothing, or the address of X at [0, 8) */
   prefixes = ralloc_array(NULL, struct op, 2);
   nprefixes = 0;
   make_store(&prefixes[nprefixes], OP_EXACT, ADDR_BYTES, 0, true);
   nprefixes++;

   printf("ptx_slot_oracle_test: %u stores, %u loads, depth %u\n",
          ops.nstores, ops.nloads, depth);

   for (p = 0; p <= nprefixes; p++) {
      const struct op *prefix = p ? &prefixes[p - 1] : NULL;

      walk(&oracle, prefix, &ops, sel, 0, depth);
   }
   printf("sequences: %lu, counterexamples: %lu\n", sequences_run,
          counterexamples);
   printf("answers: address %lu, data %lu, mixed %lu, unknown %lu, other %lu\n",
          answers_address, answers_data, answers_mixed, answers_unknown,
          answers_other);
   printf("exactness check: %lu answers that are not the kind the bytes give\n",
          imprecise);
   printf("fixed point: %lu programs that change when the stores are given again\n",
          not_converged);

   check(counterexamples == 0, "the analysis holds the rules of the frame",
         "%lu counterexamples of %lu sequences", counterexamples,
         sequences_run);
   check(imprecise == 0, "the answer of the analysis is exact",
         "%lu answers that are not the kind the bytes give", imprecise);
   check(not_converged == 0, "the analysis reaches its fixed point",
         "%lu programs that change when the stores are given again",
         not_converged);

   return bad_count ? 1 : 0;
}
