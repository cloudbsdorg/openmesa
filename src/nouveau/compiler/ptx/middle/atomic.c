/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/atomic.c: the NIR builder of libnvptx (CloudBSD fork): atom and red.
 */

#include "ptx_nir_private.h"
#include "ptx_nir_insns.h"

/* CloudBSD fork: NAK_ACCESS_SYSTEM_SCOPE */
#include "nak.h"

/* The atomic operations of PTX and the NIR operation of each form. */
static const struct {
   const char *name;
   nir_atomic_op sop, uop, fop; /* signed, unsigned and float forms */
} ptx_nir_atomics[] = {
   { "add", nir_atomic_op_iadd, nir_atomic_op_iadd, nir_atomic_op_fadd },
   { "min", nir_atomic_op_imin, nir_atomic_op_umin, 0 },
   { "max", nir_atomic_op_imax, nir_atomic_op_umax, 0 },
   { "inc", nir_atomic_op_inc_wrap, nir_atomic_op_inc_wrap, 0 },
   { "dec", nir_atomic_op_dec_wrap, nir_atomic_op_dec_wrap, 0 },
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
   bool have_ty, acquire, release, sys;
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
   a->have_ty = a->acquire = a->release = a->sys = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      mesa_scope s;
      enum ptx_nir_space space;
      bool is_sys;

      if (!strcmp(m, "shared::cluster") && !ptx_nir_cluster_space_ok(ctx, insn))
         return false;
      if (ptx_nir_space_of_modifier(m, &space)) {
         if (a->space != PTX_NIR_NSPACES) {
            ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one state "
                                  "space: write one", insn->opcode);
            return false;
         }
         a->space = space;
         continue;
      } else if (!strcmp(m, "relaxed")) {
         continue;
      } else if (!strcmp(m, "acquire")) {
         a->acquire = true;
      } else if (!strcmp(m, "release")) {
         a->release = true;
      } else if (!strcmp(m, "acq_rel")) {
         a->acquire = a->release = true;
      } else if (ptx_nir_scope_of_modifier(m, &s, &is_sys)) {
         /* CloudBSD fork: .sys is the cross-device scope of the fences. */
         a->scope = is_sys ? SCOPE_CROSS_DEVICE : s;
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

/*
 * CloudBSD fork: an atom or a red with no state space is generic (clang writes it so when the pointer is spilled to the stack and read back,
 * as an unoptimised build does).  It takes the space the address has, by the rule every access of the builder follows (ptx_nir_access_space):
 * the space the address was made in (a cvta, an object), or global for a plain pointer (the launch passes global pointers).  An address that
 * names a space the atomic has none in (local, a parameter, a constant) stays refused by name, by the check of the form.
 */
static void
infer_atom_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, struct ptx_nir_atom *a, unsigned first)
{
   enum ptx_nir_space space;

   if (a->space != PTX_NIR_NSPACES || insn->noperands <= first || insn->operands[first].kind != PTX_OPERAND_ADDRESS)
      return;
   if (ptx_nir_access_space(ctx, insn, &insn->operands[first], "operates on", &space))
      a->space = space;
}

/* Does the form of the atomic exist: its space, width and scope? */
static bool
check_atom_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_atom *a)
{
   if (a->op == ARRAY_SIZE(ptx_nir_atomics) || !a->have_ty) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs an operation and a "
                            "type", insn->opcode);
   } else if (!strcmp(insn->opcode, "red") &&
              (!strcmp(ptx_nir_atomics[a->op].name, "cas") ||
               !strcmp(ptx_nir_atomics[a->op].name, "exch"))) {
      /* The ISA: red has and, or, xor, add, inc, dec, min and max only. */
      ptx_nir_fail(ctx, insn->line, "red has no %s form: it is atom without the "
                            "old value, for and, or, xor, add, inc, dec, min and "
                            "max; use atom.%s", ptx_nir_atomics[a->op].name,
                   ptx_nir_atomics[a->op].name);
   } else if (a->space != PTX_NIR_GLOBAL && a->space != PTX_NIR_SHARED) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs .global or .shared, or an address "
                            "of one of them: an atomic of another memory is not supported",
                   insn->opcode);
   } else if ((!strcmp(ptx_nir_atomics[a->op].name, "inc") ||
               !strcmp(ptx_nir_atomics[a->op].name, "dec")) &&
              a->ty.type != PTX_TYPE_U32) {
      /* CloudBSD fork: the wrapping increment and decrement are .u32 forms. */
      ptx_nir_fail(ctx, insn->line, "%s.%s takes the type .u32, not .%s",
                   insn->opcode, ptx_nir_atomics[a->op].name,
                   ptx_type_name(a->ty.type));
   } else if (a->ty.bits != 32 && a->ty.bits != 64) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s works on 32 and 64 bits, not "
                            "%u", insn->opcode, a->ty.bits);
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

/* The atomic itself: shared or global, with or without a comparand.  A global
 * atomic at the PTX scope .sys carries the access bit that makes NAK encode
 * it at the system scope. */
static nir_def *
emit_atomic(nir_builder *bld, const struct ptx_nir_atom *a, nir_atomic_op aop,
            nir_def *addr, nir_def *value, nir_def *cmp)
{
   unsigned access = a->sys ? NAK_ACCESS_SYSTEM_SCOPE : 0;

   if (a->space == PTX_NIR_SHARED) {
      nir_def *off = nir_u2u32(bld, addr);

      if (cmp != NULL)
         return nir_shared_atomic_swap(bld, a->ty.bits, off, value, cmp,
                                       .base = 0, .atomic_op = aop);
      return nir_shared_atomic(bld, a->ty.bits, off, value, .base = 0,
                               .atomic_op = aop);
   }
   if (cmp != NULL)
      return nir_global_atomic_swap(bld, a->ty.bits, addr, value, cmp,
                                    .atomic_op = aop, .access = access);
   return nir_global_atomic(bld, a->ty.bits, addr, value, .atomic_op = aop,
                            .access = access);
}

/*
 * atom and red: an atomic read-modify-write of global or shared memory.
 * red is atom without the old value.  The semantic of the ISA (.release,
 * .acquire, .acq_rel) is a fence before, after or around the atomic;
 * .relaxed and none are the atomic alone.  The atomic is made at the scope
 * of the device for .cta and .gpu and at the system scope for .sys; the
 * fences of an acquire or a release take the scope the instruction names,
 * the system scope included.
 */
bool
ptx_nir_lower_atom(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool is_red = !strcmp(insn->opcode, "red");
   unsigned first = is_red ? 0 : 1; /* the operand of the address */
   struct ptx_nir_atom a;
   nir_atomic_op aop;
   unsigned nsrc;
   nir_def *addr, *value, *cmp = NULL, *res;
   nir_variable_mode mode;
   nir_builder *bld = &ctx->b;

   if (!parse_atom_mods(ctx, insn, &a))
      return false;
   infer_atom_space(ctx, insn, &a, first);
   if (!check_atom_form(ctx, insn, &a))
      return false;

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

   res = emit_atomic(bld, &a, aop, addr, value, cmp);

   if (a.acquire)
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, a.scope, NIR_MEMORY_ACQUIRE, mode);

   return is_red ? true : ptx_nir_store_to_reg(ctx, insn->operands[0].name, res,
                                               insn->line);
}
