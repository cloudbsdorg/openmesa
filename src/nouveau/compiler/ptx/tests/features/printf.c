/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/printf.c: the feature test of libnvptx: device printf.  A call of
 * vprintf is lowered to an append of a record to the printf buffer of the
 * launch (ptx_launch.h), and the format strings go to the table of the
 * image.  A kernel that prints must print: a call whose format the compiler
 * cannot read is refused, never dropped.
 */

#include "features_test.h"
#include "ptx_launch.h"

#define MAX_TEST_STRING 64

/* The size of the table of facts of the builder (ptx_nir_facts.h). */
#define PTX_NIR_MAX_FACTS_FOR_TEST 256u

static const char vprintf_decl[] =
   ".extern .func (.param .b32 func_retval0) vprintf\n"
   "(\n\t.param .b64 vprintf_param_0,\n\t.param .b64 vprintf_param_1\n);\n";

/* The bytes of a C string as the initializer of a .global array. */
static char *
string_object(void *ctx, const char *name, const char *s)
{
   char *list = ralloc_strdup(ctx, "");
   size_t n = strlen(s) + 1, i;

   for (i = 0; i < n; i++)
      ralloc_asprintf_append(&list, "%s%u", i ? ", " : "", (unsigned)(uint8_t)s[i]);

   return ralloc_asprintf(ctx, ".global .align 1 .b8 %s[%zu] = {%s};\n", name,
                          n, list);
}

/* The 32-bit word at an offset of the table. */
static uint32_t
table_u32(const uint8_t *t, unsigned off)
{
   return (uint32_t)t[off] | (uint32_t)t[off + 1] << 8 |
          (uint32_t)t[off + 2] << 16 | (uint32_t)t[off + 3] << 24;
}

/* The nth entry of a table into out; false when the table has fewer. */
static bool
table_entry(const struct ptx_nir_out *o, unsigned n, char *out, unsigned max)
{
   unsigned off = 4, i;

   if (!o->printf_data || n >= table_u32(o->printf_data, 0))
      return false;

   for (i = 0; i < n; i++)
      off += 4 + table_u32(o->printf_data, off);

   i = table_u32(o->printf_data, off);
   if (i + 1 > max)
      return false;
   memcpy(out, o->printf_data + off + 4, i);
   out[i] = '\0';
   return true;
}

/*
 * A kernel that prints.  objects: the .global arrays; fill: the stores of
 * the arguments into the struct at %SP (a 64-byte depot); pre: the code that
 * runs between the setup and the .param block; set: the code that names the
 * format into %rd3 (a cvta of the object).
 */
static char *
printf_kernel_mid(void *ctx, const char *objects, const char *fill,
                  const char *pre, const char *set, const char *mid)
{
   return ralloc_asprintf(
      ctx, "%s%s"
           ".visible .entry k(.param .u64 p)\n{\n"
           "\t.local .align 8 .b8 __local_depot0[4096];\n"
           "\t.reg .b64 %%SP;\n\t.reg .b64 %%SPL;\n\t.reg .b32 %%r<8>;\n"
           "\t.reg .b64 %%rd<8>;\n\t.reg .pred %%p<2>;\n"
           "\tmov.b64 %%SPL, __local_depot0;\n\tcvta.local.u64 %%SP, %%SPL;\n"
           "%s%s"
           "\t{\n\t.param .b64 param0;\n\t.param .b64 param1;\n"
           "\t.param .b32 retval0;\n"
           "\tadd.u64 %%rd1, %%SP, 0;\n\tst.param.b64 [param1], %%rd1;\n"
           "%s"
           "\tst.param.b64 [param0], %%rd3;\n%s"
           "\tcall.uni (retval0), vprintf, (param0, param1);\n"
           "\tld.param.b32 %%r7, [retval0+0];\n\t}\n\tret;\n}\n",
      vprintf_decl, objects, fill, pre, set, mid);
}

static char *
printf_kernel(void *ctx, const char *objects, const char *fill,
              const char *pre, const char *set)
{
   return printf_kernel_mid(ctx, objects, fill, pre, set, "");
}

static const char set_fmt0[] =
   "\tmov.b64 %rd2, fmt0;\n\tcvta.global.u64 %rd3, %rd2;\n";

/* The constant a global atomic add of a kernel adds, or -1. */
static int64_t
atomic_add_amount(nir_shader *s)
{
   nir_intrinsic_instr *a = find_intr(s, nir_intrinsic_global_atomic, 0);

   if (!a || !nir_src_is_const(a->src[1]))
      return -1;
   return nir_src_as_int(a->src[1]);
}

/* The constants the 32-bit stores of global memory write, in order. */
static unsigned
store_constants(nir_shader *shader, int64_t *out, unsigned max, unsigned *all)
{
   unsigned n = 0;

   *all = 0;
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;
            (*all)++;
            if (intr->src[0].ssa->bit_size == 32 &&
                nir_src_is_const(intr->src[0]) && n < max)
               out[n++] = nir_src_as_int(intr->src[0]);
         }
      }
   }

   return n;
}

static void
test_one_record(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_nir_out out;
   struct ptx_diag diag;
   char entry[MAX_TEST_STRING];
   char *objects = string_object(ctx, "fmt0", "v=%d x=%lld f=%f\n");
   char *body = printf_kernel(
      ctx, objects,
      "\tmov.u32 %r1, 5;\n\tst.b32 [%SP], %r1;\n"
      "\tmov.b64 %rd5, 7;\n\tst.b64 [%SP+8], %rd5;\n"
      "\tst.b64 [%SP+16], %rd5;\n", "", set_fmt0);
   nir_shader *s;

   memset(&out, 0, sizeof(out));
   s = lower_full(ctx, body, "k", &out, &diag);
   check(s != NULL, "vprintf with a constant format lowers", "%s at line %u",
         diag.msg, diag.line);
   if (!s) {
      ralloc_free(ctx);
      return;
   }

   check(count_intr(s, nir_intrinsic_global_atomic) == 2,
         "vprintf reserves its record with an atomic add and counts a drop "
         "with another", "%u atomics", count_intr(s, nir_intrinsic_global_atomic));
   check(atomic_add_amount(s) == PTX_PRINTF_RECORD_HEADER +
                                    3 * PTX_PRINTF_SLOT_BYTES,
         "a record is the header and one slot per conversion",
         "reserves %lld bytes", (long long)atomic_add_amount(s));
   check(out.printf_entries == 1 && table_entry(&out, 0, entry, sizeof(entry)) &&
            !strcmp(entry, "v=%d x=%lld f=%f\n"),
         "the format string is entry 0 of the table of the image",
         "%u entries, entry 0 '%s'", out.printf_entries, entry);
   {
      int64_t c[8];
      unsigned all, n = store_constants(s, c, ARRAY_SIZE(c), &all);

      check(all == 2 + 3 && n == 2 && c[0] == PTX_PRINTF_RECORD_HEADER +
                                                 3 * PTX_PRINTF_SLOT_BYTES &&
               c[1] == 0,
            "the record stores its size, its format id and one slot per "
            "conversion", "%u stores, %u constants: %lld %lld", all, n,
            (long long)c[0], (long long)c[1]);
   }
   check(out.printf_bytes ==
            4 + 4 + (unsigned)strlen("v=%d x=%lld f=%f\n"),
         "the table is a count, then a length and the bytes of each entry",
         "%u bytes", out.printf_bytes);
   ralloc_free(ctx);
}

static void
test_two_calls(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_nir_out out;
   struct ptx_diag diag;
   char *objects = ralloc_asprintf(ctx, "%s%s", string_object(ctx, "fmt0", "a\n"),
                                   string_object(ctx, "fmt1", "b\n"));
   char *body = ralloc_asprintf(
      ctx,
      "%s%s"
      ".visible .entry k(.param .u64 p)\n{\n"
      "\t.local .align 8 .b8 __local_depot0[16];\n"
      "\t.reg .b64 %%SP;\n\t.reg .b64 %%SPL;\n\t.reg .b32 %%r<4>;\n"
      "\t.reg .b64 %%rd<8>;\n"
      "\tmov.b64 %%SPL, __local_depot0;\n\tcvta.local.u64 %%SP, %%SPL;\n"
      "\t{\n\t.param .b64 param0;\n\t.param .b64 param1;\n"
      "\t.param .b32 retval0;\n\tst.param.b64 [param1], %%SP;\n"
      "\tmov.b64 %%rd2, fmt0;\n\tcvta.global.u64 %%rd3, %%rd2;\n"
      "\tst.param.b64 [param0], %%rd3;\n"
      "\tcall.uni (retval0), vprintf, (param0, param1);\n"
      "\tmov.b64 %%rd2, fmt1;\n\tcvta.global.u64 %%rd3, %%rd2;\n"
      "\tst.param.b64 [param0], %%rd3;\n"
      "\tcall.uni (retval0), vprintf, (param0, param1);\n"
      "\tmov.b64 %%rd2, fmt0;\n\tcvta.global.u64 %%rd3, %%rd2;\n"
      "\tst.param.b64 [param0], %%rd3;\n"
      "\tcall.uni (retval0), vprintf, (param0, param1);\n\t}\n\tret;\n}\n",
      vprintf_decl, objects);
   nir_shader *s;
   char e0[MAX_TEST_STRING] = "", e1[MAX_TEST_STRING] = "";

   memset(&out, 0, sizeof(out));
   s = lower_full(ctx, body, "k", &out, &diag);
   check(s != NULL, "three vprintf calls of two formats lower", "%s at line %u",
         diag.msg, diag.line);
   if (s) {
      int64_t c[8];
      unsigned all, n = store_constants(s, c, ARRAY_SIZE(c), &all);

      check(n == 6 && c[1] == 0 && c[3] == 1 && c[5] == 0,
            "each call stores the id of its own format",
            "%u constants: %lld %lld %lld", n, (long long)c[1],
            (long long)c[3], (long long)c[5]);
      check(out.printf_entries == 2 && table_entry(&out, 0, e0, sizeof(e0)) &&
               table_entry(&out, 1, e1, sizeof(e1)) && !strcmp(e0, "a\n") &&
               !strcmp(e1, "b\n"),
            "a format that is used twice has one entry in the table",
            "%u entries '%s' '%s'", out.printf_entries, e0, e1);
   }
   ralloc_free(ctx);
}

static void
test_string_argument(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_nir_out out;
   struct ptx_diag diag;
   char e1[MAX_TEST_STRING] = "";
   char *objects = ralloc_asprintf(ctx, "%s%s",
                                   string_object(ctx, "fmt0", "name=%s\n"),
                                   string_object(ctx, "str1", "gemma"));
   char *body = printf_kernel(
      ctx, objects,
      "\tmov.b64 %rd5, str1;\n\tcvta.global.u64 %rd6, %rd5;\n"
      "\tst.b64 [%SP], %rd6;\n", "", set_fmt0);
   nir_shader *s;

   memset(&out, 0, sizeof(out));
   s = lower_full(ctx, body, "k", &out, &diag);
   check(s != NULL, "an %s argument that names a constant string lowers",
         "%s at line %u", diag.msg, diag.line);
   if (s) {
      check(out.printf_entries == 2 && table_entry(&out, 1, e1, sizeof(e1)) &&
               !strcmp(e1, "gemma"),
            "the string of an %s argument is an entry of the table",
            "%u entries, entry 1 '%s'", out.printf_entries, e1);
   }

   /* The pointer was loaded from the kernel parameters: no string to find. */
   body = printf_kernel(
      ctx, objects,
      "\tld.param.u64 %rd6, [p];\n\tst.b64 [%SP], %rd6;\n", "", set_fmt0);
   refused("an %s argument whose string is not known is refused", body, "k",
           "the string of the %s argument");
   ralloc_free(ctx);
}

/*
 * What a fact survives and what forgets it: the format is stored in the
 * first parameter, then something happens, then vprintf.
 */
static void
test_forgetting(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *o1 = ralloc_asprintf(ctx, "%s%s", string_object(ctx, "fmt0", "v=%d\n"),
                              string_object(ctx, "fmt1", "w=%d\n"));
   const char *fill = "\tmov.u32 %r1, 5;\n\tst.b32 [%SP], %r1;\n";
   static const char unknown_address[] =
      "\tld.param.u64 %rd5, [p];\n\tadd.u64 %rd5, %SP, %rd5;\n"
      "\tst.b32 [%rd5], %r1;\n";
   char *body;
   char *stores = ralloc_strdup(ctx, "");
   unsigned i;

   /* The positive controls: what the refusals below change, unchanged. */
   body = printf_kernel_mid(ctx, o1, fill, "", set_fmt0,
                            "\tst.b32 [%SP+4], %r1;\n");
   check(lower_full(ctx, body, "k", NULL, &diag) != NULL,
         "a store to another known address keeps the format", "%s", diag.msg);
   body = printf_kernel(ctx, o1, fill, "",
                        "\tmov.b64 %rd2, fmt0;\n\tcvta.global.u64 %rd3, %rd2;\n"
                        "\tadd.u64 %rd3, %rd3, 0;\n");
   check(lower_full(ctx, body, "k", NULL, &diag) != NULL,
         "an address plus an offset into itself stays a fact", "%s", diag.msg);

   body = printf_kernel_mid(ctx, o1, fill, "", set_fmt0, unknown_address);
   refused("a store at an address that is not a fact forgets the format", body,
           "k", "the format of vprintf is not a constant string");

   body = printf_kernel_mid(ctx, o1, fill, "", set_fmt0,
                            "\tst.param.b32 [param0], %r1;\n");
   refused("a store over the format forgets it", body, "k",
           "the format of vprintf is not a constant string");

   /* The table of facts is capped: it forgets all once it is full. */
   ralloc_asprintf_append(&stores, "\tmov.b64 %%rd6, 1;\n");
   for (i = 0; i < PTX_NIR_MAX_FACTS_FOR_TEST / 2; i++)
      ralloc_asprintf_append(&stores, "\tst.b64 [%%SP+%u], %%rd6;\n", 16 + 8 * i);
   body = printf_kernel_mid(ctx, o1, fill, "", set_fmt0, stores);
   check(lower_full(ctx, body, "k", NULL, &diag) != NULL,
         "fewer stores than the table of facts holds keep the format", "%s",
         diag.msg);
   for (; i <= PTX_NIR_MAX_FACTS_FOR_TEST + 1; i++)
      ralloc_asprintf_append(&stores, "\tst.b64 [%%SP+%u], %%rd6;\n", 16 + 8 * i);
   body = printf_kernel_mid(ctx, o1, fill, "", set_fmt0, stores);
   refused("more stores than the table of facts holds forget the format",
           body, "k", "the format of vprintf is not a constant string");
   ralloc_free(ctx);
}

static void
test_refusals(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *o0 = string_object(ctx, "fmt0", "v=%d\n");
   char *o1 = ralloc_asprintf(ctx, "%s%s", o0,
                              string_object(ctx, "fmt1", "w=%d\n"));
   char *body;

   body = printf_kernel(ctx, o0, "\tmov.u32 %r1, 5;\n\tst.b32 [%SP], %r1;\n", "",
                        "\tld.param.u64 %rd3, [p];\n");
   refused("a format that is not a constant string is refused", body, "k",
           "the format of vprintf is not a constant string");

   /* The format was named before a label: the label is a join. */
   body = printf_kernel(
      ctx, o0, "\tmov.u32 %r1, 5;\n\tst.b32 [%SP], %r1;\n",
      "\tmov.b64 %rd2, fmt0;\n\tcvta.global.u64 %rd3, %rd2;\n$Ljoin:\n", "");
   refused("a label forgets the format a register holds", body, "k",
           "the format of vprintf is not a constant string");

   /* A guarded write may or may not have happened. */
   body = printf_kernel(
      ctx, o1, "\tmov.u32 %r1, 5;\n\tst.b32 [%SP], %r1;\n",
      "\tmov.b64 %rd2, fmt0;\n\tcvta.global.u64 %rd3, %rd2;\n"
      "\tsetp.eq.u32 %p1, %r1, 5;\n"
      "\t@%p1 mov.b64 %rd3, fmt1;\n", "");
   refused("a guarded write forgets the format a register holds", body, "k",
           "the format of vprintf is not a constant string");

   body = printf_kernel(ctx, string_object(ctx, "fmt0", "%n\n"), "", "",
                        set_fmt0);
   refused("the conversion %n is refused", body, "k",
           "the conversion %n of the format");

   body = printf_kernel(ctx, string_object(ctx, "fmt0", "%*d\n"), "", "",
                        set_fmt0);
   refused("a width given by an argument is refused", body, "k",
           "a width or a precision that is an argument");

   body = printf_kernel(ctx, string_object(ctx, "fmt0", "100%"), "", "",
                        set_fmt0);
   refused("a format that ends inside a conversion is refused", body, "k",
           "ends inside a conversion");

   body = printf_kernel(ctx, string_object(ctx, "fmt0", "%q\n"), "", "",
                        set_fmt0);
   refused("an unknown conversion is refused", body, "k",
           "the conversion %q of the format");

   {
      char many[PTX_PRINTF_MAX_ARGS * 2 + 3] = "", limit_msg[64];
      unsigned i;
      char *big = ralloc_size(ctx, PTX_PRINTF_MAX_FORMAT_BYTES + 8);

      for (i = 0; i <= PTX_PRINTF_MAX_ARGS; i++)
         strcat(many, "%d");
      body = printf_kernel(ctx, string_object(ctx, "fmt0", many), "", "",
                           set_fmt0);
      snprintf(limit_msg, sizeof(limit_msg), "more than %u conversions",
               PTX_PRINTF_MAX_ARGS);
      refused("a format of more conversions than a record holds is refused",
              body, "k", limit_msg);

      memset(big, 'a', PTX_PRINTF_MAX_FORMAT_BYTES + 1);
      big[PTX_PRINTF_MAX_FORMAT_BYTES] = '\0';
      body = printf_kernel(ctx, string_object(ctx, "fmt0", big), "", "",
                           set_fmt0);
      check(lower_full(ctx, body, "k", NULL, &diag) != NULL,
            "a format of exactly the limit lowers", "%s", diag.msg);
      big[PTX_PRINTF_MAX_FORMAT_BYTES] = 'a';
      big[PTX_PRINTF_MAX_FORMAT_BYTES + 1] = '\0';
      body = printf_kernel(ctx, string_object(ctx, "fmt0", big), "", "",
                           set_fmt0);
      refused("a format of one byte over the limit is refused", body, "k",
              "the format of vprintf is not a constant string");
   }
   ralloc_free(ctx);
}

/* A format with no conversion needs no arguments: "%%" is one character. */
static void
test_no_arguments(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_nir_out out;
   struct ptx_diag diag;
   char *body = printf_kernel(ctx, string_object(ctx, "fmt0", "100%%\n"), "", "",
                              set_fmt0);
   nir_shader *s;

   memset(&out, 0, sizeof(out));
   s = lower_full(ctx, body, "k", &out, &diag);
   check(s != NULL && atomic_add_amount(s) == PTX_PRINTF_RECORD_HEADER,
         "a format without a conversion makes a record of the header alone",
         "%s: reserves %lld", s ? "built" : diag.msg,
         (long long)(s ? atomic_add_amount(s) : -1));
   ralloc_free(ctx);
}

static void
test_contract(void)
{
   check(PTX_PRINTF_RECORDS % PTX_PRINTF_RECORD_ALIGN == 0 &&
            PTX_PRINTF_RECORD_HEADER % PTX_PRINTF_RECORD_ALIGN == 0 &&
            PTX_PRINTF_SLOT_BYTES % PTX_PRINTF_RECORD_ALIGN == 0,
         "the records and their parts keep the alignment of the buffer",
         "records at %u, header %u, slot %u", PTX_PRINTF_RECORDS,
         PTX_PRINTF_RECORD_HEADER, PTX_PRINTF_SLOT_BYTES);
   check(PTX_CBUF_PRINTF + 8 <= PTX_CBUF_PARAMS && PTX_CBUF_PRINTF >= PTX_CBUF_NTID + 12,
         "the printf buffer address fits between the block size and the "
         "parameters", "at %u", PTX_CBUF_PRINTF);
}

void
run_printf(void)
{
   test_forgetting();
   test_contract();
   test_one_record();
   test_two_calls();
   test_string_argument();
   test_refusals();
   test_no_arguments();
}
