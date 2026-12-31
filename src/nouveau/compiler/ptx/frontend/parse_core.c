/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_core.c: the parser of libnvptx, the PTX front end of native CUDA:
 * growing arrays, errors, the limits of the input and the token stream.
 */

#include "ptx_parse_private.h"

void
ptx_dyn_init(struct ptx_dyn *a, void *ctx, size_t esize)
{
   a->ctx = ctx;
   a->data = NULL;
   a->n = 0;
   a->cap = 0;
   a->esize = esize;
   a->copies = 0;
}

/*
 * Add one element to the array.  The array grows by doubling, so the time
 * and the memory of the whole list are linear in the number of elements.
 * The array counts the elements it copies, so that a caller can tell a
 * list that grows by doubling from one that grows one element at a time.
 * Returns false when the memory is gone or when the size of the array would
 * overflow.
 */
bool
ptx_dyn_add(struct ptx_dyn *a, const void *elem)
{
   char *slot;

   if (a->n == a->cap) {
      unsigned cap = a->cap ? a->cap * 2 : 8;
      void *data;

      /* The size of the array must not overflow. */
      if (cap > SIZE_MAX / a->esize)
         return false;

      data = ralloc_size(a->ctx, (size_t)cap * a->esize);
      if (!data)
         return false;

      if (a->n) {
         memcpy(data, a->data, a->n * a->esize);
         a->copies += a->n;
      }
      if (a->data)
         ralloc_free(a->data);
      a->data = data;
      a->cap = cap;
   }

   slot = (char *)a->data + a->n * a->esize;
   memcpy(slot, elem, a->esize);
   a->n++;

   return true;
}

/* Record an error.  The first error wins. */
bool
ptx_error(struct ptx_parser *p, const struct ptx_token *tok, const char *fmt, ...)
{
   va_list ap;

   if (p->diag.msg[0] == '\0') {
      va_start(ap, fmt);
      vsnprintf(p->diag.msg, sizeof(p->diag.msg), fmt, ap);
      va_end(ap);
      p->diag.line = tok->line;
      p->diag.col = tok->col;
   }

   return false;
}

/* Record that the memory is gone. */
bool
ptx_oom(struct ptx_parser *p)
{
   return ptx_error(p, &p->tok, "out of memory");
}

/*
 * Count one statement of the function that is being read.  A function that
 * holds more statements than the limit is refused, so that a module cannot
 * grow its tree without bound.
 */
bool
ptx_count_stmt(struct ptx_parser *p)
{
   p->func_stmts++;
   if (p->func_stmts > p->max_func_stmts)
      p->max_func_stmts = p->func_stmts;

   if (p->func_stmts > p->limits->stmts_per_func) {
      return ptx_error(p, &p->tok,
                       "the function holds more than %u statements",
                       p->limits->stmts_per_func);
   }

   return true;
}

/*
 * Count one operand of the module.  A module that holds more operands than
 * the limit is refused, for the same reason.
 */
bool
ptx_count_operand(struct ptx_parser *p)
{
   p->operands++;

   if (p->operands > p->limits->operands_per_module) {
      return ptx_error(p, &p->tok, "the module holds more than %u operands",
                       p->limits->operands_per_module);
   }

   return true;
}

/*
 * Count one node of the tree of the module.
 *
 * Every node the parser puts in the tree is counted before it is
 * allocated: a function, a module declaration, a parameter, a statement
 * (an instruction, a declaration or a label) and a nested scope.  The
 * limits above count the statements of one function and the operands of
 * the module; this one counts the tree of the whole module, so that many
 * functions, many declarations or many parameters cannot grow it without
 * bound either.
 */
bool
ptx_count_node(struct ptx_parser *p)
{
   p->nodes++;

   if (p->nodes > p->limits->module_nodes) {
      return ptx_error(p, &p->tok, "the module holds more than %u nodes",
                       p->limits->module_nodes);
   }

   return true;
}

/*
 * Read the next token into p->tok.
 *
 * An error of the lexer is sticky: the parser remembers it, the token
 * becomes an error token that no grammar rule accepts and no token comes
 * any more.  The caller may ignore the result: the module is refused at the
 * end of the parse.
 */
bool
ptx_next(struct ptx_parser *p)
{
   if (p->failed) {
      /*
       * No token comes any more.  The current token becomes an error token,
       * so that a loop that tests it stops instead of running again and
       * again on the token it already has.
       */
      p->tok.kind = PTX_TOKEN_ERROR;
      p->tok.line = p->diag.line;
      p->tok.col = p->diag.col;
      return false;
   }

   if (p->has_ahead) {
      p->tok = p->ahead;
      p->has_ahead = false;
      return true;
   }

   if (!ptx_lex_next(&p->lex, &p->tok, &p->diag)) {
      p->failed = true;
      p->tok.kind = PTX_TOKEN_ERROR;
      p->tok.line = p->diag.line;
      p->tok.col = p->diag.col;
      return false;
   }

   return true;
}

/* The token after the current one. */
const struct ptx_token *
ptx_peek(struct ptx_parser *p)
{
   if (p->failed)
      return NULL;

   if (!p->has_ahead) {
      if (!ptx_lex_next(&p->lex, &p->ahead, &p->diag)) {
         p->failed = true;
         p->ahead.kind = PTX_TOKEN_ERROR;
         p->ahead.line = p->diag.line;
         p->ahead.col = p->diag.col;
         return NULL;
      }
      p->has_ahead = true;
   }

   return &p->ahead;
}

/* Is the current token the given punctuation? */
bool
ptx_is_punct(const struct ptx_parser *p, const char *punct)
{
   return p->tok.kind == PTX_TOKEN_PUNCT && !strcmp(p->tok.text, punct);
}

/* Is the current token the given dotted word? */
bool
ptx_is_dotword(const struct ptx_parser *p, const char *word)
{
   return p->tok.kind == PTX_TOKEN_DOTWORD && !strcmp(p->tok.text, word);
}
