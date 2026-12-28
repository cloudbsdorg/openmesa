/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/lex_chars.c: the lexer of libnvptx: errors, the classes of characters, comments and white space.
 */

#include "ptx_lex_private.h"

bool
ptx_lex_error(struct ptx_diag *diag, unsigned line, unsigned col, const char *fmt,
              ...)
{
   va_list ap;

   /* The first error is the one that counts. */
   if (diag->msg[0] == '\0') {
      va_start(ap, fmt);
      vsnprintf(diag->msg, sizeof(diag->msg), fmt, ap);
      va_end(ap);
      diag->line = line;
      diag->col = col;
   }

   return false;
}

/* Move the cursor over n bytes, keeping the line and the column. */
void
ptx_lex_skip(struct ptx_lexer *lex, size_t n)
{
   size_t i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < n && lex->pos < lex->len; i++) {
      char c = lex->text[lex->pos++];

      if (c == '\n') {
         lex->line++;
         lex->col = 1;
      } else {
         lex->col++;
      }
   }
}

bool
ptx_lex_is_ident_start(char c)
{
   return isalpha((unsigned char)c) || c == '_' || c == '$' || c == '%';
}

bool
ptx_lex_is_ident_char(char c)
{
   return isalnum((unsigned char)c) || c == '_' || c == '$';
}

/*
 * Can the character start the scope that follows a "::" in a modifier?
 *
 * The scope is a word of the language of the modifiers: it starts with a
 * letter, a digit or an underscore.  A digit starts one: the prefetch sizes
 * of ld and cp.async are "L2::64B", "L2::128B" and "L2::256B" (PTX ISA).
 */
bool
ptx_lex_is_scope_start(char c)
{
   return isalnum((unsigned char)c) || c == '_';
}

/*
 * A register or a label may carry a dot in it: "%tid.x" is one token.  The
 * dot is only taken when a name follows it, so that ".b32" after an opcode
 * stays a word of its own.
 */
bool
ptx_lex_ident_char(char c, bool dotted)
{
   if (ptx_lex_is_ident_char(c))
      return true;

   return dotted && c == '.';
}

/* Skip a line comment. */
static void
lex_skip_line_comment(struct ptx_lexer *lex)
{
   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len && lex->text[lex->pos] != '\n')
      ptx_lex_skip(lex, 1);
}

/* Skip a block comment.  Returns false on an error. */
static bool
lex_skip_block_comment(struct ptx_lexer *lex, struct ptx_diag *diag)
{
   unsigned line = lex->line;
   unsigned col = lex->col;
   bool closed = false;

   ptx_lex_skip(lex, 2);
   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len) {
      if (lex->text[lex->pos] == '*' && lex->pos + 1 < lex->len &&
          lex->text[lex->pos + 1] == '/') {
         ptx_lex_skip(lex, 2);
         closed = true;
         break;
      }
      ptx_lex_skip(lex, 1);
   }
   if (!closed)
      return ptx_lex_error(diag, line, col, "unterminated block comment");

   return true;
}

/* Skip the whitespace and the comments.  Returns false on an error. */
bool
ptx_lex_skip_space(struct ptx_lexer *lex, struct ptx_diag *diag)
{
   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len) {
      char c = lex->text[lex->pos];

      if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
          c == '\v') {
         ptx_lex_skip(lex, 1);
         continue;
      }

      if (c == '/' && lex->pos + 1 < lex->len &&
          lex->text[lex->pos + 1] == '/') {
         lex_skip_line_comment(lex);
         continue;
      }

      if (c == '/' && lex->pos + 1 < lex->len &&
          lex->text[lex->pos + 1] == '*') {
         if (!lex_skip_block_comment(lex, diag))
            return false;
         continue;
      }

      break;
   }

   return true;
}

/* Copy the text of a token and check that it fits. */
bool
ptx_lex_set_text(struct ptx_token *tok, const char *text, size_t len,
                 struct ptx_diag *diag)
{
   if (len > PTX_MAX_IDENT) {
      return ptx_lex_error(diag, tok->line, tok->col, "identifier too long");
   }

   memcpy(tok->text, text, len);
   tok->text[len] = '\0';
   tok->len = len;

   return true;
}
