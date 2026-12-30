/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/special.c: the NIR builder of libnvptx (CloudBSD fork): the special
 * registers (%tid, %ctaid, %ntid, %nctaid and the cluster ones).
 */

#include "ptx_nir_insns.h"

/*
 * A special register: its name, the system value it reads, its components, and
 * the first target that has it (0 for every target).
 */
struct ptx_nir_sreg {
   const char *name;
   nir_def *(*load)(struct ptx_nir_ctx *ctx);
   unsigned ncomp;
   unsigned min_sm;
};

static nir_def *
load_tid(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_load_local_invocation_id(b);
}

static nir_def *
load_ctaid(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_load_workgroup_id(b);
}

static nir_def *
load_ntid(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_load_workgroup_size(b);
}

static nir_def *
load_nctaid(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_load_num_workgroups(b);
}

/*
 * CloudBSD fork: %smid, the index of the multiprocessor the block runs on
 * (the hardware's own number: it may have gaps, and it is not the count of
 * multiprocessors).
 */
static nir_def *
load_smid(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_load_sm_id_nv(b);
}

/*
 * CloudBSD fork: the cluster registers.  Every launch runs clusters of one
 * block (a larger .reqnctapercluster is refused, workgroup.c), so the cluster
 * is the block: its index is the block's, the grid of clusters is the grid,
 * the block is rank 0 of 1 in its cluster.  %is_explicit_cluster is true when
 * the cluster is named (a .reqnctapercluster on the kernel).
 */
static nir_def *
load_zero3(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_imm_ivec3(b, 0, 0, 0);
}

static nir_def *
load_one3(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_imm_ivec3(b, 1, 1, 1);
}

static nir_def *
load_zero(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_imm_int(b, 0);
}

/* %is_explicit_cluster: true when the kernel names a cluster. */
static nir_def *
load_explicit(struct ptx_nir_ctx *ctx)
{
   return nir_imm_int(&ctx->b, ctx->root && ctx->root->nreqnctapercluster);
}

static nir_def *
load_one(struct ptx_nir_ctx *ctx)
{
   nir_builder *b = &ctx->b;

   return nir_imm_int(b, 1);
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
   { "clusterid", load_ctaid, 3, PTX_NIR_SM_CLUSTER },
   { "nclusterid", load_nctaid, 3, PTX_NIR_SM_CLUSTER },
   { "cluster_ctaid", load_zero3, 3, PTX_NIR_SM_CLUSTER },
   { "cluster_nctaid", load_one3, 3, PTX_NIR_SM_CLUSTER },
   { "cluster_ctarank", load_zero, 1, PTX_NIR_SM_CLUSTER },
   { "cluster_nctarank", load_one, 1, PTX_NIR_SM_CLUSTER },
   { "is_explicit_cluster", load_explicit, 1, PTX_NIR_SM_CLUSTER },
   { "smid", load_smid, 1 },
   { "tid", load_tid, 4 },
   { "ctaid", load_ctaid, 3 },
   { "ntid", load_ntid, 3 },
   { "nctaid", load_nctaid, 3 },
};

/* The value of a special register ("%tid.x", "%ctaid.y", ...). */
nir_def *
ptx_nir_sreg_value(struct ptx_nir_ctx *ctx, const char *name, unsigned line)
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

   if (sreg->min_sm && !ptx_nir_require_sm(ctx, line, sreg->min_sm, name))
      return NULL;

   return nir_channel(&ctx->b, sreg->load(ctx), comp);
}
