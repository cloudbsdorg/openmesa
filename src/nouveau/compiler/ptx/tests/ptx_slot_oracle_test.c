/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_slot_oracle_test: the oracle of the frame memory of libnvptx (CloudBSD
 * fork, Track #2433).
 *
 * The analysis of the frame memory (middle/constslot.c, middle/constbytes.c)
 * is flow-insensitive: it is asked what a load gives, after every operation of
 * a program has been given to it.  This test is the oracle of that analysis:
 * it runs every small program of stores and loads on a frame of real bytes,
 * and it holds the analysis to what the bytes say.
 *
 * The frame.
 *
 * The frame is sixteen bytes.  Every byte of it is either plain data, or byte
 * k of the address of a shared object X.  A program is a sequence of at most
 * three stores, and then a load: the load is the one the analysis is asked
 * about.  Before the program, the frame holds nothing, or the address of X at
 * [0, 8).
 *
 * A store is one of:
 *
 *   - a store of 1, 2, 4 or 8 bytes at an offset that fits in the frame, of
 *     plain data or of the address of X;
 *   - a store of the same widths at an unknown offset of the frame ("@?"):
 *     an address inside the frame whose offset the analysis does not know, so
 *     the run may have put it at any offset that fits;
 *   - a store through an address that is lost ("@!"): the analysis does not
 *     know where the value went, so it may have gone to any address at all,
 *     inside the frame or outside it.
 *
 * A load is of 1, 2, 4 or 8 bytes, at an offset that fits in the frame, or at
 * an unknown offset of it.
 *
 * A load in the middle of a program changes neither the slots of the
 * analysis nor the bytes of the frame, and its result is never stored (the
 * stores hold plain data or the address of X), so it adds no case: the
 * operations before the last load are stores.
 *
 * The truth.
 *
 * A run of a program is a choice of the offsets of the stores whose offset is
 * not known; the frame of a run holds the bytes that program writes.  The
 * analysis does not know the choice, so its answer must hold for every run.
 * The test keeps, for every byte of the frame, the set of the values it has
 * over the runs: the byte may be plain data, and it may be byte k of the
 * address of X for every k a run may have put there.  A byte of the address
 * keeps its own number, so that a read of the whole address is told from a
 * read of a part of one.
 *
 * The analysis is flow-insensitive: it does not know in which order the
 * stores of a program happen, so a byte that two stores wrote may hold the
 * value of either of them.  The truth of the analysis is that set of the
 * values of every byte, and a byte that no store wrote holds what the frame
 * held: plain data.  The truth of a load is the kind those bytes give:
 * plain data, the address of X, or a mix of the two (MIXED).
 *
 * The rules the analysis must keep:
 *
 *   - if it says "the address of X", then the bytes the load reads are exactly
 *     the eight bytes of the address, in every run;
 *   - if it says "plain data", then in no run is any byte the load reads a
 *     byte of an address;
 *   - a load at an unknown offset may not say "the address of X" at all: it
 *     reads bytes that are not known, and it says plain data only when no
 *     byte of the frame is a byte of an address;
 *   - MIXED and UNKNOWN are always allowed.
 *
 * An address is eight bytes wide.  A load narrower than that reads a part of
 * an address, and a part of an address is no address: the truth of such a
 * load is a mix, and the analysis may not say "the address of X" for it.  A
 * store of the address of X of a width below eight writes the low bytes of
 * the address: a load of that width reads a part of an address too, and its
 * truth is a mix as well.
 *
 * The exactness check, a check of its own: for every sequence of at most two
 * stores without an unknown offset, the answer of the analysis must be the
 * kind the bytes give, and not MIXED.  An analysis that answers MIXED to
 * everything has no counterexample either and is worth nothing.
 *
 * The fixed point, a check of its own: the analysis is given the stores until
 * nothing changes, and giving them again must change nothing (a function that
 * changes a value says so in its result).
 *
 * The depth (the number of stores before the load) is 2 by default; the
 * environment variable PTX_SLOT_ORACLE_DEPTH sets it to 1, 2 or 3.
 */

#include "ptx_slot_oracle.h"


/* The counts of the run. */
static unsigned long sequences_run;
static unsigned long counterexamples;
static unsigned long imprecise;
static unsigned long not_converged;
static unsigned long answers_address;
static unsigned long answers_data;
static unsigned long answers_mixed;
static unsigned long answers_unknown;
static unsigned long answers_other;
static unsigned long print_limit = 10;



/* The module the analysis works on: a frame, an object X, and the registers
 * the instructions of the programs name. */







/* The stores of a program: every width, at every offset that fits, at an
 * unknown offset, and through a lost address; of plain data and of the
 * address of X.  The loads of a program: every width, at every offset that
 * fits, and at an unknown offset.  One function for both: they are built the
 * same way, and the stores have two more forms. */

/* The frame of a run: no byte has a value yet (a byte no store wrote holds
 * what the frame held: plain data). */


/* The frame after a store whose offset is known: the bytes it writes, and
 * nothing else.  The analysis is flow-insensitive: it does not know in which
 * order the stores happen, so the bytes keep the value of every store that
 * wrote them. */






/* The kind of the value a store writes: the address of X, or plain data. */
static struct ptx_nir_kval
stored_kind(const struct op *op)
{
   return op->is_addr ? ptx_nir_kv(PTX_KIND_SHARED, NULL)
                       : ptx_nir_kv(PTX_KIND_NONE, NULL);
}

/* The stores of a program, given to the analysis. */
static void
apply_stores(struct oracle *o, const struct op *prefix, const struct op *stores,
             unsigned nstores)
{
   unsigned i;

   if (prefix) {
      o->value->kval = stored_kind(prefix);
      o->ks.changed |= ptx_nir_store_slot(&o->ks, &prefix->insn);
   }
   for (i = 0; i < nstores; i++) {
      o->value->kval = stored_kind(&stores[i]);
      o->ks.changed |= ptx_nir_store_slot(&o->ks, &stores[i].insn);
   }
}

/* The analysis of the stores of a program: the stores, until nothing
 * changes. */
static void
analyse_stores(struct oracle *o, const struct op *prefix,
               const struct op *stores, unsigned nstores)
{
   unsigned pass, iter;

   oracle_reset(o);
   for (pass = 0; pass < 2; pass++) {
      /* the first pass waits for a store, the second one takes a slot that
       * nothing wrote as data */
      o->ks.empty_is_data = (pass == 1);
      o->ks.changed = true;
      iter = 0;
      while (o->ks.changed) {
         o->ks.changed = false;
         apply_stores(o, prefix, stores, nstores);
         /* an analysis that does not reach a fixed point is a failure of its
          * own: the stores are given again and again and the state changes */
         if (++iter > 100) {
            not_converged++;
            break;
         }
      }
   }
   /* the analysis has reached its fixed point: giving the stores again changes
    * nothing (a function that changes a value says so in its result) */
   o->ks.changed = false;
   apply_stores(o, prefix, stores, nstores);
   if (o->ks.changed)
      not_converged++;
}

/* The value a byte of the frame holds over the runs: what the stores wrote in
 * it, or plain data when no store wrote it. */


/* The first and the last byte of the frame the load reads that may be a byte
 * of an address. */


/* Is the sequence one the exactness check covers: at most two stores, and
 * none of them at an unknown offset. */

/* One load of a program: the answer of the analysis, and whether the bytes of
 * every run hold it.  exact says the sequence is one the exactness check
 * covers: at most two stores, none at an unknown offset. */
static void
check_load(struct oracle *o, const struct op *prefix, const struct op *stores,
           unsigned nstores, const uint16_t *frame, const struct op *load, bool exact)
{
   enum ptx_nir_kind kind = ptx_nir_def_kval(&o->ks, &load->insn).kind;
   char why[128] = "";

   switch (kind) {
   case PTX_KIND_SHARED:
      answers_address++;
      break;
   case PTX_KIND_NONE:
      answers_data++;
      break;
   case PTX_KIND_MIXED:
      answers_mixed++;
      break;
   case PTX_KIND_UNKNOWN:
      answers_unknown++;
      break;
   default:
      answers_other++;
      break;
   }

   sequences_run++;
   if (!answer_holds(frame, load, kind, why, sizeof(why))) {
      counterexamples++;
      if (counterexamples <= print_limit) {
         char seq[512];

         print_program(seq, sizeof(seq), prefix, stores, nstores, load);
         printf("not ok - %s -> says %s, %s\n", seq, kind_name(kind), why);
         bad_count++;
      }
      return;
   }

   /* the exactness check: the answer must be the kind the bytes give, and not
    * MIXED */
   if (exact && kind != truth_kind(frame, load)) {
      imprecise++;
      if (imprecise <= print_limit) {
         char seq[512];

         print_program(seq, sizeof(seq), prefix, stores, nstores, load);
         printf("not exact - %s -> says %s, the bytes give %s\n", seq,
                kind_name(kind), kind_name(truth_kind(frame, load)));
         bad_count++;
      }
   }
}

/* Every program of the given number of stores, and every load. */
static void
walk(struct oracle *o, const struct op *prefix, const struct program_ops *ops,
     struct op *sel, unsigned depth, unsigned maxdepth)
{
   uint16_t frame[FRAME_BYTES];
   unsigned i, l;

   if (depth == maxdepth) {
      /* the analysis of the stores is the same for every load */
      analyse_stores(o, prefix, sel, maxdepth);
      frame_init(frame);
      if (prefix)
         frame_store(frame, prefix);
      for (i = 0; i < maxdepth; i++)
         frame_store(frame, &sel[i]);
      for (l = 0; l < ops->nloads; l++)
         check_load(o, prefix, sel, maxdepth, frame, &ops->loads[l],
                    exact_sequence(sel, maxdepth));
      return;
   }

   for (i = 0; i < ops->nstores; i++) {
      sel[depth] = ops->stores[i];
      walk(o, prefix, ops, sel, depth + 1, maxdepth);
   }
}

int
main(int argc, char **argv)
{
   struct oracle oracle;
   struct program_ops ops;
   struct op *prefixes;
   struct op sel[MAX_STORES];
   unsigned nprefixes, depth, p;
   const char *env;
   (void)argc;
   (void)argv;

   env = getenv("PTX_SLOT_ORACLE_DEPTH");
   depth = env ? (unsigned)atoi(env) : DEFAULT_DEPTH;
   if (depth > MAX_STORES)
      depth = MAX_STORES;

   env = getenv("PTX_SLOT_ORACLE_PRINT");
   if (env)
      print_limit = (unsigned)atoi(env);

   oracle_init(&oracle);
   make_ops(&ops);

   /* the state before a program: nothing, or the address of X at [0, 8) */
   prefixes = ralloc_array(NULL, struct op, 2);
   nprefixes = 0;
   make_store(&prefixes[nprefixes], OP_EXACT, ADDR_BYTES, 0, true);
   nprefixes++;

   printf("ptx_slot_oracle_test: %u stores, %u loads, depth %u\n",
          ops.nstores, ops.nloads, depth);

   for (p = 0; p <= nprefixes; p++) {
      const struct op *prefix = p ? &prefixes[p - 1] : NULL;

      walk(&oracle, prefix, &ops, sel, 0, depth);
   }
   printf("sequences: %lu, counterexamples: %lu\n", sequences_run,
          counterexamples);
   printf("answers: address %lu, data %lu, mixed %lu, unknown %lu, other %lu\n",
          answers_address, answers_data, answers_mixed, answers_unknown,
          answers_other);
   printf("exactness check: %lu answers that are not the kind the bytes give\n",
          imprecise);
   printf("fixed point: %lu programs that change when the stores are given again\n",
          not_converged);

   check(counterexamples == 0, "the analysis holds the rules of the frame",
         "%lu counterexamples of %lu sequences", counterexamples,
         sequences_run);
   check(imprecise == 0, "the answer of the analysis is exact",
         "%lu answers that are not the kind the bytes give", imprecise);
   check(not_converged == 0, "the analysis reaches its fixed point",
         "%lu programs that change when the stores are given again",
         not_converged);

   return bad_count ? 1 : 0;
}
