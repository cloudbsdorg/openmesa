/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/lex_words.c: the lexer of libnvptx: identifiers, dotted words and strings.
 */

#include "ptx_lex_private.h"

/* Read an identifier, a register or a label. */
bool
ptx_lex_ident(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   size_t start = lex->pos;
   bool dotted = lex->text[start] == '%' || lex->text[start] == '$';

   ptx_lex_skip(lex, 1); /* the first character */
   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len) {
      char c = lex->text[lex->pos];

      if (!ptx_lex_ident_char(c, dotted))
         break;
      if (c == '.' && (lex->pos + 1 >= lex->len ||
                       !ptx_lex_is_ident_char(lex->text[lex->pos + 1])))
         break;
      ptx_lex_skip(lex, 1);
   }

   tok->kind = PTX_TOKEN_IDENT;
   return ptx_lex_set_text(tok, lex->text + start, lex->pos - start, diag);
}

/*
 * Read a dotted word: a directive or a modifier.
 *
 * A modifier of PTX 8.x and 9.x may carry a scope, and the scope stays
 * inside the word: "ld.global.L1::no_allocate", "cp.async.bulk.shared::cluster"
 * and "mma.sync.aligned.kind::mxf4" are one word each, and the modifier is
 * stored whole ("L1::no_allocate").  A "::" belongs to the word only when an
 * identifier character follows it; a "::" that ends the word is named where
 * it stands, so that "ld.global.L1:: b32" is refused and not read as a
 * modifier and an operand.
 *
 * The scope that follows the "::" is a word that starts with a letter, a
 * digit or an underscore: "L2::256B" is the prefetch size of a load.  The
 * "::" must also follow an identifier of the word, so that ".::foo" is
 * refused: there is no scope to qualify.
 */
bool
ptx_lex_dotword(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   size_t start = lex->pos;
   unsigned scope_line = lex->line;
   unsigned scope_col = lex->col;

   ptx_lex_skip(lex, 1); /* the dot */
   /* Time: O(n) Space: O(1) */
   for (;;) {
      size_t word = lex->pos;

      while (lex->pos < lex->len && ptx_lex_is_ident_char(lex->text[lex->pos]))
         ptx_lex_skip(lex, 1);

      /* A scope operator inside the word. */
      if (lex->pos + 1 >= lex->len || lex->text[lex->pos] != ':' ||
          lex->text[lex->pos + 1] != ':')
         break;

      /* The error names the place of the "::". */
      scope_line = lex->line;
      scope_col = lex->col;

      if (lex->pos == word) {
         return ptx_lex_error(diag, scope_line, scope_col,
                              "a '::' in a modifier must follow an identifier");
      }
      ptx_lex_skip(lex, 2); /* the "::" */
      if (lex->pos >= lex->len || !ptx_lex_is_scope_start(lex->text[lex->pos])) {
         return ptx_lex_error(diag, scope_line, scope_col,
                              "a '::' in a modifier must be followed by a "
                              "scope name: a word that starts with a letter, "
                              "a digit or an underscore");
      }
   }

   if (lex->pos == start + 1) {
      return ptx_lex_error(diag, tok->line, tok->col,
                           "unexpected character '%c'", lex->text[start]);
   }

   tok->kind = PTX_TOKEN_DOTWORD;
   return ptx_lex_set_text(tok, lex->text + start, lex->pos - start, diag);
}

/*
 * Read a string, as the ".file" and the ".pragma" directives carry one.
 *
 * The text of the string keeps the spelling it had in the source: the
 * escapes stay in it, so that the printer writes back exactly what was
 * read.  A NUL byte is not a character of the language and is refused.
 */
bool
ptx_lex_string(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   size_t start;
   size_t len;

   ptx_lex_skip(lex, 1); /* the quote */
   start = lex->pos;

   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len) {
      char c = lex->text[lex->pos];

      if (c == '"')
         break;
      if (c == '\n')
         return ptx_lex_error(diag, tok->line, tok->col,
                              "unterminated string literal");
      if (c == '\0')
         return ptx_lex_error(diag, tok->line, tok->col,
                              "unexpected NUL byte in a string literal");
      if (c == '\\' && lex->pos + 1 < lex->len) {
         if (lex->text[lex->pos + 1] == '\0')
            return ptx_lex_error(diag, tok->line, tok->col,
                                 "unexpected NUL byte in a string literal");
         ptx_lex_skip(lex, 2);
         continue;
      }
      ptx_lex_skip(lex, 1);
   }

   if (lex->pos >= lex->len) {
      return ptx_lex_error(diag, tok->line, tok->col,
                           "unterminated string literal");
   }

   len = lex->pos - start;
   if (len > PTX_MAX_IDENT) {
      return ptx_lex_error(diag, tok->line, tok->col, "identifier too long");
   }

   memcpy(tok->text, lex->text + start, len);
   tok->text[len] = '\0';
   tok->len = len;
   tok->kind = PTX_TOKEN_STRING;
   ptx_lex_skip(lex, 1); /* the closing quote */

   return true;
}
