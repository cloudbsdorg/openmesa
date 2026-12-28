/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvptx_parse_test: the parser test of libnvptx, the PTX front end of native
 * CUDA (CloudBSD fork, Track #2426).
 *
 * A plain C program: no gtest, one line per check, exit status 1 when
 * anything failed.
 */

#include "parse_test.h"

int
main(void)
{
   run_samples();
   run_hand();
   run_forms();
   run_roundtrip();
   run_limits();
   run_diagnostics();
   run_lists();
   run_scopes();
   run_modifiers();
   run_namelist();
   run_tree();

   printf("%u checks passed, %u failed\n", ok_count, bad_count);

   return bad_count == 0 ? 0 : 1;
}
