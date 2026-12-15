/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/mem.c: the NIR builder of libnvptx (CloudBSD fork): ld, st and the
 * state spaces they name.
 */

#include "ptx_nir_private.h"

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
static void
spill_record(struct ptx_nir_ctx *ctx, const void *base, uint64_t offset,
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

   ctx->spills = reralloc(ctx->mem_ctx, ctx->spills, struct ptx_nir_spill,
                          ctx->nspills + 1);
   ctx->spills[ctx->nspills++] = (struct ptx_nir_spill){
      .base = base,
      .offset = offset,
      .bytes = bytes,
      .space = space,
   };
}

/* The space of the value stored at an address, or NSPACES. */
static enum ptx_nir_space
spill_lookup(struct ptx_nir_ctx *ctx, const void *base, uint64_t offset,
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
static nir_def *
store_value(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_ty *ty)
{
   const struct ptx_operand *op = &insn->operands[1];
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
   *space = modifier_space(insn);
   if (*space != PTX_NIR_NSPACES)
      return true;

   *space = ptx_nir_operand_space(ctx, addr_op->base);
   if (*space != PTX_NIR_NSPACES)
      return true;

   if (addr_op->base) {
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
 * CloudBSD fork: the asynchronous global-to-shared copy and its group commit
 * and wait (SPEC.md 4 to 7).  The copy takes the shared address (its low 32
 * bits, the convention of the ordinary shared accesses), the global address,
 * the size, the cache level and the optional L2 prefetch; the descriptor is
 * the family's default pair, loaded from the constant bank slot of the
 * target (0x118, 0x208 or 0x358), and the valid-source predicate is the
 * always-true one.  The commit and the wait order the copies.  The offsets
 * are folded into the address registers by ptx_nir_address_value, so the
 * instruction's own offsets are zero.
 */
/*
 * CloudBSD fork: the four forms of cp.async, each one small enough for the
 * code-quality gate's complexity band.  SPEC.md 4 to 7 give the fields and
 * the sequences; the plain copy, the commit, the wait_group and wait_all are
 * what this item implements.
 */
static bool
lower_commit(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 0, false))
      return false;
   for (i = 2; i < insn->nmodifiers; i++) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of cp.async.commit_group "
                    "is not supported", insn->modifiers[i]);
      return false;
   }
   nir_cp_async_commit_nv(&ctx->b);
   return true;
}

static bool
lower_wait(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 0, false))
      return false;
   for (i = 2; i < insn->nmodifiers; i++) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of cp.async.wait_all is "
                    "not supported", insn->modifiers[i]);
      return false;
   }
   nir_cp_async_commit_nv(&ctx->b);
   nir_cp_async_wait_nv(&ctx->b, 0);
   return true;
}

static bool
lower_wait_group(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i;
   uint64_t count;

   if (!ptx_nir_check_form(ctx, insn, 1, false))
      return false;
   for (i = 2; i < insn->nmodifiers; i++) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of cp.async.wait_group "
                    "is not supported", insn->modifiers[i]);
      return false;
   }
   if (insn->operands[0].kind != PTX_OPERAND_IMM_INT) {
      ptx_nir_fail(ctx, insn->line, "the count of cp.async.wait_group must be "
                    "an immediate");
      return false;
   }
   count = (uint64_t)insn->operands[0].imm;
   if (count > 63)
      count = 63;
   nir_cp_async_wait_nv(&ctx->b, (unsigned)count);
   return true;
}

/* SPEC.md 4.4: the size field is 0 for 4 bytes, 1 for 8 and 2 for 16. */
static bool
copy_size_code(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               uint64_t size, const char *form, unsigned *code)
{
   if (size == 16)
      *code = 2;
   else if (size == 8)
      *code = 1;
   else if (size == 4)
      *code = 0;
   else {
      ptx_nir_fail(ctx, insn->line, "the size %llu of cp.async.%s is not 4, "
                    "8 or 16", (unsigned long long)size, form);
      return false;
   }
   return true;
}

static bool
lower_copy(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *form = insn->modifiers[1];
   nir_def *shared, *global, *descriptor, *valid;
   unsigned i, size_code, level_code, prefetch_code, slot;
   uint64_t size;
   unsigned sm;

   if (insn->nmodifiers < 4 ||
       strcmp(insn->modifiers[2], "shared") ||
       strcmp(insn->modifiers[3], "global")) {
      ptx_nir_fail(ctx, insn->line, "the instruction cp.async.%s needs the "
                    ".shared.global spelling", form);
      return false;
   }
   prefetch_code = 0;
   for (i = 4; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "L2::64B"))
         prefetch_code = 1;
      else if (!strcmp(m, "L2::128B"))
         prefetch_code = 2;
      else if (!strcmp(m, "L2::256B"))
         prefetch_code = 3;
      else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of cp.async.%s is not "
                       "supported", m, form);
         return false;
      }
   }
   if (!ptx_nir_check_form(ctx, insn, 3, false))
      return false;
   if (insn->operands[0].kind != PTX_OPERAND_ADDRESS ||
       insn->operands[1].kind != PTX_OPERAND_ADDRESS) {
      ptx_nir_fail(ctx, insn->line, "the first two operands of cp.async.%s "
                    "are the shared and the global address", form);
      return false;
   }
   if (insn->operands[2].kind != PTX_OPERAND_IMM_INT) {
      ptx_nir_fail(ctx, insn->line, "the size of cp.async.%s must be an "
                    "immediate 4, 8 or 16", form);
      return false;
   }
   size = (uint64_t)insn->operands[2].imm;
   if (!copy_size_code(ctx, insn, size, form, &size_code))
      return false;
   if (!strcmp(form, "cg") && size != 16) {
      ptx_nir_fail(ctx, insn->line, "cp.async.cg needs 16 bytes: use .ca for "
                    "4 or 8");
      return false;
   }
   level_code = !strcmp(form, "ca") ? 1 : 0;

   shared = ptx_nir_address_value(ctx, &insn->operands[0], insn);
   global = ptx_nir_address_value(ctx, &insn->operands[1], insn);
   if (!shared || !global)
      return false;

   sm = ctx->module->targets[0].sm;
   if (sm < 90)
      slot = 0x118;
   else if (sm < 100)
      slot = 0x208;
   else
      slot = 0x358;

   descriptor = nir_ldc_nv(&ctx->b, 2, 32,
                           nir_imm_int(&ctx->b, PTX_CBUF_INDEX),
                           nir_imm_int(&ctx->b, slot),
                           .access = ACCESS_CAN_REORDER, .align_mul = 8,
                           .align_offset = 0);
   valid = nir_imm_int(&ctx->b, 1);

   nir_cp_async_nv(&ctx->b, nir_u2u32(&ctx->b, shared),
                   nir_unpack_64_2x32(&ctx->b, global), descriptor, valid,
                   0, 0, size_code, level_code, prefetch_code, 0, 0, 0);
   return true;
}

bool
ptx_nir_lower_cp_async(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *form;

   if (insn->nmodifiers < 2 || strcmp(insn->modifiers[0], "async")) {
      ptx_nir_fail(ctx, insn->line, "the instruction cp.async needs .async: use "
                   "cp.async.cg.shared.global, cp.async.commit_group, "
                   "cp.async.wait_group or cp.async.wait_all");
      return false;
   }

   form = insn->modifiers[1];

   if (!strcmp(form, "commit_group"))
      return lower_commit(ctx, insn);
   if (!strcmp(form, "wait_all"))
      return lower_wait(ctx, insn);
   if (!strcmp(form, "wait_group"))
      return lower_wait_group(ctx, insn);
   if (!strcmp(form, "cg") || !strcmp(form, "ca"))
      return lower_copy(ctx, insn);

   ptx_nir_fail(ctx, insn->line, "the instruction cp.async.%s is not supported",
                form);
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
           uint64_t offset, const struct ptx_nir_ty *ty)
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
      prov = spill_lookup(ctx, base, offset, bytes);

   value = nir_load_deref(&ctx->b, ptx_nir_deref_of_address(ctx, space, addr, ty));
   if (dst_ty.bits > ty->bits)
      value = ptx_nir_widen(ctx, value, ty, dst_ty.bits);

   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, value, insn->line))
      return false;

   ptx_nir_set_reg_space(ctx, insn->operands[0].name, prov);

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
            uint64_t offset, const struct ptx_nir_ty *ty)
{
   unsigned bytes = (ty->bits + 7) / 8;
   nir_def *value;

   value = store_value(ctx, insn, ty);
   if (!value)
      return false;

   if (space == PTX_NIR_PARAM) {
      ptx_nir_fail(ctx, insn->line, "a store to the parameter space is not supported "
                            "yet");
      return false;
   }

   nir_store_deref(&ctx->b, ptx_nir_deref_of_address(ctx, space, addr, ty), value, 1);

   if (space == PTX_NIR_LOCAL)
      spill_record(ctx, base, offset, bytes,
                   ptx_nir_operand_space(ctx, &insn->operands[1]));

   return true;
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
   const void *base;
   uint64_t offset;
   nir_def *addr;

   if (!ptx_nir_check_form(ctx, insn, 2, is_load) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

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

   addr = ptx_nir_address_value(ctx, addr_op, insn);
   if (!addr)
      return false;

   base = address_base(ctx, addr_op->base);
   offset = (uint64_t)addr_op->offset;

   if (is_load)
      return lower_load(ctx, insn, space, addr, base, offset, &ty);

   return lower_store(ctx, insn, space, addr, base, offset, &ty);
}
