/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir_test: the NIR builder test of libnvptx, the PTX front end of native
 * CUDA (CloudBSD fork, Track #2426).
 *
 * A plain C program: no gtest, one line per check, exit status 1 when
 * anything failed.
 *
 * The corpus of the test is the PTX of a few kernels: the program reads
 * each of them, builds the NIR, checks that the NIR is valid and compares
 * the NIR that nir_print writes with the reference file that goes with the
 * kernel.
 *
 * The reference files are written when the environment holds
 * PTX_NIR_TEST_UPDATE=1.  Without it, a kernel whose reference file is
 * missing or different fails the test.
 */

#include "nir_test.h"

int
main(void)
{
   /* A crash must not eat the lines of the checks that ran before it. */
   setvbuf(stdout, NULL, _IOLBF, 0);

   /* The types of the variables of the shader live in the cache of the
    * types of GLSL, so the cache is held while the program runs.
    */
   glsl_type_singleton_init_or_ref();

   static void (*const tests[])(void) = {
      run_corpus,
      run_structure,
      run_arith,
      run_layout,
      run_lowering,
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(tests); i++)
      tests[i]();

   printf("%u checks passed, %u failed\n", ok_count, bad_count);

   glsl_type_singleton_decref();

   return bad_count == 0 ? 0 : 1;
}
