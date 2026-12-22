/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/operand.c: the NIR builder of libnvptx (CloudBSD fork): special
 * registers, operands and the registers of a function.
 */

#include "ptx_nir_private.h"
#include "ptx_launch.h"

/* A special register: its name, the system value it reads, its components. */
struct ptx_nir_sreg {
   const char *name;
   nir_def *(*load)(nir_builder *b);
   unsigned ncomp;
};

static nir_def *
load_tid(nir_builder *b)
{
   return nir_load_local_invocation_id(b);
}

static nir_def *
load_ctaid(nir_builder *b)
{
   return nir_load_workgroup_id(b);
}

static nir_def *
load_ntid(nir_builder *b)
{
   return nir_load_workgroup_size(b);
}

static nir_def *
load_nctaid(nir_builder *b)
{
   return nir_load_num_workgroups(b);
}

/*
 * The special registers of PTX and the system values of NIR:
 *
 *   %tid      the index of the invocation in its work group
 *   %ctaid    the index of the work group in the grid
 *   %ntid     the number of invocations in a work group
 *   %nctaid   the number of work groups in the grid
 *
 * The system values have three components.  %tid has a fourth one in PTX,
 * which the ISA calls unused and always zero: the builder gives it the
 * value zero.  A component beyond what a register has is refused.
 */
static const struct ptx_nir_sreg ptx_nir_sregs[] = {
   { "tid", load_tid, 4 },
   { "ctaid", load_ctaid, 3 },
   { "ntid", load_ntid, 3 },
   { "nctaid", load_nctaid, 3 },
};

/* The value of a special register ("%tid.x", "%ctaid.y", ...). */
static nir_def *
sreg_value(struct ptx_nir_ctx *ctx, const char *name, unsigned line)
{
   const char *base = name + 1;
   const char *dot = strchr(base, '.');
   size_t len = dot ? (size_t)(dot - base) : strlen(base);
   const struct ptx_nir_sreg *sreg = NULL;
   unsigned comp = 0;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_sregs); i++) {
      if (strlen(ptx_nir_sregs[i].name) == len &&
          !strncmp(base, ptx_nir_sregs[i].name, len))
         sreg = &ptx_nir_sregs[i];
   }

   if (!sreg) {
      ptx_nir_fail(ctx, line, "the special register %s is not supported yet", name);
      return NULL;
   }

   if (dot) {
      static const char comps[] = "xyzw";
      const char *c = dot[1] ? strchr(comps, dot[1]) : NULL;

      /* One letter after the dot, and it names a component of the register. */
      if (!c || dot[2] || (unsigned)(c - comps) >= sreg->ncomp) {
         ptx_nir_fail(ctx, line, "the special register %s does not exist", name);
         return NULL;
      }
      comp = c - comps;
   }

   if (comp == 3)
      return nir_imm_int(&ctx->b, 0);

   return nir_channel(&ctx->b, sreg->load(&ctx->b), comp);
}

/*
 * Can a register of the declared type hold a value of the type of an
 * instruction?  A register of an untyped bit vector (the .b types) holds a
 * value of any kind of that width: the PTX of the NVPTX back-end declares
 * the float values of a kernel that way (see the corpus of the test).  A
 * register of a float type holds a float and nothing else, and a register
 * of an integer type holds an integer.
 */
static bool
reg_holds_ty(const struct ptx_nir_reg *reg, const struct ptx_nir_ty *ty)
{
   if (reg->ty.bits != ty->bits)
      return false;

   /*
    * An instruction of an untyped bit type (mov.b32, and.b32) moves the bits
    * of a register of any type of that width: mov.b32 %r1, %f1 is the way
    * PTX reads the bits of a float.
    */
   switch (ty->type) {
   case PTX_TYPE_B8:
   case PTX_TYPE_B16:
   case PTX_TYPE_B32:
   case PTX_TYPE_B64:
      return true;
   default:
      break;
   }

   switch (reg->type) {
   case PTX_TYPE_B8:
   case PTX_TYPE_B16:
   case PTX_TYPE_B32:
   case PTX_TYPE_B64:
      return true;
   default:
      return reg->ty.is_float == ty->is_float;
   }
}

/* The destination register of an instruction, or NULL with a diagnostic. */
struct ptx_nir_reg *
ptx_nir_dest_reg(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, insn->operands[0].name);

   if (!reg) {
      ptx_nir_fail(ctx, insn->line, "the destination %s is not declared: declare "
                            "it with .reg", insn->operands[0].name);
      return NULL;
   }
   return reg;
}

/*
 * Is a register a 32-bit integer register: 32 bits wide, not a predicate and
 * not a float?  The video instructions and the ballot/reduction destinations
 * take one.
 */
bool
ptx_nir_reg_is_int32(const struct ptx_nir_reg *reg)
{
   return reg->ty.bits == 32 && reg->type != PTX_TYPE_PRED &&
          !reg->ty.is_float;
}

/*
 * The value of a predicate operand: a .pred register, which the builder keeps
 * as a 32-bit value of 0 or 1, with the ISA's '!' (a negated predicate)
 * applied.  The instruction is named in a diagnostic.
 */
nir_def *
ptx_nir_predicate_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                        const struct ptx_insn *insn)
{
   struct ptx_nir_reg *reg;
   nir_def *p;

   if (op->kind != PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "the predicate of %s is not a register",
                   insn->opcode);
      return NULL;
   }

   reg = ptx_nir_find_reg(ctx, op->name);
   if (!reg) {
      ptx_nir_fail(ctx, insn->line, "the register %s is not declared", op->name);
      return NULL;
   }

   /*
    * A predicate is a .pred register: any other register would be read as a
    * value and its width would not be the width of a predicate.
    */
   if (reg->type != PTX_TYPE_PRED) {
      ptx_nir_fail(ctx, insn->line, "the operand %s of %s is a %s: %s takes a "
                            ".pred register", op->name, insn->opcode,
                   ptx_type_name(reg->type), insn->opcode);
      return NULL;
   }

   p = nir_load_var(&ctx->b, reg->var);
   if (op->neg)
      return nir_ieq(&ctx->b, p, nir_imm_int(&ctx->b, 0));
   return nir_ine(&ctx->b, p, nir_imm_int(&ctx->b, 0));
}

/* The value of an operand. */
nir_def *
ptx_nir_operand_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                      const struct ptx_nir_ty *ty, const struct ptx_insn *insn)
{
   unsigned line = insn->line;

   switch (op->kind) {
   case PTX_OPERAND_REG: {
      struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, op->name);

      if (!reg) {
         ptx_nir_fail(ctx, line, "the register %s is not declared", op->name);
         return NULL;
      }

      /*
       * The ISA says that the operands of an instruction have the type of
       * the instruction.  NIR checks the size of a value but not whether it
       * is a float or an integer, so the builder checks it: a float
       * operation on an integer register would add the bit patterns as if
       * they were floats.
       */
      if (!reg_holds_ty(reg, ty)) {
         ptx_nir_fail(ctx, line, "the register %s is a %s: the instruction %s needs "
               "the type %s", op->name, ptx_type_name(reg->type),
               insn->opcode, ptx_type_name(ty->type));
         return NULL;
      }

      return nir_load_var(&ctx->b, reg->var);
   }

   case PTX_OPERAND_SREG:
      return sreg_value(ctx, op->name, line);

   case PTX_OPERAND_IMM_INT:
      return nir_imm_intN_t(&ctx->b, op->imm_bits, ty->bits);

   case PTX_OPERAND_IMM_FLOAT: {
      if (op->fwidth == 32) {
         uint32_t bits = (uint32_t)op->fbits;
         float f;

         memcpy(&f, &bits, sizeof(f));
         return nir_imm_floatN_t(&ctx->b, f, 32);
      } else {
         uint64_t bits = op->fbits;
         double d;

         memcpy(&d, &bits, sizeof(d));
         return nir_imm_floatN_t(&ctx->b, d, 64);
      }
   }

   case PTX_OPERAND_SYMBOL: {
      uint64_t offset;
      const struct ptx_nir_symbol *obj = ptx_nir_find_symbol(ctx, op->name);

      /*
       * CloudBSD fork: a .global object is in the module data region: its
       * address is the base the launch wrote in the constant buffer plus
       * the offset of the object (ptx_launch.h).
       */
      if (obj && obj->in_region) {
         nir_def *base;

         if (ty->bits != 64) {
            ptx_nir_fail(ctx, line, "the address of the .global object %s is "
                         "64 bits wide: use a 64-bit register or type",
                         op->name);
            return NULL;
         }
         base = nir_ldc_nv(&ctx->b, 1, 64,
                                    nir_imm_int(&ctx->b, PTX_CBUF_INDEX),
                                    nir_imm_int(&ctx->b, PTX_CBUF_MODDATA),
                                    .access = ACCESS_CAN_REORDER, .align_mul = 8,
                                    .align_offset = 0);

         return nir_iadd_imm(&ctx->b, base, obj->offset);
      }

      if (!ptx_nir_symbol_offset(ctx, op->name, &offset)) {
         unsigned dline = ptx_nir_declared_line(ctx, op->name);

         /*
          * CloudBSD fork: a name that is declared somewhere else is not
          * missing: it is in another scope, in another kernel, or in a block
          * that has closed.  The diagnostic says where it is declared, so
          * that the reader does not look for a name that is there.
          */
         if (dline) {
            ptx_nir_fail(ctx, line, "the symbol %s is declared at line %u, not in "
                  "the scope of this use: it is in another scope, in another "
                  "kernel or in a block that has closed", op->name, dline);
         } else {
            ptx_nir_fail(ctx, line, "the symbol %s is not declared", op->name);
         }
         return NULL;
      }
      return nir_imm_intN_t(&ctx->b, offset, 64);
   }

   default:
      ptx_nir_fail(ctx, line, "the operand of the instruction is not supported yet");
      return NULL;
   }
}

/* The address of an address operand: its base and its offset. */
nir_def *
ptx_nir_address_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                      const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty = { 64, false, false, PTX_TYPE_B64 };
   nir_def *base = ptx_nir_operand_value(ctx, op->base, &ty, insn);

   if (!base)
      return NULL;

   if (op->offset != 0) {
      base = nir_iadd(&ctx->b, base,
                      nir_imm_intN_t(&ctx->b, (uint64_t)op->offset, 64));
   }

   return base;
}

/*
 * The dereference of the variable of a state space.  Like
 * nir_build_deref_var, but a pointer of the builder is 64 bits wide: the
 * addresses of PTX are 64 bits and the index of an array dereference is as
 * wide as the pointer, so a pointer of 32 bits would cut the address.
 */
static nir_deref_instr *
build_deref_var64(struct ptx_nir_ctx *ctx, nir_variable *var)
{
   nir_deref_instr *deref =
      nir_deref_instr_create(ctx->shader, nir_deref_type_var);

   deref->modes = (nir_variable_mode)var->data.mode;
   deref->type = var->type;
   deref->var = var;
   nir_def_init(&deref->instr, &deref->def, 1, 64);
   nir_builder_instr_insert(&ctx->b, &deref->instr);

   return deref;
}

/* The dereference of an address in a state space. */
nir_deref_instr *
ptx_nir_deref_of_address(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
                         nir_def *addr, const struct ptx_nir_ty *ty)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type = ptx_nir_glsl_type_of_access(ty);
   nir_deref_instr *base = build_deref_var64(ctx, arena->var);
   nir_deref_instr *elem;

   /* An address is 64 bits wide already: the index keeps all of it. */
   addr = nir_u2uN(&ctx->b, addr, 64);

   elem = nir_build_deref_array(&ctx->b, base, addr);
   return nir_build_deref_cast(&ctx->b, &elem->def, arena->mode, type, 0);
}

/* The type of the register of a name. */
bool
ptx_nir_reg_ty(struct ptx_nir_ctx *ctx, const char *name, struct ptx_nir_ty *ty,
               unsigned line)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, name);

   if (!reg) {
      ptx_nir_fail(ctx, line, "the register %s is not declared", name);
      return false;
   }

   *ty = reg->ty;
   return true;
}

/* Store a value in a register. */
bool
ptx_nir_store_to_reg(struct ptx_nir_ctx *ctx, const char *name, nir_def *value,
                     unsigned line)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, name);

   if (!reg) {
      ptx_nir_fail(ctx, line, "the register %s is not declared", name);
      return false;
   }

   nir_store_var(&ctx->b, reg->var, value, 1);

   /*
    * CloudBSD fork: an ordinary write makes the value's state space unknown,
    * and an address based on this register no longer names the memory the
    * pointers spilled through it were stored in.  The instructions that keep
    * an address (cvta, mov, add, sub, a load) set the space again after this.
    */
   reg->space = PTX_NIR_NSPACES;
   ptx_nir_spill_forget(ctx, reg->var);
   return true;
}

/*
 * The object of a name, or NULL: the alias of a call's parameter first, then
 * the scope of the statement being built.
 */
const struct ptx_nir_symbol *
ptx_nir_find_symbol(struct ptx_nir_ctx *ctx, const char *name)
{
   const struct ptx_nir_symbol *sym;

   sym = ctx->aliases ? ptx_nir_hash_find(ctx->aliases, name) : NULL;
   if (!sym)
      sym = ptx_nir_scope_find(ctx->scope ? ctx->scope : ctx->symbols, name);

   return sym;
}

/*
 * CloudBSD fork: the state space an operand names, when the builder knows it.
 * A register keeps the space of the address it holds; an object of the module
 * lives in the space it was declared in.
 */
enum ptx_nir_space
ptx_nir_operand_space(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   if (!op)
      return PTX_NIR_NSPACES;

   if (op->kind == PTX_OPERAND_REG) {
      struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, op->name);

      if (!reg || reg->ambiguous)
         return PTX_NIR_NSPACES;
      /*
       * After a label a branch back may bring the register another space
       * than the one it has now: the read is remembered, and a later write
       * of another space refuses the module (ptx_nir_set_reg_space).
       */
      if (reg->space != PTX_NIR_NSPACES && ctx->nlabels)
         reg->spaces_read |= 1u << reg->space;
      return reg->space;
   }

   if (op->kind == PTX_OPERAND_SYMBOL) {
      const struct ptx_nir_symbol *sym = ptx_nir_find_symbol(ctx, op->name);

      return sym ? sym->space : PTX_NIR_NSPACES;
   }

   return PTX_NIR_NSPACES;
}

/* Give a register the state space of the address it now holds. */
void
ptx_nir_set_reg_space(struct ptx_nir_ctx *ctx, const char *name,
                      enum ptx_nir_space space)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, name);
   unsigned others;

   if (!reg)
      return;

   if (space == PTX_NIR_NSPACES) {
      reg->space = space;
      return;
   }

   /*
    * The tracking is the last write in the order of the text.  Where two
    * known spaces are given to one register and a join can mix them (a label
    * was lowered, or the write is guarded) a later read may see either: the
    * register names no space from here on.  A space that was read after a
    * label cannot be changed at all, as a branch back reaches that read with
    * the new value: the module is refused.
    */
   others = (reg->spaces_set | reg->spaces_read) & ~(1u << space);
   if (others && (ctx->nlabels || ctx->guarded)) {
      if (reg->spaces_read & ~(1u << space)) {
         ptx_nir_fail(ctx, ctx->line, "the register %s is read as an address "
                      "of one state space and written here with another, "
                      "where a branch back reaches the read: use one "
                      "register for each state space", name);
         return;
      }
      reg->ambiguous = true;
   }
   reg->spaces_set |= 1u << space;
   reg->space = space;
}

/* Widen a value to the given width. */
nir_def *
ptx_nir_widen(struct ptx_nir_ctx *ctx, nir_def *value, const struct ptx_nir_ty *ty,
              unsigned bits)
{
   if (ty->is_signed)
      return nir_i2iN(&ctx->b, value, bits);

   return nir_u2uN(&ctx->b, value, bits);
}

/*
 * The form of an instruction: how many operands it has and, when it has a
 * destination, that the first operand is a register.  Every lowering asks
 * before it reads an operand.
 */
bool
ptx_nir_check_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   unsigned noperands, bool has_dest)
{
   if (insn->noperands != noperands) {
      ptx_nir_fail(ctx, insn->line,
                   "the instruction %s takes %u operand%s, not %u",
                   insn->opcode, noperands, noperands == 1 ? "" : "s",
                   insn->noperands);
      return false;
   }

   if (has_dest && insn->operands[0].kind != PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line,
                   "the first operand of the instruction %s is not a "
                   "register", insn->opcode);
      return false;
   }

   return true;
}

/*
 * The modifiers whose meaning the builder cannot give an operation: a
 * saturation, a rounding mode other than the default round to nearest and a
 * carry.  An operation that carries one is refused: ignoring it would
 * compute another value.
 */
static const char *const ptx_nir_unsupported_mods[] = {
   "sat", "rz", "rm", "rp", "rni", "rmi", "rpi", "cc",
};

bool
ptx_nir_refuse_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                         bool allow_sat)
{
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_unsupported_mods); i++) {
      if (allow_sat && !strcmp(ptx_nir_unsupported_mods[i], "sat"))
         continue;
      if (ptx_nir_has_modifier(insn, ptx_nir_unsupported_mods[i])) {
         ptx_nir_fail(ctx, insn->line,
                      "the modifier %s of the instruction %s is not "
                      "supported yet", ptx_nir_unsupported_mods[i],
                      insn->opcode);
         return false;
      }
   }

   return true;
}

bool
ptx_nir_refuse_ftz(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (!ptx_nir_has_modifier(insn, "ftz"))
      return true;

   ptx_nir_fail(ctx, insn->line, "the instruction %s has no .ftz form: remove "
                "the modifier", insn->opcode);
   return false;
}

bool
ptx_nir_refuse_packed_type(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                           const struct ptx_nir_ty *ty)
{
   if (ty->type != PTX_TYPE_BF16 && ty->type != PTX_TYPE_BF16X2 &&
       ty->type != PTX_TYPE_F16X2)
      return true;

   ptx_nir_fail(ctx, insn->line, "the instruction %s does not take the type "
                "%s in this compiler: convert the value with cvt to f32 and "
                "use the f32 form", insn->opcode, ptx_type_name(ty->type));
   return false;
}

/* The operation of the module that a name names. */
const struct ptx_nir_op *
ptx_nir_op_of_name(const struct ptx_nir_op *ops, unsigned nops, const char *name)
{
   unsigned i;

   for (i = 0; i < nops; i++) {
      if (!strcmp(name, ops[i].name))
         return &ops[i];
   }

   return NULL;
}
