/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cpasync.c: the feature test of libnvptx: cp.async (PTX ISA, sm_80).
 * The mask of the bytes src-size lets through is checked against a host
 * reference that goes byte by byte; the copies are checked by the memory
 * accesses they build, and the forms that are not built by their refusals.
 */

#include "features_test.h"

/* middle/cpasync.c: not in the public header of the library */
nir_def *ptx_nir_cp_zfill_mask(nir_builder *b, nir_def *src_size, unsigned word);

/* The sizes of the src-size and the words of the largest copy the test tries. */
enum { MAX_SIZE = 20, WORDS = 4, WORD_BYTES = 4, BYTE_BITS = 8 };

/* The reference: byte j of word w is kept when it lies below src-size. */
static uint32_t
ref_mask(unsigned size, unsigned word)
{
   uint32_t mask = 0;

   for (unsigned j = 0; j < WORD_BYTES; j++) {
      if (word * WORD_BYTES + j < size)
         mask |= 0xffu << (BYTE_BITS * j);
   }
   return mask;
}

static void
test_cp_mask(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL, "cp_mask");
   nir_def *size = nir_load_subgroup_invocation(&b);
   unsigned n = 0, bad = 0;

   for (unsigned w = 0; w < WORDS; w++) {
      nir_def *mask = ptx_nir_cp_zfill_mask(&b, size, w);

      for (unsigned s = 0; s <= MAX_SIZE; s++) {
         struct ev e = { .lane = s };

         bad += ev_def(&e, mask) != ref_mask(s, w) || e.bad;
         n++;
      }
   }
   check(bad == 0, "the mask of src-size keeps the bytes below it, in every word", "%u of %u are wrong", bad, n);
   ralloc_free(b.shader);
}

/* A kernel with a global pointer in %rd1, a shared object at %rd2, a count in %r1 and the body. */
static char *
cp_kernel(void *ctx, const char *body)
{
   return ralloc_asprintf(
      ctx, ".shared .align 16 .b8 sh[256];\n"
           ".const .align 4 .b32 tc[8] = {1, 2, 3, 4, 5, 6, 7, 8};\n"
           ".global .align 4 .b32 gi[4] = {1, 2, 3, 4};\n"
           ".visible .entry k(.param .u64 p, .param .u32 n)\n{\n"
           "\t.reg .pred %%p<3>;\n\t.reg .b32 %%r<4>;\n\t.reg .b64 %%rd<8>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tcvta.to.global.u64 %%rd1, %%rd1;\n"
           "\tld.param.u32 %%r1, [n];\n\tsetp.ne.u32 %%p1, %%r1, 0;\n\tmov.u64 %%rd2, sh;\n"
           "%s\tret;\n}\n", body);
}

/* The global loads that run only under a condition: the ones of a copy with a src-size that may be zero. */
static unsigned
loads_under_if(nir_shader *shader)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_load_global &&
                block->cf_node.parent && block->cf_node.parent->type == nir_cf_node_if)
               n++;
         }
      }
   }
   return n;
}

/* The accesses a body builds: the global loads and the shared stores a copy is made of. */
static void
check_cp(const char *name, const char *body, unsigned loads, unsigned stores, unsigned under_if)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s = accepted(ctx, name, cp_kernel(ctx, body), "k");

   /* the kernel itself loads one global value for none of these: the parameter is a constant buffer read */
   check(s && count_intr(s, nir_intrinsic_load_global) == loads &&
            count_intr(s, nir_intrinsic_store_shared) == stores && loads_under_if(s) == under_if,
         ralloc_asprintf(ctx, "%s builds %u loads (%u under a condition) and %u stores", name, loads, under_if, stores),
         "%u loads, %u under a condition", s ? count_intr(s, nir_intrinsic_load_global) : 0, s ? loads_under_if(s) : 0);
   ralloc_free(ctx);
}

static void
test_cp_copies(void)
{
   check_cp("cp.async.ca of 4 bytes", "\tcp.async.ca.shared.global [%rd2], [%rd1], 4;\n", 1, 1, 0);
   check_cp("cp.async.ca of 8 bytes", "\tcp.async.ca.shared.global [%rd2+8], [%rd1+8], 8;\n", 2, 2, 0);
   check_cp("cp.async.cg of 16 bytes", "\tcp.async.cg.shared.global [%rd2], [%rd1], 16;\n", 4, 4, 0);
   check_cp("cp.async.cg with the L2 prefetch hint 64B", "\tcp.async.cg.shared.global.L2::64B [%rd2], [%rd1], 16;\n", 4, 4, 0);
   check_cp("cp.async.cg with the L2 prefetch hint 128B", "\tcp.async.cg.shared.global.L2::128B [%rd2], [%rd1], 16;\n", 4, 4, 0);
   check_cp("cp.async.cg with the L2 prefetch hint 256B", "\tcp.async.cg.shared.global.L2::256B [%rd2], [%rd1], 16;\n", 4, 4, 0);
   check_cp("cp.async.cg with shared::cta", "\tcp.async.cg.shared::cta.global [%rd2], [%rd1], 16;\n", 4, 4, 0);
   check_cp("cp.async.cg with src-size", "\tcp.async.cg.shared.global [%rd2], [%rd1], 16, %r1;\n", 4, 4, 4);
   check_cp("cp.async.ca with a constant src-size", "\tcp.async.ca.shared.global [%rd2], [%rd1], 8, 3;\n", 2, 2, 2);
   check_cp("cp.async.cg with ignore-src", "\tcp.async.cg.shared.global [%rd2], [%rd1], 16, %p1;\n", 4, 4, 4);
   check_cp("a guarded cp.async", "\t@%p1 cp.async.ca.shared.global [%rd2], [%rd1], 4;\n", 1, 1, 1);
   check_cp("the shared address in a 32-bit register",
            "\tcvt.u32.u64 %r2, %rd2;\n\tcp.async.cg.shared.global [%r2+16], [%rd1], 16;\n", 4, 4, 0);
   check_cp("the address of a table of structs: mad.lo and a narrowed shared address",
            "\tmad.lo.s64 %rd3, %rd1, 4, %rd2;\n\tcvt.u32.u64 %r2, %rd3;\n"
            "\tcp.async.cg.shared.global [%r2], [%rd1], 16;\n", 4, 4, 0);
   check_cp("commit_group, wait_group and wait_all",
            "\tcp.async.commit_group;\n\tcp.async.wait_group 1;\n\tcp.async.wait_all;\n", 0, 0, 0);
}

static void
test_cp_refused(void)
{
   static const char *const rows[] = {
      "cp.async.cg of 8 bytes\tcp.async.cg.shared.global [%rd1], [%rd1], 8;\tcp.async.cg copies 16 bytes, not 8",
      "cp.async of 12 bytes\tcp.async.ca.shared.global [%rd1], [%rd1], 12;\tthe size of cp.async is 4, 8 or 16 bytes, not 12",
      "cp.async with no cache level\tcp.async.shared.global [%rd1], [%rd1], 4;\tcp.async is cp.async.ca or .cg",
      "the bulk copy is not built\tcp.async.bulk.shared::cluster.global [%rd1], [%rd1], %r1, [%rd1];\tthe modifier bulk of cp.async is not supported yet",
      "the cache hint is not built\tcp.async.ca.shared.global.L2::cache_hint [%rd1], [%rd1], 4, %rd1;\tthe modifier L2::cache_hint of cp.async is not supported yet",
      "cp.async.mbarrier.arrive is not built\tcp.async.mbarrier.arrive.noinc.shared::cta.b64 [%rd1];\tthe modifier mbarrier of cp.async is not supported yet",
      "cp without .async\tcp.reduce.async.bulk.global.shared [%rd1], [%rd1], %r1;\tthe instruction cp is not supported yet",
      "wait_group without a number\tcp.async.wait_group;\tcp.async.wait_group takes one number",
      "commit_group with an operand\tcp.async.commit_group %r1;\tcp.async.commit_group takes no operand",
   };

   refused_rows(rows, ARRAY_SIZE(rows));
}

/*
 * The copies run: the kernel has a constant source address and a size that is a
 * constant, so the NIR folds to the loads that are made and the stores of
 * their values.  Each load is fed the bytes of a model of the source, and
 * the stores are collected into the shared memory the kernel would have.
 */
enum { SRC_BASE = 0x1000, DST_BASE = 16, WINDOW = 64, MAX_LOADS = 8, MODEL_MUL = 37, MODEL_ADD = 11, UNTOUCHED = 0xaa };

static uint8_t
src_byte(uint64_t addr)
{
   return (uint8_t)(addr * MODEL_MUL + MODEL_ADD);
}

static void
fold_all(nir_shader *s)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, s, nir_opt_constant_folding);
      NIR_PASS(progress, s, nir_opt_copy_prop);
      NIR_PASS(progress, s, nir_opt_if, 0);
      NIR_PASS(progress, s, nir_opt_dead_cf);
      NIR_PASS(progress, s, nir_opt_remove_phis);
      NIR_PASS(progress, s, nir_opt_dce);
   } while (progress);
}

/* Every global load gets the four bytes of the model at its address; the offsets read are kept. */
static bool
feed_loads(nir_shader *s, unsigned *offsets, unsigned *nloads)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            nir_intrinsic_instr *i = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;
            uint64_t addr;
            uint32_t word = 0;

            if (!i || i->intrinsic != nir_intrinsic_load_global)
               continue;
            if (!nir_src_is_const(i->src[0]) || *nloads == MAX_LOADS)
               return false;
            addr = nir_src_as_uint(i->src[0]);
            for (unsigned j = 0; j < WORD_BYTES; j++)
               word |= (uint32_t)src_byte(addr + j) << (BYTE_BITS * j);
            offsets[(*nloads)++] = (unsigned)(addr - SRC_BASE);
            nir_def_rewrite_uses(&i->def, nir_imm_int(&(nir_builder){ .shader = s,
                                 .impl = impl, .cursor = nir_before_instr(instr) }, word));
            nir_instr_remove(instr);
         }
      }
   }
   return true;
}

/* The shared memory after the stores, with UNTOUCHED where none wrote; false when a store is not a number. */
static bool
collect_stores(nir_shader *s, uint8_t *mem)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *i = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;
            uint64_t off, value;

            if (!i || i->intrinsic != nir_intrinsic_store_shared)
               continue;
            if (!nir_src_is_const(i->src[0]) || !nir_src_is_const(i->src[1]))
               return false;
            off = nir_src_as_uint(i->src[1]) + nir_intrinsic_base(i);
            value = nir_src_as_uint(i->src[0]);
            if (off + WORD_BYTES > WINDOW)
               return false;
            for (unsigned j = 0; j < WORD_BYTES; j++)
               mem[off + j] = (uint8_t)(value >> (BYTE_BITS * j));
         }
      }
   }
   return true;
}

/*
 * One copy: pre is the code that sets the registers the last operand names, operand the text of the last
 * operand (nothing when src-size is left out), cp the size of the copy and want how many bytes of the source
 * reach the destination.  The whole destination and the reads are compared.
 */
struct cp_run {
   const char *label, *form, *hint, *pre, *operand;
   unsigned cp, want;
};

/* How many copies were run and how many were wrong. */
struct cp_count {
   unsigned n, bad;
};

static void
check_run_text(const struct cp_run *r, struct cp_count *count)
{
   void *ctx = ralloc_context(NULL);
   char *text = ralloc_asprintf(ctx, "mov.u64 %%rd1, %d;\nmov.u64 %%rd2, sh;\n%s"
                                     "cp.async.%s.shared.global%s [%%rd2+%d], [%%rd1], %u%s;\n",
                                SRC_BASE, r->pre, r->form, r->hint, DST_BASE, r->cp, r->operand);
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, cp_kernel(ctx, text), "k", NULL, &diag);
   unsigned offsets[MAX_LOADS], nloads = 0;
   uint8_t mem[WINDOW];
   bool ok = s != NULL;

   memset(mem, UNTOUCHED, sizeof(mem));
   if (ok) {
      NIR_PASS(ok, s, nir_lower_vars_to_ssa);
      fold_all(s);
      ok = feed_loads(s, offsets, &nloads);
   }
   if (ok) {
      fold_all(s);
      ok = collect_stores(s, mem);
   }
   for (unsigned j = 0; ok && j < WINDOW; j++) {
      bool inside = j >= DST_BASE && j < DST_BASE + r->cp;
      uint8_t expect = !inside ? UNTOUCHED : (j - DST_BASE < r->want ? src_byte(SRC_BASE + j - DST_BASE) : 0);

      ok = mem[j] == expect;
   }
   for (unsigned i = 0; ok && i < nloads; i++)
      ok = offsets[i] < r->want; /* a word that src-size does not reach is not read */
   ok = ok && nloads == (r->want + WORD_BYTES - 1) / WORD_BYTES;
   check(ok, ralloc_asprintf(ctx, "cp.async.%s of %u bytes, %s, copies the bytes", r->form, r->cp, r->label),
         "%s", s ? "a byte of the destination or a read is wrong" : diag.msg);
   count->n++;
   count->bad += !ok;
   ralloc_free(ctx);
}

/* One copy with the src-size as a number (-1: none). */
static void
check_run(const char *form, unsigned cp, int size, struct cp_count *count)
{
   void *ctx = ralloc_context(NULL);
   struct cp_run r = { ralloc_asprintf(ctx, "src-size %d", size), form, "", "",
                       size < 0 ? "" : ralloc_asprintf(ctx, ", %d", size), cp, size < 0 ? cp : (unsigned)size };

   check_run_text(&r, count);
   ralloc_free(ctx);
}

/* The forms that name a register or carry a hint: src-size in a register, ignore-src, the prefetch sizes. */
static void
check_run_registers(struct cp_count *count)
{
   static const struct cp_run runs[] = {
      { "src-size 3 in a register", "cg", "", "mov.u32 %r2, 3;\n", ", %r2", 16, 3 },
      { "src-size 5 in a register", "cg", "", "mov.u32 %r2, 5;\n", ", %r2", 16, 5 },
      /* the prefetch size is a hint: the bytes are those of the copy without it */
      { "the L2 hint 64B", "cg", ".L2::64B", "", "", 16, 16 },
      { "the L2 hint 128B", "ca", ".L2::128B", "", ", 5", 8, 5 },
      { "the L2 hint 256B", "cg", ".L2::256B", "", "", 16, 16 },
      { "ignore-src true", "cg", "", "mov.u32 %r2, 1;\nsetp.ne.u32 %p2, %r2, 0;\n", ", %p2", 16, 0 },
      { "ignore-src false", "cg", "", "mov.u32 %r2, 0;\nsetp.ne.u32 %p2, %r2, 0;\n", ", %p2", 16, 16 },
      { "ignore-src not true", "ca", "", "mov.u32 %r2, 1;\nsetp.ne.u32 %p2, %r2, 0;\n", ", !%p2", 8, 8 },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(runs); i++)
      check_run_text(&runs[i], count);
}

static void
test_cp_runs(void)
{
   static const int sizes[] = { -1, 0, 1, 3, 4, 5, 8, 15, 16 };
   static const struct { const char *form; unsigned bytes; } copies[] = { { "ca", 4 }, { "ca", 8 }, { "ca", 16 }, { "cg", 16 } };
   struct cp_count count = { 0, 0 };

   for (unsigned c = 0; c < ARRAY_SIZE(copies); c++) {
      for (unsigned k = 0; k < ARRAY_SIZE(sizes); k++) {
         if (sizes[k] <= (int)copies[c].bytes)
            check_run(copies[c].form, copies[c].bytes, sizes[k], &count);
      }
   }
   check_run_registers(&count);
   check(count.bad == 0, "the copies hold the source bytes, zero past src-size, and read only what src-size reaches",
         "%u of %u copies are wrong", count.bad, count.n);
}

/* Refusals of whole kernels: rows "name<TAB>body<TAB>message", the body of cp_kernel with newlines in it. */
static void
test_cp_refused_kernels(void)
{
   static const char *const rows[] = {
      "a destination that mixes a table and a shared address\tmov.u64 %rd3, tc;\nadd.s64 %rd3, %rd3, %rd2;\ncp.async.ca.shared.global [%rd3], [%rd1], 4;\n\tan address of more than one space",
      "a source that mixes a table and a shared address\tmov.u64 %rd3, tc;\nadd.s64 %rd3, %rd3, %rd2;\ncp.async.ca.shared.global [%rd2], [%rd3], 4;\n\tan address of more than one space",
      "a .const symbol as the source\tcp.async.ca.shared.global [%rd2], [tc], 4;\n\tcp.async reads global memory",
      "the address of a table as the source\tmov.u64 %rd3, tc;\ncp.async.ca.shared.global [%rd2], [%rd3], 4;\n\tcp.async reads global memory",
      "an initialized .global object as the source\tcp.async.ca.shared.global [%rd2], [gi], 4;\n\tcp.async reads global memory",
      "src-size above the size\tcp.async.ca.shared.global [%rd2], [%rd1], 4, 5;\n\tsrc-size 5 is larger than the 4 bytes of the copy",
      "src-size above the size of cg\tcp.async.cg.shared.global [%rd2], [%rd1], 16, 17;\n\tsrc-size 17 is larger than the 16 bytes of the copy",
      "a negative src-size\tcp.async.ca.shared.global [%rd2], [%rd1], 4, -1;\n\tsrc-size -1 is negative",
      "wait_group with a negative count\tcp.async.wait_group -1;\n\tcp.async.wait_group takes a count that is not negative",
   };

   refused_kernel_rows(cp_kernel, rows, ARRAY_SIZE(rows));
}

void
run_cpasync(void)
{
   test_cp_mask();
   test_cp_copies();
   test_cp_runs();
   test_cp_refused();
   test_cp_refused_kernels();
}
