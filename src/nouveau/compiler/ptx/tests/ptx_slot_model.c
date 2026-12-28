/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */


/*
 * ptx_slot_model.c: the oracle of the frame memory: the byte model (what each
 * byte of the frame holds over the runs of a program), the truth of a load,
 * the comparison of an answer of the analysis with it, and the names the
 * report prints.
 */

#include "ptx_slot_oracle.h"

void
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
void
frame_store(uint16_t *frame, const struct op *op)
{
   if (op->how == OP_EXACT)
      frame_store_exact(frame, op);
   else
      frame_store_unknown(frame, op);
}

/* The name of a kind of value. */
const char *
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
void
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
void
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
enum ptx_nir_kind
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
bool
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

bool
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
