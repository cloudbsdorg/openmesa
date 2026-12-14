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
 * so the test follows the constant.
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
   check(parse_text(ctx, text, n, &diag) == NULL &&
         strstr(diag.msg, "too many modifiers") != NULL,
         "one modifier past the limit is refused", "got '%s'", diag.msg);

   ralloc_free(ctx);
}

void
run_forms(void)
{
   test_mma_modifiers();
   test_modifier_limit();
}
