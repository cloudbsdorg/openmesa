/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/warp.c: the feature test of libnvptx: bar.warp.sync, activemask,
 * match.sync (any and all, 32 and 64 bits, partial masks), exit and
 * prefetch.  match.sync is evaluated as every lane of the warp in turn
 * against a reference computed here from the text of the ISA.
 */

#include "features_test.h"

#define KHEAD ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<3>;\n"    \
              "\t.reg .b32 %%r<9>;\n\t.reg .b64 %%q<5>;\n\t.reg .pred %%p<3>;\n" \
              "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"

/* The ways the lanes of a test group themselves, by their value. */
enum key_kind {
   KEY_LOW2,   /* lane & 3: four groups, interleaved */
   KEY_BYTE,   /* lane >> 3: four groups, side by side */
   KEY_SAME,   /* one value for the warp */
   KEY_LANE,   /* a value of each lane */
   KEY_HIGH,   /* 64 bits: the two values differ in the high word only */
   KEY_KINDS,
};

static const char *const key_code[KEY_KINDS] = {
   [KEY_LOW2] = "\tand.b32 %r2, %r1, 3;\n",
   [KEY_BYTE] = "\tshr.u32 %r2, %r1, 3;\n",
   [KEY_SAME] = "\tmov.b32 %r2, 7;\n",
   [KEY_LANE] = "\tmov.b32 %r2, %r1;\n",
   [KEY_HIGH] = "\tand.b32 %r2, %r1, 1;\n\tcvt.u64.u32 %q1, %r2;\n"
                "\tshl.b64 %q1, %q1, 32;\n\tor.b64 %q1, %q1, 5;\n",
};

static uint64_t
key_of(enum key_kind kind, unsigned lane)
{
   switch (kind) {
   case KEY_LOW2:
      return lane & 3;
   case KEY_BYTE:
      return lane >> 3;
   case KEY_SAME:
      return 7;
   case KEY_LANE:
      return lane;
   default:
      return ((uint64_t)(lane & 1) << 32) | 5;
   }
}

/* The ISA: the threads of the mask that have the value of the lane. */
static uint32_t
ref_match_any(enum key_kind kind, unsigned lane, uint32_t mask)
{
   uint32_t d = 0;
   unsigned j;

   for (j = 0; j < 32; j++) {
      if (((mask >> j) & 1) && key_of(kind, j) == key_of(kind, lane))
         d |= 1u << j;
   }
   return d;
}

/* The ISA: the whole mask if every thread of it has one value, else 0. */
static bool
ref_match_all(enum key_kind kind, uint32_t mask)
{
   unsigned j, first = 32;

   for (j = 0; j < 32; j++) {
      if (!((mask >> j) & 1))
         continue;
      if (first == 32)
         first = j;
      else if (key_of(kind, j) != key_of(kind, first))
         return false;
   }
   return true;
}

static void
test_match(void)
{
   static const uint32_t masks[] = { 0xffffffffu, 0x0000ffffu, 0xaaaaaaaau,
                                     0x00000001u, 0x80000000u, 0x01010101u };
   static const unsigned lanes[] = { 0, 1, 2, 5, 17, 24, 31 };
   unsigned kind, mi, li, mode, bad[3] = { 0, 0, 0 }, n[3] = { 0, 0, 0 };
   unsigned shown = 0;

   for (kind = 0; kind < KEY_KINDS; kind++) {
      const char *type = kind == KEY_HIGH ? "b64" : "b32";
      char val = kind == KEY_HIGH ? 'q' : 'r';

      for (mi = 0; mi < ARRAY_SIZE(masks); mi++) {
         for (li = 0; li < ARRAY_SIZE(lanes); li++) {
            unsigned lane = lanes[li];
            uint32_t mask = masks[mi], any, all;
            bool same;

            if (!((mask >> lane) & 1))
               continue; /* the ISA leaves a thread outside the mask undefined */
            any = ref_match_any(kind, lane, mask);
            same = ref_match_all(kind, mask);
            all = same ? mask : 0;
            ev_set_lane(lane);

            for (mode = 0; mode < 3; mode++) {
               void *ctx = ralloc_context(NULL);
               const char *what[] = { "match.any d", "match.all d", "match.all p" };
               char *insn = mode == 0
                  ? ralloc_asprintf(ctx, "match.any.sync.%s %%r5, %%%c%u, 0x%x;",
                                    type, val, kind == KEY_HIGH ? 1 : 2, mask)
                  : ralloc_asprintf(ctx, "match.all.sync.%s %%r5|%%p1, %%%c%u, "
                                         "0x%x;\n\tselp.b32 %%r6, 1, 0, %%p1;",
                                    type, val, kind == KEY_HIGH ? 1 : 2, mask);
               char *body = ralloc_asprintf(
                  ctx, KHEAD "%s\t%s\n\tst.global.b32 [%%rd1], %%r%c;\n\tret;\n}\n",
                  key_code[kind], insn, mode == 2 ? '6' : '5');

               n[mode]++;
               if (!eval_case(body, "k", mode == 0 ? any : mode == 1 ? all : same,
                              &shown, "%s %s.%s lane %u mask %#x", what[mode],
                              type, kind == KEY_HIGH ? "high" : "key", lane, mask))
                  bad[mode]++;
               ralloc_free(ctx);
            }
            ev_set_lane(0);
         }
      }
   }

   check(bad[0] == 0, "match.any.sync.{b32,b64} gives the threads of the mask "
         "with the value of the lane", "%u of %u cases are wrong", bad[0], n[0]);
   check(bad[1] == 0, "match.all.sync.{b32,b64} gives the mask or zero",
         "%u of %u cases are wrong", bad[1], n[1]);
   check(bad[2] == 0, "match.all.sync.{b32,b64} sets the predicate",
         "%u of %u cases are wrong", bad[2], n[2]);
}

/* A kernel with the body between the head and the store of r5. */
static char *
warp_kernel(void *ctx, const char *insns)
{
   return ralloc_asprintf(ctx, KHEAD "%s\tst.global.b32 [%%rd1], %%r5;\n\tret;\n}\n",
                          insns);
}

/* The ballot of true the activemask makes, and where it is. */
static void
test_activemask(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s;
   nir_intrinsic_instr *ballot;
   unsigned shown = 0;

   check(eval_case(warp_kernel(ctx, "\tactivemask.b32 %r5;\n"), "k", 0xffffffffu,
                   &shown, "activemask of a converged warp"),
         "activemask.b32 of a converged warp is every lane", "");

   /* In a branch only the threads of the branch run it: the ballot is there. */
   s = lower_full(ctx, warp_kernel(ctx, "\tsetp.lt.u32 %p1, %r1, 16;\n"
                                        "\t@%p1 activemask.b32 %r5;\n"),
                  "k", NULL, &diag);
   ballot = s ? find_intr(s, nir_intrinsic_ballot, 0) : NULL;
   check(ballot && nir_def_block(&ballot->def)->cf_node.parent->type ==
                      nir_cf_node_if,
         "activemask under a guard is the ballot inside the branch",
         "%s", s ? "the ballot is not in the branch" : diag.msg);
   ralloc_free(ctx);
}

/* The barrier of bar.warp.sync: the subgroup, over shared and global. */
static void
test_bar_warp(void)
{
   static const char *const masks[] = { "0xffffffff", "0x0000ffff", "%r1" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(masks); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      char *name = ralloc_asprintf(ctx, "bar.warp.sync %s is a subgroup barrier",
                                   masks[i]);
      nir_shader *s = lower_full(
         ctx, warp_kernel(ctx, ralloc_asprintf(ctx, "\tbar.warp.sync %s;\n",
                                               masks[i])), "k", NULL, &diag);
      nir_intrinsic_instr *bar = s ? find_intr(s, nir_intrinsic_barrier, 0) : NULL;

      check(bar && count_intr(s, nir_intrinsic_barrier) == 1 &&
               nir_intrinsic_execution_scope(bar) == SCOPE_SUBGROUP &&
               nir_intrinsic_memory_scope(bar) == SCOPE_SUBGROUP &&
               (nir_intrinsic_memory_modes(bar) &
                (nir_var_mem_shared | nir_var_mem_global)) ==
                  (nir_var_mem_shared | nir_var_mem_global),
            name, "%s", s ? "the barrier is not the subgroup's" : diag.msg);
      ralloc_free(ctx);
   }
}

/* The jumps that return in the NIR of a kernel before it is structured. */
static unsigned
count_returns(const char *body)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
   struct ptx_nir_params params = { "k", NULL, NULL };
   nir_shader *s = m ? ptx_to_nir_ex(ctx, m, &params, &diag) : NULL;
   unsigned n = 0;

   if (s) {
      nir_foreach_function_impl(impl, s) {
         nir_foreach_block_unstructured(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type == nir_instr_type_jump &&
                   nir_instr_as_jump(instr)->type == nir_jump_return)
                  n++;
            }
         }
      }
   }
   ralloc_free(ctx);
   return s ? n : UINT_MAX;
}

/* exit leaves the kernel from a function the kernel calls; ret does not. */
static void
test_exit(void)
{
   static const char *const callee_ret =
      ".func f()\n{\n\t.reg .b32 %r<2>;\n\t.reg .pred %p<2>;\n"
      "\tmov.u32 %r1, %tid.x;\n\tsetp.lt.u32 %p1, %r1, 16;\n\tret;\n}\n";
   static const char *const callee_exit =
      ".func f()\n{\n\t.reg .b32 %r<2>;\n\t.reg .pred %p<2>;\n"
      "\tmov.u32 %r1, %tid.x;\n\tsetp.lt.u32 %p1, %r1, 16;\n\t@%p1 exit;\n"
      "\tret;\n}\n";
   static const char *const kernel =
      ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   unsigned plain = count_returns(ralloc_asprintf(ctx, "%s%s", callee_ret, kernel));
   unsigned leave = count_returns(ralloc_asprintf(ctx, "%s%s", callee_exit, kernel));

   check(plain == 1 && leave == 2,
         "exit in a called function returns from the kernel, ret does not",
         "ret gives %u returns and exit %u", plain, leave);
   check(count_returns(".visible .entry k()\n{\n\texit;\n}\n") == 1,
         "exit at the end of a kernel is one return", "");

   /* A guarded exit leaves only the threads whose predicate holds. */
   {
      struct ptx_diag diag;
      nir_shader *s = lower_full(ctx, warp_kernel(ctx,
                         "\tsetp.lt.u32 %p1, %r1, 16;\n\t@%p1 exit;\n"
                         "\tmov.b32 %r5, 9;\n"), "k", NULL, &diag);

      check(s && count_intr(s, nir_intrinsic_store_global) == 1,
            "a guarded exit keeps the code after it", "%s", diag.msg);
   }
   ralloc_free(ctx);
}

/* prefetch is a hint: it builds, and it makes no memory access. */
static void
test_prefetch(void)
{
   static const char *const forms[] = {
      "prefetch.global.L1 [%rd1+64];", "prefetch.L2 [%rd1];",
      "prefetch.local.L1 [%rd1];", "prefetch.global.L2::evict_last [%rd1];", "prefetch.global.L2::evict_first [%rd1];",
      "prefetchu.L1 [%rd1];",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(forms); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      char *name = ralloc_asprintf(ctx, "%s builds and reads nothing", forms[i]);
      nir_shader *s = lower_full(ctx, warp_kernel(ctx, ralloc_asprintf(
                                    ctx, "\t%s\n\tmov.b32 %%r5, 1;\n", forms[i])),
                                 "k", NULL, &diag);

      check(s && count_intr(s, nir_intrinsic_load_global) == 0,
            name, "%s", diag.msg);
      ralloc_free(ctx);
   }
}

static void
test_warp_refusals(void)
{
   static const struct ptx_insn_refusal r1[] = {
      { "bar.warp 0xffffffff;",
        "needs .sync" },
      { "bar.warp.sync;",
        "takes 1 operand" },
      { "bar.warp.sync 0xffffffff, 32;",
        "takes 1 operand" },
      { "bar.warp.arrive 0xffffffff;",
        "modifier arrive" },
      { "activemask.b64 %q1;",
        "takes the type .b32" },
   };
   static const struct ptx_insn_refusal r2[] = {
      { "activemask.b32 %q1;",
        "needs a 32-bit integer register" },
      { "match.sync.b32 %r1, %r2, 0xffffffff;",
        "needs one mode" },
      { "match.any.all.sync.b32 %r1, %r2, 0xffffffff;",
        "names one mode" },
      { "match.any.sync.b16 %r1, %r2, 0xffffffff;",
        "modifier b16" },
      { "match.any.sync.b32 %r1|%p1, %r2, 0xffffffff;",
        "only match.all.sync takes d|p" },
   };
   static const struct ptx_insn_refusal r3[] = {
      { "match.all.sync.b32 %r1|%r2, %r3, 0xffffffff;",
        "is a .pred register" },
      { "match.all.sync.b32 %r1, 0xffffffff;",
        "takes 3 operands" },
      { "bar.warp.sync.sync 0xffffffff;",
        "names each of .warp and .sync once" },
      { "match.any.any.sync.b32 %r1, %r2, 0xffffffff;",
        "names one mode" },
      { "prefetch.global.local.L1 [%rd1];",
        "two hints of one kind" },
   };
   static const struct ptx_insn_refusal r4[] = {
      { "prefetch.L1.L2 [%rd1];",
        "two hints of one kind" },
      { "exit %r1;",
        "takes 0 operands" },
      { "exit.uni;",
        "modifier uni" },
      { "prefetch.tensormap [%rd1];",
        "modifier tensormap" },
      { "prefetch.L1 %rd1;",
        "does not name an address" },
   };

   refused_insns(r1, ARRAY_SIZE(r1));
   refused_insns(r2, ARRAY_SIZE(r2));
   refused_insns(r3, ARRAY_SIZE(r3));
   refused_insns(r4, ARRAY_SIZE(r4));
}

void
run_warp(void)
{
   test_match();
   test_activemask();
   test_bar_warp();
   test_exit();
   test_prefetch();
   test_warp_refusals();
}
