/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/vec.c: the NIR builder of libnvptx (CloudBSD fork): ld and st of a
 * vector of two or more elements (ld.global.v4.u32 {a, b, c, d}, [addr]).
 *
 * The ISA reads and writes the elements one after the other from the
 * address, so a vector access is one NIR access of a vector type: one
 * load_global of four components, not four loads.  NAK then has the whole
 * access and makes the widest memory instruction the alignment allows.
 */

#include "ptx_nir_private.h"

/*
 * The widths of a vector the builder takes.  The parser reads a vector
 * operand of at most PTX_MAX_VECTOR (4) elements, so the v8 forms of the ISA
 * never reach the builder.
 */
enum ptx_nir_vec {
   PTX_NIR_VEC_V2 = 2,
   PTX_NIR_VEC_V4 = 4,
};

/* The widest vector, in bytes, that a state space other than the global takes. */
#define PTX_NIR_VEC_NON_GLOBAL_MAX_BYTES 16

/* The width a modifier names, or 0 when it is not a vector width. */
static unsigned
width_of_modifier(const char *mod)
{
   if (!strcmp(mod, "v2"))
      return PTX_NIR_VEC_V2;
   if (!strcmp(mod, "v4"))
      return PTX_NIR_VEC_V4;
   return 0;
}

/*
 * The width of the vector an instruction names: 1 when it names none.  A
 * word that looks like a width and is not one the builder takes (.v2 and
 * .v4; .v8 is valid PTX that the parser does not read) is refused rather
 * than ignored.
 */
bool
ptx_nir_vec_width(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  unsigned *width)
{
   unsigned i;

   *width = 1;
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      unsigned w = width_of_modifier(m);

      if (w) {
         if (*width != 1) {
            ptx_nir_fail(ctx, insn->line, "the instruction %s names a vector "
                                  "width twice", insn->opcode);
            return false;
         }
         *width = w;
      } else if (m[0] == 'v' && m[1] >= '0' && m[1] <= '9') {
         ptx_nir_fail(ctx, insn->line, "the vector width .%s of the instruction "
                               "%s is not supported (.v8 is valid PTX, but this "
                               "compiler reads vectors of two and four "
                               "elements): use .v2 or .v4", m, insn->opcode);
         return false;
      }
   }

   return true;
}

/*
 * Does the ISA have this vector: the type and the state space?  A vector of
 * 64-bit types of four elements is for global memory only (the ISA, ld and
 * st); every other form takes every state space.
 */
static bool
check_vec_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               enum ptx_nir_space space, const struct ptx_nir_ty *ty,
               unsigned width)
{
   unsigned bytes = width * ty->bits / 8;

   if (ty->type == PTX_TYPE_PRED) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes no vector of "
                            "predicates", insn->opcode);
      return false;
   }

   if (bytes > PTX_NIR_VEC_NON_GLOBAL_MAX_BYTES && space != PTX_NIR_GLOBAL) {
      ptx_nir_fail(ctx, insn->line, "the vector of %u bytes of the instruction "
                            "%s is for global memory only: %s takes at most "
                            "%u bytes", bytes, insn->opcode,
                   ptx_nir_space_names[space], PTX_NIR_VEC_NON_GLOBAL_MAX_BYTES);
      return false;
   }

   return true;
}

/*
 * The ISA asks the address of a vector to be a multiple of its size.  The
 * address of an object of the module is known: the object is at a known
 * offset of its space, and the space starts aligned.  An address that is
 * wrong for sure is refused; the address in a register is taken as the
 * program wrote it, as the ISA says it must be aligned.
 */
static bool
check_vec_alignment(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    enum ptx_nir_space space, const struct ptx_operand *addr_op,
                    unsigned bytes)
{
   const struct ptx_nir_symbol *sym;
   uint64_t addr, align;

   /* The parameter space is read one element at a time: no alignment needed. */
   if (space == PTX_NIR_PARAM || !addr_op->base ||
       addr_op->base->kind != PTX_OPERAND_SYMBOL)
      return true;

   sym = ptx_nir_find_symbol(ctx, addr_op->base->name);
   if (!sym)
      return true;

   align = MIN2(bytes, PTX_NIR_VEC_ALIGN_MAX);
   addr = sym->offset + (uint64_t)addr_op->offset;
   if (addr % align != 0) {
      ptx_nir_fail(ctx, insn->line, "the address %s%+lld of the vector access "
                            "is not a multiple of %llu: the ISA asks a vector "
                            "of %u bytes to be aligned to its size (checked "
                            "up to %u bytes); use an offset that is a multiple "
                            "of %llu or declare the object with .align %llu",
                   addr_op->base->name, (long long)addr_op->offset,
                   (unsigned long long)align, bytes, PTX_NIR_VEC_ALIGN_MAX,
                   (unsigned long long)align, (unsigned long long)align);
      return false;
   }

   return true;
}

/* The elements of a vector operand: the count must be the width. */
static bool
check_vec_operand(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  const struct ptx_operand *vec, unsigned width)
{
   if (vec->kind != PTX_OPERAND_VECTOR) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s.v%u takes a vector "
                            "operand in braces", insn->opcode, width);
      return false;
   }

   if (vec->nelems != width) {
      ptx_nir_fail(ctx, insn->line, "the vector operand of the instruction %s "
                            "names %u elements: the vector is %u wide",
                   insn->opcode, vec->nelems, width);
      return false;
   }

   return true;
}

/*
 * ld.v: one load of the whole vector, and each element goes to its register.
 * The space of every element is read before a register is written, so that
 * a load through one of its own destinations keeps the space of the value it
 * read, as the scalar load does.
 */
static bool
lower_vec_load(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               enum ptx_nir_space space, nir_def *addr, const void *base,
               uint64_t offset, const struct ptx_nir_ty *ty, unsigned width)
{
   const struct ptx_operand *vec = &insn->operands[0];
   enum ptx_nir_space prov[PTX_MAX_VECTOR];
   unsigned bytes = ty->bits / 8, i;
   nir_def *value;

   for (i = 0; i < width; i++) {
      struct ptx_nir_ty dst_ty;
      const struct ptx_operand *e = &vec->elems[i];

      prov[i] = PTX_NIR_NSPACES;
      if (e->kind == PTX_OPERAND_SINK)
         continue;
      if (e->kind != PTX_OPERAND_REG) {
         ptx_nir_fail(ctx, insn->line, "an element of the destination of the "
                               "instruction %s is not a register", insn->opcode);
         return false;
      }
      if (!ptx_nir_reg_ty(ctx, e->name, &dst_ty, insn->line))
         return false;
      if (dst_ty.bits < ty->bits) {
         ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                               "instruction %s loads %u bits; declare the "
                               "register wider or load a narrower type",
                      e->name, dst_ty.bits, insn->opcode, ty->bits);
         return false;
      }
      if (space == PTX_NIR_PARAM && ty->bits == 64)
         prov[i] = PTX_NIR_GLOBAL;
      else if (space == PTX_NIR_LOCAL)
         prov[i] = ptx_nir_spill_lookup(ctx, base, offset + i * bytes, bytes);
   }

   value = nir_load_deref(&ctx->b,
                          ptx_nir_deref_of_access(ctx, space, addr, ty, width));

   for (i = 0; i < width; i++) {
      const struct ptx_operand *e = &vec->elems[i];
      struct ptx_nir_ty dst_ty;
      nir_def *elem;

      if (e->kind == PTX_OPERAND_SINK)
         continue;

      ptx_nir_reg_ty(ctx, e->name, &dst_ty, insn->line);
      elem = nir_channel(&ctx->b, value, i);
      if (dst_ty.bits > ty->bits)
         elem = ptx_nir_widen(ctx, elem, ty, dst_ty.bits);
      if (!ptx_nir_store_to_reg(ctx, e->name, elem, insn->line))
         return false;
      ptx_nir_set_reg_space(ctx, e->name, prov[i]);
   }

   return true;
}

/*
 * The value of one element of a store: a register of the width of the type
 * or wider (the low bits are written), or an immediate.
 */
static nir_def *
vec_store_element(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  const struct ptx_operand *e, const struct ptx_nir_ty *ty)
{
   struct ptx_nir_ty src_ty;

   if (e->kind != PTX_OPERAND_REG)
      return ptx_nir_operand_value(ctx, e, ty, insn);

   if (!ptx_nir_reg_ty(ctx, e->name, &src_ty, insn->line))
      return NULL;

   if (src_ty.bits < ty->bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                            "instruction %s writes %u bits in each element of "
                            "the vector; declare the register wider or store "
                            "a narrower type", e->name, src_ty.bits,
                   insn->opcode, ty->bits);
      return NULL;
   }

   if (src_ty.bits == ty->bits)
      return ptx_nir_operand_value(ctx, e, ty, insn);

   /* A wider register of integers: the low bits are written, as st does. */
   if (src_ty.is_float || ty->is_float) {
      ptx_nir_fail(ctx, insn->line, "the register %s is a %s: the instruction "
                            "%s writes %s in each element; convert it with cvt "
                            "first", e->name, ptx_type_name(src_ty.type),
                   insn->opcode, ptx_type_name(ty->type));
      return NULL;
   }

   return nir_u2uN(&ctx->b, nir_load_var(&ctx->b, ptx_nir_find_reg(ctx, e->name)->var),
                   ty->bits);
}

/* st.v: the elements are gathered and written by one store. */
static bool
lower_vec_store(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                enum ptx_nir_space space, nir_def *addr, const void *base,
                uint64_t offset, const struct ptx_nir_ty *ty, unsigned width)
{
   const struct ptx_operand *vec = &insn->operands[1];
   nir_def *elems[PTX_MAX_VECTOR];
   unsigned bytes = ty->bits / 8, i;

   if (space == PTX_NIR_PARAM) {
      ptx_nir_fail(ctx, insn->line, "the parameter space is read only: a "
                            "kernel cannot store to it; use .local or "
                            ".global");
      return false;
   }

   for (i = 0; i < width; i++) {
      elems[i] = vec_store_element(ctx, insn, &vec->elems[i], ty);
      if (!elems[i])
         return false;
   }

   nir_store_deref(&ctx->b,
                   ptx_nir_deref_of_access(ctx, space, addr, ty, width),
                   nir_vec(&ctx->b, elems, width), BITFIELD_MASK(width));

   if (space == PTX_NIR_LOCAL) {
      for (i = 0; i < width; i++)
         ptx_nir_spill_record(ctx, base, offset + i * bytes, bytes,
                              ptx_nir_operand_space(ctx, &vec->elems[i]));
   }

   return true;
}

/*
 * ld and st of a vector: the form is checked (the width, the type, the state
 * space, the alignment and the operand), then the access is made.  The
 * address of the access is already lowered by the caller.
 */
bool
ptx_nir_lower_vec_mem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                      enum ptx_nir_space space, nir_def *addr, const void *base,
                      uint64_t offset, const struct ptx_nir_ty *ty,
                      unsigned width)
{
   bool is_load = !strcmp(insn->opcode, "ld");
   const struct ptx_operand *addr_op = &insn->operands[is_load ? 1 : 0];

   if (!check_vec_form(ctx, insn, space, ty, width) ||
       !check_vec_operand(ctx, insn, &insn->operands[is_load ? 0 : 1], width) ||
       !check_vec_alignment(ctx, insn, space, addr_op, width * ty->bits / 8))
      return false;

   if (is_load)
      return lower_vec_load(ctx, insn, space, addr, base, offset, ty, width);

   return lower_vec_store(ctx, insn, space, addr, base, offset, ty, width);
}
