/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_function.c: the parser of libnvptx, the PTX front end of native CUDA:
 * the statements, the scopes and the functions.
 */

#include "ptx_parse_private.h"

/*
 * The .branchtargets of a label: the labels a brx.idx may branch to, one or
 * more, ended by ';'.  The list is kept with the label.
 */
static bool
ptx_parse_branchtargets(struct ptx_parser *p, struct ptx_stmt *stmt)
{
   struct ptx_dyn names;

   /* the .branchtargets */
   if (!ptx_next(p))
      return false;

   ptx_dyn_init(&names, p->ctx, sizeof(const char *));

   if (p->tok.kind != PTX_TOKEN_IDENT)
      return ptx_error(p, &p->tok, "expected a label after .branchtargets");

   while (p->tok.kind == PTX_TOKEN_IDENT) {
      const char *name = ralloc_strdup(p->ctx, p->tok.text);

      if (!name)
         return ptx_oom(p);
      if (!ptx_count_operand(p))
         return false;
      if (!ptx_dyn_add(&names, &name))
         return ptx_oom(p);
      if (!ptx_next(p))
         return false;
      if (ptx_is_punct(p, ",")) {
         if (!ptx_next(p))
            return false;
         if (p->tok.kind != PTX_TOKEN_IDENT)
            return ptx_error(p, &p->tok, "expected a label after ','");
         continue;
      }
      break;
   }

   if (!ptx_is_punct(p, ";"))
      return ptx_error(p, &p->tok, "expected ';'");
   if (!ptx_next(p))
      return false;

   stmt->u.label.targets = ralloc(p->ctx, struct ptx_branchtargets);
   if (!stmt->u.label.targets)
      return ptx_oom(p);
   stmt->u.label.targets->names = names.data;
   stmt->u.label.targets->nnames = names.n;
   return true;
}

/* Count and keep one statement of a body. */
static bool
ptx_add_stmt(struct ptx_parser *p, struct ptx_dyn *stmts, const struct ptx_stmt *stmt)
{
   if (!ptx_count_stmt(p))
      return false;
   if (!ptx_count_node(p))
      return false;
   if (!ptx_dyn_add(stmts, stmt))
      return ptx_oom(p);
   return true;
}

/* A declaration of a body: ".reg .b32 a, b;" is one statement for each name, and the registers named without a % are kept. */
static bool
ptx_parse_decl_stmt(struct ptx_parser *p, struct ptx_dyn *stmts, struct ptx_stmt *stmt)
{
   enum ptx_space space;

   if (!ptx_space_from_name(p->tok.text, &space))
      return ptx_error(p, &p->tok, "unknown directive %s", p->tok.text);
   if (!ptx_parse_decl(p, &stmt->u.decl, false))
      return false;
   stmt->kind = PTX_STMT_DECL;
   if (!ptx_note_reg(p, &stmt->u.decl))
      return false;
   while (ptx_is_punct(p, ",")) {
      if (!ptx_add_stmt(p, stmts, stmt) || !ptx_parse_decl_next(p, &stmt->u.decl) ||
          !ptx_note_reg(p, &stmt->u.decl))
         return false;
   }
   return true;
}

/* Read one statement of a function body. */
static bool
ptx_parse_stmt(struct ptx_parser *p, struct ptx_func *f, struct ptx_dyn *stmts)
{
   struct ptx_stmt stmt;
   const struct ptx_token *t = &p->tok;

   memset(&stmt, 0, sizeof(stmt));
   stmt.line = t->line;

   if (t->kind == PTX_TOKEN_DOTWORD) {
      if (!strcmp(t->text, ".file"))
         return ptx_skip_file(p);
      if (!strcmp(t->text, ".loc"))
         return ptx_skip_loc(p);
      if (ptx_is_perf_directive(t->text))
         return ptx_parse_perf_directives(p, f, false);

      if (!ptx_parse_decl_stmt(p, stmts, &stmt))
         return false;
   } else {
      const struct ptx_token *nx = ptx_peek(p);

      if (!nx)
         return false;

      if (nx->kind == PTX_TOKEN_PUNCT && !strcmp(nx->text, ":")) {
         /*
          * A label is an identifier: a string or any other token that
          * stands before a colon is not a label, and printing it would
          * put text in the module that the parser did not read.
          */
         if (t->kind != PTX_TOKEN_IDENT)
            return ptx_error(p, t, "expected a label");
         stmt.kind = PTX_STMT_LABEL;
         stmt.u.label.name = ralloc_strdup(p->ctx, t->text);
         if (!stmt.u.label.name)
            return ptx_oom(p);
         if (!ptx_next(p))
            return false;
         if (!ptx_next(p))
            return false;
         if (ptx_is_dotword(p, ".branchtargets") &&
             !ptx_parse_branchtargets(p, &stmt))
            return false;
      } else {
         if (!ptx_parse_insn(p, &stmt.u.insn))
            return false;
         stmt.kind = PTX_STMT_INSN;
      }
   }

   return ptx_add_stmt(p, stmts, &stmt);
}

/*
 * Read the statements of a scope, up to the brace that closes it.
 *
 * A nested scope is a statement of its own: it holds the statements it
 * contains, because a declaration of PTX lives in the scope it was made
 * in.  The depth of the nesting is bounded, so that a module that opens
 * scopes without closing them cannot exhaust the stack.
 */
static bool
ptx_parse_scope(struct ptx_parser *p, struct ptx_func *f, struct ptx_dyn *stmts,
                unsigned depth)
{
   unsigned regs_mark = p->regs.n; /* the registers of this scope go out of sight with it */

   /* Time: O(n) Space: O(n) */
   for (;;) {
      const struct ptx_token *t = &p->tok;

      if (t->kind == PTX_TOKEN_EOF)
         return ptx_error(p, t, "unexpected end of file");

      /* The brace that closes the scope belongs to the caller. */
      if (ptx_is_punct(p, "}")) {
         p->regs.n = regs_mark;
         return true;
      }

      if (ptx_is_punct(p, "{")) {
         struct ptx_stmt stmt;
         struct ptx_dyn inner;

         if (depth >= PTX_MAX_SCOPE_DEPTH)
            return ptx_error(p, t,
                             "the scopes are nested more than %u deep",
                             PTX_MAX_SCOPE_DEPTH);

         memset(&stmt, 0, sizeof(stmt));
         stmt.kind = PTX_STMT_SCOPE;
         stmt.line = t->line;
         ptx_dyn_init(&inner, p->ctx, sizeof(struct ptx_stmt));
         if (!ptx_next(p)) /* the '{' */
            return false;
         if (!ptx_parse_scope(p, f, &inner, depth + 1))
            return false;
         if (!ptx_is_punct(p, "}"))
            return ptx_error(p, &p->tok, "expected '}'");
         if (!ptx_next(p)) /* the '}' */
            return false;
         stmt.u.scope.stmts = inner.data;
         stmt.u.scope.nstmts = inner.n;
         p->copies += inner.copies;
         if (!ptx_count_stmt(p))
            return false;
         if (!ptx_count_node(p))
            return false;
         if (!ptx_dyn_add(stmts, &stmt))
            return ptx_oom(p);
         continue;
      }

      if (!ptx_parse_stmt(p, f, stmts))
         return false;
   }
}

/* Read the body of a function. */
static bool
ptx_parse_body(struct ptx_parser *p, struct ptx_func *f)
{
   struct ptx_dyn stmts;

   ptx_dyn_init(&stmts, p->ctx, sizeof(struct ptx_stmt));
   if (!ptx_next(p)) /* the '{' */
      return false;

   if (!ptx_parse_scope(p, f, &stmts, 0))
      return false;
   if (!ptx_is_punct(p, "}"))
      return ptx_error(p, &p->tok, "expected '}'");
   if (!ptx_next(p)) /* the '}' */
      return false;

   f->stmts = stmts.data;
   f->nstmts = stmts.n;

   /* The list of the statements copied its elements when it grew. */
   p->copies += stmts.copies;

   /* CloudBSD fork: a name declared again in a block is a register of its own. */
   return ptx_scope_registers(p, f);
}

/*
 * The attributes between the parameter list and the body: the performance
 * directives and .noreturn, in either order.
 */
static bool
parse_func_attrs(struct ptx_parser *p, struct ptx_func *f)
{
   for (;;) {
      if (ptx_is_dotword(p, ".noreturn")) {
         if (f->is_entry)
            return ptx_error(p, &p->tok, ".noreturn applies to .func only");
         if (f->noreturn)
            return ptx_error(p, &p->tok, "duplicate .noreturn on function %s: "
                               "remove one", f->name);
         f->noreturn = true;
         if (!ptx_next(p))
            return false;
         continue;
      }
      if (p->tok.kind == PTX_TOKEN_DOTWORD &&
          ptx_is_perf_directive(p->tok.text)) {
         if (!ptx_parse_perf_directives(p, f, true))
            return false;
         continue;
      }
      break;
   }
   return true;
}

/* Read one function of the module. */
bool
ptx_parse_func(struct ptx_parser *p)
{
   struct ptx_func f;
   enum ptx_linkage linkage = PTX_LINKAGE_NONE;
   bool is_entry;

   memset(&f, 0, sizeof(f));
   f.line = p->tok.line;

   /* The statements of a function are counted on their own. */
   p->func_stmts = 0;

   /* The linkage words come first. */
   /* Time: O(n) Space: O(1) */
   while (p->tok.kind == PTX_TOKEN_DOTWORD &&
          ptx_linkage_from_name(p->tok.text, &linkage)) {
      if (!ptx_next(p))
         return false;
   }

   if (ptx_is_dotword(p, ".entry")) {
      is_entry = true;
   } else if (ptx_is_dotword(p, ".func")) {
      is_entry = false;
   } else {
      return ptx_error(p, &p->tok, "expected .entry or .func");
   }
   ptx_next(p);

   f.is_entry = is_entry;
   f.linkage = linkage;

   /* The return parameters of a .func come before its name. */
   if (!is_entry && ptx_is_punct(p, "(")) {
      if (!ptx_parse_param_list(p, &f.ret_params, &f.nret_params))
         return false;
   }

   if (p->tok.kind != PTX_TOKEN_IDENT)
      return ptx_error(p, &p->tok, "expected a function name");
   f.name = ralloc_strdup(p->ctx, p->tok.text);
   if (!f.name)
      return ptx_oom(p);
   ptx_next(p);

   if (ptx_is_punct(p, "(")) {
      if (!ptx_parse_param_list(p, &f.params, &f.nparams))
         return false;
   }

   /*
    * The performance directives and .noreturn stand between the parameter
    * list and the body, in either order.
    */
   if (!parse_func_attrs(p, &f))
      return false;

   if (ptx_is_punct(p, "{")) {
      f.has_body = true;
      if (!ptx_parse_body(p, &f))
         return false;
   } else if (ptx_is_punct(p, ";")) {
      ptx_next(p);
   } else {
      return ptx_error(p, &p->tok, "expected '{' or ';'");
   }

   if (!ptx_count_node(p))
      return false;
   if (!ptx_dyn_add(&p->funcs, &f))
      return ptx_oom(p);

   return true;
}
