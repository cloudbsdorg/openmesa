/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * report.c: the reports of nvptx-compile (libnvptx, the PTX front end of
 * native CUDA): the JSON string the tool writes, and the dry run, which
 * reads a PTX module and reports the instruction forms it uses and which
 * of them the NIR builder has no lowering for.  The dry run builds
 * nothing: the report is what the module needs and what the builder
 * cannot yet do with it.
 */

#include "report.h"

#include "ptx_nir.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* The forms whose opcode the builder has no lowering for. */
static unsigned
unlowered_forms(const struct ptx_op_list *list)
{
   unsigned i, n = 0;

   for (i = 0; i < list->nforms; i++) {
      if (!ptx_nir_op_lowered(list->forms[i].opcode))
         n++;
   }

   return n;
}

void
dry_write_text(FILE *f, unsigned sm, const struct ptx_op_list *list)
{
   unsigned i;

   /*
    * The first line names the module the report is about: the SM, the
    * number of forms and the number of them without a lowering.  The count
    * is of the forms whose *opcode* has no lowering; a form of an opcode
    * the builder lowers may still be refused by a build.
    */
   fprintf(f, "sm %u: instruction forms %u, without a NIR lowering %u\n", sm,
           list->nforms, unlowered_forms(list));

   for (i = 0; i < list->nforms; i++) {
      const struct ptx_op_form *form = &list->forms[i];

      fprintf(f, "%s %u use%s, line %u: %s\n", form->name, form->count,
              form->count == 1 ? "" : "s", form->first_line,
              ptx_nir_op_lowered(form->opcode)
                 ? "the opcode has a NIR lowering"
                 : "the opcode has no NIR lowering");
   }
}

/* A string of JSON. */
void
json_string(FILE *f, const char *s)
{
   fputc('"', f);
   for (; *s; s++) {
      if (*s == '"' || *s == '\\')
         fprintf(f, "\\%c", *s);
      else if ((unsigned char)*s < 0x20)
         fprintf(f, "\\u%04x", *s);
      else
         fputc(*s, f);
   }
   fputc('"', f);
}

void
dry_write_json(FILE *f, unsigned sm, const struct ptx_op_list *list)
{
   unsigned i;

   fprintf(f, "{\"schema_version\":%d,\"sm\":%u,\"unlowered_forms\":%u,"
              "\"forms\":[", DRY_JSON_SCHEMA_VERSION, sm, unlowered_forms(list));

   for (i = 0; i < list->nforms; i++) {
      const struct ptx_op_form *form = &list->forms[i];

      fprintf(f, "%s{\"name\":", i ? "," : "");
      json_string(f, form->name);
      fprintf(f, ",\"opcode\":");
      json_string(f, form->opcode);
      fprintf(f, ",\"count\":%u,\"first_line\":%u,\"lowered\":%s}",
              form->count, form->first_line,
              ptx_nir_op_lowered(form->opcode) ? "true" : "false");
   }

   fprintf(f, "]}\n");
}

int
dry_run(void *ctx, const struct ptx_module *m, unsigned sm, bool json)
{
   struct ptx_op_list *list = ptx_ops_collect(ctx, m);

   if (json)
      dry_write_json(stdout, sm, list);
   else
      dry_write_text(stdout, sm, list);

   /*
    * A write of the middle of a long report that failed (a full disk, a
    * closed pipe) leaves the error flag of the stream set and the report cut
    * short, while the last flush may succeed: both are asked.
    */
   if (fflush(stdout) != 0) {
      fprintf(stderr, "nvptx-compile: cannot write the report: %s\n",
              strerror(errno));
      return 1;
   }
   /* errno is not the cause here: the failing write was an earlier one. */
   if (ferror(stdout)) {
      fprintf(stderr, "nvptx-compile: cannot write the report: an earlier "
              "write to the standard output failed (check the free space, or "
              "that the reader of the pipe is still running)\n");
      return 1;
   }

   return 0;
}
