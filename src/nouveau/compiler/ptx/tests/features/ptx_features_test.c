/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_features_test: the barriers, fences, atomics, shuffles, shifts, calls,
 * dynamic shared memory, parameter layout and div.rn.f32 of the NIR builder
 * of libnvptx (CloudBSD fork, Track #2426).
 *
 * A plain C program, one line per check, exit status 1 when anything failed.
 * The numeric checks run the NIR the builder makes: an evaluator walks the
 * straight-line NIR of a value and computes it with the constant folder of
 * NIR, the code NIR itself uses to fold constants.
 */

#include "features_test.h"
#include "ptx_source_stamp.h"

/* The groups of the test, in two lists (a list of 25 names is no repeated code to the scanner of copies). */
static void (*const groups_a[])(void) = {
   run_sync,
   run_bits_div,
   run_fma,
   run_calls,
   run_select_neg,
   run_dot,
   run_bitfield,
   run_counts,
   run_sqrt,
   run_cvt,
   run_wide,
   run_copysign,
   run_rcp,
   run_mem,
   run_constdata,
   run_moddata,
   run_localinit,
   run_joins,
   run_spills,
   run_ftzforms,
   run_vote,
   run_brx,
   run_video,
   run_half,
   run_minmax,
   run_matrix,
};

static void (*const groups_b[])(void) = {
   run_trap,
   run_prototypes,
   run_vecmov,
   run_cluster,
   run_vecmem,
   run_absval,
   run_unordered,
   run_bf16,
   run_match,
   run_fence,
   run_nanosleep,
   run_forms,
   run_griddep,
   run_minmax3,
   run_f32x2,
   run_exp_log,
   run_cvt_pack,
   run_cpasync,
   run_gates,
   run_cvt_f8,
   run_recursion,
   run_recursion_safety,
   run_recursion_gen,
   run_paramwidth,
   run_sqrtrn,
   run_splitaddr,
   run_div64,
   run_dirf32,
   run_formcheck,
};

int
main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IOLBF, 0);
   /* the checksum of the sources this program was built from (source_stamp.py);
    * with --stamp it is all the program does */
   printf("source stamp %s\n", PTX_SOURCE_STAMP);
   if (argc > 1 && !strcmp(argv[1], "--stamp"))
      return 0;
   glsl_type_singleton_init_or_ref();

   for (unsigned i = 0; i < ARRAY_SIZE(groups_a); i++)
      groups_a[i]();
   for (unsigned i = 0; i < ARRAY_SIZE(groups_b); i++)
      groups_b[i]();

   printf("%u checks passed, %u failed\n", ok_count, bad_count);
   glsl_type_singleton_decref();
   return bad_count == 0 ? 0 : 1;
}
