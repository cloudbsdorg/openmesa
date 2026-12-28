/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/gates.c: the feature test of libnvptx: the checks that stand in
 * front of a form and make no value: the target a form needs (f32x2, and min
 * and max of three inputs, from sm_100) and the modifiers cvta gives no meaning.
 * Each row turns red when its check is taken out.
 */

#include "features_test.h"

/* The target a module names besides the one of the test header. */
#define TARGET_SM90 ".target sm_90"
#define TARGET_SM75 ".target sm_75"

static void
test_target_gates(void)
{
   static const char *const rows[] = {
      "add.rn.f32x2 below sm_100\tadd.rn.f32x2 %q1, %q1, %q2;\tadd needs a target of sm_100 or higher",
      "sub.rn.f32x2 below sm_100\tsub.rn.f32x2 %q1, %q1, %q2;\tsub needs a target of sm_100 or higher",
      "mul.rn.ftz.f32x2 below sm_100\tmul.rn.ftz.f32x2 %q1, %q1, %q2;\tmul needs a target of sm_100 or higher",
      "fma.rn.f32x2 below sm_100\tfma.rn.f32x2 %q1, %q1, %q2, %q1;\tfma needs a target of sm_100 or higher",
      "max of three f32 below sm_100\tmax.f32 %f1, %f1, %f2, %f1;\tmax needs a target of sm_100 or higher",
      "min.NaN of three f32 below sm_100\tmin.NaN.f32 %f1, %f1, %f2, %f1;\tmin needs a target of sm_100 or higher",
   };

   refused_rows_on(TARGET_SM90, rows, ARRAY_SIZE(rows));
}

static void
test_cvt_pack_target(void)
{
   static const char *const rows[] = {
      "cvt.rn.f16x2.f32 below sm_80\tcvt.rn.f16x2.f32 %r1, %f1, %f2;\tneeds a target of sm_80 or higher",
      "cvt.rn.bf16x2.f32 below sm_80\tcvt.rn.bf16x2.f32 %r1, %f1, %f2;\tneeds a target of sm_80 or higher",
   };

   refused_rows_on(TARGET_SM75, rows, ARRAY_SIZE(rows));
}

static void
test_cvta_modifiers(void)
{
   static const char *const rows[] = {
      "cvta.rzi is refused\tcvta.rzi.to.global.u64 %rd1, %rd1;\tthe modifier rzi of the instruction cvta is not supported yet",
      "cvta.rna is refused\tcvta.rna.to.global.u64 %rd1, %rd1;\tthe modifier rna of the instruction cvta is not supported yet",
      "cvta.sat is refused\tcvta.sat.to.global.u64 %rd1, %rd1;\tthe modifier sat of the instruction cvta is not supported yet",
   };

   refused_rows(rows, ARRAY_SIZE(rows));
}

void
run_gates(void)
{
   test_target_gates();
   test_cvt_pack_target();
   test_cvta_modifiers();
}
