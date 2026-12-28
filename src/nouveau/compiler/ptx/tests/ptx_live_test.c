/* SPDX-License-Identifier: MIT
 * CloudBSD fork: the liveness of the registers (middle/live.c) on its own: the
 * live sets of small graphs, written down by hand, and the bound on the rounds.
 * With an argument the program reads a module on its input and prints, for the
 * interpreter of the fuzz test, the registers that are dead at each label of
 * the first kernel ("-"), or the rounds and blocks of each function ("rounds").
 * No NIR construction and no address analysis.
 */
#include "ptx_nir_private.h"
#include "ptx_test_util.h"
#include <limits.h>
#include <stdio.h>

/* What the solution of one function took. */
struct stats {
   unsigned rounds, blocks;
   const char *name;
};

/* The line the dump prints for a function whose sets were not solved. */
#define NOT_ANALYSED "# not-analysed"

/* The first line of a dump: the labels of the kernel the sets were solved for. */
#define ANALYSED_HEADER "# analysed %u labels\n"

/* The function of the module that has the index, or the first kernel for UINT_MAX. */
static bool
analyse(struct ptx_nir_ctx *ctx, const char *text, unsigned index,
        struct ptx_nir_flat *flat, struct stats *stats)
{
   void *mem = ctx->mem_ctx;
   const struct ptx_module *m = ptx_parse(mem, text, strlen(text), &ctx->diag);

   if (!m)
      return false;
   ctx->module = m;
   ctx->dyn_align = 1;
   ctx->symbols = ptx_nir_scope_create(ctx, NULL);
   ctx->scope_of = _mesa_pointer_hash_table_create(mem);
   ctx->declared = _mesa_string_hash_table_create(mem);
   ctx->funcs_by_name = _mesa_string_hash_table_create(mem);
   for (unsigned i = 0; i < m->nfuncs; i++)
      _mesa_hash_table_insert(ctx->funcs_by_name, m->funcs[i].name,
                              (void *)(uintptr_t)(i + 1));
   if (!ptx_nir_layout_module(ctx, m))
      return false;

   ctx->regs = _mesa_string_hash_table_create(mem);
   for (unsigned i = 0; i < ctx->nlayouts; i++) {
      const struct ptx_nir_layout *layout = &ctx->layouts[i];
      if (index == UINT_MAX ? !layout->func->is_entry : i != index)
         continue;
      if (!ptx_nir_declare_light(ctx, layout->func, layout, flat))
         return false;
      stats->name = layout->func->name;
      stats->rounds = ptx_nir_live(ctx, flat, &stats->blocks);
      return true;
   }
   return index != UINT_MAX; /* past the last function: nothing to do */
}

static bool
matches(struct ptx_nir_ctx *ctx, const char *expected)
{
   hash_table_foreach(ctx->regs, e) {
      bool live = ptx_nir_live_at(ctx, "L", e->data);
      if (live != (strstr(expected, e->key) != NULL))
         return false;
   }
   return true;
}

static void
graphs(void)
{
   static const struct {
      const char *body, *expected;
   } cases[] = {
      { "mov.b32 %a, %b; add.u32 %b, %a, 1; bra L;", "%b" },
      { "@%p ret; mov.b32 %a, 1;", "%p" },
      { "@%p mov.b32 %a, 1; mov.b32 %c, %a;", "%p %a" },
      { "mov.b16 %a, 1;", "%a" },
      { "mystery %a, %b;", "%a %b" },
      { "bra M; U: mov.b32 %c, %a; ret; M: bra U;", "%a" },
      { "bra missing;", "%a %b %c %p" },
      { "brx.idx %a, T; T: .branchtargets A, B, C; A: ret; "
        "B: mov.b32 %a, %b; ret; C: mov.b32 %a, %c;", "%a %b %c" },
      { "trap; mov.b32 %a, %b;", "" },
      { "exit; mov.b32 %a, %b;", "" },
      { "@%p bra L; mov.b32 %c, %a;", "%p %a" },
      { "@%p bra M; mov.b32 %a, 1; bra N; M: mov.b32 %a, 2; N: mov.b32 %c, %a;", "%p" },
      { "mov.b32 %a, 1; add.u32 %c, %a, %b; bra L;", "%b" },
      { "ld.global.u32 %a, [%b]; st.global.u32 [%c], %a;", "%b %c" },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct ptx_nir_ctx ctx = { .mem_ctx = ralloc_context(NULL) };
      struct ptx_nir_flat flat;
      struct stats stats;
      char *text = ralloc_asprintf(ctx.mem_ctx, ".version 8.0\n.target sm_80\n"
         ".address_size 64\n.visible .entry k() { .reg .b32 %%a; .reg .b32 %%b; .reg .b32 %%c; "
         ".reg .pred %%p; L: %s ret; }\n", cases[i].body);

      check(analyse(&ctx, text, UINT_MAX, &flat, &stats) &&
            matches(&ctx, cases[i].expected),
            cases[i].body, "expected {%s} %s", cases[i].expected, ctx.diag.msg);
      ralloc_free(ctx.mem_ctx);
   }
}

/* The rounds of a chain of blocks that jump to the one above: the worst order. */
static void
chains(void)
{
   static const unsigned lengths[] = { 1, 2, 8, 64 };

   for (unsigned i = 0; i < ARRAY_SIZE(lengths); i++) {
      struct ptx_nir_ctx ctx = { .mem_ctx = ralloc_context(NULL) };
      struct ptx_nir_flat flat;
      struct stats stats = { 0 };
      char *text = ralloc_asprintf(ctx.mem_ctx, ".version 8.0\n.target sm_80\n"
         ".address_size 64\n.visible .entry k() { .reg .b32 %%a; .reg .b32 %%c; "
         "bra B%u; L: mov.b32 %%c, %%a; ret; ", lengths[i]);

      for (unsigned n = 1; n <= lengths[i]; n++) {
         if (n == 1)
            ralloc_asprintf_append(&text, "B1: bra L; ");
         else
            ralloc_asprintf_append(&text, "B%u: bra B%u; ", n, n - 1);
      }
      ralloc_strcat(&text, "}\n");

      bool ok = analyse(&ctx, text, UINT_MAX, &flat, &stats);
      check(ok && stats.rounds > lengths[i] && stats.rounds <= stats.blocks,
            "a chain of blocks takes no more rounds than blocks",
            "chain %u: %u rounds, %u blocks, %s", lengths[i], stats.rounds,
            stats.blocks, ctx.diag.msg);
      ralloc_free(ctx.mem_ctx);
   }
}

static char *
read_input(struct ptx_nir_ctx *ctx)
{
   char *line = NULL, *text = ralloc_strdup(ctx->mem_ctx, "");
   size_t size = 0;

   while (getline(&line, &size, stdin) >= 0)
      ralloc_strcat(&text, line);
   free(line);
   return text;
}

/* The registers that are dead at each label of the first kernel, one label a line,
 * after a header that says how many labels were analysed (or that none was). */
static bool
dump(void)
{
   struct ptx_nir_ctx ctx = { .mem_ctx = ralloc_context(NULL) };
   struct ptx_nir_flat flat;
   struct stats stats;
   bool ok = analyse(&ctx, read_input(&ctx), UINT_MAX, &flat, &stats);

   if (!ok)
      fprintf(stderr, "%s\n", ctx.diag.msg);
   if (ok && !ctx.live)
      puts(NOT_ANALYSED); /* the sets were not solved: no label can be dead */
   unsigned labels = 0;
   for (unsigned i = 0; ok && ctx.live && i < flat.nstmts; i++)
      labels += flat.stmts[i]->kind == PTX_STMT_LABEL;
   if (ok && ctx.live)
      printf(ANALYSED_HEADER, labels);
   for (unsigned i = 0; ok && ctx.live && i < flat.nstmts; i++) {
      const struct ptx_stmt *s = flat.stmts[i];
      if (s->kind != PTX_STMT_LABEL)
         continue;
      printf("%s", s->u.label.name);
      hash_table_foreach(ctx.regs, e) {
         if (!ptx_nir_live_at(&ctx, s->u.label.name, e->data))
            printf(" %s", (const char *)e->key);
      }
      putchar('\n');
   }
   ralloc_free(ctx.mem_ctx);
   return ok;
}

/* The rounds and the blocks of every function of the module on the input. */
static bool
rounds(void)
{
   struct ptx_nir_ctx first = { .mem_ctx = ralloc_context(NULL) };
   char *text = read_input(&first);
   bool ok = true;

   for (unsigned i = 0; ok; i++) {
      struct ptx_nir_ctx ctx = { .mem_ctx = ralloc_context(NULL) };
      struct ptx_nir_flat flat;
      struct stats stats = { 0 };

      ok = analyse(&ctx, text, i, &flat, &stats);
      if (ok && !stats.name)
         break; /* past the last function */
      if (ok)
         printf("rounds %u blocks %u %s\n", stats.rounds, stats.blocks, stats.name);
      else
         fprintf(stderr, "%s\n", ctx.diag.msg);
      ralloc_free(ctx.mem_ctx);
   }
   ralloc_free(first.mem_ctx);
   return ok;
}

int
main(int argc, char **argv)
{
   glsl_type_singleton_init_or_ref();
   if (argc == 1) {
      graphs();
      chains();
   } else if (!strcmp(argv[1], "rounds") ? !rounds() : !dump()) {
      bad_count++;
   }
   glsl_type_singleton_decref();
   return bad_count != 0;
}
