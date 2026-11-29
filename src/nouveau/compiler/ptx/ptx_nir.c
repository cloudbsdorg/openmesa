/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir.c: the NIR builder of libnvptx, the PTX front end of native CUDA
 * (CloudBSD fork).
 *
 * The builder turns the syntax tree of a PTX module into NIR: every function
 * of the module becomes a NIR function and the entry functions of the module
 * become the entry points of a compute shader.
 *
 * The model
 * --------
 *
 * PTX has one flat address space: an address is a 64-bit integer and the
 * arithmetic on the addresses is integer arithmetic.  NIR has no flat
 * address space: a pointer names a memory space and the arithmetic on the
 * addresses is the arithmetic on the indices of an array.
 *
 * The builder therefore gives every state space of the module one NIR
 * variable: a byte-addressed array.  An address is a byte offset into the
 * variable of its space, so the arithmetic of PTX stays the arithmetic of
 * NIR: the offsets are 64-bit integers and they are added, subtracted and
 * multiplied as they are.
 *
 *   .param   the parameters of every function of the module
 *   .global  the memory the kernel works on
 *   .shared  the memory the invocations of a work group share
 *   .local   the memory of one invocation
 *
 * The parameter space holds the arguments of the kernels and the parameters
 * of the functions of the module.  It is a variable of its own because PTX
 * writes to it: a function that calls another one writes the arguments of
 * the call into the parameter space and the callee reads them there.
 *
 * The registers of a function are NIR variables of the mode
 * nir_var_function_temp.  They hold the value of the register until the
 * next instruction writes to it.  They are not SSA values yet: the pass
 * that turns the variables of a function into SSA values
 * (nir_lower_vars_to_ssa) needs a structured function, and the builder
 * does not build one yet.
 *
 * What the builder does not do: it does not call a function, it does not
 * synchronize the invocations of a work group and it does not touch the
 * vector types.  Each of them is refused with a message that names it.
 */

#include "ptx_nir.h"

#include "nir_builder.h"
#include "util/hash_table.h"
#include "util/u_math.h"
#include "util/u_string.h"

#include <stdarg.h>
#include <string.h>

/* The state spaces of the module, one arena each. */
enum ptx_nir_space {
   PTX_NIR_PARAM,
   PTX_NIR_GLOBAL,
   PTX_NIR_SHARED,
   PTX_NIR_LOCAL,
   PTX_NIR_NSPACES,
};

/* One state space: the variable that holds it and its layout. */
struct ptx_nir_arena {
   const char *name;
   nir_variable_mode mode;
   nir_variable *var;
   uint64_t size; /* the bytes the space holds */
   uint64_t used; /* the bytes that are taken */
};

/* The type of a value: its width and what it holds. */
struct ptx_nir_ty {
   unsigned bits;
   bool is_float;
   bool is_signed;
};

/* One register of the function being built. */
struct ptx_nir_reg {
   nir_variable *var;
   struct ptx_nir_ty ty;
};

/* One object of the module: a shared or a local array. */
struct ptx_nir_symbol {
   enum ptx_nir_space space;
   uint64_t offset;
};

/* The parameters of one function of the module. */
struct ptx_nir_layout {
   const struct ptx_func *func;
   struct hash_table *params; /* the name of a parameter to its offset */
};

/* The state of the build. */
struct ptx_nir_ctx {
   void *mem_ctx;
   nir_shader *shader;
   struct ptx_diag diag;
   bool failed;

   /* The arenas, one per state space. */
   struct ptx_nir_arena arenas[PTX_NIR_NSPACES];

   /* The objects of the module: the name of an object to where it lives. */
   struct hash_table *symbols;

   /* The layouts of the functions of the module. */
   struct ptx_nir_layout *layouts;
   unsigned nlayouts;

   /* The function being built. */
   const struct ptx_nir_layout *layout;
   nir_function *func;
   nir_function_impl *impl;
   nir_builder b;

   /* The registers of the function: the name of a register to its variable. */
   struct hash_table *regs;

   /* The labels of the function: the name of a label to its block. */
   struct hash_table *labels;

   /* The block the builder writes into, or NULL after a jump. */
   nir_block *block;

   /* The block the next statement goes into, when a branch made it. */
   nir_block *pending;
};

/* Report the first error of the build and stop. */
static void
fail(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...)
{
   va_list ap;

   if (ctx->failed)
      return;

   ctx->failed = true;
   ctx->diag.line = line;
   ctx->diag.col = 1;

   va_start(ap, fmt);
   vsnprintf(ctx->diag.msg, sizeof(ctx->diag.msg), fmt, ap);
   va_end(ap);
}

/* The type of a PTX type. */
static bool
ty_of_ptx_type(enum ptx_type type, struct ptx_nir_ty *ty)
{
   ty->bits = 0;
   ty->is_float = false;
   ty->is_signed = false;

   switch (type) {
   case PTX_TYPE_B8:
      ty->bits = 8;
      break;
   case PTX_TYPE_B16:
      ty->bits = 16;
      break;
   case PTX_TYPE_B32:
      ty->bits = 32;
      break;
   case PTX_TYPE_B64:
      ty->bits = 64;
      break;
   case PTX_TYPE_U8:
      ty->bits = 8;
      break;
   case PTX_TYPE_U16:
      ty->bits = 16;
      break;
   case PTX_TYPE_U32:
      ty->bits = 32;
      break;
   case PTX_TYPE_U64:
      ty->bits = 64;
      break;
   case PTX_TYPE_S8:
      ty->bits = 8;
      ty->is_signed = true;
      break;
   case PTX_TYPE_S16:
      ty->bits = 16;
      ty->is_signed = true;
      break;
   case PTX_TYPE_S32:
      ty->bits = 32;
      ty->is_signed = true;
      break;
   case PTX_TYPE_S64:
      ty->bits = 64;
      ty->is_signed = true;
      break;
   case PTX_TYPE_F32:
      ty->bits = 32;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_F64:
      ty->bits = 64;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_PRED:
      /* A predicate lives in a 32-bit register and holds 0 or 1. */
      ty->bits = 32;
      break;
   default:
      return false;
   }

   return true;
}

/*
 * The type a modifier names ("b32", "u32", "s32", "f32", ...).
 *
 * The parser holds the table of the names of the types, so the builder asks
 * it for the name of every type it knows instead of keeping a table of its
 * own.  A type the builder does not build (a 128-bit type, a half float)
 * is refused by ty_of_ptx_type.
 */
static bool
ty_of_modifier(const char *mod, struct ptx_nir_ty *ty)
{
   unsigned i;

   for (i = 0; i <= PTX_TYPE_F64; i++) {
      if (!strcmp(mod, ptx_type_name(i)))
         return ty_of_ptx_type(i, ty);
   }

   return false;
}

/* The glsl type of an access of the given type. */
static const struct glsl_type *
glsl_type_of_access(const struct ptx_nir_ty *ty)
{
   switch (ty->bits) {
   case 8:
      return glsl_uint8_t_type();
   case 16:
      return glsl_uint16_t_type();
   case 32:
      if (ty->is_float)
         return glsl_float_type();
      return ty->is_signed ? glsl_int_type() : glsl_uint_type();
   case 64:
      if (ty->is_float)
         return glsl_double_type();
      return ty->is_signed ? glsl_int64_t_type() : glsl_uint64_t_type();
   default:
      return NULL;
   }
}

/* The state space a modifier names ("param", "global", "shared", "local"). */
static bool
space_of_modifier(const char *mod, enum ptx_nir_space *space)
{
   if (!strcmp(mod, "param")) {
      *space = PTX_NIR_PARAM;
      return true;
   }
   if (!strcmp(mod, "global")) {
      *space = PTX_NIR_GLOBAL;
      return true;
   }
   if (!strcmp(mod, "shared")) {
      *space = PTX_NIR_SHARED;
      return true;
   }
   if (!strcmp(mod, "local")) {
      *space = PTX_NIR_LOCAL;
      return true;
   }

   return false;
}

/* Does the instruction have the given modifier? */
static bool
has_modifier(const struct ptx_insn *insn, const char *mod)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (!strcmp(insn->modifiers[i], mod))
         return true;
   }

   return false;
}

/* The type of an instruction: the modifier that names it. */
static bool
ty_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           struct ptx_nir_ty *ty)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ty_of_modifier(insn->modifiers[i], ty))
         return true;
   }

   fail(ctx, insn->line,
        "the instruction %s does not name the type of its operands", insn->opcode);
   return false;
}

/* The data of an entry of a hash table, or NULL when there is none. */
static void *
hash_find(struct hash_table *ht, const char *key)
{
   struct hash_entry *entry = _mesa_hash_table_search(ht, key);

   return entry ? entry->data : NULL;
}

/* The register of the name, or NULL when there is none. */
static struct ptx_nir_reg *
find_reg(struct ptx_nir_ctx *ctx, const char *name)
{
   return hash_find(ctx->regs, name);
}

/* The offset of a symbol in the space it lives in. */
static bool
symbol_offset(struct ptx_nir_ctx *ctx, const char *name, uint64_t *offset)
{
   struct ptx_nir_symbol *sym;

   if (ctx->layout && ctx->layout->params) {
      uint64_t *param = hash_find(ctx->layout->params, name);

      if (param) {
         *offset = *param;
         return true;
      }
   }

   sym = hash_find(ctx->symbols, name);
   if (sym) {
      *offset = sym->offset;
      return true;
   }

   return false;
}

/* The value of a special register ("%tid.x", "%ctaid.y", ...). */
static nir_def *
sreg_value(struct ptx_nir_ctx *ctx, const char *name, unsigned line)
{
   const char *base = name + 1;
   unsigned comp = 0;
   unsigned ncomp;
   nir_def *value;

   /*
    * The special registers of PTX and the system values of NIR:
    *
    *   %tid      the index of the invocation in its work group
    *   %ctaid    the index of the work group in the grid
    *   %ntid     the number of invocations in a work group
    *   %nctaid   the number of work groups in the grid
    *
    * The index of a thread has four components (x, y, z and w), the three
    * others have three (x, y and z).  A component beyond them is refused:
    * the value of the system value has no such component to take, and a
    * channel out of range would make the NIR invalid.
    */
   if (!strncmp(base, "nctaid", 6)) {
      value = nir_load_num_workgroups(&ctx->b);
      ncomp = 3;
   } else if (!strncmp(base, "ctaid", 5)) {
      value = nir_load_workgroup_id(&ctx->b);
      ncomp = 3;
   } else if (!strncmp(base, "ntid", 4)) {
      value = nir_load_workgroup_size(&ctx->b);
      ncomp = 3;
   } else if (!strncmp(base, "tid", 3)) {
      value = nir_load_local_invocation_id(&ctx->b);
      ncomp = 4;
   } else {
      fail(ctx, line, "the special register %s is not supported yet", name);
      return NULL;
   }

   if (strchr(base, '.')) {
      switch (base[strchr(base, '.') - base + 1]) {
      case 'x':
         comp = 0;
         break;
      case 'y':
         comp = 1;
         break;
      case 'z':
         comp = 2;
         break;
      case 'w':
         comp = 3;
         break;
      default:
         /* Not a component at all: the check below refuses it. */
         comp = ncomp;
         break;
      }

      if (comp >= ncomp) {
         fail(ctx, line, "the special register %s is not supported yet", name);
         return NULL;
      }
   }

   return nir_channel(&ctx->b, value, comp);
}

/* The value of an operand. */
static nir_def *
operand_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
              const struct ptx_nir_ty *ty, unsigned line)
{
   switch (op->kind) {
   case PTX_OPERAND_REG: {
      struct ptx_nir_reg *reg = find_reg(ctx, op->name);

      if (!reg) {
         fail(ctx, line, "the register %s is not declared", op->name);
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

      if (!symbol_offset(ctx, op->name, &offset)) {
         fail(ctx, line, "the symbol %s is not declared", op->name);
         return NULL;
      }
      return nir_imm_intN_t(&ctx->b, offset, 64);
   }

   default:
      fail(ctx, line, "the operand of the instruction is not supported yet");
      return NULL;
   }
}

/* The address of an address operand: its base and its offset. */
static nir_def *
address_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
              unsigned line)
{
   struct ptx_nir_ty ty = { 64, false, false };
   nir_def *base = operand_value(ctx, op->base, &ty, line);

   if (!base)
      return NULL;

   if (op->offset != 0) {
      base = nir_iadd(&ctx->b, base,
                      nir_imm_intN_t(&ctx->b, (uint64_t)op->offset, 64));
   }

   return base;
}

/* The dereference of an address in a state space. */
static nir_deref_instr *
deref_of_address(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
                 nir_def *addr, const struct ptx_nir_ty *ty)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type = glsl_type_of_access(ty);
   nir_deref_instr *base = nir_build_deref_var(&ctx->b, arena->var);
   nir_deref_instr *elem;

   /* The index of a dereference is as wide as a pointer. */
   addr = nir_u2uN(&ctx->b, addr, base->def.bit_size);

   elem = nir_build_deref_array(&ctx->b, base, addr);
   return nir_build_deref_cast(&ctx->b, &elem->def, arena->mode, type, 0);
}

/* The type of the register of a name. */
static bool
reg_ty(struct ptx_nir_ctx *ctx, const char *name, struct ptx_nir_ty *ty,
       unsigned line)
{
   struct ptx_nir_reg *reg = find_reg(ctx, name);

   if (!reg) {
      fail(ctx, line, "the register %s is not declared", name);
      return false;
   }

   *ty = reg->ty;
   return true;
}

/* Store a value in a register. */
static bool
store_to_reg(struct ptx_nir_ctx *ctx, const char *name, nir_def *value,
             unsigned line)
{
   struct ptx_nir_reg *reg = find_reg(ctx, name);

   if (!reg) {
      fail(ctx, line, "the register %s is not declared", name);
      return false;
   }

   nir_store_var(&ctx->b, reg->var, value, 1);
   return true;
}

/* Widen a value to the given width. */
static nir_def *
widen(struct ptx_nir_ctx *ctx, nir_def *value, const struct ptx_nir_ty *ty,
      unsigned bits)
{
   if (ty->is_signed)
      return nir_i2iN(&ctx->b, value, bits);

   return nir_u2uN(&ctx->b, value, bits);
}

/* mov: the copy of a value. */
static bool
lower_mov(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;

   if (!ty_of_insn(ctx, insn, &ty))
      return false;

   if (insn->noperands != 2) {
      fail(ctx, insn->line, "the instruction %s has the wrong number of "
                            "operands", insn->opcode);
      return false;
   }

   nir_def *value = operand_value(ctx, &insn->operands[1], &ty, insn->line);

   if (!value)
      return false;

   return store_to_reg(ctx, insn->operands[0].name, value, insn->line);
}

/*
 * An operation of the module: an arithmetic operation or a comparison.
 *
 * The tables below give the name of the operation and the NIR operation it
 * stands for on two floats, on two signed integers and on two unsigned
 * integers.  An operation of zero is one the operation does not have: the
 * comparisons of the unsigned integers have no float, and mad is a multiply
 * and an add, so it has an operation of its own.
 *
 * The operands go the other way round when the operation says so, because a
 * less-or-equal is a greater-or-equal with the operands the other way
 * round: NIR has no less-or-equal.
 */
struct ptx_nir_op {
   const char *name;
   nir_op float_op;
   nir_op signed_op;
   nir_op unsigned_op;
   bool swap;
   bool is_mad;
};

/* The arithmetic operations of the module. */
static const struct ptx_nir_op ptx_nir_ariths[] = {
   { "add", nir_op_fadd, nir_op_iadd, nir_op_iadd, false, false },
   { "sub", nir_op_fsub, nir_op_isub, nir_op_isub, false, false },
   { "mul", nir_op_fmul, nir_op_imul, nir_op_imul, false, false },
   { "mad", nir_op_ffma, 0, 0, false, true },
   { "div", nir_op_fdiv, nir_op_idiv, nir_op_udiv, false, false },
   { "rem", nir_op_fmod, nir_op_imod, nir_op_umod, false, false },
};

/* The operation of the module that a name names. */
static const struct ptx_nir_op *
op_of_name(const struct ptx_nir_op *ops, unsigned nops, const char *name)
{
   unsigned i;

   for (i = 0; i < nops; i++) {
      if (!strcmp(name, ops[i].name))
         return &ops[i];
   }

   return NULL;
}

/* The comparisons of the module. */
static const struct ptx_nir_op ptx_nir_cmps[] = {
   { "eq", nir_op_feq, nir_op_ieq, nir_op_ieq, false, false },
   { "ne", nir_op_fneo, nir_op_ine, nir_op_ine, false, false },
   { "lt", nir_op_flt, nir_op_ilt, nir_op_ult, false, false },
   { "le", nir_op_fge, nir_op_ige, nir_op_uge, true, false },
   { "gt", nir_op_flt, nir_op_ilt, nir_op_ult, true, false },
   { "ge", nir_op_fge, nir_op_ige, nir_op_uge, false, false },
   { "lo", 0, 0, nir_op_ult, false, false },
   { "ls", 0, 0, nir_op_uge, true, false },
   { "hi", 0, 0, nir_op_ult, true, false },
   { "hs", 0, 0, nir_op_uge, false, false },
};

/* The result of an arithmetic operation of the module. */
static nir_def *
arith_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
             const struct ptx_nir_ty *ty, nir_def *a, nir_def *b, nir_def *c)
{
   if (op->is_mad) {
      /* mad multiplies and adds: it is not one operation. */
      if (ty->is_float)
         return nir_build_alu3(&ctx->b, op->float_op, a, b, c);

      return nir_iadd(&ctx->b, nir_imul(&ctx->b, a, b), c);
   }

   if (ty->is_float)
      return nir_build_alu2(&ctx->b, op->float_op, a, b);
   if (ty->is_signed)
      return nir_build_alu2(&ctx->b, op->signed_op, a, b);

   return nir_build_alu2(&ctx->b, op->unsigned_op, a, b);
}

/* The arithmetic of the module: add, sub, mul, mad, div and rem. */
static bool
lower_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_op *op)
{
   struct ptx_nir_ty ty;
   struct ptx_nir_ty dst_ty;
   struct ptx_nir_ty src_ty;
   bool wide = has_modifier(insn, "wide");
   unsigned nops = insn->noperands;
   nir_def *a, *b, *c = NULL, *r;

   if (!ty_of_insn(ctx, insn, &ty))
      return false;

   /*
    * The result has the width of the register it goes into: a widening
    * operation names 32-bit operands and writes 64 bits.  Its sign and its
    * kind come from the type of the instruction.
    */
   if (!reg_ty(ctx, insn->operands[0].name, &dst_ty, insn->line))
      return false;
   dst_ty.is_float = ty.is_float;
   dst_ty.is_signed = ty.is_signed;

   if (nops != (op->is_mad ? 4u : 3u)) {
      fail(ctx, insn->line, "the instruction %s has the wrong number of "
                            "operands", insn->opcode);
      return false;
   }

   /* A widening operation takes 32-bit operands and gives a 64-bit result. */
   src_ty = ty;
   if (wide)
      src_ty.bits = 32;

   a = operand_value(ctx, &insn->operands[1], &src_ty, insn->line);
   b = operand_value(ctx, &insn->operands[2], &src_ty, insn->line);
   if (!a || !b)
      return false;

   if (op->is_mad) {
      c = operand_value(ctx, &insn->operands[3], &src_ty, insn->line);
      if (!c)
         return false;
   }

   if (wide) {
      a = widen(ctx, a, &src_ty, dst_ty.bits);
      b = widen(ctx, b, &src_ty, dst_ty.bits);
      if (c)
         c = widen(ctx, c, &src_ty, dst_ty.bits);
   }

   r = arith_result(ctx, op, &dst_ty, a, b, c);

   return store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* The result of a comparison of the module. */
static nir_def *
compare_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
               const struct ptx_nir_ty *ty, nir_def *a, nir_def *b, unsigned line)
{
   nir_op alu_op;
   nir_def *x = a;
   nir_def *y = b;

   if (ty->is_float)
      alu_op = op->float_op;
   else if (ty->is_signed && op->signed_op)
      alu_op = op->signed_op;
   else
      alu_op = op->unsigned_op;

   if (!alu_op) {
      fail(ctx, line, "the comparison %s of a float is not supported yet",
           op->name);
      return NULL;
   }

   if (op->swap) {
      x = b;
      y = a;
   }

   return nir_build_alu2(&ctx->b, alu_op, x, y);
}

/* setp: the comparison of two values. */
static bool
lower_setp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty, mod_ty;
   const struct ptx_nir_op *op = NULL;
   const char *unknown = NULL;
   nir_def *a, *b, *r;
   unsigned i;

   if (insn->noperands != 3) {
      fail(ctx, insn->line, "the instruction setp has the wrong number of "
                            "operands");
      return false;
   }

   if (!ty_of_insn(ctx, insn, &ty))
      return false;

   /*
    * One of the modifiers names the comparison and another one names the
    * type.  A modifier that names neither is a name the builder does not
    * know: it is the comparison the instruction should have named.
    */
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];

      op = op_of_name(ptx_nir_cmps, ARRAY_SIZE(ptx_nir_cmps), mod);
      if (op)
         break;

      if (!unknown && !ty_of_modifier(mod, &mod_ty))
         unknown = mod;
   }

   a = operand_value(ctx, &insn->operands[1], &ty, insn->line);
   b = operand_value(ctx, &insn->operands[2], &ty, insn->line);
   if (!a || !b)
      return false;

   if (!op) {
      if (!unknown) {
         fail(ctx, insn->line, "the instruction setp does not name its "
                               "comparison");
         return false;
      }

      if (ty.is_float)
         fail(ctx, insn->line, "the comparison %s of a float is not supported "
                               "yet", unknown);
      else
         fail(ctx, insn->line, "the comparison %s is not supported yet",
              unknown);
      return false;
   }

   r = compare_result(ctx, op, &ty, a, b, insn->line);
   if (!r)
      return false;

   /* A predicate is a 32-bit register that holds 0 or 1. */
   return store_to_reg(ctx, insn->operands[0].name, nir_b2i32(&ctx->b, r),
                        insn->line);
}

/* cvt: the conversion of a value. */
static bool
lower_cvt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, src;
   bool have_dst = false, have_src = false;
   nir_def *value, *r;
   unsigned i;

   if (insn->noperands != 2) {
      fail(ctx, insn->line, "the instruction cvt has the wrong number of "
                            "operands");
      return false;
   }

   /* The type modifiers name the destination and then the source. */
   for (i = 0; i < insn->nmodifiers; i++) {
      struct ptx_nir_ty ty;

      if (!ty_of_modifier(insn->modifiers[i], &ty))
         continue;

      if (!have_dst) {
         dst = ty;
         have_dst = true;
      } else if (!have_src) {
         src = ty;
         have_src = true;
      }
   }

   if (!have_dst) {
      fail(ctx, insn->line, "the instruction cvt does not name the type of "
                            "its result");
      return false;
   }

   if (!have_src)
      src = dst;

   value = operand_value(ctx, &insn->operands[1], &src, insn->line);
   if (!value)
      return false;

   if (src.is_float && dst.is_float)
      r = nir_f2fN(&ctx->b, value, dst.bits);
   else if (src.is_float && dst.is_signed)
      r = nir_f2iN(&ctx->b, value, dst.bits);
   else if (src.is_float)
      r = nir_f2uN(&ctx->b, value, dst.bits);
   else if (dst.is_float && src.is_signed)
      r = nir_i2fN(&ctx->b, value, dst.bits);
   else if (dst.is_float)
      r = nir_u2fN(&ctx->b, value, dst.bits);
   else if (src.is_signed)
      r = nir_i2iN(&ctx->b, value, dst.bits);
   else
      r = nir_u2uN(&ctx->b, value, dst.bits);

   return store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* cvta: the conversion of an address to the address of a state space. */
static bool
lower_cvta(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *value;

   if (insn->noperands != 2) {
      fail(ctx, insn->line, "the instruction cvta has the wrong number of "
                            "operands");
      return false;
   }

   if (!ty_of_insn(ctx, insn, &ty))
      return false;

   /*
    * An address is a byte offset into the variable of its space, so the
    * conversion of an address to the address of another space does not
    * change the value: the space of an address is named by the instruction
    * that reads or writes it.
    */
   value = operand_value(ctx, &insn->operands[1], &ty, insn->line);
   if (!value)
      return false;

   return store_to_reg(ctx, insn->operands[0].name, value, insn->line);
}

/* The state space the modifiers of an instruction name. */
static bool
space_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const char *verbs, enum ptx_nir_space *space)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (space_of_modifier(insn->modifiers[i], space))
         return true;
   }

   fail(ctx, insn->line, "the instruction %s does not name the state space "
                         "it %s", insn->opcode, verbs);
   return false;
}

/*
 * ld: the read of a value.  st: the write of a value.
 *
 * A load and a store are the same instruction with the operands the other
 * way round: a load reads the address in its second operand and writes the
 * value in its first, a store writes the address in its first operand and
 * reads the value in its second.
 */
static bool
lower_mem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   enum ptx_nir_space space;
   bool is_load = !strcmp(insn->opcode, "ld");
   unsigned addr_operand = is_load ? 1 : 0;
   const char *verb = is_load ? "read" : "write";
   const char *verbs = is_load ? "reads" : "writes";
   nir_def *addr, *value;

   if (insn->noperands != 2) {
      fail(ctx, insn->line, "the instruction %s has the wrong number of "
                            "operands", insn->opcode);
      return false;
   }

   if (!ty_of_insn(ctx, insn, &ty))
      return false;

   if (!space_of_insn(ctx, insn, verbs, &space))
      return false;

   if (insn->operands[addr_operand].kind != PTX_OPERAND_ADDRESS) {
      fail(ctx, insn->line, "the instruction %s does not %s an address",
           insn->opcode, verb);
      return false;
   }

   addr = address_value(ctx, &insn->operands[addr_operand], insn->line);
   if (!addr)
      return false;

   if (is_load) {
      value = nir_load_deref(&ctx->b, deref_of_address(ctx, space, addr, &ty));
      return store_to_reg(ctx, insn->operands[0].name, value, insn->line);
   }

   value = operand_value(ctx, &insn->operands[1], &ty, insn->line);
   if (!value)
      return false;

   nir_store_deref(&ctx->b, deref_of_address(ctx, space, addr, &ty), value, 1);
   return true;
}

/* A new block at the end of the body of the function. */
static nir_block *
new_block(struct ptx_nir_ctx *ctx)
{
   nir_block *block = nir_block_create(ctx->impl);

   block->cf_node.parent = &ctx->impl->cf_node;
   exec_list_push_tail(&ctx->impl->body, &block->cf_node.node);
   return block;
}

/* The block a label names. */
static nir_block *
find_label(struct ptx_nir_ctx *ctx, const char *name)
{
   return hash_find(ctx->labels, name);
}

/* bra: the jump to a label. */
static bool
lower_branch(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_stmt *next)
{
   nir_block *target;

   if (insn->noperands != 1) {
      fail(ctx, insn->line, "the instruction bra has the wrong number of "
                            "operands");
      return false;
   }

   target = find_label(ctx, insn->operands[0].name);
   if (!target) {
      fail(ctx, insn->line, "the label %s is not defined",
           insn->operands[0].name);
      return false;
   }

   if (insn->guard) {
      struct ptx_nir_reg *reg = find_reg(ctx, insn->guard);
      nir_def *value, *cond;
      nir_block *fallthrough;

      if (!reg) {
         fail(ctx, insn->line, "the register %s is not declared", insn->guard);
         return false;
      }

      value = nir_load_var(&ctx->b, reg->var);
      if (insn->guard_neg)
         cond = nir_ieq(&ctx->b, value, nir_imm_int(&ctx->b, 0));
      else
         cond = nir_ine(&ctx->b, value, nir_imm_int(&ctx->b, 0));

      /*
       * The branch that does not jump goes to the statement that follows
       * the branch.  That statement is a label or an instruction: a label
       * has a block of its own, an instruction goes into a block that is
       * made here.
       */
      if (next && next->kind == PTX_STMT_LABEL) {
         fallthrough = find_label(ctx, next->u.label);
      } else {
         fallthrough = new_block(ctx);
         ctx->pending = fallthrough;
      }

      nir_goto_if(&ctx->b, target, cond, fallthrough);
   } else {
      nir_goto(&ctx->b, target);
   }

   ctx->block = NULL;
   return true;
}

/* ret: the end of a function. */
static bool
lower_return(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_jump(&ctx->b, nir_jump_return);
   ctx->block = NULL;
   return true;
}

/* The instruction of a statement. */
static bool
lower_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           const struct ptx_stmt *next)
{
   const char *op = insn->opcode;
   const struct ptx_nir_op *arith;

   if (!strcmp(op, "mov"))
      return lower_mov(ctx, insn);

   arith = op_of_name(ptx_nir_ariths, ARRAY_SIZE(ptx_nir_ariths), op);
   if (arith)
      return lower_arith(ctx, insn, arith);

   if (!strcmp(op, "setp"))
      return lower_setp(ctx, insn);
   if (!strcmp(op, "cvt"))
      return lower_cvt(ctx, insn);
   if (!strcmp(op, "cvta"))
      return lower_cvta(ctx, insn);
   if (!strcmp(op, "ld") || !strcmp(op, "st"))
      return lower_mem(ctx, insn);
   if (!strcmp(op, "bra"))
      return lower_branch(ctx, insn, next);
   if (!strcmp(op, "ret"))
      return lower_return(ctx, insn);

   fail(ctx, insn->line, "the instruction %s is not supported yet", op);
   return false;
}

/* The variables of the registers a declaration names. */
static bool
declare_regs(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
             unsigned line)
{
   struct ptx_nir_ty ty;
   unsigned count, i;

   if (!ty_of_ptx_type(decl->type, &ty)) {
      fail(ctx, line, "the type of the register %s is not supported yet",
           decl->name);
      return false;
   }

   count = decl->param_count ? decl->param_count : 1;
   for (i = 0; i < count; i++) {
      const struct glsl_type *type = glsl_type_of_access(&ty);
      struct ptx_nir_reg *reg;
      nir_variable *var;
      char *name;

      if (decl->param_count)
         name = ralloc_asprintf(ctx->mem_ctx, "%s%u", decl->name, i);
      else
         name = ralloc_strdup(ctx->mem_ctx, decl->name);

      var = nir_local_variable_create(ctx->impl, type, name);

      reg = ralloc(ctx->mem_ctx, struct ptx_nir_reg);
      reg->var = var;
      reg->ty = ty;
      _mesa_hash_table_insert(ctx->regs, name, reg);
   }

   return true;
}

/* The declarations of a body, in the scopes they live in. */
static bool
declare_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
             unsigned nstmts)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_DECL:
         if (stmt->u.decl.space == PTX_SPACE_REG &&
             !declare_regs(ctx, &stmt->u.decl, stmt->line))
            return false;
         break;

      case PTX_STMT_SCOPE:
         if (!declare_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts))
            return false;
         break;

      default:
         break;
      }
   }

   return true;
}

/* The statements of a body, in the order they are lowered. */
struct ptx_nir_flat {
   const struct ptx_stmt **stmts;
   unsigned nstmts;
};

static void
flatten_body(const struct ptx_stmt *stmts, unsigned nstmts,
             struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      if (stmt->kind == PTX_STMT_SCOPE) {
         flatten_body(stmt->u.scope.stmts, stmt->u.scope.nstmts, flat);
         continue;
      }

      flat->stmts[flat->nstmts++] = stmt;
   }
}

/* The labels of a body get a block each. */
static bool
make_labels(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < flat->nstmts; i++) {
      const struct ptx_stmt *stmt = flat->stmts[i];
      nir_block *block;

      if (stmt->kind != PTX_STMT_LABEL)
         continue;

      block = nir_block_create(ctx->impl);
      _mesa_hash_table_insert(ctx->labels, stmt->u.label, block);
   }

   return true;
}

/* The body of a function. */
static bool
lower_body(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < flat->nstmts; i++) {
      const struct ptx_stmt *stmt = flat->stmts[i];
      const struct ptx_stmt *next =
         i + 1 < flat->nstmts ? flat->stmts[i + 1] : NULL;

      switch (stmt->kind) {
      case PTX_STMT_LABEL: {
         nir_block *label = find_label(ctx, stmt->u.label);

         if (ctx->block) {
            /* The block that ends here falls into the label. */
            nir_goto(&ctx->b, label);
         }

         label->cf_node.parent = &ctx->impl->cf_node;
         exec_list_push_tail(&ctx->impl->body, &label->cf_node.node);
         ctx->b.cursor = nir_after_block(label);
         ctx->block = label;
         ctx->pending = NULL;
         break;
      }

      case PTX_STMT_INSN:
         if (!ctx->block) {
            if (ctx->pending) {
               ctx->block = ctx->pending;
               ctx->pending = NULL;
            } else {
               ctx->block = new_block(ctx);
            }

            /* The builder writes into the block it is given, and the
             * block it was in may end with a jump.
             */
            ctx->b.cursor = nir_after_block(ctx->block);
         }

         if (!lower_insn(ctx, &stmt->u.insn, next))
            return false;
         break;

      default:
         break;
      }

      if (ctx->failed)
         return false;
   }

   return true;
}

/* Every block of the function ends with a jump. */
static void
end_blocks(struct ptx_nir_ctx *ctx)
{
   nir_foreach_block_unstructured(block, ctx->impl) {
      if (nir_block_ends_in_jump(block))
         continue;

      ctx->b.cursor = nir_after_block(block);
      nir_jump(&ctx->b, nir_jump_return);
   }
}

/* The function of the module. */
static bool
lower_func(struct ptx_nir_ctx *ctx, const struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   struct ptx_nir_flat flat;
   nir_block *start;

   ctx->layout = layout;
   ctx->func = nir_function_create(ctx->shader, func->name);
   ctx->func->is_entrypoint = func->is_entry;
   ctx->impl = nir_function_impl_create(ctx->func);
   ctx->impl->structured = false;
   ctx->b = nir_builder_create(ctx->impl);
   ctx->regs = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->labels = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->block = NULL;
   ctx->pending = NULL;

   /*
    * The implementation starts with a link from the start block to the end
    * block.  The body of the function replaces it.
    */
   start = nir_start_block(ctx->impl);
   nir_block_remove_pred(ctx->impl->end_block, start);
   start->successors[0] = NULL;
   ctx->block = start;
   ctx->b.cursor = nir_after_block(start);

   if (!declare_body(ctx, func->stmts, func->nstmts))
      return false;

   flat.stmts = ralloc_array(ctx->mem_ctx, const struct ptx_stmt *,
                              func->nstmts ? func->nstmts : 1);
   flat.nstmts = 0;
   flatten_body(func->stmts, func->nstmts, &flat);

   if (!make_labels(ctx, &flat))
      return false;

   if (!lower_body(ctx, &flat))
      return false;

   end_blocks(ctx);

   return true;
}

/* The size of an object of the module, in bytes. */
static bool
object_size(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
            unsigned line, uint64_t *size)
{
   struct ptx_nir_ty ty;

   if (!ty_of_ptx_type(decl->type, &ty)) {
      fail(ctx, line, "the type of the object %s is not supported yet",
           decl->name);
      return false;
   }

   if (decl->unsized) {
      fail(ctx, line, "the object %s has no size of its own, which is not "
                      "supported yet", decl->name);
      return false;
   }

   *size = (uint64_t)decl->count * ((ty.bits + 7) / 8);
   return true;
}

/* The alignment of an object of the module, in bytes. */
static unsigned
object_align(const struct ptx_decl *decl)
{
   unsigned size = (ptx_type_bits(decl->type) + 7) / 8;

   if (size == 0)
      size = 1;

   return MAX2(decl->align, size);
}

/* The declaration of an object of the module: it takes room in its space. */
static bool
layout_decl(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line)
{
   enum ptx_nir_space space;
   struct ptx_nir_arena *arena;
   struct ptx_nir_symbol *sym;
   uint64_t size, offset;

   switch (decl->space) {
   case PTX_SPACE_SHARED:
      space = PTX_NIR_SHARED;
      break;
   case PTX_SPACE_LOCAL:
      space = PTX_NIR_LOCAL;
      break;
   default:
      /* The other spaces hold no object. */
      return true;
   }

   if (!object_size(ctx, decl, line, &size))
      return false;

   arena = &ctx->arenas[space];
   offset = align64(arena->used, object_align(decl));
   arena->used = offset + size;

   sym = ralloc(ctx->mem_ctx, struct ptx_nir_symbol);
   sym->space = space;
   sym->offset = offset;
   _mesa_hash_table_insert(ctx->symbols, decl->name, sym);

   return true;
}

/* The declarations of a body of a function. */
static bool
layout_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
            unsigned nstmts)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_DECL:
         if (!layout_decl(ctx, &stmt->u.decl, stmt->line))
            return false;
         break;

      case PTX_STMT_SCOPE:
         if (!layout_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts))
            return false;
         break;

      default:
         break;
      }
   }

   return true;
}

/* The parameters of a function take room in the parameter space. */
static bool
layout_params(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   struct ptx_nir_arena *arena = &ctx->arenas[PTX_NIR_PARAM];
   unsigned i;

   for (i = 0; i < func->nparams; i++) {
      const struct ptx_decl *decl = &func->params[i];
      struct ptx_nir_ty ty;
      uint64_t *offset;
      unsigned size, align;

      if (!ty_of_ptx_type(decl->type, &ty)) {
         fail(ctx, decl->line, "the type of the parameter %s is not supported "
                               "yet", decl->name);
         return false;
      }

      size = (ty.bits + 7) / 8;
      align = MAX2(decl->align, size);
      if (align == 0)
         align = 1;

      arena->used = align64(arena->used, align);

      offset = ralloc(ctx->mem_ctx, uint64_t);
      *offset = arena->used;
      _mesa_hash_table_insert(layout->params, decl->name, offset);

      arena->used += size;
   }

   return true;
}

/* The layout of the module: where the objects and the parameters live. */
static bool
layout_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   unsigned i;

   ctx->nlayouts = module->nfuncs;
   ctx->layouts = ralloc_array(ctx->mem_ctx, struct ptx_nir_layout,
                               module->nfuncs ? module->nfuncs : 1);

   for (i = 0; i < module->ndecls; i++) {
      if (!layout_decl(ctx, &module->decls[i], module->decls[i].line))
         return false;
   }

   for (i = 0; i < module->nfuncs; i++) {
      ctx->layouts[i].func = &module->funcs[i];
      ctx->layouts[i].params =
         _mesa_string_hash_table_create(ctx->mem_ctx);

      if (!layout_params(ctx, &ctx->layouts[i]))
         return false;

      if (!layout_body(ctx, module->funcs[i].stmts, module->funcs[i].nstmts))
         return false;
   }

   return true;
}

/* The variable that holds a state space. */
static void
make_arena(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
           const char *name, nir_variable_mode mode, uint64_t size,
           bool runtime_size)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type;

   arena->name = name;
   arena->mode = mode;

   if (runtime_size)
      type = glsl_array_type(glsl_uint8_t_type(), 0, 1);
   else
      type = glsl_array_type(glsl_uint8_t_type(), size ? size : 1, 1);

   arena->var = nir_variable_create(ctx->shader, mode, type, name);
   arena->size = size;
}

/*
 * Build the NIR of a PTX module.
 *
 * See ptx_nir.h for what this returns and what it does with diag.
 */
struct nir_shader *
ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
           struct ptx_diag *diag)
{
   struct ptx_nir_ctx ctx;
   struct nir_shader_compiler_options options = { 0 };
   unsigned i;

   memset(&ctx, 0, sizeof(ctx));
   ctx.mem_ctx = mem_ctx;
   ctx.symbols = _mesa_string_hash_table_create(mem_ctx);

   if (!module) {
      fail(&ctx, 0, "there is no module to build");
      goto fail;
   }

   if (module->address_size != 64) {
      fail(&ctx, 0, "the address size %u is not supported yet",
           module->address_size);
      goto fail;
   }

   if (!layout_module(&ctx, module))
      goto fail;

   ctx.shader = nir_shader_create(mem_ctx, MESA_SHADER_COMPUTE, &options);

   /*
    * The global space stands for the memory the kernel works on.  Its size
    * is not known when the module is read, so the variable that holds it
    * has the size of a run time array and every access to it uses an index
    * that is only known at run time.
    */
   make_arena(&ctx, PTX_NIR_PARAM, "param", nir_var_mem_ssbo,
              ctx.arenas[PTX_NIR_PARAM].used, false);
   make_arena(&ctx, PTX_NIR_GLOBAL, "global", nir_var_mem_global, 0, true);
   make_arena(&ctx, PTX_NIR_SHARED, "shared", nir_var_mem_shared,
              ctx.arenas[PTX_NIR_SHARED].used, false);
   make_arena(&ctx, PTX_NIR_LOCAL, "local", nir_var_shader_temp,
              ctx.arenas[PTX_NIR_LOCAL].used, false);

   for (i = 0; i < module->nfuncs; i++) {
      if (!lower_func(&ctx, &ctx.layouts[i]))
         goto fail;

      /* The work group of a kernel is the size the module asks for. */
      if (ctx.layouts[i].func->is_entry && ctx.layouts[i].func->nmaxntid) {
         unsigned j;

         for (j = 0; j < 3; j++)
            ctx.shader->info.workgroup_size[j] =
               j < ctx.layouts[i].func->nmaxntid
                  ? ctx.layouts[i].func->maxntid[j]
                  : 1;
      }
   }

   /* The blocks of the functions are sorted and numbered, so that the NIR
    * can be checked and printed.
    */
   nir_foreach_function(func, ctx.shader) {
      nir_sort_unstructured_blocks(func->impl);
   }

   if (diag) {
      memset(diag, 0, sizeof(*diag));
   }

   return ctx.shader;

fail:
   if (diag) {
      *diag = ctx.diag;
   }

   return NULL;
}
