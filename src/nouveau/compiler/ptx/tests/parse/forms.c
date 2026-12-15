/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/forms.c: the parser test of libnvptx: the modules clang emits for the
 * forms llama.cpp's kernels use, which the parser did not take before step 4
 * of #2433.  The file grows one form at a time; it starts with the modifier
 * list of mma.sync.
 */

#include "parse_test.h"

static const char header[] =
   ".version 9.0\n"
   ".target sm_120\n"
   ".address_size 64\n";

/*
 * mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 carries nine modifiers:
 * more than the parser took before step 4.
 */
static void
test_mma_modifiers(void)
{
   static const char body[] =
      ".visible .entry k()\n{\n"
      "\t.reg .f32 %f<9>;\n\t.reg .b32 %r<5>;\n"
      "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
      "{%f1, %f2, %f3, %f4}, {%r1, %r2}, {%r3}, {%f5, %f6, %f7, %f8};\n"
      "\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];

   snprintf(text, sizeof(text), "%s%s", header, body);
   check_round_trip("the round trip of mma.sync with its nine modifiers",
                    text, strlen(text));
}

/* The modifiers of an instruction, one per word, from the limit in ptx.h. */
static size_t
modifier_list(char *text, size_t size, unsigned count)
{
   size_t n = 0;
   unsigned i;

   for (i = 0; i < count; i++)
      n += snprintf(text + n, size - n, ".m%02u", i);
   return n;
}

/*
 * The limit of the modifier list is PTX_MAX_MODIFIERS: an instruction with
 * that many parses, and one more is refused.  Both are built from the macro,
 * so the test follows the constant.  The opcode and the modifiers are
 * synthetic: the parser reads any identifier as an opcode and any dotword as
 * a modifier, so the boundary is the list itself and not a form of the ISA.
 */
static void
test_modifier_limit(void)
{
   void *ctx = ralloc_context(NULL);
   char text[2048], mods[1024];
   struct ptx_diag diag;
   size_t n, mn;

   n = (size_t)snprintf(text, sizeof(text), "%s.visible .entry k()\n{\n\tfoo",
                        header);
   mn = modifier_list(mods, sizeof(mods), PTX_MAX_MODIFIERS);
   memcpy(text + n, mods, mn);
   n += mn;
   n += (size_t)snprintf(text + n, sizeof(text) - n, " %%r1;\n\tret;\n}\n");
   check_round_trip("an instruction with the modifier limit round-trips", text, n);

   n = (size_t)snprintf(text, sizeof(text), "%s.visible .entry k()\n{\n\tfoo",
                        header);
   mn = modifier_list(mods, sizeof(mods), PTX_MAX_MODIFIERS + 1);
   memcpy(text + n, mods, mn);
   n += mn;
   n += (size_t)snprintf(text + n, sizeof(text) - n, " %%r1;\n\tret;\n}\n");
   memset(&diag, 0, sizeof(diag));
   check(parse_text(ctx, text, n, &diag) == NULL &&
         strstr(diag.msg, "too many modifiers") != NULL,
         "one modifier past the limit is refused", "got '%s'", diag.msg);

   ralloc_free(ctx);
}

/*
 * The round trip of a module, and the parse its checks read.  The caller
 * frees the context it gave.
 */
static struct ptx_module *
parse_round_trip(const char *name, const char *text, void *ctx,
                 struct ptx_diag *diag)
{
   check_round_trip(name, text, strlen(text));
   return parse_text(ctx, text, strlen(text), diag);
}

/* The module of the text is refused with the message. */
static void
check_parse_error(const char *name, const char *text, const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text(ctx, text, strlen(text), &diag);

   check(m == NULL && strstr(diag.msg, msg) != NULL, name, "got '%s'",
         m ? "a module" : diag.msg);
   ralloc_free(ctx);
}

/* The module of the header and the body is refused with the message. */
static void
check_body_error(const char *name, const char *body, const char *msg)
{
   char text[512];

   snprintf(text, sizeof(text), "%s%s", header, body);
   check_parse_error(name, text, msg);
}

/* The module is refused with the message, at the line. */
static void
check_body_error_at(const char *name, const char *body, const char *msg,
                    unsigned line)
{
   char text[512];
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;

   snprintf(text, sizeof(text), "%s%s", header, body);
   m = parse_text(ctx, text, strlen(text), &diag);
   check(m == NULL && diag.line == line && strstr(diag.msg, msg) != NULL,
         name, "got '%s' at %u", m ? "a module" : diag.msg, diag.line);
   ralloc_free(ctx);
}

/*
 * The initializer of a module declaration: the values, in source order.  The
 * corpus's modules carry them for the constant tables of the quantized
 * kernels (convert, cpy, getrows, mmvq, softmax).
 */
static void
test_initializer(void)
{
   static const char body[] =
      ".const .align 1 .b8 kv[4] = {0, 1, 2, 3};\n"
      ".visible .entry k0()\n{\n\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;

   snprintf(text, sizeof(text), "%s%s", header, body);
   m = parse_round_trip("the round trip of an initializer", text, ctx, &diag);
   check(m && m->ndecls == 1 && m->decls[0].ninit == 4 &&
         m->decls[0].init[0].imm == 0 && m->decls[0].init[3].imm == 3,
         "an initializer keeps its values in order", "%s",
         m ? "the declaration is not as written" : diag.msg);

   /* A scalar initializer has no braces: ".global .u32 x = 5". */
   snprintf(text, sizeof(text),
            "%s.global .align 4 .u32 x = 5;\n"
            ".visible .entry k0()\n{\n\tret;\n}\n", header);
   m = parse_round_trip("the round trip of a scalar initializer", text, ctx,
                        &diag);
   check(m && m->ndecls == 1 && m->decls[0].has_init &&
         m->decls[0].ninit == 1 && m->decls[0].init[0].imm == 5,
         "a scalar initializer keeps its value", "%s",
         m ? "the declaration is not as written" : diag.msg);

   /* An empty list is an initializer with no values, not an absent one. */
   snprintf(text, sizeof(text),
            "%s.const .align 1 .b8 kv[4] = {};\n"
            ".visible .entry k0()\n{\n\tret;\n}\n", header);
   m = parse_round_trip("the round trip of an empty initializer", text, ctx,
                        &diag);
   if (m) {
      char *printed = NULL;
      size_t len = 0;

      print_to_string(m, &printed, &len);
      check(m->decls[0].has_init && m->decls[0].ninit == 0 &&
            strstr(printed, "= {}") != NULL,
            "an empty initializer is kept", "%s", printed);
      free(printed);
   } else {
      check(false, "an empty initializer is kept", "%s", diag.msg);
   }

   ralloc_free(ctx);
}

/* The initializers and the lists the parser refuses. */
static void
test_initializer_errors(void)
{
   check_body_error("a parameter takes no initializer",
                    ".visible .entry k(.param .u32 p = 1)\n{\n\tret;\n}\n",
                    "a parameter takes no initializer");
   check_body_error("a register is not an initializer value",
                    ".const .align 1 .b8 kv[1] = {%r1};\n"
                    ".visible .entry k0()\n{\n\tret;\n}\n",
                    "an initializer takes an integer, a float or a symbol");
   check_body_error("a trailing comma in an initializer is refused",
                    ".const .align 1 .b8 kv[4] = {1, 2,};\n"
                    ".visible .entry k0()\n{\n\tret;\n}\n",
                    "expected a value after ','");
   check_body_error_at("the too many values error names the declaration's line",
                       ".const .align 1 .b8 kv[2] = {1, 2, 3};\n"
                       ".visible .entry k0()\n{\n\tret;\n}\n",
                       "has 3 values: the array holds 2", 4);
   check_body_error("an empty .branchtargets is refused",
                    ".visible .entry k()\n{\n$L: .branchtargets;\n\tret;\n}\n",
                    "expected a label after .branchtargets");
   check_body_error("a trailing comma in .branchtargets is refused",
                    ".visible .entry k()\n{\n"
                    "$L: .branchtargets $L0,;\n\tret;\n}\n",
                    "expected a label after ','");
}

/* A module of an initializer and one instruction of a body. */
static void
check_form_with_initializer(const char *name, const char *decls,
                            const char *insn)
{
   char text[512];

   snprintf(text, sizeof(text),
            "%s.const .align 1 .b8 kv[4] = {1, 2, 3, 4};\n"
            ".visible .entry k()\n{\n%s\t%s\n\tret;\n}\n",
            header, decls, insn);
   check_round_trip(name, text, strlen(text));
}

/* vset4 is in mmvq, whose module carries initializers. */
static void
test_vset4(void)
{
   check_form_with_initializer("the round trip of vset4 with an initializer",
                               "\t.reg .b32 %r<5>;\n",
                               "vset4.u32.u32.ne %r1, %r2, %r3, %r4;");
}

/* trap is in the modules that carry the constant tables. */
static void
test_trap(void)
{
   check_form_with_initializer("the round trip of trap with an initializer",
                               "", "trap;");
}

/*
 * clang writes the performance directives of a function without a semicolon
 * between them and the body: ".maxntid 256" then ".minnctapersm 1" then "{".
 * The modules of the quantized kernels (mmvq, softmax) carry them so.
 */
static void
test_perf_directives(void)
{
   static const char body[] =
      ".visible .entry k()\n.maxntid 256\n.minnctapersm 1\n{\n\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;

   snprintf(text, sizeof(text), "%s%s", header, body);
   m = parse_round_trip("the round trip of directives without a semicolon",
                        text, ctx, &diag);
   check(m && m->nfuncs == 1 && m->funcs[0].nmaxntid == 1 &&
         m->funcs[0].maxntid[0] == 256 && m->funcs[0].minnctapersm == 1,
         "the directives keep their values", "%s",
         m ? "the function is not as written" : diag.msg);
   ralloc_free(ctx);

   /* In the header a directive is followed by ';', another directive or
    * '{'; anything else is refused with that choice. */
   snprintf(text, sizeof(text),
            "%s.visible .entry k() .maxntid 256 foo\n{\n\tret;\n}\n", header);
   check_parse_error("a header directive followed by something else is refused",
                     text, "expected ';', '{', a performance directive or .noreturn");
}

/*
 * .noreturn stands between the parameter list and the body, on a prototype
 * or on a function with a body.  fattn, fattn-mma and the mmq instances
 * carry it, and their ldmatrix, cp.async, mma and vsub4 are behind it.
 */
static void
test_noreturn(void)
{
   static const char body[] =
      ".func f()\n.noreturn;\n"
      ".func g()\n.noreturn\n{\n\tret;\n}\n"
      ".visible .entry k()\n{\n\tret;\n}\n";
   static const char both[] =
      ".func f() .maxntid 256 .noreturn;\n"
      ".func g() .noreturn .maxntid 128;\n"
      ".visible .entry k()\n{\n\tret;\n}\n";
   char text[512];
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;

   snprintf(text, sizeof(text), "%s%s", header, body);
   m = parse_round_trip("the round trip of .noreturn", text, ctx, &diag);
   check(m && m->nfuncs == 3 && m->funcs[0].noreturn && !m->funcs[0].has_body &&
         m->funcs[1].noreturn && m->funcs[1].has_body && !m->funcs[2].noreturn,
         ".noreturn is kept on a prototype and on a body", "%s",
         m ? "the functions are not as written" : diag.msg);

   /* .noreturn and a performance directive stand in either order. */
   snprintf(text, sizeof(text), "%s%s", header, both);
   m = parse_round_trip("the round trip of .noreturn and a directive", text,
                        ctx, &diag);
   check(m && m->nfuncs == 3 && m->funcs[0].noreturn &&
         m->funcs[0].nmaxntid == 1 && m->funcs[0].maxntid[0] == 256 &&
         m->funcs[1].noreturn && m->funcs[1].maxntid[0] == 128,
         ".noreturn and a directive stand in either order", "%s",
         m ? "the functions are not as written" : diag.msg);
   ralloc_free(ctx);

   check_body_error("a function takes .noreturn once",
                    ".func f()\n.noreturn\n.noreturn;\n"
                    ".visible .entry k()\n{\n\tret;\n}\n",
                    "duplicate .noreturn on function f: remove one");
   check_body_error("a .entry takes no .noreturn",
                    ".visible .entry k() .noreturn\n{\n\tret;\n}\n",
                    ".noreturn applies to .func only");
}

/* ldmatrix is in fattn and fattn-mma, whose modules carry .noreturn. */
static void
test_ldmatrix(void)
{
   static const char body[] =
      ".func f()\n.noreturn;\n"
      ".visible .entry k()\n{\n"
      "\t.reg .b32 %r<5>;\n\t.reg .b64 %rd<2>;\n"
      "\tldmatrix.sync.aligned.m8n8.x4.b16 {%r1, %r2, %r3, %r4}, [%rd1];\n"
      "\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];

   snprintf(text, sizeof(text), "%s%s", header, body);
   check_round_trip("the round trip of ldmatrix with .noreturn", text,
                    strlen(text));
}

/* cp.async is in fattn, whose module carries .noreturn. */
static void
test_cpasync(void)
{
   static const char body[] =
      ".func f()\n.noreturn;\n"
      ".visible .entry k()\n{\n"
      "\t.reg .b32 %r<2>;\n\t.reg .b64 %rd<2>;\n"
      "\tcp.async.cg.shared.global [%r1], [%rd1], 16;\n"
      "\tcp.async.wait_all;\n"
      "\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];

   snprintf(text, sizeof(text), "%s%s", header, body);
   check_round_trip("the round trip of cp.async with .noreturn", text,
                    strlen(text));
}

/*
 * brx.idx branches through a label that names its targets with
 * .branchtargets; the modules of mmq and mmvq carry the directive.
 */
static void
test_brx_idx(void)
{
   static const char body[] =
      ".visible .entry k()\n{\n"
      "\t.reg .b32 %r<2>;\n"
      "\tbrx.idx %r1, $L_brx_0;\n"
      "$L_brx_0: .branchtargets\n\t$L0,\n\t$L1;\n"
      "$L0:\n\tret;\n$L1:\n\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];

   snprintf(text, sizeof(text), "%s%s", header, body);
   check_round_trip("the round trip of brx.idx and .branchtargets", text,
                    strlen(text));
}

/* vsub4 is in mmvq and mmq, whose modules carry initializers. */
static void
test_vsub4(void)
{
   check_form_with_initializer("the round trip of vsub4 with an initializer",
                               "\t.reg .b32 %r<5>;\n",
                               "vsub4.u32.u32.u32 %r1, %r2, %r3, %r4;");
}

/*
 * match.all.sync writes a result and a predicate, "d|p": the bar joins the
 * first two operands of the instruction.  The tree keeps them as two operands
 * with a flag, and the printer writes the bar back.
 */
static void
test_dest_pair(void)
{
   static const char body[] =
      ".visible .entry k()\n{\n"
      "\t.reg .b32 %r<4>;\n\t.reg .pred %p<2>;\n"
      "\tmatch.all.sync.b32 %r1|%p1, %r2, 0xffffffff;\n"
      "\tmatch.all.sync.b32 _|%p1, %r2, %r3;\n"
      "\tmatch.all.sync.b32 %r1|_, %r2, %r3;\n"
      "\tmatch.any.sync.b32 %r1, %r2, %r3;\n"
      "\tret;\n}\n";
   char text[sizeof(header) + sizeof(body)];
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   const struct ptx_insn *pair, *plain;

   snprintf(text, sizeof(text), "%s%s", header, body);
   check_round_trip("the round trip of match.all.sync with d|p", text,
                    strlen(text));

   m = parse_text(ctx, text, strlen(text), &diag);
   pair = m ? find_insn_nth(m, "match", 0) : NULL;
   plain = m ? find_insn_nth(m, "match", 3) : NULL;
   check(pair && pair->dest_pair && pair->noperands == 4 &&
            !strcmp(pair->operands[0].name, "%r1") &&
            !strcmp(pair->operands[1].name, "%p1"),
         "d|p is two operands with the pair flag", "");
   check(plain && !plain->dest_pair && plain->noperands == 3,
         "an instruction with no bar has no pair flag", "");
   ralloc_free(ctx);

   check_body_error("a bar after the second operand is refused",
                    ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
                    "\tfoo %r1, %r2|%r3;\n\tret;\n}\n", "expected ';'");
   check_body_error("a bar that ends the instruction is refused",
                    ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
                    "\tfoo %r1|;\n\tret;\n}\n", "operand");
   check_body_error("a bar before the first operand is refused",
                    ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
                    "\tfoo |%r1;\n\tret;\n}\n", "operand");
}

void
run_forms(void)
{
   test_mma_modifiers();
   test_modifier_limit();
   test_initializer();
   test_initializer_errors();
   test_perf_directives();
   test_noreturn();
   test_ldmatrix();
   test_cpasync();
   test_brx_idx();
   test_vset4();
   test_vsub4();
   test_trap();
   test_dest_pair();
}
