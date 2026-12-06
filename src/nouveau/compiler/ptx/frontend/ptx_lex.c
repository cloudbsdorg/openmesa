/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/ptx_lex.c: the lexer of libnvptx, the PTX front end of native CUDA.
 *
 * CloudBSD fork, Track #2426.
 *
 * The lexer turns PTX text into tokens.  It knows the shapes of the PTX
 * lexical elements: identifiers (which may start with '%' or '$'), the
 * dotted words of the directives and the modifiers, integers in four bases,
 * float literals, the punctuation, the comments and the strings of the
 * ".file" directive.
 *
 * The parser caps the size of the module it accepts; the lexer only sees
 * the text of one module.
 */

#include "ptx_lex_private.h"

void
ptx_lex_init(struct ptx_lexer *lex, const char *text, size_t len)
{
   lex->text = text;
   lex->len = len;
   lex->pos = 0;
   lex->line = 1;
   lex->col = 1;
}

/* Read one character of punctuation. */
static bool
lex_punct(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   static const char punct[] = "{}()[]<>,;:+-!@=|";
   char c = lex->text[lex->pos];

   if (!strchr(punct, c)) {
      return ptx_lex_error(diag, tok->line, tok->col, "unexpected character '%c'",
                           c);
   }

   tok->kind = PTX_TOKEN_PUNCT;
   ptx_lex_skip(lex, 1);

   return ptx_lex_set_text(tok, lex->text + lex->pos - 1, 1, diag);
}

bool
ptx_lex_next(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   char c;

   memset(tok, 0, sizeof(*tok));

   if (!ptx_lex_skip_space(lex, diag))
      return false;

   tok->line = lex->line;
   tok->col = lex->col;

   if (lex->pos >= lex->len) {
      tok->kind = PTX_TOKEN_EOF;
      return true;
   }

   c = lex->text[lex->pos];

   /*
    * A NUL byte is not a character of the language.  It must be named and
    * not mistaken for the end of the text: strchr would match the
    * terminator of the punctuation table.
    */
   if (c == '\0')
      return ptx_lex_error(diag, tok->line, tok->col, "unexpected NUL byte");

   if (c == '"')
      return ptx_lex_string(lex, tok, diag);
   if (c == '.')
      return ptx_lex_dotword(lex, tok, diag);
   if (ptx_lex_is_ident_start(c))
      return ptx_lex_ident(lex, tok, diag);
   if (isdigit((unsigned char)c))
      return ptx_lex_number(lex, tok, diag);

   return lex_punct(lex, tok, diag);
}
