/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_instructions.c: the parser of libnvptx, the PTX front end of native CUDA:
 * the operands and the instructions.
 */

#include "ptx_parse_private.h"

static bool
ptx_parse_operand(struct ptx_parser *p, struct ptx_operand *op, bool in_vector);

/*
 * CloudBSD fork: the address of a tensor instruction names the tensor map and
 * the coordinates: "[tensorMap, {c0, c1}]" (PTX ISA, cp.async.bulk.tensor).
 * The coordinates, a register or a vector, are kept as the one element of the
 * address; an address is not one of them.  The token is the comma.
 */
static bool
ptx_parse_coordinates(struct ptx_parser *p, struct ptx_operand *op)
{
   static const char rule[] = "the coordinates of an address are a register "
                              "or a vector";
   struct ptx_operand *coords;
   struct ptx_token start;
   bool parsed;

   if (!ptx_next(p))
      return false;
   start = p->tok;
   /* An address is refused before it is read: it would recurse into this. */
   if (ptx_is_punct(p, "["))
      return ptx_error(p, &start, "%s", rule);
   coords = rzalloc(p->ctx, struct ptx_operand);
   if (!coords)
      return ptx_oom(p);
   /* An address in a vector of the coordinates takes no coordinates. */
   p->in_tensor = false;
   parsed = ptx_parse_operand(p, coords, false);
   p->in_tensor = true;
   if (!parsed)
      return false;
   if (coords->kind != PTX_OPERAND_REG && coords->kind != PTX_OPERAND_VECTOR)
      return ptx_error(p, &start, "%s", rule);
   op->elems = coords;
   op->nelems = 1;
   return true;
}

/* Read the address operand of an instruction. */
static bool
ptx_parse_address(struct ptx_parser *p, struct ptx_operand *op)
{
   struct ptx_operand *base;

   op->kind = PTX_OPERAND_ADDRESS;
   ptx_next(p); /* the '[' */

   if (p->tok.kind != PTX_TOKEN_IDENT)
      return ptx_error(p, &p->tok, "expected the base of an address");

   base = rzalloc(p->ctx, struct ptx_operand);
   if (!base)
      return ptx_oom(p);
   base->kind = p->tok.text[0] == '%' || ptx_is_declared_reg(p, p->tok.text) ? PTX_OPERAND_REG : PTX_OPERAND_SYMBOL;
   base->name = ralloc_strdup(p->ctx, p->tok.text);
   if (!base->name)
      return ptx_oom(p);
   op->base = base;
   ptx_next(p);

   if (ptx_is_punct(p, "+") || ptx_is_punct(p, "-")) {
      bool negative = ptx_is_punct(p, "-");
      uint64_t magnitude;

      ptx_next(p);
      if (ptx_is_punct(p, "-")) {
         negative = !negative;
         ptx_next(p);
      }
      if (p->tok.kind != PTX_TOKEN_INT)
         return ptx_error(p, &p->tok, "expected an offset");
      magnitude = p->tok.bits;
      /*
       * The offset is signed and the magnitude is unsigned: the sign is
       * applied with defined arithmetic, so that the smallest offset does
       * not overflow.
       */
      if (!negative) {
         if (magnitude > (uint64_t)INT64_MAX)
            return ptx_error(p, &p->tok, "the offset is out of range");
         op->offset = (int64_t)magnitude;
      } else if (magnitude == (uint64_t)INT64_MAX + 1u) {
         op->offset = INT64_MIN;
      } else if (magnitude > (uint64_t)INT64_MAX) {
         return ptx_error(p, &p->tok, "the offset is out of range");
      } else {
         op->offset = -(int64_t)magnitude;
      }
      /* The offset is also the immediate value of the operand. */
      op->imm = op->offset;
      ptx_next(p);
   }

   if (p->in_tensor && ptx_is_punct(p, ",") && !ptx_parse_coordinates(p, op))
      return false;

   if (!ptx_is_punct(p, "]"))
      return ptx_error(p, &p->tok, "expected ']'");
   ptx_next(p);

   return true;
}

/* Read the vector operand of an instruction. */
static bool
ptx_parse_vector(struct ptx_parser *p, struct ptx_operand *op)
{
   op->kind = PTX_OPERAND_VECTOR;
   op->elems = ralloc_array(p->ctx, struct ptx_operand, PTX_MAX_VECTOR);
   if (!op->elems)
      return ptx_oom(p);
   ptx_next(p); /* the '{' */

   /* Time: O(n) Space: O(1) */
   for (;;) {
      struct ptx_operand e;

      if (op->nelems == PTX_MAX_VECTOR)
         return ptx_error(p, &p->tok, "too many elements in a vector");

      if (!ptx_parse_operand(p, &e, true))
         return false;
      op->elems[op->nelems++] = e;

      if (ptx_is_punct(p, ",")) {
         if (!ptx_next(p))
            return false;
         continue;
      }
      break;
   }

   if (!ptx_is_punct(p, "}"))
      return ptx_error(p, &p->tok, "expected '}'");
   if (!ptx_next(p))
      return false;

   return true;
}

/*
 * Read the list of a call: "(a, b)" or "()".  The elements are the .param
 * objects of the arguments, or the return values; each counts as an operand
 * of the module.
 */
static bool
ptx_parse_list(struct ptx_parser *p, struct ptx_operand *op)
{
   struct ptx_operand elems[PTX_MAX_CALL_ARGS];

   op->kind = PTX_OPERAND_LIST;
   ptx_next(p); /* the '(' */

   if (!ptx_is_punct(p, ")")) {
      /* Time: O(n) Space: O(1) */
      for (;;) {
         if (op->nelems == PTX_MAX_CALL_ARGS)
            return ptx_error(p, &p->tok, "too many arguments in a call: the "
                             "limit is %u", PTX_MAX_CALL_ARGS);

         if (!ptx_parse_operand(p, &elems[op->nelems], true) ||
             !ptx_count_operand(p))
            return false;
         op->nelems++;

         if (ptx_is_punct(p, ",")) {
            if (!ptx_next(p))
               return false;
            continue;
         }
         break;
      }
   }

   if (!ptx_is_punct(p, ")"))
      return ptx_error(p, &p->tok, "expected ')'");
   if (!ptx_next(p))
      return false;

   if (op->nelems) {
      op->elems = ralloc_array(p->ctx, struct ptx_operand, op->nelems);
      if (!op->elems)
         return ptx_oom(p);
      memcpy(op->elems, elems, op->nelems * sizeof(*elems));
   }

   return true;
}

/*
 * Fill an integer operand with the value of a token.
 *
 * The magnitude of a literal is an unsigned number and the sign is applied
 * with defined arithmetic, so that the smallest negative value does not
 * overflow (PTX ISA, section 4.5.1: a literal is signed unless its
 * magnitude does not fit in .s64 or it carries the U suffix, in which case
 * it is unsigned).
 */
static bool
ptx_set_int_operand(struct ptx_parser *p, struct ptx_operand *op,
                    const struct ptx_token *tok, bool negative)
{
   uint64_t magnitude = tok->bits;

   op->kind = PTX_OPERAND_IMM_INT;

   if (!negative) {
      if (magnitude > (uint64_t)INT64_MAX) {
         /* The literal does not fit in .s64: it is an unsigned one. */
         op->imm = 0;
         op->imm_bits = magnitude;
         op->imm_unsigned = true;
         return true;
      }
      op->imm = (int64_t)magnitude;
      op->imm_bits = magnitude;
      op->imm_unsigned = tok->is_unsigned;
      return true;
   }

   if (magnitude > (uint64_t)INT64_MAX + 1u)
      return ptx_error(p, tok, "integer out of range");

   if (magnitude == (uint64_t)INT64_MAX + 1u) {
      op->imm = INT64_MIN;
      op->imm_bits = (uint64_t)INT64_MAX + 1u;
      op->imm_unsigned = false;
      return true;
   }

   op->imm = -(int64_t)magnitude;
   op->imm_bits = (uint64_t)op->imm;
   op->imm_unsigned = false;

   return true;
}

/* Read one operand of an instruction. */
/* #lizard forgives -- one case for each token that starts an operand */
static bool
ptx_parse_operand(struct ptx_parser *p, struct ptx_operand *op, bool in_vector)
{
   const struct ptx_token *t = &p->tok;

   memset(op, 0, sizeof(*op));

   switch (t->kind) {
   case PTX_TOKEN_IDENT:
      if (!strcmp(t->text, "_")) {
         op->kind = PTX_OPERAND_SINK;
      } else if (t->text[0] == '%') {
         op->kind = ptx_is_sreg(t->text) ? PTX_OPERAND_SREG : PTX_OPERAND_REG;
      } else {
         op->kind = ptx_is_declared_reg(p, t->text) ? PTX_OPERAND_REG : PTX_OPERAND_SYMBOL;
      }
      op->name = ralloc_strdup(p->ctx, t->text);
      if (!op->name)
         return ptx_oom(p);
      if (!ptx_next(p))
         return false;
      /*
       * CloudBSD fork: "d|p", the pair of destinations of setp and of
       * match.all: a register (or the sink) and the predicate it comes with.
       */
      if (!in_vector && (op->kind == PTX_OPERAND_REG ||
                         op->kind == PTX_OPERAND_SINK) &&
          ptx_is_punct(p, "|")) {
         if (!ptx_next(p))
            return false;
         if (p->tok.kind == PTX_TOKEN_IDENT && ptx_is_sreg(p->tok.text))
            return ptx_error(p, &p->tok, "expected a destination register "
                             "after '|', not the special register %s",
                             p->tok.text);
         if (p->tok.kind != PTX_TOKEN_IDENT || p->tok.text[0] != '%')
            return ptx_error(p, &p->tok, "expected a register after '|'");
         op->name2 = ralloc_strdup(p->ctx, p->tok.text);
         if (!op->name2)
            return ptx_oom(p);
         return ptx_next(p);
      }
      return true;

   case PTX_TOKEN_INT:
      if (!ptx_set_int_operand(p, op, t, false))
         return false;
      return ptx_next(p);

   case PTX_TOKEN_FLOAT:
      op->kind = PTX_OPERAND_IMM_FLOAT;
      op->fbits = t->fbits;
      op->fwidth = t->fwidth;
      return ptx_next(p);

   case PTX_TOKEN_PUNCT:
      if (!strcmp(t->text, "!")) {
         ptx_next(p);
         if (p->tok.kind != PTX_TOKEN_IDENT)
            return ptx_error(p, &p->tok, "expected a predicate");
         op->kind = PTX_OPERAND_REG;
         op->neg = true;
         op->name = ralloc_strdup(p->ctx, p->tok.text);
         if (!op->name)
            return ptx_oom(p);
         return ptx_next(p);
      }
      if (!strcmp(t->text, "["))
         return ptx_parse_address(p, op);
      if (!strcmp(t->text, "(") && p->in_call) {
         /* A list may not hold a list, as a vector may not hold a vector. */
         if (in_vector)
            return ptx_error(p, t, "a list element may not be a list");
         return ptx_parse_list(p, op);
      }
      if (!strcmp(t->text, "{")) {
         /*
          * A vector element may not be a vector: the PTX ISA has no
          * vector of vectors.  Refusing it here also keeps the recursion
          * of the parser and of the printer at one level.
          */
         if (in_vector)
            return ptx_error(p, t, "a vector element may not be a vector");
         return ptx_parse_vector(p, op);
      }
      if (!strcmp(t->text, "-")) {
         ptx_next(p);
         if (p->tok.kind != PTX_TOKEN_INT)
            return ptx_error(p, &p->tok, "expected an integer");
         if (!ptx_set_int_operand(p, op, &p->tok, true))
            return false;
         return ptx_next(p);
      }
      return ptx_error(p, t, "unexpected operand '%s'", t->text);

   default:
      return ptx_error(p, t, "unexpected operand");
   }
}

/*
 * One value of an initializer: an integer, a float or a symbol.  A register
 * or a special register is not an initializer value.
 */
bool
ptx_parse_init_value(struct ptx_parser *p, struct ptx_operand *op)
{
   struct ptx_token at = p->tok;

   if (!ptx_parse_operand(p, op, false))
      return false;

   switch (op->kind) {
   case PTX_OPERAND_IMM_INT:
   case PTX_OPERAND_IMM_FLOAT:
   case PTX_OPERAND_SYMBOL:
      return true;
   default:
      return ptx_error(p, &at, "an initializer takes an integer, a float or a "
                        "symbol");
   }
}

/* Read one instruction. */
bool
ptx_parse_insn(struct ptx_parser *p, struct ptx_insn *insn)
{
   memset(insn, 0, sizeof(*insn));
   insn->line = p->tok.line;

   if (ptx_is_punct(p, "@")) {
      ptx_next(p);
      if (ptx_is_punct(p, "!")) {
         insn->guard_neg = true;
         ptx_next(p);
      }
      if (p->tok.kind != PTX_TOKEN_IDENT)
         return ptx_error(p, &p->tok, "expected a predicate");
      insn->guard = ralloc_strdup(p->ctx, p->tok.text);
      if (!insn->guard)
         return ptx_oom(p);
      ptx_next(p);
   }

   if (p->tok.kind != PTX_TOKEN_IDENT)
      return ptx_error(p, &p->tok, "expected an opcode");
   insn->opcode = ralloc_strdup(p->ctx, p->tok.text);
   if (!insn->opcode)
      return ptx_oom(p);
   p->in_call = !strcmp(insn->opcode, "call");
   p->in_tensor = false;
   ptx_next(p);

   /* Time: O(n) Space: O(1) */
   while (p->tok.kind == PTX_TOKEN_DOTWORD) {
      if (insn->nmodifiers == PTX_MAX_MODIFIERS)
         return ptx_error(p, &p->tok, "too many modifiers");
      /* The modifiers keep their order and lose the dot: "ld.global.b32"
       * has the modifiers "global" and "b32".  A modifier that carries a
       * scope keeps it whole: "ld.global.L1::no_allocate" has the modifiers
       * "global" and "L1::no_allocate".
       */
      insn->modifiers[insn->nmodifiers] =
         ralloc_strdup(p->ctx, p->tok.text + 1);
      if (!insn->modifiers[insn->nmodifiers])
         return ptx_oom(p);
      p->in_tensor |= !strcmp(insn->modifiers[insn->nmodifiers], "tensor");
      insn->nmodifiers++;
      if (!ptx_next(p))
         return false;
   }

   if (!ptx_is_punct(p, ";")) {
      /* Time: O(n) Space: O(1) */
      for (;;) {
         struct ptx_operand op;

         if (insn->noperands == PTX_MAX_OPERANDS)
            return ptx_error(p, &p->tok, "too many operands");
         if (!ptx_parse_operand(p, &op, false))
            return false;
         if (!ptx_count_operand(p))
            return false;
         insn->operands[insn->noperands++] = op;

         if (ptx_is_punct(p, ",")) {
            if (!ptx_next(p))
               return false;
            continue;
         }
         break;
      }
   }

   if (!ptx_is_punct(p, ";"))
      return ptx_error(p, &p->tok, "expected ';'");
   ptx_next(p);

   return true;
}
