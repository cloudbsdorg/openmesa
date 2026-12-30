/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/memsem.c: the memory semantic of ld and st (CloudBSD fork): the
 * modifiers .acquire and .release and the scope they need.
 */

#include "ptx_nir_insns.h"

#include <limits.h>

/* The first target of the forms that name the cluster (the PTX ISA: sm_90). */
#define PTX_NIR_FIRST_CLUSTER_SM 90

/* The lowest target of the module. */
static unsigned
lowest_target(const struct ptx_nir_ctx *ctx)
{
   unsigned i, sm = UINT_MAX;

   for (i = 0; i < ctx->module->ntargets; i++)
      sm = MIN2(sm, ctx->module->targets[i].sm);
   return sm == UINT_MAX ? 0 : sm;
}

/*
 * .shared::cluster names the shared window of the whole cluster.  A cluster of
 * this device is always ONE block, so the window is the block's own shared
 * memory and a read or write through it is the access it asks for.  That
 * holds only while no cluster of more than one block can exist, and every way
 * to one is refused:
 *   - the compiler: .reqnctapercluster above 1 is refused (workgroup.c,
 *     check_cluster_size), and so is .explicitcluster (read by the parser and
 *     refused there with its reason); .maxclusterrank is only a bound;
 *   - the driver library (lib/libcuda/cuda_launch_ex.c, cuda_func_attr.c): a
 *     launch with CLUSTER_DIMENSION or PREFERRED_CLUSTER_DIMENSION other than
 *     1,1,1 and every cluster attribute of a kernel are refused.
 * Whoever builds a real cluster has to change both and this function: until
 * then the contract tests of each side (tests/features/cluster.c,
 * test_cluster_contract, and tests/libcuda/kernel_launch_test.c) fail and say so.
 * The form exists from sm_90 only: below it the refusal names the target.
 */
bool
ptx_nir_cluster_space_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned sm = lowest_target(ctx);

   if (sm >= PTX_NIR_FIRST_CLUSTER_SM)
      return true;
   ptx_nir_fail(ctx, insn->line, "the .shared::cluster form of %s needs a target of sm_%u or "
                         "higher, and the module targets sm_%u", insn->opcode,
                PTX_NIR_FIRST_CLUSTER_SM, sm);
   return false;
}

/* The cache operators and the eviction and prefetch hints: they steer the caches and change no value. */
static bool
is_cache_hint(const char *m)
{
   static const char *const ops[] = { "ca", "cg", "cs", "lu", "cv", "wb", "wt", "nc" };
   static const char *const prefixes[] = { "L1::", "L2::", "level::" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ops); i++)
      if (!strcmp(m, ops[i]))
         return true;
   for (i = 0; i < ARRAY_SIZE(prefixes); i++)
      if (!strncmp(m, prefixes[i], strlen(prefixes[i])))
         return true;
   return false;
}

/* The vector widths of ld and st. */
static bool
is_vector_width(const char *m)
{
   return !strcmp(m, "v2") || !strcmp(m, "v4") || !strcmp(m, "v8");
}

/* The words that are a memory semantic of an access (.mmio is one of the forms that need none). */
static bool
is_semantic(const char *m)
{
   return !strcmp(m, "relaxed") || !strcmp(m, "volatile") || !strcmp(m, "weak") ||
          !strcmp(m, "acquire") || !strcmp(m, "release");
}

/* The scope .cluster of an access: the scope of the block, from sm_90. */
static bool
take_cluster_scope(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   struct ptx_nir_access_sem *a)
{
   if (lowest_target(ctx) < PTX_NIR_FIRST_CLUSTER_SM) {
      ptx_nir_fail(ctx, insn->line, "the scope .cluster of %s needs a target of sm_%u or "
                            "higher, and the module targets sm_%u", insn->opcode,
                   PTX_NIR_FIRST_CLUSTER_SM, lowest_target(ctx));
      return false;
   }
   a->scope = SCOPE_WORKGROUP;
   a->have_scope = true;
   return true;
}

/* A word that is no space, type, vector width, cache hint, memory semantic or scope is refused. */
static bool
other_word_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const char *m)
{
   struct ptx_nir_ty ty;
   enum ptx_nir_space space;

   if (ptx_nir_space_of_modifier(m, &space) || ptx_nir_ty_of_modifier(m, &ty) ||
       is_vector_width(m) || is_cache_hint(m) || is_semantic(m) || !strcmp(m, "mmio"))
      return true;
   ptx_nir_fail(ctx, insn->line, "the modifier %s is not a form of the instruction %s: "
                         "it is no space, type, vector width, cache hint, memory "
                         "semantic or scope of it", m, insn->opcode);
   return false;
}

/* What the words together must be: one semantic, and a scope with it and with nothing else. */
static bool
check_access_sem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_nir_access_sem *a, unsigned semantics)
{
   bool is_load = !strcmp(insn->opcode, "ld");
   bool relaxed = ptx_nir_has_modifier(insn, "relaxed");

   if (semantics > 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one memory "
                            "semantic (.weak, .volatile, .relaxed, .acquire, "
                            ".release): the ISA takes one", insn->opcode);
      return false;
   }
   /* The ISA: a scope belongs to .relaxed, .acquire or .release; alone it is no form. */
   if (a->have_scope && !relaxed && !a->acquire && !a->release) {
      ptx_nir_fail(ctx, insn->line, "the scope of %s is not a form by itself: it follows .relaxed, "
                            "or .%s", insn->opcode, is_load ? "acquire" : "release");
      return false;
   }
   if (relaxed && !a->have_scope) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s with .relaxed needs a scope "
                            "(.cta, .cluster from sm_90, .gpu or .sys)", insn->opcode);
      return false;
   }
   if ((a->acquire || a->release) && !a->have_scope) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s with .%s needs a scope "
                            "(.cta, .cluster from sm_90, .gpu or .sys)", insn->opcode,
                   a->acquire ? "acquire" : "release");
      return false;
   }
   return true;
}

/*
 * The modifiers of ld and st.  Every one is a space, a type, a vector width,
 * a cache hint, a memory semantic or a scope, and has its meaning; a word
 * that is none of them (a qualifier that no form of the instruction has) is
 * refused, never read and dropped.
 *
 * The modifiers .acquire and .release of ld and st, with the scope they
 * need.  The ISA: an acquire load is a relaxed load followed by an acquire
 * fence of the scope, a release store a release fence of the scope followed
 * by a relaxed store; .relaxed.SCOPE and .volatile are the strong access
 * alone (NAK makes every global access a strong one at the scope of the
 * device).  .acquire on a store and .release on a load are no form of the
 * instruction, and a semantic without a scope is refused.  The ISA writes
 * one semantic for an access (.weak, .volatile, .relaxed.scope, .acquire.scope
 * or .release.scope): two of them give the instruction no meaning, and a
 * .relaxed without a scope is no form of it (PTX ISA 9.5, ld and st syntax).
 * The scope .cluster is the scope of the block: a cluster is one block here.
 */
bool
ptx_nir_parse_access_sem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 struct ptx_nir_access_sem *a)
{
   bool is_load = !strcmp(insn->opcode, "ld"), is_sys;
   unsigned i, semantics = 0, scopes = 0;
   mesa_scope other;

   memset(a, 0, sizeof(*a));
   if (ptx_nir_has_modifier(insn, "shared::cluster") && !ptx_nir_cluster_space_ok(ctx, insn))
      return false;
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      bool acquire = !strcmp(m, "acquire");

      semantics += is_semantic(m);
      scopes += !strcmp(m, "cluster") || ptx_nir_scope_of_modifier(m, &other, &is_sys);
      if (acquire || !strcmp(m, "release")) {
         if (acquire != is_load) {
            ptx_nir_fail(ctx, insn->line, "the modifier %s is not a form of the "
                                  "instruction %s: a load acquires and a store "
                                  "releases", m, insn->opcode);
            return false;
         }
         a->acquire = acquire;
         a->release = !acquire;
      } else if (!strcmp(m, "cluster")) {
         if (!take_cluster_scope(ctx, insn, a))
            return false;
      } else if (ptx_nir_scope_of_modifier(m, &a->scope, &is_sys)) {
         if (is_sys)
            a->scope = SCOPE_CROSS_DEVICE;
         a->have_scope = true;
      } else if (!other_word_ok(ctx, insn, m)) {
         return false;
      }
   }
   if (scopes > 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one scope (.cta, .cluster, "
                            ".gpu, .sys): the ISA takes one", insn->opcode);
      return false;
   }
   return check_access_sem(ctx, insn, a, semantics);
}
