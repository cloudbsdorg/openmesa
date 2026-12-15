/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/evwarp.c: the feature test of libnvptx: the warp intrinsics of the
 * evaluator that the lane of a test decides.  The evaluator computes the
 * value of one lane; a match asks every lane for its value.
 */

#include "features_test.h"

/* The lane the next evaluation runs as. */
static unsigned eval_lane;

void
ev_set_lane(unsigned lane)
{
   eval_lane = lane;
}

unsigned
ev_get_lane(void)
{
   return eval_lane;
}

bool
ev_warp_intrinsic(struct ev *e, nir_intrinsic_instr *i, uint64_t *val)
{
   uint64_t mine;
   unsigned lane;

   if (i->intrinsic != nir_intrinsic_match_any_nv)
      return false;

   /* The lanes whose value is this lane's. */
   mine = ev_def(e, i->src[0].ssa);
   *val = 0;
   for (lane = 0; lane < EV_WARP_LANES; lane++) {
      if (ev_lane(e, i->src[0].ssa, lane) == mine)
         *val |= 1ull << lane;
   }
   return true;
}
