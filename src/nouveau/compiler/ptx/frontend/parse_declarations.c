/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_declarations.c: the parser of libnvptx, the PTX front end of native CUDA:
 * the declarations of variables and the parameter lists.
 */

#include "ptx_parse_private.h"

/* Read the attributes of a declaration, in any order. */
static bool
ptx_parse_decl_attrs(struct ptx_parser *p, struct ptx_decl *d)
{
   const struct ptx_token *t;

   /* The attributes of the declaration, in any order. */
   /* Time: O(n) Space: O(1) */
   for (;;) {
      t = &p->tok;
      if (t->kind != PTX_TOKEN_DOTWORD)
         break;

      if (!strcmp(t->text, ".align")) {
         if (!ptx_next(p))
            return false;
         if (p->tok.kind != PTX_TOKEN_INT)
            return ptx_error(p, &p->tok, "expected an alignment");
         /* The alignment is a positive number that fits in the field. */
         if (p->tok.bits == 0 || p->tok.bits > UINT_MAX)
            return ptx_error(p, &p->tok, "the alignment is out of range");
         d->align = (unsigned)p->tok.bits;
         if (!ptx_next(p))
            return false;
         continue;
      }
      if (!strcmp(t->text, ".v2") || !strcmp(t->text, ".v4")) {
         d->vec = (unsigned)(t->text[2] - '0');
         if (!ptx_next(p))
            return false;
         continue;
      }
      if (!strcmp(t->text, ".ptr")) {
         d->is_ptr = true;
         if (!ptx_next(p))
            return false;
         continue;
      }
      if (!ptx_type_from_name(t->text, &d->type))
         return ptx_error(p, t, "unknown declaration attribute %s", t->text);
      if (!ptx_next(p))
         return false;
   }

   return true;
}

/*
 * Read a count between two marks: "open INT close".
 *
 * The count is an unsigned number that fits in an unsigned int.  The two
 * messages say what a count that is missing and a count that does not fit
 * are called.  An array may have no count at all ("buf[]"), whose size is
 * set at launch or at link time: unsized_out says where that flag goes,
 * and is NULL for a count that may not be left out.
 */
static bool
ptx_parse_count_between(struct ptx_parser *p, const char *open, const char *close,
                        unsigned *count, bool *unsized_out,
                        const char *expected_msg, const char *range_msg)
{
   if (!ptx_is_punct(p, open))
      return ptx_error(p, &p->tok, "expected '%s'", open);
   ptx_next(p);

   /* An array without a size is sized at launch or at link time. */
   if (unsized_out && ptx_is_punct(p, close)) {
      *unsized_out = true;
      ptx_next(p);
      return true;
   }

   if (p->tok.kind != PTX_TOKEN_INT)
      return ptx_error(p, &p->tok, "%s", expected_msg);
   if (p->tok.bits == 0 || p->tok.bits > UINT_MAX)
      return ptx_error(p, &p->tok, "%s", range_msg);

   *count = (unsigned)p->tok.bits;
   ptx_next(p);

   if (!ptx_is_punct(p, close))
      return ptx_error(p, &p->tok, "expected '%s'", close);
   ptx_next(p);

   return true;
}

/* Read the array size or the parameterized count of a declaration. */
static bool
ptx_parse_decl_suffix(struct ptx_parser *p, struct ptx_decl *d)
{
   if (ptx_is_punct(p, "[")) {
      if (!ptx_parse_count_between(p, "[", "]", &d->count, &d->unsized,
                                   "expected an array size",
                                   "the array size is out of range"))
         return false;
   } else if (ptx_is_punct(p, "<")) {
      if (!ptx_parse_count_between(p, "<", ">", &d->param_count, NULL,
                                   "expected a count",
                                   "the register count is out of range"))
         return false;
   }

   return true;
}

/*
 * The initializer of a declaration: "= { value, value, ... }" or a scalar
 * "= value".  The values are kept in the order of the source, one operand
 * each.  An empty list is taken; the ISA writes it for an array whose values
 * are all zero.  A list may not hold more values than the array has elements.
 */
static bool
ptx_parse_initializer(struct ptx_parser *p, struct ptx_decl *d)
{
   struct ptx_token at = p->tok;
   struct ptx_dyn vals;
   struct ptx_operand v;

   /* the '=' */
   if (!ptx_next(p))
      return false;

   ptx_dyn_init(&vals, p->ctx, sizeof(struct ptx_operand));

   if (!ptx_is_punct(p, "{")) {
      /* A scalar initializer has no braces: ".global .u32 x = 5". */
      if (!ptx_parse_init_value(p, &v))
         return false;
      if (!ptx_count_operand(p))
         return false;
      if (!ptx_dyn_add(&vals, &v))
         return ptx_oom(p);
   } else {
      if (!ptx_next(p))
         return false;
      while (!ptx_is_punct(p, "}")) {
         if (!ptx_parse_init_value(p, &v))
            return false;
         if (!ptx_count_operand(p))
            return false;
         if (!ptx_dyn_add(&vals, &v))
            return ptx_oom(p);
         if (ptx_is_punct(p, ",")) {
            if (!ptx_next(p))
               return false;
            if (ptx_is_punct(p, "}"))
               return ptx_error(p, &p->tok, "expected a value after ','");
            continue;
         }
         break;
      }
      if (!ptx_is_punct(p, "}"))
         return ptx_error(p, &p->tok, "expected '}'");
      if (!ptx_next(p))
         return false;
   }

   if (!d->unsized && d->count && vals.n > d->count)
      return ptx_error(p, &at, "the initializer of %s has %u values: the array "
                        "holds %u", d->name, vals.n, d->count);

   d->init = vals.data;
   d->ninit = vals.n;
   d->has_init = true;
   return true;
}

/* Read one declaration. */
bool
ptx_parse_decl(struct ptx_parser *p, struct ptx_decl *d, bool in_params)
{
   const struct ptx_token *t = &p->tok;

   memset(d, 0, sizeof(*d));
   d->vec = 1;
   d->line = t->line;

   if (t->kind != PTX_TOKEN_DOTWORD)
      return ptx_error(p, t, "expected a declaration");

   if (!ptx_space_from_name(t->text, &d->space))
      return ptx_error(p, t, "unknown directive %s", t->text);

   ptx_next(p);

   if (!ptx_parse_decl_attrs(p, d))
      return false;

   /* The name. */
   t = &p->tok;
   if (t->kind != PTX_TOKEN_IDENT)
      return ptx_error(p, t, "expected a name");
   d->name = ralloc_strdup(p->ctx, t->text);
   if (!d->name)
      return ptx_oom(p);
   ptx_next(p);

   return ptx_parse_decl_tail(p, d, in_params);
}

/*
 * The rest of a declaration after its name: the size or the count, an initializer, and the ';'.
 * A declaration of a list of names ("a, b, c;") stops at a ',' that the caller goes on with
 * (ptx_parse_decl_next).
 */
bool
ptx_parse_decl_tail(struct ptx_parser *p, struct ptx_decl *d, bool in_params)
{
   if (!ptx_parse_decl_suffix(p, d))
      return false;

   if (ptx_is_punct(p, "=")) {
      if (in_params)
         return ptx_error(p, &p->tok, "a parameter takes no initializer");
      if (!ptx_parse_initializer(p, d))
         return false;
   }

   if (!in_params && !ptx_is_punct(p, ",")) {
      if (!ptx_is_punct(p, ";"))
         return ptx_error(p, &p->tok, "expected ';'");
      ptx_next(p);
   }

   return true;
}

/* The next name of a list of names ("a, b, c;"): the declaration d goes on with it, with the same space and type. */
bool
ptx_parse_decl_next(struct ptx_parser *p, struct ptx_decl *d)
{
   const struct ptx_token *t;

   if (!ptx_next(p)) /* the ',' */
      return false;
   t = &p->tok;
   if (t->kind != PTX_TOKEN_IDENT)
      return ptx_error(p, t, "expected a name");
   d->name = ralloc_strdup(p->ctx, t->text);
   if (!d->name)
      return ptx_oom(p);
   d->line = t->line;
   d->count = 0;
   d->unsized = false;
   d->param_count = 0;
   d->init = NULL;
   d->ninit = 0;
   d->has_init = false;
   ptx_next(p);

   return ptx_parse_decl_tail(p, d, false);
}

/* Read the parameter list of a function. */
bool
ptx_parse_param_list(struct ptx_parser *p, struct ptx_decl **out,
                     unsigned *nout)
{
   struct ptx_dyn params;

   ptx_dyn_init(&params, p->ctx, sizeof(struct ptx_decl));
   ptx_next(p); /* the '(' */

   if (ptx_is_punct(p, ")")) {
      ptx_next(p);
      *out = NULL;
      *nout = 0;
      return true;
   }

   /* Time: O(n) Space: O(n) */
   for (;;) {
      struct ptx_decl d;

      if (!ptx_parse_decl(p, &d, true))
         return false;
      if (!ptx_count_node(p))
         return false;
      if (!ptx_dyn_add(&params, &d))
         return ptx_oom(p);

      if (ptx_is_punct(p, ",")) {
         if (!ptx_next(p))
            return false;
         continue;
      }
      if (ptx_is_punct(p, ")")) {
         if (!ptx_next(p))
            return false;
         break;
      }
      return ptx_error(p, &p->tok, "expected ',' or ')'");
   }

   *out = params.data;
   *nout = params.n;

   /* The list of the parameters copied its elements when it grew. */
   p->copies += params.copies;

   return true;
}
