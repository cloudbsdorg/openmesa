/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_test_util.h: what the test programs of libnvptx share.
 *
 * The programs count their checks, report them one line each, read the files
 * of the corpus and parse them.  The code is here so that the programs do
 * not each hold a copy of it.
 */

#ifndef PTX_TEST_UTIL_H
#define PTX_TEST_UTIL_H

#include "ptx.h"

#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The counts of the checks of the program (ptx_test_util.c): the files of a
 * program share them. */
extern unsigned ok_count;
extern unsigned bad_count;

/* Report one check: it passed, or it did not and why. */
static inline void
check(bool cond, const char *name, const char *fmt, ...)
{
   va_list ap;

   if (cond) {
      ok_count++;
      printf("ok - %s\n", name);
      return;
   }

   bad_count++;
   printf("not ok - %s: ", name);
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
   printf("\n");
}

/* The text of a file, or NULL when the file cannot be read. */
static inline char *
read_file(const char *path, size_t *len_out)
{
   FILE *f = fopen(path, "rb");
   char *buf;
   long size;

   if (!f)
      return NULL;

   if (fseek(f, 0, SEEK_END) != 0) {
      fclose(f);
      return NULL;
   }
   size = ftell(f);
   if (size < 0) {
      fclose(f);
      return NULL;
   }
   rewind(f);

   buf = malloc((size_t)size + 1);
   if (!buf) {
      fclose(f);
      return NULL;
   }

   if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
      free(buf);
      fclose(f);
      return NULL;
   }
   buf[size] = '\0';
   fclose(f);

   *len_out = (size_t)size;
   return buf;
}

/* Write a file: it is the reference file of a kernel. */
static inline bool
write_file(const char *path, const char *text, size_t len)
{
   FILE *f = fopen(path, "wb");

   if (!f)
      return false;

   if (fwrite(text, 1, len, f) != len) {
      fclose(f);
      return false;
   }

   fclose(f);
   return true;
}

/* The module of a file of the corpus. */
static inline struct ptx_module *
parse_file(void *ctx, const char *path, struct ptx_diag *diag)
{
   struct ptx_module *m;
   char *text;
   size_t len = 0;

   text = read_file(path, &len);
   if (!text) {
      snprintf(diag->msg, sizeof(diag->msg), "cannot read %s", path);
      diag->line = 1;
      diag->col = 1;
      return NULL;
   }

   m = ptx_parse(ctx, text, len, diag);
   free(text);
   return m;
}

#endif
