/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/printf.c: the NIR builder of libnvptx (CloudBSD fork): device
 * printf.
 *
 * vprintf(format, args) is lowered to the append of one record to the printf
 * buffer of the launch (ptx_launch.h): the kernel reserves the room with an
 * atomic add, and stores the size of the record, the table index of the
 * format and one 8-byte slot per conversion.  The host prints the record
 * after the launch from the table the compiler wrote into the image.
 *
 * The compiler has to know the format: it names the arguments the record
 * holds, and its text goes to the table.  The format is read from the
 * constant data of the module through the facts of the builder
 * (ptx_nir_facts.h); a format that is not a fact is refused, so a kernel
 * never prints less than it says.
 */

#include "ptx_nir_facts.h"

#include <assert.h>
#include <string.h>

#define PRINTF_ERR_BYTES 160

/* The calls the compiler lowers itself. */
bool
ptx_nir_is_builtin_call(const char *name)
{
   return !strcmp(name, "vprintf");
}

struct ptx_nir_printf_entry {
   const char *text;
   unsigned len;
};

struct ptx_nir_printf {
   struct ptx_nir_printf_entry *entries;
   unsigned n;
   unsigned bytes; /* of the table of the image, count included */
};

/* The index of a string in the table: new when it is not there yet. */
static bool
intern(struct ptx_nir_ctx *ctx, const char *text, unsigned len, unsigned line,
       unsigned *id)
{
   struct ptx_nir_printf *t = ctx->printf_table;
   unsigned i;

   if (!t) {
      t = rzalloc(ctx->mem_ctx, struct ptx_nir_printf);
      t->bytes = PTX_PRINTF_TABLE_WORD;
      ctx->printf_table = t;
   }

   for (i = 0; i < t->n; i++) {
      if (t->entries[i].len == len && !memcmp(t->entries[i].text, text, len)) {
         *id = i;
         return true;
      }
   }

   if (t->n == PTX_PRINTF_MAX_ENTRIES) {
      ptx_nir_fail(ctx, line, "the kernel has more than %u printf formats and "
                   "strings", PTX_PRINTF_MAX_ENTRIES);
      return false;
   }

   t->entries = reralloc(ctx->mem_ctx, t->entries, struct ptx_nir_printf_entry,
                         t->n + 1);
   t->entries[t->n].text = ralloc_memdup(ctx->mem_ctx, text, len);
   t->entries[t->n].len = len;
   t->bytes += PTX_PRINTF_TABLE_WORD + len;
   *id = t->n++;
   return true;
}

/*
 * The string of the constant data that starts at an offset of the const
 * arena: its bytes up to the terminator, which has to be inside the arena
 * and within the limit of a format.
 */
static bool
const_string(struct ptx_nir_ctx *ctx, uint64_t off, const char **text,
             unsigned *len)
{
   uint64_t used = ctx->arenas[PTX_NIR_CONST].used, i;

   if (off >= used || !ctx->const_data)
      return false;

   for (i = off; i < used && i - off <= PTX_PRINTF_MAX_FORMAT_BYTES; i++) {
      if (ctx->const_data[i] == 0) {
         *text = (const char *)&ctx->const_data[off];
         *len = (unsigned)(i - off);
         return true;
      }
   }

   return false;
}

/* The address of the printf buffer: the 64-bit word of constant buffer 0. */
static nir_def *
printf_base(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;
   nir_def *lo = nir_ldc_nv(b, 1, 32, nir_imm_int(b, PTX_CBUF_INDEX),
                            nir_imm_int(b, PTX_CBUF_PRINTF),
                            .access = ACCESS_CAN_REORDER, .align_mul = 4,
                            .align_offset = 0);
   nir_def *hi = nir_ldc_nv(b, 1, 32, nir_imm_int(b, PTX_CBUF_INDEX),
                            nir_imm_int(b, PTX_CBUF_PRINTF + 4),
                            .access = ACCESS_CAN_REORDER, .align_mul = 4,
                            .align_offset = 0);

   return nir_pack_64_2x32_split(b, lo, hi);
}

static nir_def *
load_u32(struct ptx_nir_ctx *ctx, nir_def *addr)
{
   return nir_load_global(&ctx->b, 1, 32, addr, .align_mul = 4,
                          .align_offset = 0);
}

static void
store_u32(struct ptx_nir_ctx *ctx, nir_def *value, nir_def *addr)
{
   nir_store_global(&ctx->b, value, addr, .align_mul = 4, .align_offset = 0,
                    .write_mask = 1);
}

static void
store_u64(struct ptx_nir_ctx *ctx, nir_def *value, nir_def *addr)
{
   nir_store_global(&ctx->b, value, addr, .align_mul = 8, .align_offset = 0,
                    .write_mask = 1);
}

static void
begin_block(struct ptx_nir_ctx *ctx, nir_block *block)
{
   ctx->block = block;
   ctx->b.cursor = nir_after_block(block);
}

/*
 * The record: reserve, test the room, write; or count a drop.  The result
 * is nargs when the record is written and -1 when it is dropped.
 */
static nir_def *
emit_record(struct ptx_nir_ctx *ctx, unsigned format_id, unsigned nargs,
            nir_def **slots)
{
   static const struct ptx_nir_ty ty32 = { 32, false, false, PTX_TYPE_U32 };
   nir_builder *b = &ctx->b;
   unsigned size = PTX_PRINTF_RECORD_HEADER + nargs * PTX_PRINTF_SLOT_BYTES;
   nir_variable *result = nir_local_variable_create(
      ctx->impl, ptx_nir_glsl_type_of_access(&ty32), "printf_result");
   nir_block *reserve = ptx_nir_new_block(ctx), *write = ptx_nir_new_block(ctx),
             *drop = ptx_nir_new_block(ctx), *join = ptx_nir_new_block(ctx);
   nir_def *base = printf_base(ctx), *old, *cap, *fits;
   unsigned i;

   cap = load_u32(ctx, nir_iadd_imm(b, base, PTX_PRINTF_OFF_CAPACITY));

   /* Past the capacity nothing is reserved: write_offset cannot wrap. */
   nir_goto_if(b, reserve,
               nir_ult(b, load_u32(ctx, nir_iadd_imm(b, base,
                                                     PTX_PRINTF_OFF_WRITE)),
                       cap),
               drop);

   begin_block(ctx, reserve);
   old = nir_global_atomic(b, 32, nir_iadd_imm(b, base, PTX_PRINTF_OFF_WRITE),
                           nir_imm_int(b, size),
                           .atomic_op = nir_atomic_op_iadd);
   fits = nir_uge(b, nir_u2u64(b, cap),
                  nir_iadd_imm(b, nir_u2u64(b, old), size));
   nir_goto_if(b, write, fits, drop);

   begin_block(ctx, write);
   {
      nir_def *rec = nir_iadd(b, nir_iadd_imm(b, base, PTX_PRINTF_RECORDS),
                              nir_u2u64(b, old));

      store_u32(ctx, nir_imm_int(b, size), rec);
      store_u32(ctx, nir_imm_int(b, format_id),
               nir_iadd_imm(b, rec, PTX_PRINTF_OFF_FORMAT_ID));
      for (i = 0; i < nargs; i++)
         store_u64(ctx, slots[i],
                   nir_iadd_imm(b, rec, PTX_PRINTF_RECORD_HEADER +
                                           i * PTX_PRINTF_SLOT_BYTES));
      nir_store_var(b, result, nir_imm_int(b, nargs), 1);
      nir_goto(b, join);
   }

   begin_block(ctx, drop);
   nir_global_atomic(b, 32, nir_iadd_imm(b, base, PTX_PRINTF_OFF_DROPPED),
                     nir_imm_int(b, 1), .atomic_op = nir_atomic_op_iadd);
   nir_store_var(b, result, nir_imm_int(b, -1), 1);
   nir_goto(b, join);

   begin_block(ctx, join);
   return nir_load_var(b, result);
}

/* The value of one conversion: the slot of the record. */
static nir_def *
read_slot(struct ptx_nir_ctx *ctx, const struct ptx_printf_conv *c,
          nir_def *args_addr, enum ptx_nir_space args_space)
{
   static const struct ptx_nir_ty ty32 = { 32, false, false, PTX_TYPE_U32 };
   static const struct ptx_nir_ty ty64 = { 64, false, false, PTX_TYPE_U64 };
   const struct ptx_nir_ty *ty = c->size == sizeof(uint32_t) ? &ty32 : &ty64;
   nir_def *addr = nir_iadd_imm(&ctx->b, args_addr, c->offset);
   nir_def *v = nir_load_deref(
      &ctx->b, ptx_nir_deref_of_address(ctx, args_space, addr, ty));

   return nir_u2u64(&ctx->b, v);
}

/* Is the space one that holds the argument struct of a vprintf? */
static bool
holds_arguments(enum ptx_nir_space space)
{
   return space == PTX_NIR_LOCAL || space == PTX_NIR_SHARED ||
          space == PTX_NIR_GLOBAL || space == PTX_NIR_CONST;
}

/*
 * The text of the format: the first argument of the call, which has to be a
 * fact that names a string of the constant data.
 */
static bool
read_format(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_symbol *arg0, const char **text,
            unsigned *len)
{
   enum ptx_nir_space space = PTX_NIR_NSPACES;
   uint64_t off;

   if (!ptx_nir_facts_value_at(ctx, arg0->offset, sizeof(uint64_t), &off,
                               &space) ||
       space != PTX_NIR_CONST || !const_string(ctx, off, text, len)) {
      ptx_nir_fail(ctx, insn->line, "the format of vprintf is not a constant "
                   "string: store the address of an initialized .global "
                   "string in the first parameter, in the same basic "
                   "block as the call, with no label or predicated "
                   "instruction between them (see Device printf in the "
                   "README)");
      return false;
   }

   return true;
}

/*
 * The text of the string that the slot of a %s names: it is in the argument
 * struct, which has to be in the local memory at a known address, and holds
 * a fact that names a constant string.
 */
static bool
read_string_arg(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                bool args_known, uint64_t args_at, unsigned offset,
                unsigned index, unsigned *id)
{
   enum ptx_nir_space space = PTX_NIR_NSPACES;
   const char *text;
   unsigned len;
   uint64_t off;

   if (!args_known ||
       !ptx_nir_facts_value_at(ctx, args_at + offset, sizeof(uint64_t), &off,
                               &space) ||
       space != PTX_NIR_CONST || !const_string(ctx, off, &text, &len)) {
      ptx_nir_fail(ctx, insn->line, "the string of the %%s argument %u of vprintf "
                   "is not known: the pointer has to be the address of an "
                   "initialized .global string stored in the local argument "
                   "struct in the same block of code", index + 1);
      return false;
   }

   return intern(ctx, text, len, insn->line, id);
}

/* The value the call returns goes to the .param object of its result. */
static void
store_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_symbol *ret,
             nir_def *value)
{
   static const struct ptx_nir_ty ty32 = { 32, false, false, PTX_TYPE_U32 };
   nir_def *addr = nir_imm_intN_t(&ctx->b, ret->offset, 64);

   nir_store_deref(&ctx->b,
                   ptx_nir_deref_of_address(ctx, PTX_NIR_LOCAL, addr, &ty32),
                   value, 1);
   ptx_nir_facts_forget_range(ctx, ret->offset, sizeof(uint32_t));
}

/* The operands of the call: two .param objects and one for the result. */
static bool
call_objects(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_nir_call *call,
             const struct ptx_nir_symbol *obj[3])
{
   const struct ptx_operand *args = call->args, *rets = call->rets;
   unsigned i;

   if (!args || args->nelems != 2 || !rets || rets->nelems != 1) {
      ptx_nir_fail(ctx, insn->line, "vprintf takes a format and an argument "
                   "pointer and returns one value");
      return false;
   }

   obj[0] = ptx_nir_param_object(ctx, &args->elems[0]);
   obj[1] = ptx_nir_param_object(ctx, &args->elems[1]);
   obj[2] = ptx_nir_param_object(ctx, &rets->elems[0]);
   for (i = 0; i < 3; i++) {
      if (!obj[i]) {
         ptx_nir_fail(ctx, insn->line, "the operands of vprintf are not .param "
                      "objects of the caller");
         return false;
      }
   }

   return true;
}

bool
ptx_nir_lower_vprintf(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                      const struct ptx_nir_call *call)
{
   static const struct ptx_nir_ty ty64 = { 64, false, false, PTX_TYPE_U64 };
   const struct ptx_nir_symbol *obj[3];
   struct ptx_printf_conv conv[PTX_PRINTF_MAX_ARGS];
   nir_def *slots[PTX_PRINTF_MAX_ARGS], *args_addr = NULL, *result;
   enum ptx_nir_space args_space = PTX_NIR_NSPACES;
   char err[PRINTF_ERR_BYTES];
   const char *format;
   unsigned flen, nconv = 0, id, i;
   uint64_t args_at = 0;
   bool args_known = false;

   if (!call_objects(ctx, insn, call, obj) ||
       !read_format(ctx, insn, obj[0], &format, &flen))
      return false;

   if (!ptx_printf_parse(format, conv, PTX_PRINTF_MAX_ARGS, &nconv, err,
                         sizeof(err))) {
      ptx_nir_fail(ctx, insn->line, "%s", err);
      return false;
   }
   if (!intern(ctx, format, flen, insn->line, &id))
      return false;

   if (nconv) {
      args_known = ptx_nir_facts_value_at(ctx, obj[1]->offset, sizeof(uint64_t),
                                          &args_at, &args_space);
      if (!args_known)
         args_space = ptx_nir_spill_lookup(ctx, obj[1], 0, sizeof(uint64_t));
      if (!holds_arguments(args_space)) {
         ptx_nir_fail(ctx, insn->line, "the argument pointer of vprintf does "
                      "not name a state space: take it from a cvta or from "
                      "the address of an object");
         return false;
      }

      args_addr = args_known
         ? nir_imm_intN_t(&ctx->b, args_at, 64)
         : nir_load_deref(&ctx->b, ptx_nir_deref_of_address(
              ctx, PTX_NIR_LOCAL, nir_imm_intN_t(&ctx->b, obj[1]->offset, 64),
              &ty64));
   }

   for (i = 0; i < nconv; i++) {
      if (conv[i].kind == PTX_PRINTF_STRING) {
         unsigned sid;

         if (!read_string_arg(ctx, insn, args_known && args_space == PTX_NIR_LOCAL,
                              args_at, conv[i].offset, i, &sid))
            return false;
         slots[i] = nir_imm_intN_t(&ctx->b, sid, 64);
      } else {
         slots[i] = read_slot(ctx, &conv[i], args_addr, args_space);
      }
   }

   result = emit_record(ctx, id, nconv, slots);
   store_result(ctx, obj[2], result);
   return true;
}

void
ptx_nir_printf_report(struct ptx_nir_ctx *ctx)
{
   struct ptx_nir_printf *t = ctx->printf_table;
   uint8_t *data, *p;
   unsigned i;

   if (!ctx->out || !t || !t->n)
      return;

   data = ralloc_size(ctx->mem_ctx, t->bytes);
   p = data;
   memcpy(p, &(uint32_t){ t->n }, PTX_PRINTF_TABLE_WORD);
   p += PTX_PRINTF_TABLE_WORD;
   for (i = 0; i < t->n; i++) {
      memcpy(p, &(uint32_t){ t->entries[i].len }, PTX_PRINTF_TABLE_WORD);
      p += PTX_PRINTF_TABLE_WORD;
      memcpy(p, t->entries[i].text, t->entries[i].len);
      p += t->entries[i].len;
   }

   /* The bytes are counted where they are written: one place says the size. */
   assert((unsigned)(p - data) == t->bytes);
   ctx->out->printf_entries = t->n;
   ctx->out->printf_bytes = (unsigned)(p - data);
   ctx->out->printf_data = data;
}
