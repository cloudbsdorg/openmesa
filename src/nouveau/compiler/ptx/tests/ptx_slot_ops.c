/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */


/*
 * ptx_slot_ops.c: the oracle of the frame memory: the operations of a
 * program (the stores and the loads the analysis is given) and the state of
 * the analysis they are given to.
 */

#include "ptx_slot_oracle.h"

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
struct ptx_nir_reg *
add_reg(struct oracle *o, const char *name, enum ptx_nir_kind kind)
{
   struct ptx_nir_reg *reg = rzalloc(o->mem_ctx, struct ptx_nir_reg);

   reg->type = PTX_TYPE_B64;
   reg->kval = ptx_nir_kv(kind, NULL);
   _mesa_hash_table_insert(o->regs, name, reg);
   return reg;
}

void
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
void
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
void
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
void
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

void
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
