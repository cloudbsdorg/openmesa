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
   unsigned mi, ki, si, ni, bad = 0, n = 0;

   for (mi = 0; mi < ARRAY_SIZE(modes); mi++) {
      for (ki = 0; ki < ARRAY_SIZE(ks); ki++) {
         for (si = 0; si < ARRAY_SIZE(masks); si++) {
            for (ni = 0; ni < 2; ni++) {
               void *ctx = ralloc_context(NULL);
               struct ptx_diag diag;
               uint32_t bits = ref_lane_bits(ks[ki]);
               uint32_t want;
               char *body;

               /* The '!' of the ISA negates the predicate of every lane. */
               if (ni)
                  bits = ~bits;
               bits &= masks[si];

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
                       "\tvote.sync.%s.pred %%p2, %s%%p1, 0x%08x;\n"
                       "\tselp.b32 %%r2, 1, 0, %%p2;\n"
                       "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
                  ks[ki], modes[mi], ni ? "!" : "", masks[si]);
               {
                  uint64_t got = 0;

                  n++;
                  if (!eval_stored(ctx, body, "k", &diag, &got) ||
                      (uint32_t)got != want) {
                     if (bad++ < 5)
                        printf("# vote.sync.%s.pred lt=%u mask=%#x%s: got %u want %u (%s)\n",
                               modes[mi], ks[ki], masks[si], ni ? " !" : "",
                               (uint32_t)got, want, diag.msg);
                  }
               }
               ralloc_free(ctx);
            }
         }
      }
   }

   check(bad == 0, "vote.sync.all, any and uni reduce the masked lanes",
         "%u of %u cases are wrong", bad, n);
}

/* One lane combined into the value so far. */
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

/* The value of a lane for the forms of the reduction. */
static uint32_t
form_value(unsigned kind, unsigned lane)
{
   if (kind == 1)
      return lane - 16;          /* the signed forms see negative values */
   if (kind == 2)
      return lane ^ 0x80000000u; /* the unsigned forms see the high bit */
   return lane;
}

/*
 * redux.sync.op.type d, a, membermask: the reduction of a over the lanes in
 * the member mask.  The value of a lane is the lane itself, the lane less 16
 * so that the signed forms see negative values, or the lane with the high
 * bit set so that the unsigned forms see values above INT32_MAX.
 */
static void
test_redux(void)
{
   static const struct {
      const char *form;   /* the modifiers after .sync */
      const char *op;
      bool is_signed;
      unsigned kind;      /* the value of a lane: 0 lane, 1 lane-16, 2 high */
      uint32_t empty;     /* the result of an empty member mask */
   } forms[] = {
      { "add.s32", "add", true, 1, 0 },
      { "add.u32", "add", false, 0, 0 },
      { "min.s32", "min", true, 1, 0x7fffffffu },
      { "max.s32", "max", true, 1, 0x80000000u },
      { "min.u32", "min", false, 2, 0xffffffffu },
      { "max.u32", "max", false, 0, 0 },
      { "and.b32", "and", false, 0, 0xffffffffu },
      { "or.b32", "or", false, 0, 0 },
      { "xor.b32", "xor", false, 0, 0 },
   };
   static const uint32_t masks[] = { 0xffffffffu, 0x0000ffffu, 0xffff0000u,
                                     0x5a5a5a5au, 0x00000000u };
   unsigned fi, mi, bad = 0, n = 0;

   for (fi = 0; fi < ARRAY_SIZE(forms); fi++) {
      for (mi = 0; mi < ARRAY_SIZE(masks); mi++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         uint64_t acc = 0;
         bool started = false;
         const char *value_insn;
         uint32_t want;
         char *body;
         unsigned lane;

         /*
          * The reference starts at the first lane in the mask and combines
          * the others: the identity the lowering gives the lanes outside the
          * mask is not repeated here, so a wrong identity shows as a
          * different value.  An empty mask has no first lane; its result is
          * the identity of the operation, written in the table above (the
          * ISA does not define it, the builder gives the identity).
          */
         for (lane = 0; lane < LANES; lane++) {
            if (!(masks[mi] & (1u << lane)))
               continue;
            if (!started) {
               acc = form_value(forms[fi].kind, lane);
               started = true;
            } else {
               acc = ref_redux_combine(forms[fi].op, forms[fi].is_signed, acc,
                                       form_value(forms[fi].kind, lane));
            }
         }
         want = masks[mi] ? (uint32_t)acc : forms[fi].empty;

         if (forms[fi].kind == 1)
            value_insn = "\tadd.s32 %r2, %r1, -16;\n";
         else if (forms[fi].kind == 2)
            value_insn = "\txor.b32 %r2, %r1, 0x80000000;\n";
         else
            value_insn = "\tmov.u32 %r2, %r1;\n";

         body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                 "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.u32 %%r1, %%tid.x;\n%s"
                 "\tredux.sync.%s %%r3, %%r2, 0x%08x;\n"
                 "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
            value_insn, forms[fi].form, masks[mi]);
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

/*
 * The y and z components of the invocation id are zero in a warp: the lane
 * is the x one.  The value is read in lane 7, so a component that returns
 * the lane instead of zero shows.
 */
static void
test_invocation_components(void)
{
   static const char comps[] = "yz";
   unsigned ci, bad = 0, n = 0;

   for (ci = 0; ci < 2; ci++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b32 %%r<2>;\n\tld.param.u64 %%rd1, [p];\n"
              "\tmov.u32 %%r1, %%tid.%c;\n"
              "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", comps[ci]);
      nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
      nir_intrinsic_instr *st =
         s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;

      n++;
      if (!st) {
         bad++;
      } else {
         struct ev e = { .lane = 7 };
         uint64_t got = ev_def(&e, st->src[0].ssa);

         if (e.bad || got != 0) {
            if (bad++ < 5)
               printf("# tid.%c: got %u want 0\n", comps[ci],
                      (unsigned)got);
         }
      }
      ralloc_free(ctx);
   }

   check(bad == 0, "the y and z components of the invocation id are zero",
         "%u of %u cases are wrong", bad, n);
}

/*
 * The member mask may come from a register, not only from an immediate: the
 * ballot and the reduction read it as a .b32 value.
 */
static void
test_register_mask(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   uint64_t got = 0;
   char *body;

   body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n\tsetp.lt.u32 %%p1, %%r1, 8;\n"
           "\tmov.u32 %%r2, 0x5a5a5a5a;\n"
           "\tvote.sync.ballot.b32 %%r3, %%p1, %%r2;\n"
           "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n");
   check(eval_stored(ctx, body, "k", &diag, &got) &&
         (uint32_t)got == (ref_lane_bits(8) & 0x5a5a5a5au),
         "a member mask in a register is read by the ballot", "%s", diag.msg);
   ralloc_free(ctx);

   ctx = ralloc_context(NULL);
   body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n\tmov.u32 %%r2, 0x0000ffff;\n"
           "\tredux.sync.add.u32 %%r3, %%r1, %%r2;\n"
           "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n");
   got = 0;
   check(eval_stored(ctx, body, "k", &diag, &got) && (uint32_t)got == 120,
         "a member mask in a register reduces the masked lanes", "%s", diag.msg);
   ralloc_free(ctx);
}

/*
 * A lane whose value cannot be computed fails the evaluation: the shuffle is
 * not modelled, so a ballot over it must not be read as a ballot of zeros.
 */
static void
test_evaluator_failure(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n"
           "\tshfl.sync.bfly.b32 %%r2, %%r1, 1, 31, -1;\n"
           "\tsetp.ne.b32 %%p1, %%r2, 0;\n"
           "\tvote.sync.ballot.b32 %%r3, %%p1, 0xffffffff;\n"
           "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n");
   nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
   nir_intrinsic_instr *st =
      s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   struct ev e = { .lane = 7 };

   if (st)
      ev_def(&e, st->src[0].ssa);

   check(st && e.bad,
         "a lane whose value cannot be computed fails the evaluation", "%s",
         st ? "the value was computed" : diag.msg);
   ralloc_free(ctx);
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
        "redux.sync.add.f32 %f1, %f2, 0xffffffff;", "or .u32" },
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
        "redux.sync.add.s32.u32 %r1, %r2, 0xffffffff;",
        ".s32 is given, then .u32" },
      { "vote.sync.all with an integer predicate is refused",
        "vote.sync.all.pred %p1, %r1, 0xffffffff;",
        "vote takes a .pred register" },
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
        "vote.sync.all.pred.b32 %p1, %p2, 0xffffffff;",
        ".pred is given, then .b32" },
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
   test_invocation_components();
   test_register_mask();
   test_evaluator_failure();
   test_vote_refusals();
}
