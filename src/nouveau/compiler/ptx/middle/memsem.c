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

/*
 * The cache operators and the hints of ld and st, with the exact words of the PTX ISA (9.5, ld, ld.global.nc and st): they steer the
 * caches and change no value.  The cache operators differ: a load takes ca, cg, cs, lu and cv, a store takes wb, cg, cs and wt.  The
 * eviction priorities and the cache hint are those of both; the prefetch size, .nc (ld.global.nc)
 * and .proxy::readonly are the ones of a load only.
 */
static bool
in_list(const char *m, const char *const *list, unsigned n)
{
   unsigned i;

   for (i = 0; i < n; i++)
      if (!strcmp(m, list[i]))
         return true;
   return false;
}

/* The kinds of cache word: an instruction takes at most one of each kind (a cache operator, an eviction priority of each level, ...). */
enum hint_kind {
   HINT_NONE,
   HINT_OPERATOR,
   HINT_L1_PRIORITY,
   HINT_L2_PRIORITY,
   HINT_CACHE_HINT,
   HINT_PREFETCH,
   HINT_NC,
   HINT_PROXY,
   HINT_KINDS,
};

static enum hint_kind
hint_kind_of(const char *m, bool is_load)
{
   static const char *const load_ops[] = { "ca", "cg", "cs", "lu", "cv" };
   static const char *const store_ops[] = { "wb", "cg", "cs", "wt" };
   static const char *const l1[] = { "L1::evict_normal", "L1::evict_unchanged", "L1::evict_first", "L1::evict_last", "L1::no_allocate" };
   static const char *const l2[] = { "L2::evict_normal", "L2::evict_first", "L2::evict_last" };
   static const char *const prefetch[] = { "L2::64B", "L2::128B", "L2::256B" };

   if (is_load ? in_list(m, load_ops, ARRAY_SIZE(load_ops)) : in_list(m, store_ops, ARRAY_SIZE(store_ops)))
      return HINT_OPERATOR;
   if (in_list(m, l1, ARRAY_SIZE(l1)))
      return HINT_L1_PRIORITY;
   if (in_list(m, l2, ARRAY_SIZE(l2)))
      return HINT_L2_PRIORITY;
   if (!strcmp(m, "L2::cache_hint"))
      return HINT_CACHE_HINT;
   if (!is_load)
      return HINT_NONE;
   if (in_list(m, prefetch, ARRAY_SIZE(prefetch)))
      return HINT_PREFETCH;
   return !strcmp(m, "nc") ? HINT_NC : !strcmp(m, "proxy::readonly") ? HINT_PROXY : HINT_NONE;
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
other_word_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const char *m, bool is_load)
{
   struct ptx_nir_ty ty;
   enum ptx_nir_space space;

   if (ptx_nir_space_of_modifier(m, &space) || ptx_nir_ty_of_modifier(m, &ty) ||
       is_vector_width(m) || hint_kind_of(m, is_load) != HINT_NONE || is_semantic(m) || !strcmp(m, "mmio"))
      return true;
   ptx_nir_fail(ctx, insn->line, "the modifier %s is not a form of the instruction %s: "
                         "it is no space, type, vector width, cache hint, memory "
                         "semantic or scope of it", m, insn->opcode);
   return false;
}

/*
 * What the cache and space words together must be: one state space, at most one cache word of each kind, and the qualifiers of the global
 * space with it: .nc is ld.global.nc (a cache operator with it is ca, cg or cs), .proxy::readonly is for global memory.
 */
static bool
check_words(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool is_load)
{
   static const char *const kind_names[HINT_KINDS] = {
      "word", "cache operator", "L1 eviction priority", "L2 eviction priority", "L2::cache_hint", "prefetch size", ".nc", "proxy::readonly",
   };
   unsigned kinds[HINT_KINDS] = { 0 }, spaces = 0, i;
   enum ptx_nir_space space, named = PTX_NIR_NSPACES;
   bool lu_or_cv = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (ptx_nir_space_of_modifier(m, &space)) {
         spaces++;
         named = space;
      }
      kinds[hint_kind_of(m, is_load)]++;
      lu_or_cv |= !strcmp(m, "lu") || !strcmp(m, "cv");
   }
   if (spaces > 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one state space: write one", insn->opcode);
      return false;
   }
   for (i = HINT_OPERATOR; i < HINT_KINDS; i++) {
      if (kinds[i] > 1) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one %s: the ISA takes one", insn->opcode, kind_names[i]);
         return false;
      }
   }
   if (kinds[HINT_NC] && (named != PTX_NIR_GLOBAL || lu_or_cv)) {
      ptx_nir_fail(ctx, insn->line, "the modifier nc of %s is ld.global.nc: it needs .global, and a cache operator ca, cg or cs",
                   insn->opcode);
      return false;
   }
   if (kinds[HINT_PROXY] && named != PTX_NIR_NSPACES && named != PTX_NIR_GLOBAL) {
      ptx_nir_fail(ctx, insn->line, "the modifier proxy::readonly of %s is for the global state space: it "
                            "cannot be used with another one", insn->opcode);
      return false;
   }
   return true;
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
      } else if (!other_word_ok(ctx, insn, m, is_load)) {
         return false;
      }
   }
   if (!check_words(ctx, insn, is_load))
      return false;
   if (scopes > 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one scope (.cta, .cluster, "
                            ".gpu, .sys): the ISA takes one", insn->opcode);
      return false;
   }
   return check_access_sem(ctx, insn, a, semantics);
}
