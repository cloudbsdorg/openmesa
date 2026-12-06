/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/lex_number.c: the lexer of libnvptx: integer and float literals.
 */

#include "ptx_lex_private.h"

/* Count the hex digits that follow, at most max of them. */
static unsigned
lex_count_hex(const char *text, size_t len, size_t pos, unsigned max)
{
   unsigned n = 0;

   /* Time: O(n) Space: O(1) */
   while (pos + n < len && n < max && isxdigit((unsigned char)text[pos + n]))
      n++;

   return n;
}

/* Is the character the end of a literal? */
static bool
lex_is_delimiter(char c)
{
   if (c == '\0' || isspace((unsigned char)c))
      return true;

   return strchr("{}()[]<>,;:+-!@=|", c) != NULL;
}

/* Read the "0fXXXXXXXX" and the "0dXXXXXXXXXXXXXXXX" float literals. */
static bool
lex_hex_float(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   char kind = lex->text[lex->pos + 1];
   unsigned width = (kind == 'f' || kind == 'F') ? 8 : 16;
   unsigned digits = lex_count_hex(lex->text, lex->len, lex->pos + 2, width);
   uint64_t bits = 0;
   unsigned i;

   if (digits != width) {
      return ptx_lex_error(diag, tok->line, tok->col,
                           "malformed float literal");
   }

   /* The literal ends here: another character is not part of it. */
   if (lex->pos + 2 + digits < lex->len &&
       !lex_is_delimiter(lex->text[lex->pos + 2 + digits])) {
      return ptx_lex_error(diag, tok->line, tok->col,
                           "malformed float literal");
   }

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < digits; i++) {
      char c = lex->text[lex->pos + 2 + i];
      unsigned v = isdigit((unsigned char)c) ? (unsigned)(c - '0')
                                             : (unsigned)(tolower(c) - 'a' + 10);

      bits = bits * 16 + v;
   }

   tok->kind = PTX_TOKEN_FLOAT;
   tok->fbits = bits;
   tok->fwidth = width == 8 ? 32 : 64;
   ptx_lex_skip(lex, 2 + digits);

   return ptx_lex_set_text(tok, lex->text + lex->pos - (2 + digits), 2 + digits,
                           diag);
}

/* The bits of a double, in the order of the IEEE 754 binary64 format. */
static uint64_t
lex_double_bits(double d)
{
   uint64_t bits;

   /* The bytes of the double and the bytes of the integer keep the same
    * order on the host, so the copy is the IEEE 754 bit pattern whichever
    * order the host keeps its bytes in.
    */
   memcpy(&bits, &d, sizeof(bits));

   return bits;
}

/* Is the character the suffix of a float literal? */
static bool
lex_is_float_suffix(char c)
{
   return c == 'f' || c == 'F' || c == 'd' || c == 'D';
}

/* Read the digits of a hexadecimal integer. */
static bool
lex_hex_integer(struct ptx_lexer *lex, struct ptx_token *tok,
                struct ptx_diag *diag)
{
   size_t start = lex->pos;

   ptx_lex_skip(lex, 2);
   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len && isxdigit((unsigned char)lex->text[lex->pos]))
      ptx_lex_skip(lex, 1);
   if (lex->pos == start + 2) {
      return ptx_lex_error(diag, tok->line, tok->col,
                           "malformed hexadecimal integer");
   }

   return true;
}

/* Read the digits of a binary integer. */
static bool
lex_binary_integer(struct ptx_lexer *lex, struct ptx_token *tok,
                   struct ptx_diag *diag)
{
   size_t start = lex->pos;

   ptx_lex_skip(lex, 2);
   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len &&
          (lex->text[lex->pos] == '0' || lex->text[lex->pos] == '1'))
      ptx_lex_skip(lex, 1);
   if (lex->pos == start + 2) {
      return ptx_lex_error(diag, tok->line, tok->col, "malformed binary integer");
   }

   return true;
}

/*
 * Read the digits of a decimal integer.  A leading zero means octal, as in
 * C, and octal is told apart from the other bases here.
 */
static bool
lex_decimal_integer(struct ptx_lexer *lex, struct ptx_token *tok,
                    struct ptx_diag *diag, bool *octal)
{
   size_t start = lex->pos;

   /* Time: O(n) Space: O(1) */
   while (lex->pos < lex->len && isdigit((unsigned char)lex->text[lex->pos]))
      ptx_lex_skip(lex, 1);

   if (lex->pos - start > 1 && lex->text[start] == '0') {
      size_t i;

      *octal = true;
      /* Time: O(n) Space: O(1) */
      for (i = start; i < lex->pos; i++) {
         if (lex->text[i] > '7') {
            return ptx_lex_error(diag, tok->line, tok->col,
                                 "malformed octal integer");
         }
      }
   }

   return true;
}

/* Read the fraction and the exponent of a decimal number. */
static void
lex_decimal_float_part(struct ptx_lexer *lex, bool *is_float)
{
   /* A dot or an exponent makes it a float. */
   if (lex->pos < lex->len && lex->text[lex->pos] == '.') {
      *is_float = true;
      ptx_lex_skip(lex, 1);
      /* Time: O(n) Space: O(1) */
      while (lex->pos < lex->len && isdigit((unsigned char)lex->text[lex->pos]))
         ptx_lex_skip(lex, 1);
   }
   if (lex->pos < lex->len &&
       (lex->text[lex->pos] == 'e' || lex->text[lex->pos] == 'E')) {
      size_t save = lex->pos;

      ptx_lex_skip(lex, 1);
      if (lex->pos < lex->len &&
          (lex->text[lex->pos] == '+' || lex->text[lex->pos] == '-'))
         ptx_lex_skip(lex, 1);
      if (lex->pos < lex->len && isdigit((unsigned char)lex->text[lex->pos])) {
         *is_float = true;
         /* Time: O(n) Space: O(1) */
         while (lex->pos < lex->len &&
                isdigit((unsigned char)lex->text[lex->pos]))
            ptx_lex_skip(lex, 1);
      } else {
         size_t back = lex->pos - save;

         lex->pos = save;
         lex->col -= (unsigned)back;
      }
   }
}

/* Take the suffix of a number: the unsigned 'U' and the float 'f' or 'd'. */
static void
lex_number_suffix(struct ptx_lexer *lex, bool is_float)
{
   /* An unsigned suffix. */
   if (lex->pos < lex->len &&
       (lex->text[lex->pos] == 'U' || lex->text[lex->pos] == 'u')) {
      ptx_lex_skip(lex, 1);
   }

   /* A float suffix, as in "1.5f". */
   if (is_float && lex->pos < lex->len &&
       lex_is_float_suffix(lex->text[lex->pos])) {
      ptx_lex_skip(lex, 1);
   }
}

/* Read the value of a float literal. */
static bool
lex_float_value(struct ptx_token *tok, struct ptx_diag *diag)
{
   char *end;
   double d;

   /*
    * The decimal point of a PTX literal is a dot, whatever the locale of
    * the process is: _mesa_strtod always reads the number in the C
    * locale.
    */
   d = _mesa_strtod(tok->text, &end);

   if (end == tok->text) {
      return ptx_lex_error(diag, tok->line, tok->col, "malformed float %s",
                           tok->text);
   }
   /*
    * The PTX ISA (section 4.5.2) gives a decimal float literal no suffix:
    * "Unlike C and C++, there is no suffix letter to specify size; literals
    * are always represented in 64-bit double-precision format."  A letter
    * is refused and not ignored, because the width of the literal is the
    * width of the instruction that takes it.
    */
   if (*end != '\0') {
      if (lex_is_float_suffix(*end) && end[1] == '\0') {
         return ptx_lex_error(diag, tok->line, tok->col,
                              "a decimal float literal takes no suffix");
      }
      return ptx_lex_error(diag, tok->line, tok->col, "malformed float %s",
                           tok->text);
   }
   tok->kind = PTX_TOKEN_FLOAT;
   tok->fbits = lex_double_bits(d);
   tok->fwidth = 64;

   return true;
}

/* Read the value of an integer literal. */
static bool
lex_int_value(struct ptx_token *tok, struct ptx_diag *diag, bool octal)
{
   const char *digits = tok->text;
   int base = 10;
   char *end;
   unsigned long long value;

   tok->kind = PTX_TOKEN_INT;

   if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
      digits += 2;
      base = 16;
   } else if (digits[0] == '0' && (digits[1] == 'b' || digits[1] == 'B')) {
      digits += 2;
      base = 2;
   } else if (octal) {
      base = 8;
   }

   /*
    * An integer that does not fit in 64 bits is an error and not a
    * silent clamp: strtoull returns ULLONG_MAX and sets ERANGE.  The
    * value is kept as an unsigned magnitude, so that the parser can tell
    * a value that does not fit in int64_t from a negative one.
    */
   errno = 0;
   value = strtoull(digits, &end, base);
   if (errno == ERANGE) {
      return ptx_lex_error(diag, tok->line, tok->col, "integer out of range");
   }
   /* The unsigned suffix may follow the number, and nothing else. */
   if (end == digits)
      return ptx_lex_error(diag, tok->line, tok->col, "malformed integer %s",
                           tok->text);
   if (*end != '\0' && (*end != 'U' && *end != 'u'))
      return ptx_lex_error(diag, tok->line, tok->col, "malformed integer %s",
                           tok->text);
   if (*end != '\0' && end[1] != '\0')
      return ptx_lex_error(diag, tok->line, tok->col, "malformed integer %s",
                           tok->text);

   tok->bits = (uint64_t)value;
   /* The U suffix makes the literal unsigned (PTX ISA, section 4.5.1). */
   tok->is_unsigned = *end != '\0';

   return true;
}

/*
 * The character that follows the leading zero of a number, if there is one.
 * It tells the base of the number apart: 'x' and 'b' are the hexadecimal and
 * the binary bases, 'f' and 'd' are the hexadecimal float literals.
 */
static char
lex_number_prefix(const struct ptx_lexer *lex, size_t start)
{
   if (start + 1 >= lex->len || lex->text[start] != '0')
      return '\0';

   return lex->text[start + 1];
}

/* Read a number: an integer in any base or a float. */
bool
ptx_lex_number(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag)
{
   size_t start = lex->pos;
   bool is_float = false;
   bool octal = false;
   char prefix;

   prefix = lex_number_prefix(lex, start);

   if (prefix == 'f' || prefix == 'F' || prefix == 'd' || prefix == 'D')
      return lex_hex_float(lex, tok, diag);

   if (prefix == 'x' || prefix == 'X') {
      if (!lex_hex_integer(lex, tok, diag))
         return false;
   } else if (prefix == 'b' || prefix == 'B') {
      if (!lex_binary_integer(lex, tok, diag))
         return false;
   } else {
      if (!lex_decimal_integer(lex, tok, diag, &octal))
         return false;
      lex_decimal_float_part(lex, &is_float);
   }

   lex_number_suffix(lex, is_float);

   if (!ptx_lex_set_text(tok, lex->text + start, lex->pos - start, diag))
      return false;

   if (is_float)
      return lex_float_value(tok, diag);

   return lex_int_value(tok, diag, octal);
}
