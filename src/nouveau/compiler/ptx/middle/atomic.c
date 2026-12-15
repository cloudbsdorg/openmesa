/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/atomic.c: the NIR builder of libnvptx (CloudBSD fork): atom and red.
 */

#include "ptx_nir_private.h"

/* The atomic operations of PTX and the NIR operation of each form. */
static const struct {
   const char *name;
   nir_atomic_op sop, uop, fop; /* signed, unsigned and float forms */
} ptx_nir_atomics[] = {
   { "add", nir_atomic_op_iadd, nir_atomic_op_iadd, nir_atomic_op_fadd },
   { "min", nir_atomic_op_imin, nir_atomic_op_umin, 0 },
   { "max", nir_atomic_op_imax, nir_atomic_op_umax, 0 },
   { "and", nir_atomic_op_iand, nir_atomic_op_iand, 0 },
   { "or", nir_atomic_op_ior, nir_atomic_op_ior, 0 },
   { "xor", nir_atomic_op_ixor, nir_atomic_op_ixor, 0 },
   { "exch", nir_atomic_op_xchg, nir_atomic_op_xchg, 0 },
   { "cas", nir_atomic_op_cmpxchg, nir_atomic_op_cmpxchg, 0 },
};

/* What the modifiers of an atom or a red say. */
struct ptx_nir_atom {
   unsigned op; /* an index of ptx_nir_atomics, or the count when none */
   struct ptx_nir_ty ty;
   bool have_ty, acquire, release, sys, noftz;
   enum ptx_nir_space space;
   mesa_scope scope;
};

/* The atomic operation a modifier names, or the count of them. */
static unsigned
atomic_of_modifier(const char *m)
{
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(ptx_nir_atomics); k++) {
      if (!strcmp(m, ptx_nir_atomics[k].name))
         break;
   }
   return k;
}

static bool
parse_atom_mods(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                struct ptx_nir_atom *a)
{
   unsigned i;

   a->op = ARRAY_SIZE(ptx_nir_atomics);
   a->space = PTX_NIR_NSPACES;
   a->scope = SCOPE_DEVICE;
   a->have_ty = a->acquire = a->release = a->sys = a->noftz = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      mesa_scope s;
      bool is_sys;

      if (!strcmp(m, "noftz")) {
         /*
          * .noftz keeps the denormals of a float add, which is what the
          * atomic of the hardware does; it is for a float add only.
          */
         a->noftz = true;
      } else if (ptx_nir_space_of_modifier(m, &a->space) ||
                 !strcmp(m, "relaxed") || !strcmp(m, "v2") ||
                 !strcmp(m, "v4")) {
         /* The vector width is read by ptx_nir_vec_width. */
         continue;
      } else if (!strcmp(m, "acquire")) {
         a->acquire = true;
      } else if (!strcmp(m, "release")) {
         a->release = true;
      } else if (!strcmp(m, "acq_rel")) {
         a->acquire = a->release = true;
      } else if (ptx_nir_scope_of_modifier(m, &s, &is_sys)) {
         a->scope = s;
         a->sys = is_sys;
      } else if (ptx_nir_ty_of_modifier(m, &a->ty)) {
         a->have_ty = true;
      } else if (atomic_of_modifier(m) < ARRAY_SIZE(ptx_nir_atomics)) {
         a->op = atomic_of_modifier(m);
      } else {
         ptx_nir_fail(ctx, insn->line, "the atomic operation or modifier %s of the "
                               "instruction %s is not supported yet", m,
                      insn->opcode);
         return false;
      }
   }

   return true;
}

/* Does the form of the atomic exist: its space, width and scope? */
static bool
check_atom_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_atom *a)
{
   if (a->op == ARRAY_SIZE(ptx_nir_atomics) || !a->have_ty) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs an operation and a "
                            "type", insn->opcode);
   } else if (a->space != PTX_NIR_GLOBAL && a->space != PTX_NIR_SHARED) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs .global or .shared: an "
                            "atomic of another memory is not supported",
                   insn->opcode);
   } else if (a->ty.bits != 32 && a->ty.bits != 64) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s works on 32 and 64 bits, not "
                            "%u", insn->opcode, a->ty.bits);
   } else if (a->sys && (a->acquire || a->release)) {
      ptx_nir_fail(ctx, insn->line, "the scope .sys of %s with an acquire or a "
                            "release is not supported: NIR has no system "
                            "scope", insn->opcode);
   } else if (a->noftz && !a->ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the modifier .noftz of %s is for a float "
                            "add: the type .%s is not a float", insn->opcode,
                   ptx_type_name(a->ty.type));
   } else if (a->ty.type == PTX_TYPE_F16X2 || a->ty.type == PTX_TYPE_BF16X2) {
      ptx_nir_fail(ctx, insn->line, "the type .%s of %s is not supported: the "
                            "atomic add of NIR is on 32-bit floats, not on two "
                            "halves in a word", ptx_type_name(a->ty.type),
                   insn->opcode);
   } else if (a->ty.is_float && strcmp(ptx_nir_atomics[a->op].name, "add")) {
      ptx_nir_fail(ctx, insn->line, "the operation %s is not supported on floats",
                   ptx_nir_atomics[a->op].name);
   }

   return !ctx->failed;
}

/* The operands of the atomic: the destination, the address and the values. */
static bool
check_atom_operands(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    const struct ptx_nir_atom *a, bool is_red, unsigned nsrc)
{
   unsigned first = is_red ? 0 : 1;

   if (insn->noperands != first + 1 + nsrc) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s %s takes %u operands, not %u",
                   insn->opcode, ptx_nir_atomics[a->op].name, first + 1 + nsrc,
                   insn->noperands);
   } else if (!is_red && insn->operands[0].kind != PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "the first operand of the instruction %s is not "
                            "a register", insn->opcode);
   } else if (insn->operands[first].kind != PTX_OPERAND_ADDRESS) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not name an address",
                   insn->opcode);
   }

   return !ctx->failed;
}

/*
 * red.global.add.noftz.v2.f32 and .v4.f32 [a], {b, ...}: the ISA says the
 * atomicity of a vector reduction is that of each scalar element, not of the
 * whole vector, so the reduction is one atomic add for each element, at the
 * address of the element.
 */
static bool
lower_vec_red(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const struct ptx_nir_atom *a, unsigned width)
{
   const struct ptx_operand *vec = &insn->operands[1];
   nir_def *addr, *vals[PTX_MAX_VECTOR];
   unsigned i, bytes;

   if (strcmp(insn->opcode, "red")) {
      ptx_nir_fail(ctx, insn->line, "the vector form of atom is not in the ISA: "
                            "only red takes .v2 and .v4");
      return false;
   }
   if (a->space != PTX_NIR_GLOBAL) {
      ptx_nir_fail(ctx, insn->line, "red.v%u on .shared is not supported: the "
                            "vector form is for .global", width);
      return false;
   }
   if (a->ty.type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "red.v%u takes .f32, not .%s: NIR has no "
                            "atomic on halves, so use red.global.add.v%u.f32 "
                            "or one scalar red for each half", width,
                   ptx_type_name(a->ty.type), width);
      return false;
   }
   if (strcmp(ptx_nir_atomics[a->op].name, "add")) {
      ptx_nir_fail(ctx, insn->line, "red.v%u takes .add, not .%s", width,
                   ptx_nir_atomics[a->op].name);
      return false;
   }
   if (insn->noperands != 2 || insn->operands[0].kind != PTX_OPERAND_ADDRESS ||
       vec->kind != PTX_OPERAND_VECTOR || vec->nelems != width) {
      ptx_nir_fail(ctx, insn->line, "the vector form red.v%u takes an address and "
                            "a vector of %u values in braces", width, width);
      return false;
   }

   addr = ptx_nir_address_value(ctx, &insn->operands[0], insn);
   if (!addr)
      return false;
   for (i = 0; i < width; i++) {
      vals[i] = ptx_nir_operand_value(ctx, &vec->elems[i], &a->ty, insn);
      if (!vals[i])
         return false;
   }

   bytes = a->ty.bits / 8;
   if (a->release)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, a->scope, NIR_MEMORY_RELEASE,
                           nir_var_mem_global);
   for (i = 0; i < width; i++) {
      nir_global_atomic(&ctx->b, a->ty.bits,
                        nir_iadd_imm(&ctx->b, addr, i * bytes), vals[i],
                        .atomic_op = nir_atomic_op_fadd);
   }
   if (a->acquire)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, a->scope, NIR_MEMORY_ACQUIRE,
                           nir_var_mem_global);
   return true;
}

/* The atomic of the form: shared or global, with a compare or without. */
static nir_def *
emit_atomic(struct ptx_nir_ctx *ctx, const struct ptx_nir_atom *a,
            nir_atomic_op aop, nir_def *addr, nir_def *value, nir_def *cmp)
{
   nir_builder *bld = &ctx->b;

   if (a->space == PTX_NIR_SHARED) {
      nir_def *off = nir_u2u32(bld, addr);

      if (cmp)
         return nir_shared_atomic_swap(bld, a->ty.bits, off, value, cmp,
                                       .base = 0, .atomic_op = aop);
      return nir_shared_atomic(bld, a->ty.bits, off, value, .base = 0,
                               .atomic_op = aop);
   }

   if (cmp)
      return nir_global_atomic_swap(bld, a->ty.bits, addr, value, cmp,
                                    .atomic_op = aop);
   return nir_global_atomic(bld, a->ty.bits, addr, value, .atomic_op = aop);
}

/*
 * atom and red: an atomic read-modify-write of global or shared memory.
 * red is atom without the old value.  The semantic of the ISA (.release,
 * .acquire, .acq_rel) is a fence before, after or around the atomic;
 * .relaxed and none are the atomic alone.  The atomic is made at the scope
 * of the device whatever the scope says, which is enough for .cta and .gpu;
 * at .sys only a relaxed atomic is taken.
 */
bool
ptx_nir_lower_atom(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool is_red = !strcmp(insn->opcode, "red");
   unsigned first = is_red ? 0 : 1; /* the operand of the address */
   struct ptx_nir_atom a;
   nir_atomic_op aop;
   unsigned nsrc, width;
   nir_def *addr, *value, *cmp = NULL, *res;
   nir_variable_mode mode;

   if (!ptx_nir_vec_width(ctx, insn, &width) ||
       !parse_atom_mods(ctx, insn, &a) || !check_atom_form(ctx, insn, &a))
      return false;

   if (width > 1)
      return lower_vec_red(ctx, insn, &a, width);

   if (a.ty.is_float)
      aop = ptx_nir_atomics[a.op].fop;
   else
      aop = a.ty.is_signed ? ptx_nir_atomics[a.op].sop
                           : ptx_nir_atomics[a.op].uop;

   nsrc = aop == nir_atomic_op_cmpxchg ? 2 : 1;
   if (!check_atom_operands(ctx, insn, &a, is_red, nsrc))
      return false;

   addr = ptx_nir_address_value(ctx, &insn->operands[first], insn);
   value = ptx_nir_operand_value(ctx, &insn->operands[first + 1], &a.ty, insn);
   if (nsrc == 2)
      cmp = ptx_nir_operand_value(ctx, &insn->operands[first + 2], &a.ty, insn);
   if (!addr || !value || (nsrc == 2 && !cmp))
      return false;

   mode = a.space == PTX_NIR_SHARED ? nir_var_mem_shared : nir_var_mem_global;
   if (a.release)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, a.scope, NIR_MEMORY_RELEASE, mode);

   res = emit_atomic(ctx, &a, aop, addr, value, cmp);

   if (a.acquire)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, a.scope, NIR_MEMORY_ACQUIRE, mode);

   return is_red ? true : ptx_nir_store_to_reg(ctx, insn->operands[0].name, res,
                                               insn->line);
}
