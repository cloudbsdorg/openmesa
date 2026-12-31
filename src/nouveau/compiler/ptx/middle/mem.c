/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/mem.c: the NIR builder of libnvptx (CloudBSD fork): ld, st and the
 * state spaces they name.
 */

#include "ptx_nir_insns.h"

/* The state space a modifier of the instruction names, or NSPACES. */
static enum ptx_nir_space
modifier_space(const struct ptx_insn *insn)
{
   enum ptx_nir_space space;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_space_of_modifier(insn->modifiers[i], &space))
         return space;
   }

   return PTX_NIR_NSPACES;
}

/*
 * The .param object of a call (or the parameter of an inlined function) that
 * an address names, or NULL: the address of a kernel parameter names none.
 */
const struct ptx_nir_symbol *
ptx_nir_param_object(struct ptx_nir_ctx *ctx, const struct ptx_operand *base)
{
   const struct ptx_nir_symbol *sym;

   if (!base || base->kind != PTX_OPERAND_SYMBOL)
      return NULL;

   sym = ptx_nir_find_symbol(ctx, base->name);

   return sym && sym->is_param ? sym : NULL;
}

/*
 * The base of an address as the spill map knows it: the variable of a
 * register or the object of the module.  NULL when the base is neither.
 */
static const void *
address_base(struct ptx_nir_ctx *ctx, const struct ptx_operand *base)
{
   if (!base)
      return NULL;

   if (base->kind == PTX_OPERAND_REG) {
      struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, base->name);

      return reg ? reg->var : NULL;
   }

   if (base->kind == PTX_OPERAND_SYMBOL)
      return ptx_nir_find_symbol(ctx, base->name);

   return NULL;
}

/* Forget the pointers spilled through the address based on a variable. */
void
ptx_nir_spill_forget(struct ptx_nir_ctx *ctx, const void *base)
{
   unsigned i, n = 0;

   for (i = 0; i < ctx->nspills; i++) {
      if (ctx->spills[i].base == base)
         continue;
      ctx->spills[n++] = ctx->spills[i];
   }
   if (n != ctx->nspills)
      ctx->spill_gen++;
   ctx->nspills = n;
}

/*
 * Remember the space of the value stored at an address of the local memory.
 * A store over the same bytes of the same base replaces the entry; a load
 * that the map does not cover is unknown, never guessed.
 *
 * CloudBSD fork: the map assumes that two stores through different bases do
 * not overlap.  That is what the PTX of a compiler does with the stack: each
 * spill has its own slot, and a dynamic store into an array is laid out
 * beside the slots, not over them.  A hand-written kernel that stored
 * through two bases that overlap could get a stale space; it is a known
 * limit of this slice.
 */
void
ptx_nir_spill_record(struct ptx_nir_ctx *ctx, const void *base, uint64_t offset,
             unsigned bytes, enum ptx_nir_space space)
{
   unsigned i, n = 0;

   if (!base)
      return;

   for (i = 0; i < ctx->nspills; i++) {
      const struct ptx_nir_spill *s = &ctx->spills[i];

      if (s->base == base &&
          s->offset < offset + bytes && offset < s->offset + s->bytes)
         continue;
      ctx->spills[n++] = *s;
   }
   ctx->nspills = n;
   ctx->spill_gen++;

   /* A value of no known space is not kept: a slot that is not there has none. */
   if (space == PTX_NIR_NSPACES)
      return;

   ctx->spills = reralloc(ctx->mem_ctx, ctx->spills, struct ptx_nir_spill,
                          ctx->nspills + 1);
   ctx->spills[ctx->nspills++] = (struct ptx_nir_spill){
      .base = base,
      .offset = offset,
      .bytes = bytes,
      .space = space,
   };
}

void
ptx_nir_spill_record_conflict(struct ptx_nir_ctx *ctx, const void *base,
                              uint64_t offset, unsigned bytes)
{
   if (!base)
      return;

   ptx_nir_spill_record(ctx, base, offset, bytes, PTX_NIR_GLOBAL);
   ctx->spills[ctx->nspills - 1].space = PTX_NIR_NSPACES;
   ctx->spills[ctx->nspills - 1].conflict = true;
}

/* The space of the value stored at an address, or NSPACES. */
enum ptx_nir_space
ptx_nir_spill_lookup(struct ptx_nir_ctx *ctx, const void *base, uint64_t offset,
             unsigned bytes)
{
   unsigned i;

   if (!base)
      return PTX_NIR_NSPACES;

   for (i = 0; i < ctx->nspills; i++) {
      const struct ptx_nir_spill *s = &ctx->spills[i];

      if (s->base == base && s->bytes == bytes && s->offset == offset)
         return s->space;
   }

   return PTX_NIR_NSPACES;
}

/*
 * CloudBSD fork: the value a store writes.  The ISA lets the source register
 * be wider than the type of the instruction: the low bits are written.  A
 * register narrower than the type is refused, and so is a float register
 * written as a narrower type (the builder has no half-float type).
 */
nir_def *
ptx_nir_store_value(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_operand *op, const struct ptx_nir_ty *ty)
{
   struct ptx_nir_ty src_ty;
   struct ptx_nir_reg *reg;

   if (op->kind != PTX_OPERAND_REG)
      return ptx_nir_operand_value(ctx, op, ty, insn);

   if (!ptx_nir_reg_ty(ctx, op->name, &src_ty, insn->line))
      return NULL;

   if (src_ty.bits < ty->bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                            "instruction %s writes %u bits; declare the register "
                            "wider or store a narrower type", op->name, src_ty.bits,
                   insn->opcode, ty->bits);
      return NULL;
   }

   if (src_ty.bits == ty->bits)
      return ptx_nir_operand_value(ctx, op, ty, insn);

   if (src_ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the register %s is a %s: a store of a float "
                            "register as a smaller type is not supported yet; "
                            "convert it with cvt first", op->name,
                   ptx_type_name(src_ty.type));
      return NULL;
   }

   if (ty->is_float) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s writes %s from the "
                            "register %s of type %s: declare the register as %s "
                            "or use mov to reinterpret it first", insn->opcode,
                   ptx_type_name(ty->type), op->name, ptx_type_name(src_ty.type),
                   ptx_type_name(ty->type));
      return NULL;
   }

   reg = ptx_nir_find_reg(ctx, op->name);
   return nir_u2uN(&ctx->b, nir_load_var(&ctx->b, reg->var), ty->bits);
}

/*
 * The state space of an access: the modifier the instruction names, or the
 * space the address names.  An address whose space is neither is refused.
 */
bool
ptx_nir_access_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_operand *addr_op, const char *verbs,
             enum ptx_nir_space *space)
{
   struct ptx_nir_reg *base_reg;

   /* CloudBSD fork: a table or a parameter address reads its constant buffer. */
   if (ptx_nir_kind_space(ctx, addr_op->base, space))
      return true;

   /*
    * CloudBSD fork: a register that holds no address of a table, a parameter,
    * a shared or a local object is a plain pointer: the space the instruction
    * names, or global (the launch passes global pointers).  The old guess of
    * the space of a register is not asked (constunit.c).
    */
   if (addr_op->base && addr_op->base->kind == PTX_OPERAND_REG &&
       ptx_nir_operand_kval(ctx, addr_op->base).kind == PTX_KIND_NONE) {
      *space = modifier_space(insn);
      if (*space == PTX_NIR_NSPACES) {
         *space = PTX_NIR_GLOBAL;
         if (ptx_nir_operand_space(ctx, addr_op->base) == PTX_NIR_NSPACES) /* a cvta.to.global pointer is known, not assumed */
            ptx_nir_note_assumed_global(insn);
      }
      return true;
   }

   *space = modifier_space(insn);

   /*
    * CloudBSD fork: a global access through the name or the address of a
    * .const object reads the constant data (clang writes the tables of a
    * program this way).  A .global object is writable memory of the module
    * data region and is not that.
    */
   if (*space == PTX_NIR_GLOBAL &&
       ptx_nir_operand_space(ctx, addr_op->base) == PTX_NIR_CONST)
      *space = PTX_NIR_CONST;
   if (*space != PTX_NIR_NSPACES)
      return true;

   *space = ptx_nir_operand_space(ctx, addr_op->base);
   if (*space != PTX_NIR_NSPACES)
      return true;

   if (addr_op->base && addr_op->base->kind == PTX_OPERAND_REG &&
       (base_reg = ptx_nir_find_reg(ctx, addr_op->base->name)) &&
       base_reg->space_conflict) {
      ptx_nir_fail(ctx, insn->line, "the address %s names one state space on "
                            "one way into this code and another, or none "
                            "known, on another way, so the instruction %s cannot take the "
                            "space from it: write .global, .shared or "
                            ".local on the instruction", addr_op->base->name,
                   insn->opcode);
   } else if (addr_op->base) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not name the state "
                            "space it %s, and the address %s does not name one: "
                            "write .global, .shared or .local, or take the address "
                            "from a cvta, an object or a 64-bit ld.param",
                   insn->opcode, verbs, addr_op->base->name);
   } else {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not name the state "
                            "space it %s, and the address does not name one: "
                            "write .global, .shared or .local, or take the address "
                            "from a cvta, an object or a 64-bit ld.param",
                   insn->opcode, verbs);
   }
   return false;
}

/*
 * CloudBSD fork: a load may name a type smaller than the register it writes
 * (ld.s32 into a .b64 register): the ISA extends the value to the register,
 * with sign extension for a signed type and zero extension for an unsigned or
 * bit type.  A load of more bits than the register holds is refused.  A
 * 64-bit value loaded from the kernel's parameters is a global address (the
 * launch passes global pointers), and a value loaded back from the local
 * memory keeps the space it was stored with.
 */
static bool
lower_load(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           enum ptx_nir_space space, nir_def *addr, const void *base,
           uint64_t offset, const struct ptx_nir_ty *ty, nir_variable *var)
{
   struct ptx_nir_ty dst_ty;
   unsigned bytes = (ty->bits + 7) / 8;
   enum ptx_nir_space prov = PTX_NIR_NSPACES;
   nir_def *value;

   if (!ptx_nir_reg_ty(ctx, insn->operands[0].name, &dst_ty, insn->line))
      return false;
   if (dst_ty.bits < ty->bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                            "instruction %s loads %u bits; declare the register "
                            "wider or load a narrower type", insn->operands[0].name,
                   dst_ty.bits, insn->opcode, ty->bits);
      return false;
   }

   /*
    * CloudBSD fork: read the space of the value before the destination is
    * written, so that a load through its own destination (ld.b64 %rd, [%rd])
    * keeps the space the destination was stored with.
    */
   if (space == PTX_NIR_PARAM && ty->bits == 64)
      prov = PTX_NIR_GLOBAL;
   else if (space == PTX_NIR_LOCAL)
      prov = ptx_nir_spill_lookup(ctx, base, offset, bytes);

   value = var ? nir_load_var(&ctx->b, var)
               : nir_load_deref(&ctx->b, ptx_nir_deref_of_address(ctx, space, addr, ty));
   if (dst_ty.bits > ty->bits)
      value = ptx_nir_widen(ctx, value, ty, dst_ty.bits);

   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, value, insn->line))
      return false;

   ptx_nir_set_reg_space(ctx, insn->operands[0].name, prov);
   if (space == PTX_NIR_LOCAL && ptx_nir_spill_conflicts(ctx, base, offset, bytes))
      ptx_nir_set_reg_conflict(ctx, insn->operands[0].name);

   return true;
}

/*
 * CloudBSD fork: the parameters of a kernel are the ones of the launch: they
 * are read only.  The builder refuses the store with the line of the
 * instruction, which the lowering cannot give: the NIR it lowers does not
 * carry the line of the statement it came from.  A store to the local memory
 * records the space of its value, so that a pointer spilled to the stack and
 * loaded back keeps it.
 */
static bool
lower_store(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            enum ptx_nir_space space, nir_def *addr, const void *base,
            uint64_t offset, const struct ptx_nir_ty *ty, nir_variable *var)
{
   unsigned bytes = (ty->bits + 7) / 8;
   nir_def *value;

   value = ptx_nir_store_value(ctx, insn, &insn->operands[1], ty);
   if (!value)
      return false;

   if (space == PTX_NIR_PARAM) {
      ptx_nir_fail(ctx, insn->line, "a store to the parameter space is not supported "
                            "yet");
      return false;
   }

   if (space == PTX_NIR_CONST) {
      ptx_nir_fail(ctx, insn->line, "a store to the constant data is refused: "
                            "an object of .const is read only; declare it .global if the kernel "
                            "must write it");
      return false;
   }

   if (var)
      nir_store_var(&ctx->b, var, value, 1);
   else
      nir_store_deref(&ctx->b, ptx_nir_deref_of_address(ctx, space, addr, ty), value, 1);

   if (space == PTX_NIR_LOCAL && ptx_nir_operand_conflicts(ctx, &insn->operands[1]))
      ptx_nir_spill_record_conflict(ctx, base, offset, bytes);
   else if (space == PTX_NIR_LOCAL)
      ptx_nir_spill_record(ctx, base, offset, bytes,
                   ptx_nir_operand_space(ctx, &insn->operands[1]));

   return true;
}


/*
 * The variable of a .param object of a call that the layout decided is a scalar (paramscalar.c: every access of it loads
 * or stores it whole, at its start, with its own width).  NULL for every other object, which is memory.
 */
static nir_variable *
scalar_param_var(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr_op, const struct ptx_nir_ty *ty,
                 unsigned nvec)
{
   struct ptx_nir_symbol *obj = (struct ptx_nir_symbol *)ptx_nir_param_object(ctx, addr_op->base);
   const struct glsl_type *type;

   if (!obj || !obj->scalar)
      return NULL;
   if (nvec != 1 || addr_op->offset != 0 || obj->size * 8 != ty->bits) {
      ptx_nir_fail_internal(ctx, 0, "internal error: the .param object %s was decided to be a scalar of a call and is accessed "
                                    "another way", addr_op->base->name);
      return NULL;
   }
   if (obj->var)
      return obj->var;
   type = ty->bits == 8 ? glsl_uint8_t_type() : ty->bits == 16 ? glsl_uint16_t_type()
        : ty->bits == 32 ? glsl_uint_type() : glsl_uint64_t_type();
   obj->var = nir_local_variable_create(ctx->impl, type, "param");
   return obj->var;
}

/* The access of a load or a store whose space and address operand are known: a variable of a call, or the address in its space. */
static bool
lower_access(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, enum ptx_nir_space space,
             const struct ptx_operand *addr_op, const struct ptx_nir_ty *ty, unsigned nvec)
{
   bool is_load = !strcmp(insn->opcode, "ld");
   nir_variable *var = scalar_param_var(ctx, addr_op, ty, nvec);
   nir_def *addr = var ? NULL : ptx_nir_address_value(ctx, addr_op, insn);
   const void *base = address_base(ctx, addr_op->base);
   uint64_t offset = (uint64_t)addr_op->offset;

   if (!var && !addr)
      return false;
   if (nvec > 1 && is_load)
      return ptx_nir_lower_load_vec(ctx, insn, space, addr, base, offset, ty, nvec);
   if (nvec > 1)
      return ptx_nir_lower_store_vec(ctx, insn, space, addr, base, offset, ty, nvec);
   if (is_load)
      return lower_load(ctx, insn, space, addr, base, offset, ty, var);
   return lower_store(ctx, insn, space, addr, base, offset, ty, var);
}

/*
 * ld: the read of a value.  st: the write of a value.
 *
 * A load and a store are the same instruction with the operands the other
 * way round: a load reads the address in its second operand and writes the
 * value in its first, a store writes the address in its first operand and
 * reads the value in its second.
 *
 * CloudBSD fork: the state space may be named by a modifier, as the ISA
 * writes it, or left out when the address is generic.  The builder then takes
 * the space the address names (a cvta, an object, a pointer loaded from the
 * kernel's parameters, an address plus an offset); an address whose space is
 * not known is refused rather than guessed.
 */
bool
ptx_nir_lower_mem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   enum ptx_nir_space space;
   bool is_load = !strcmp(insn->opcode, "ld");
   unsigned addr_operand = is_load ? 1 : 0;
   const struct ptx_operand *addr_op;
   const char *verb = is_load ? "read" : "write";
   const char *verbs = is_load ? "reads" : "writes";
   bool vec_ok;
   unsigned nvec = ptx_nir_vector_width(ctx, insn, &vec_ok);
   struct ptx_nir_access_sem sem;
   nir_variable_mode mode;

   if (!vec_ok || !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;
   if (nvec > 1) {
      if (!ptx_nir_check_vector_form(ctx, insn, &insn->operands[is_load ? 0 : 1], &ty,
                             nvec))
         return false;
   } else if (!ptx_nir_check_form(ctx, insn, 2, is_load)) {
      return false;
   }

   addr_op = &insn->operands[addr_operand];
   if (addr_op->kind != PTX_OPERAND_ADDRESS) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not %s an address",
                   insn->opcode, verb);
      return false;
   }

   if (!ptx_nir_access_space(ctx, insn, addr_op, verbs, &space))
      return false;

   /* CloudBSD fork: a parameter of a call is an object of local memory. */
   if (space == PTX_NIR_PARAM && ptx_nir_param_object(ctx, addr_op->base))
      space = PTX_NIR_LOCAL;

   if (!ptx_nir_parse_access_sem(ctx, insn, &sem))
      return false;
   mode = space == PTX_NIR_SHARED ? nir_var_mem_shared : nir_var_mem_global;
   if (sem.release)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, sem.scope, NIR_MEMORY_RELEASE, mode);
   if (!lower_access(ctx, insn, space, addr_op, &ty, nvec))
      return false;
   if (sem.acquire)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, sem.scope, NIR_MEMORY_ACQUIRE, mode);
   return true;
}
