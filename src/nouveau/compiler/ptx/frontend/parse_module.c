/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_module.c: the parser of libnvptx, the PTX front end of native CUDA.
 *
 * CloudBSD fork, Track #2426.
 *
 * The parser is a recursive descent over the tokens of the lexer.  It reads
 * the module header, the module scope declarations and the functions, and it
 * builds the syntax tree that ptx_print writes back out.
 */

#include "ptx_parse_private.h"

/* The biggest module the parser accepts by default. */
#define PTX_MAX_INPUT (64u * 1024u * 1024u)

const struct ptx_limits ptx_limits_default = {
   .stmts_per_func = PTX_MAX_STMTS_PER_FUNC,
   .operands_per_module = PTX_MAX_OPERANDS_PER_MODULE,
   .module_nodes = PTX_MAX_MODULE_NODES,
   .input_bytes = PTX_MAX_INPUT,
};

const struct ptx_limits ptx_limits_large = {
   .stmts_per_func = PTX_LARGE_STMTS_PER_FUNC,
   .operands_per_module = PTX_LARGE_OPERANDS_PER_MODULE,
   .module_nodes = PTX_LARGE_MODULE_NODES,
   .input_bytes = PTX_LARGE_INPUT_BYTES,
};

/* Read a module scope declaration. */
static bool
ptx_parse_module_decl(struct ptx_parser *p)
{
   struct ptx_decl d;
   enum ptx_linkage linkage = PTX_LINKAGE_NONE;

   /* A declaration may carry a linkage word: ".extern .shared ...". */
   /* Time: O(n) Space: O(1) */
   while (p->tok.kind == PTX_TOKEN_DOTWORD &&
          ptx_linkage_from_name(p->tok.text, &linkage)) {
      if (!ptx_next(p))
         return false;
   }

   if (!ptx_parse_decl(p, &d, false))
      return false;

   d.linkage = linkage;

   /* a list of names ("a, b;"): one declaration for each */
   while (ptx_is_punct(p, ",")) {
      if (!ptx_count_node(p))
         return false;
      if (!ptx_dyn_add(&p->decls, &d))
         return ptx_oom(p);
      if (!ptx_parse_decl_next(p, &d))
         return false;
   }

   if (!ptx_count_node(p))
      return false;
   if (!ptx_dyn_add(&p->decls, &d))
      return ptx_oom(p);

   return true;
}

/* Read one item of the module scope. */
static bool
ptx_parse_module_item(struct ptx_parser *p, struct ptx_module *m)
{
   const struct ptx_token *t = &p->tok;
   enum ptx_space space;

   if (t->kind != PTX_TOKEN_DOTWORD) {
      if (t->kind == PTX_TOKEN_PUNCT)
         return ptx_error(p, t, "unexpected '%s'", t->text);
      return ptx_error(p, t, "unexpected token '%s'", t->text);
   }

   if (!strcmp(t->text, ".version")) {
      return ptx_parse_version(p, m);
   }
   if (!strcmp(t->text, ".target")) {
      return ptx_parse_target(p);
   }
   if (!strcmp(t->text, ".address_size")) {
      return ptx_parse_address_size(p, m);
   }
   if (!strcmp(t->text, ".file")) {
      return ptx_skip_file(p);
   }
   if (!strcmp(t->text, ".loc")) {
      return ptx_skip_loc(p);
   }
   if (!strcmp(t->text, ".visible") || !strcmp(t->text, ".extern") ||
       !strcmp(t->text, ".weak")) {
      /* A linkage word may start a function or a declaration. */
      const struct ptx_token *next = ptx_peek(p);

      /*
       * A lookahead that failed ends the module: the lexer has recorded
       * the error and no token comes any more.  The module is not read
       * further, so that no loop runs again on the token it already has.
       */
      if (!next)
         return false;

      if (next->kind == PTX_TOKEN_DOTWORD &&
          (!strcmp(next->text, ".entry") || !strcmp(next->text, ".func")))
         return ptx_parse_func(p);

      return ptx_parse_module_decl(p);
   }
   if (!strcmp(t->text, ".entry") || !strcmp(t->text, ".func")) {
      return ptx_parse_func(p);
   }
   if (ptx_space_from_name(t->text, &space)) {
      return ptx_parse_module_decl(p);
   }

   return ptx_error(p, t, "unknown directive %s", t->text);
}

/* Read the whole module. */
static bool
ptx_parse_module(struct ptx_parser *p, struct ptx_module *m)
{
   /* Time: O(n) Space: O(n) */
   for (;;) {
      if (p->tok.kind == PTX_TOKEN_EOF)
         break;

      if (!ptx_parse_module_item(p, m))
         return false;
   }

   /*
    * A module names its version and its target: the PTX ISA wants both,
    * and a module without them is not a module.  The error is at the end
    * of the module, where the directive should have stood.
    */
   if (m->version_major == 0)
      return ptx_error(p, &p->tok, "the module has no .version directive");
   if (p->targets.n == 0)
      return ptx_error(p, &p->tok, "the module has no .target directive");

   return true;
}

struct ptx_module *
ptx_parse_limited(void *mem_ctx, const char *text, size_t len, struct ptx_diag *diag, const struct ptx_limits *limits)
{
   struct ptx_parser p;
   struct ptx_module *m;
   struct ptx_diag early;

   memset(&early, 0, sizeof(early));

   if (len > limits->input_bytes) {
      snprintf(early.msg, sizeof(early.msg),
               "the module is larger than %zu bytes", limits->input_bytes);
      early.line = 1;
      early.col = 1;
      if (diag)
         *diag = early;
      return NULL;
   }

   if (len == 0) {
      snprintf(early.msg, sizeof(early.msg), "empty input");
      early.line = 1;
      early.col = 1;
      if (diag)
         *diag = early;
      return NULL;
   }

   memset(&p, 0, sizeof(p));
   p.ctx = mem_ctx;
   p.limits = limits;
   ptx_lex_init(&p.lex, text, len);
   ptx_dyn_init(&p.targets, mem_ctx, sizeof(struct ptx_target));
   ptx_dyn_init(&p.target_flags, mem_ctx, sizeof(char *));
   ptx_dyn_init(&p.funcs, mem_ctx, sizeof(struct ptx_func));
   ptx_dyn_init(&p.decls, mem_ctx, sizeof(struct ptx_decl));
   ptx_dyn_init(&p.regs, mem_ctx, sizeof(const char *));

   m = rzalloc(mem_ctx, struct ptx_module);
   if (!m) {
      snprintf(early.msg, sizeof(early.msg), "out of memory");
      early.line = 1;
      early.col = 1;
      if (diag)
         *diag = early;
      return NULL;
   }
   m->address_size = 64;

   if (!ptx_next(&p) || !ptx_parse_module(&p, m)) {
      if (diag)
         *diag = p.diag;
      return NULL;
   }

   /*
    * An error of the lexer is sticky: the module is never accepted after
    * one, whatever the grammar made of the error token.
    */
   if (p.failed || p.diag.msg[0] != '\0') {
      if (diag)
         *diag = p.diag;
      return NULL;
   }

   /* The lists of the module scope move into the module. */
   m->targets = p.targets.data;
   m->ntargets = p.targets.n;
   m->target_flags = (const char **)p.target_flags.data;
   m->ntarget_flags = p.target_flags.n;
   m->funcs = p.funcs.data;
   m->nfuncs = p.funcs.n;
   m->decls = p.decls.data;
   m->ndecls = p.decls.n;

   /* The elements the lists of the module copied when they grew. */
   m->list_copies = p.copies + p.targets.copies + p.target_flags.copies +
                    p.funcs.copies + p.decls.copies;

   m->max_func_stmts = p.max_func_stmts;
   m->operands = p.operands;
   m->nodes = p.nodes;

   /* The module is good: the caller sees no error. */
   if (diag)
      memset(diag, 0, sizeof(*diag));

   return m;
}

struct ptx_module *
ptx_parse(void *mem_ctx, const char *text, size_t len, struct ptx_diag *diag)
{
   return ptx_parse_limited(mem_ctx, text, len, diag, &ptx_limits_default);
}
