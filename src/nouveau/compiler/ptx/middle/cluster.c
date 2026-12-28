/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/cluster.c: the NIR builder of libnvptx (CloudBSD fork): the
 * instructions of a thread block cluster.
 *
 * This device launches no cluster of more than one block (a kernel with a
 * larger .reqnctapercluster is refused, workgroup.c), so a cluster is its one
 * block:
 *
 *  - barrier.cluster.arrive orders the memory accesses of the thread as a
 *    release at the scope of the block (.relaxed makes no fence), and
 *    barrier.cluster.wait is the barrier of the block with the acquire, so the
 *    pair is what bar.sync is;
 *    the wait alone waits, because no thread leaves it before every thread
 *    of the block has been to the arrive that comes first in each thread;
 *  - mapa gives the address of a shared object in the block of a rank, and
 *    the only rank is 0 (the PTX ISA leaves any other rank undefined): the
 *    address is the one it was given;
 *  - getctarank gives the rank of the block that holds an address: 0.
 */

#include "ptx_nir_insns.h"

/* The memory a barrier orders: shared and global. */
#define PTX_NIR_CLUSTER_MODES (nir_var_mem_shared | nir_var_mem_global)

/* The semantic modifiers of a barrier.cluster. */
enum barrier_flag {
   BF_ARRIVE,
   BF_WAIT,
   BF_RELAXED,
   BF_RELEASE,
   BF_ACQUIRE,
   BF_COUNT,
};

static const char *const barrier_flag_names[BF_COUNT] = {
   "arrive", "wait", "relaxed", "release", "acquire",
};

/* A modifier written twice is refused. */
static bool
modifiers_distinct(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   const char *name)
{
   unsigned i, j;

   /* Time: O(n^2) in the few modifiers of an instruction. */
   for (i = 0; i < insn->nmodifiers; i++) {
      for (j = i + 1; j < insn->nmodifiers; j++) {
         if (!strcmp(insn->modifiers[i], insn->modifiers[j])) {
            ptx_nir_fail(ctx, insn->line, "the modifier .%s of %s is written "
                                  "twice; remove one of them",
                         insn->modifiers[i], name);
            return false;
         }
      }
   }

   return true;
}

/* mapa and getctarank take a type and the space .shared::cluster. */
static bool
address_modifiers_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   unsigned i, ntypes = 0;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      ntypes += ptx_nir_ty_of_modifier(m, &ty);
      if (strcmp(m, "shared::cluster") && !ptx_nir_ty_of_modifier(m, &ty)) {
         ptx_nir_fail(ctx, insn->line, "the modifier .%s of %s is not one it "
                               "takes: it takes one type, .u32 or .u64, and "
                               ".shared::cluster",
                      m, insn->opcode);
         return false;
      }
   }

   if (ntypes > 1) {
      ptx_nir_fail(ctx, insn->line, "%s names %u types: it takes one, .u32 "
                            "or .u64", insn->opcode, ntypes);
      return false;
   }

   return modifiers_distinct(ctx, insn, insn->opcode);
}

/* What the modifiers of a barrier.cluster say. */
struct barrier_form {
   bool has[BF_COUNT];
};

/* The modifiers of barrier.cluster; false and a diagnostic for another one. */
static bool
barrier_form_of(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                struct barrier_form *f)
{
   unsigned i, k;

   memset(f, 0, sizeof(*f));
   if (!modifiers_distinct(ctx, insn, "barrier.cluster"))
      return false;
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      for (k = 0; k < BF_COUNT; k++) {
         if (!strcmp(m, barrier_flag_names[k]))
            break;
      }
      if (k < BF_COUNT) {
         f->has[k] = true;
      } else if (strcmp(m, "cluster") && strcmp(m, "aligned")) {
         ptx_nir_fail(ctx, insn->line, "the modifier .%s of barrier.cluster is "
                               "not one it takes: .arrive, .wait, .relaxed, "
                               ".release, .acquire and .aligned are", m);
         return false;
      }
   }

   return true;
}

/* The semantic of an arrive is .release or .relaxed, and of a wait .acquire. */
static const char *
barrier_wrong_semantic(const struct barrier_form *f)
{
   if (f->has[BF_ARRIVE] && f->has[BF_ACQUIRE])
      return ".acquire";
   if (f->has[BF_ARRIVE] && f->has[BF_RELEASE] && f->has[BF_RELAXED])
      return "both .release and .relaxed";
   if (f->has[BF_WAIT] && f->has[BF_RELEASE])
      return ".release";
   if (f->has[BF_WAIT] && f->has[BF_RELAXED])
      return ".relaxed";

   return NULL;
}

/*
 * barrier.cluster.arrive{.release|.relaxed}{.aligned} and
 * barrier.cluster.wait{.acquire}{.aligned}.  The arrive releases by default
 * and with .release, and makes no fence with .relaxed; the wait acquires, by
 * default and with .acquire, and is the barrier of the block.  The semantic
 * of the other form (.acquire on an arrive, .release or .relaxed on a wait)
 * is not a form of the ISA.
 */
bool
ptx_nir_lower_barrier_cluster(struct ptx_nir_ctx *ctx,
                              const struct ptx_insn *insn)
{
   struct barrier_form f;
   const char *wrong;

   if (!ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_CLUSTER,
                           "barrier.cluster") ||
       !barrier_form_of(ctx, insn, &f))
      return false;

   if (f.has[BF_ARRIVE] == f.has[BF_WAIT]) {
      ptx_nir_fail(ctx, insn->line, "barrier.cluster needs .arrive or .wait, "
                            "and not both");
      return false;
   }
   wrong = barrier_wrong_semantic(&f);
   if (wrong) {
      ptx_nir_fail(ctx, insn->line, "barrier.cluster.%s takes %s, not %s",
                   f.has[BF_ARRIVE] ? "arrive" : "wait",
                   f.has[BF_ARRIVE] ? ".release or .relaxed" : ".acquire", wrong);
      return false;
   }
   if (insn->noperands != 0) {
      ptx_nir_fail(ctx, insn->line, "barrier.cluster takes no operand, not %u",
                   insn->noperands);
      return false;
   }

   if (f.has[BF_WAIT]) {
      ptx_nir_emit_barrier(ctx, SCOPE_WORKGROUP, SCOPE_WORKGROUP,
                           NIR_MEMORY_ACQUIRE, PTX_NIR_CLUSTER_MODES);
   } else if (!f.has[BF_RELAXED]) {
      ptx_nir_emit_barrier(ctx, SCOPE_NONE, SCOPE_WORKGROUP,
                           NIR_MEMORY_RELEASE, PTX_NIR_CLUSTER_MODES);
   }

   return true;
}

/* An unsigned integer type of 32 or 64 bits: the type of an address of mapa. */
static bool
is_address_type(const struct ptx_nir_ty *ty)
{
   return ty->type == PTX_TYPE_U32 || ty->type == PTX_TYPE_U64;
}

/* The register that takes the result is an unsigned integer of the width. */
static bool
result_reg_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const struct ptx_nir_ty *dst, unsigned bits)
{
   const char *name = insn->operands[0].name;

   if (dst->bits != bits) {
      ptx_nir_fail(ctx, insn->line, "the result of %s is an integer of %u "
                            "bits: %s holds %u bits; write the result to a "
                            "register of %u bits", insn->opcode, bits, name,
                   dst->bits, bits);
      return false;
   }
   if (dst->is_float || dst->is_signed) {
      ptx_nir_fail(ctx, insn->line, "the result of %s is an unsigned integer: "
                            "%s is declared .%s; declare it .b%u or .u%u",
                   insn->opcode, name, ptx_type_name(dst->type), bits, bits);
      return false;
   }

   return true;
}

/*
 * The form shared by mapa and getctarank: the target, the modifiers, the
 * operand count, the address type, and the register that takes the result.
 */
static bool
address_insn_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                unsigned noperands, struct ptx_nir_ty *ty,
                struct ptx_nir_ty *dst)
{
   if (!ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_CLUSTER, insn->opcode) ||
       !address_modifiers_ok(ctx, insn) ||
       !ptx_nir_check_form(ctx, insn, noperands, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, ty))
      return false;

   if (!is_address_type(ty)) {
      ptx_nir_fail(ctx, insn->line, "%s takes .u32 or .u64, not .%s",
                   insn->opcode, ptx_type_name(ty->type));
      return false;
   }

   if (!ptx_nir_reg_ty(ctx, insn->operands[0].name, dst, insn->line))
      return false;

   /* With .shared::cluster the address is a shared one. */
   if (ptx_nir_has_modifier(insn, "shared::cluster")) {
      enum ptx_nir_space space = ptx_nir_operand_space(ctx, &insn->operands[1]);

      if (space != PTX_NIR_SHARED && space != PTX_NIR_NSPACES) {
         ptx_nir_fail(ctx, insn->line, "the address of %s.shared::cluster is "
                               "in the %s space: it takes a shared address",
                      insn->opcode, ptx_nir_space_names[space]);
         return false;
      }
   }

   return true;
}

/*
 * mapa{.shared::cluster}.type d, a, rank: the address in the block of a rank.
 * The type is .u32 or .u64, and the rank is a 32-bit integer.  A cluster of
 * this device is one block, so the address is the one it was given; the
 * .shared::cluster form names an address of the shared window of the cluster,
 * which is the shared memory of the block, and its result is one.
 */
bool
ptx_nir_lower_mapa(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct ptx_nir_ty rank_ty = { 32, false, false, PTX_TYPE_U32 };
   struct ptx_nir_ty ty, dst;
   enum ptx_nir_space space;
   nir_def *addr;

   if (!address_insn_ok(ctx, insn, 3, &ty, &dst))
      return false;

   if (!result_reg_ok(ctx, insn, &dst, ty.bits))
      return false;
   if (insn->operands[2].kind == PTX_OPERAND_IMM_INT &&
       insn->operands[2].imm_bits != 0) {
      ptx_nir_fail(ctx, insn->line, "the rank %llu of mapa does not exist: a "
                            "cluster of this device is one block, rank 0 (a "
                            "rank in a register is not checked and is "
                            "taken as 0)",
                   (unsigned long long)insn->operands[2].imm_bits);
      return false;
   }
   /*
    * The rank is checked as an operand and its value is not used: a rank in a
    * register is taken as 0, the one rank there is (the PTX ISA leaves a rank
    * outside the cluster undefined).
    */
   if (!ptx_nir_operand_value(ctx, &insn->operands[2], &rank_ty, insn))
      return false;

   addr = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!addr ||
       !ptx_nir_store_to_reg(ctx, insn->operands[0].name, addr, insn->line))
      return false;

   space = ptx_nir_has_modifier(insn, "shared::cluster")
              ? PTX_NIR_SHARED
              : ptx_nir_operand_space(ctx, &insn->operands[1]);
   if (space != PTX_NIR_NSPACES)
      ptx_nir_set_reg_space(ctx, insn->operands[0].name, space);

   return true;
}

/*
 * getctarank{.shared::cluster}.type d, a: the rank of the block of an
 * address.  The type is .u32 or .u64 and d is a 32-bit integer.
 */
bool
ptx_nir_lower_getctarank(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty, dst;

   if (!address_insn_ok(ctx, insn, 2, &ty, &dst))
      return false;

   if (!result_reg_ok(ctx, insn, &dst, 32))
      return false;

   if (!ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn))
      return false;

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_imm_int(&ctx->b, 0), insn->line);
}
