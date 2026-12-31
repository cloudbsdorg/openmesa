/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/warpdiv.c: is a bar.warp.sync in divergent control flow (CloudBSD fork)?  The card tried (an RTX 3060, sm_86) does not hang at the
 * barrier where the whole warp is together, and hangs where lanes of different paths each meet their own barrier; the compiler accepts the
 * form where it can prove the first and refuses it otherwise, with no switch.  The proof is the divergence analysis of NIR, run on a copy in
 * the form it needs: LCSSA, so that a value made in a loop that some lanes leave is divergent after it, and with the loads of memory that
 * others may write taken as divergent (nir_divergence_uniform_load_tears), so that a value that is the same for the warp only because of what
 * the input holds is not taken as together.  A barrier is in divergent code when an enclosing `if` has a divergent condition or an enclosing
 * loop has a divergent break or continue.  Time: O(instructions) for the copy and the analysis, only for a shader that has the barrier.
 */

#include "ptx_nir_insns.h"

/* Is this instruction a bar.warp.sync (the intrinsic warp_sync_nv)? */
static bool
is_warp_sync(const nir_instr *instr)
{
   return instr->type == nir_instr_type_intrinsic && nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_warp_sync_nv;
}

/* Is the barrier, in this code, one that lanes may meet with different member masks, or inside a divergent `if` or a loop with a divergent exit? */
static bool
in_divergent_flow(const nir_instr *instr)
{
   /* every lane that takes part must give the same member mask: a mask that differs between lanes is a barrier that is not together */
   if (nir_src_is_divergent(&nir_instr_as_intrinsic((nir_instr *)instr)->src[0]))
      return true;
   for (const nir_cf_node *cf = instr->block->cf_node.parent; cf; cf = cf->parent) {
      if (cf->type == nir_cf_node_if && nir_src_is_divergent(&nir_cf_node_as_if((nir_cf_node *)cf)->condition))
         return true;
      if (cf->type == nir_cf_node_loop && nir_loop_is_divergent(nir_cf_node_as_loop((nir_cf_node *)cf)))
         return true;
   }
   return false;
}

/* The number of bar.warp.sync of the shader that are not provably together; 0 when it has none. */
unsigned
ptx_nir_divergent_warp_syncs(const nir_shader *shader)
{
   nir_shader *copy;
   unsigned found = 0;
   bool any = false;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block)
            any |= is_warp_sync(instr);
      }
   }
   if (!any)
      return 0;

   copy = nir_shader_clone(NULL, shader);
   if (!copy)
      return 1; /* no proof without the analysis */
   nir_convert_to_lcssa(copy, true, true);
   /* a load from memory that other lanes or blocks may write is not the same for the lanes only because the input is: it is divergent */
   nir_custom_divergence_analysis(copy, nir_divergence_uniform_load_tears);
   nir_foreach_function_impl(impl, copy) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block)
            found += is_warp_sync(instr) && in_divergent_flow(instr);
      }
   }
   ralloc_free(copy);
   return found;
}
