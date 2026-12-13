/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/vote.c: the feature test of libnvptx: vote.sync (all, any, uni
 * and ballot) and redux.sync, against a reference computed here over the
 * lanes of a warp.
 */

#include "features_test.h"

#define LANES 32

/* The bits of the lanes below lt. */
static uint32_t
ref_lane_bits(unsigned lt)
{
   uint32_t bits = 0;
   unsigned lane;

   for (lane = 0; lane < LANES; lane++) {
      if (lane < lt)
         bits |= 1u << lane;
   }
   return bits;
}

/* vote.sync.ballot.b32: the predicate of every lane in the member mask. */
static void
test_ballot(void)
{
   static const unsigned ks[] = { 0, 1, 8, 31, 32, 33 };
   static const uint32_t masks[] = { 0xffffffffu, 0x0000ffffu, 0xffff0000u,
                                     0x5a5a5a5au, 0x00000000u };
   unsigned ki, mi, bad = 0, n = 0;

   for (ki = 0; ki < ARRAY_SIZE(ks); ki++) {
      for (mi = 0; mi < ARRAY_SIZE(masks); mi++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         uint32_t want = ref_lane_bits(ks[ki]) & masks[mi];
         char *body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                 "\t.reg .b32 %%r<3>;\n\t.reg .pred %%p<2>;\n"
                 "\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.u32 %%r1, %%tid.x;\n"
                 "\tsetp.lt.u32 %%p1, %%r1, %u;\n"
                 "\tvote.sync.ballot.b32 %%r2, %%p1, 0x%08x;\n"
                 "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
            ks[ki], masks[mi]);
         uint64_t got = 0;

         n++;
         if (!eval_stored(ctx, body, "k", &diag, &got) ||
             (uint32_t)got != want) {
            if (bad++ < 5)
               printf("# vote.sync.ballot.b32 lt=%u mask=%#x: got %#x want %#x (%s)\n",
                      ks[ki], masks[mi], (uint32_t)got, want, diag.msg);
         }
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "vote.sync.ballot.b32 is the predicate of the masked lanes",
         "%u of %u cases are wrong", bad, n);
}

/* vote.sync.all, .any and .uni: the reduction of the predicate in the mask. */
static void
test_vote(void)
{
   static const char *const modes[] = { "all", "any", "uni" };
   static const unsigned ks[] = { 0, 1, 8, 31, 32, 33 };
   static const uint32_t masks[] = { 0xffffffffu, 0x0000ffffu, 0xffff0000u,
                                     0x5a5a5a5au, 0x00000000u };
   unsigned mi, ki, si, bad = 0, n = 0;

   for (mi = 0; mi < ARRAY_SIZE(modes); mi++) {
      for (ki = 0; ki < ARRAY_SIZE(ks); ki++) {
         for (si = 0; si < ARRAY_SIZE(masks); si++) {
            void *ctx = ralloc_context(NULL);
            struct ptx_diag diag;
            uint32_t bits = ref_lane_bits(ks[ki]) & masks[si];
            uint32_t want;
            char *body;

            if (mi == 0)
               want = bits == masks[si];
            else if (mi == 1)
               want = bits != 0;
            else
               want = bits == masks[si] || bits == 0;

            body = ralloc_asprintf(
               ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                    "\t.reg .b32 %%r<3>;\n\t.reg .pred %%p<3>;\n"
                    "\tld.param.u64 %%rd1, [p];\n"
                    "\tmov.u32 %%r1, %%tid.x;\n"
                    "\tsetp.lt.u32 %%p1, %%r1, %u;\n"
                    "\tvote.sync.%s.pred %%p2, %%p1, 0x%08x;\n"
                    "\tselp.b32 %%r2, 1, 0, %%p2;\n"
                    "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
               ks[ki], modes[mi], masks[si]);
            uint64_t got = 0;

            n++;
            if (!eval_stored(ctx, body, "k", &diag, &got) ||
                (uint32_t)got != want) {
               if (bad++ < 5)
                  printf("# vote.sync.%s.pred lt=%u mask=%#x: got %u want %u (%s)\n",
                         modes[mi], ks[ki], masks[si], (uint32_t)got, want,
                         diag.msg);
            }
            ralloc_free(ctx);
         }
      }
   }

   check(bad == 0, "vote.sync.all, any and uni reduce the masked lanes",
         "%u of %u cases are wrong", bad, n);
}

/* The identity of a reduction, and one lane combined into the value so far. */
static uint64_t
ref_redux_identity(const char *op, bool is_signed)
{
   if (!strcmp(op, "and"))
      return 0xffffffffu;
   if (!strcmp(op, "min"))
      return is_signed ? 0x7fffffffu : 0xffffffffu;
   if (!strcmp(op, "max"))
      return is_signed ? 0x80000000u : 0;
   return 0;
}

static uint64_t
ref_redux_combine(const char *op, bool is_signed, uint64_t acc, uint32_t v)
{
   if (!strcmp(op, "add"))
      return (uint32_t)(acc + v);
   if (!strcmp(op, "and"))
      return acc & v;
   if (!strcmp(op, "or"))
      return acc | v;
   if (!strcmp(op, "xor"))
      return acc ^ v;
   if (!strcmp(op, "min"))
      return is_signed ? ((int32_t)acc < (int32_t)v ? acc : v)
                       : ((uint32_t)acc < v ? acc : v);
   return is_signed ? ((int32_t)acc > (int32_t)v ? acc : v)
                    : ((uint32_t)acc > v ? acc : v);
}

/*
 * redux.sync.op.type d, a, membermask: the reduction of a over the lanes in
 * the member mask.  The value of a lane is the lane itself, or the lane less
 * 16 so that the signed forms see negative values.
 */
static void
test_redux(void)
{
   static const struct {
      const char *form;   /* the modifiers after .sync */
      const char *op;
      bool is_signed;
      bool negated;       /* the value of a lane is lane - 16 */
   } forms[] = {
      { "add.s32", "add", true, true },
      { "add.u32", "add", false, false },
      { "min.s32", "min", true, true },
      { "max.s32", "max", true, true },
      { "min.u32", "min", false, false },
      { "max.u32", "max", false, false },
      { "and.b32", "and", false, false },
      { "or.b32", "or", false, false },
      { "xor.b32", "xor", false, false },
   };
   static const uint32_t masks[] = { 0xffffffffu, 0x0000ffffu, 0xffff0000u,
                                     0x5a5a5a5au, 0x00000000u };
   unsigned fi, mi, bad = 0, n = 0;

   for (fi = 0; fi < ARRAY_SIZE(forms); fi++) {
      for (mi = 0; mi < ARRAY_SIZE(masks); mi++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         uint64_t acc = ref_redux_identity(forms[fi].op, forms[fi].is_signed);
         uint32_t want;
         char *body;
         unsigned lane;

         for (lane = 0; lane < LANES; lane++) {
            if (!(masks[mi] & (1u << lane)))
               continue;
            acc = ref_redux_combine(forms[fi].op, forms[fi].is_signed, acc,
                                    forms[fi].negated ? lane - 16 : lane);
         }
         want = (uint32_t)acc;

         body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                 "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.u32 %%r1, %%tid.x;\n"
                 "\tadd.s32 %%r2, %%r1, %d;\n"
                 "\tredux.sync.%s %%r3, %%r2, 0x%08x;\n"
                 "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
            forms[fi].negated ? -16 : 0, forms[fi].form, masks[mi]);
         {
            uint64_t got = 0;

            n++;
            if (!eval_stored(ctx, body, "k", &diag, &got) ||
                (uint32_t)got != want) {
               if (bad++ < 5)
                  printf("# redux.sync.%s mask=%#x: got %#x want %#x (%s)\n",
                         forms[fi].form, masks[mi], (uint32_t)got, want,
                         diag.msg);
            }
         }
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "redux.sync reduces the masked lanes by its operation",
         "%u of %u cases are wrong", bad, n);
}

/* The forms the builder refuses, and why. */
static void
test_vote_refusals(void)
{
   static const struct {
      const char *name, *insn, *msg;
   } bad[] = {
      { "vote without .sync is refused",
        "vote.all.pred %p1, %p2, 0xffffffff;", "needs .sync" },
      { "vote.sync with a mode it does not know is refused",
        "vote.sync.foo.pred %p1, %p2, 0xffffffff;", "the modifier foo" },
      { "vote.sync.all without the type .pred is refused",
        "vote.sync.all.b32 %r1, %p1, 0xffffffff;", "the type" },
      { "vote.sync.ballot with .pred is refused",
        "vote.sync.ballot.pred %r1, %p1, 0xffffffff;", "the type" },
      { "vote.sync.all with two operands is refused",
        "vote.sync.all.pred %p1, %p2;", "takes 3 operands" },
      { "redux without .sync is refused",
        "redux.add.s32 %r1, %r2, 0xffffffff;", "needs .sync" },
      { "redux.sync with an operation it does not know is refused",
        "redux.sync.mul.s32 %r1, %r2, 0xffffffff;", "the modifier mul" },
      { "redux.sync.add.f32 is refused",
        "redux.sync.add.f32 %f1, %f2, 0xffffffff;", "float" },
      { "redux.sync.add.s64 is refused",
        "redux.sync.add.s64 %q1, %q2, 0xffffffff;", "32-bit" },
      { "redux.sync.and.s32 is refused",
        "redux.sync.and.s32 %r1, %r2, 0xffffffff;", "the type" },
      { "vote.sync.all with a .b32 destination is refused",
        "vote.sync.all.pred %r1, %p1, 0xffffffff;",
        "needs a .pred destination" },
      { "vote.sync.ballot with a .pred destination is refused",
        "vote.sync.ballot.b32 %p1, %p2, 0xffffffff;",
        "needs a 32-bit integer destination" },
      { "redux.sync.add with a .pred destination is refused",
        "redux.sync.add.s32 %p1, %r1, 0xffffffff;",
        "needs a 32-bit integer destination" },
      { "redux.sync.add.pred is refused",
        "redux.sync.add.pred %r1, %p1, 0xffffffff;", "the type" },
      { "redux.sync.add with two types is refused",
        "redux.sync.add.s32.u32 %r1, %r2, 0xffffffff;", "given twice" },
      { "vote.sync.all without a type is refused",
        "vote.sync.all %p1, %p2, 0xffffffff;", "needs the type .pred" },
      { "vote.sync.ballot without a type is refused",
        "vote.sync.ballot %r1, %p1, 0xffffffff;", "needs the type .b32" },
      { "redux.sync.add without a type is refused",
        "redux.sync.add %r1, %r2, 0xffffffff;",
        "needs the type .s32 or .u32" },
      { "redux.sync.and without a type is refused",
        "redux.sync.and %r1, %r2, 0xffffffff;", "needs the type .b32" },
      { "vote.sync with two modes is refused",
        "vote.sync.all.any.pred %p1, %p2, 0xffffffff;", "already given" },
      { "redux.sync with two operations is refused",
        "redux.sync.add.add.s32 %r1, %r2, 0xffffffff;", "already given" },
      { "vote.sync with a misspelled mode is refused",
        "vote.sync.al.pred %p1, %p2, 0xffffffff;",
        "the modes are .all, .any, .uni and .ballot" },
      { "redux.sync with a misspelled operation is refused",
        "redux.sync.ad.s32 %r1, %r2, 0xffffffff;", "the operations are" },
      { "vote.sync with two types is refused",
        "vote.sync.all.pred.b32 %p1, %p2, 0xffffffff;", "given twice" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++)
      refused_insn(bad[i].name, bad[i].insn, bad[i].msg);
}

void
run_vote(void)
{
   test_ballot();
   test_vote();
   test_redux();
   test_vote_refusals();
}
