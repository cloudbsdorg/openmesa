/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/printf_format.c: the NIR builder of libnvptx (CloudBSD fork): the
 * conversions of a printf format.
 *
 * The arguments of vprintf are the members of a struct that the caller
 * built: each is the promoted type of the argument (an int or a long, a
 * double, a pointer) at its own alignment.  The format says which members
 * there are, so the compiler reads the format to know how many bytes there
 * are and where.  What the format cannot say (a width given by an argument,
 * %n) is refused.
 */

#include "ptx_nir_facts.h"
#include <stdarg.h>

#include <stdio.h>
#include <string.h>

#define PTX_PRINTF_INT_BYTES 4u
#define PTX_PRINTF_WIDE_BYTES 8u

/* The length modifiers of a conversion. */
enum length {
   LEN_NONE,
   LEN_CHAR,     /* hh */
   LEN_SHORT,    /* h */
   LEN_WIDE,     /* l, ll, z, j, t */
   LEN_LONG_DBL, /* L */
};

static bool
fail(char *err, unsigned err_size, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(err, err_size, fmt, ap);
   va_end(ap);
   return false;
}

/* Skip the flags, the width and the precision; false for an argument. */
static bool
skip_modifiers(const char **p, char *err, unsigned err_size)
{
   while (**p == '-' || **p == '+' || **p == ' ' || **p == '#' || **p == '0')
      (*p)++;

   while ((**p >= '0' && **p <= '9') || **p == '.') {
      (*p)++;
   }

   if (**p == '*')
      return fail(err, err_size, "a width or a precision that is an argument "
                  "(*) is not supported: write the number in the format");

   return true;
}

/* The length modifier at the cursor. */
static enum length
read_length(const char **p)
{
   switch (**p) {
   case 'h':
      (*p)++;
      if (**p == 'h') {
         (*p)++;
         return LEN_CHAR;
      }
      return LEN_SHORT;
   case 'l':
      (*p)++;
      if (**p == 'l')
         (*p)++;
      return LEN_WIDE;
   case 'z':
   case 'j':
   case 't':
      (*p)++;
      return LEN_WIDE;
   case 'L':
      (*p)++;
      return LEN_LONG_DBL;
   default:
      return LEN_NONE;
   }
}

static unsigned
align_up(unsigned v, unsigned a)
{
   return (v + a - 1) / a * a;
}

/* The kind and the size of the argument a conversion takes. */
static bool
classify(char conv, enum length len, struct ptx_printf_conv *c, char *err,
         unsigned err_size)
{
   static const char int_convs[] = "diuoxXc", float_convs[] = "fFeEgGaA";

   c->size = PTX_PRINTF_WIDE_BYTES;

   if (strchr(int_convs, conv)) {
      c->kind = len == LEN_WIDE ? PTX_PRINTF_LONG : PTX_PRINTF_INT;
      c->size = len == LEN_WIDE ? PTX_PRINTF_WIDE_BYTES : PTX_PRINTF_INT_BYTES;
   } else if (strchr(float_convs, conv)) {
      if (len == LEN_LONG_DBL)
         return fail(err, err_size, "the conversion %%L%c of the format is "
                     "not supported: a long double has no device type", conv);
      c->kind = PTX_PRINTF_DOUBLE;
   } else if (conv == 'p') {
      c->kind = PTX_PRINTF_POINTER;
   } else if (conv == 's') {
      c->kind = PTX_PRINTF_STRING;
   } else {
      return fail(err, err_size, "the conversion %%%c of the format is not "
                  "supported", conv);
   }

   return true;
}

bool
ptx_printf_parse(const char *format, struct ptx_printf_conv *out, unsigned max,
                 unsigned *count, char *err, unsigned err_size)
{
   const char *p = format;
   unsigned n = 0, end = 0;

   while (*p) {
      struct ptx_printf_conv c;
      enum length len;
      char conv;

      if (*p++ != '%')
         continue;

      if (!skip_modifiers(&p, err, err_size))
         return false;
      len = read_length(&p);
      conv = *p;
      if (!conv)
         return fail(err, err_size, "the format ends inside a conversion");
      p++;

      if (conv == '%')
         continue;
      if (!classify(conv, len, &c, err, err_size))
         return false;
      if (n == max)
         return fail(err, err_size, "the format has more than %u conversions",
                     max);

      end = align_up(end, c.size);
      c.offset = end;
      end += c.size;
      out[n++] = c;
   }

   *count = n;
   return true;
}
