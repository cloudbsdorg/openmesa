/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/ops.c: the instruction forms a module uses (libnvptx, the PTX
 * front end of native CUDA).
 *
 * A dry run of the compiler reports the forms of a module: which
 * instruction forms it uses, and so which of them the builder has no
 * lowering for.  The walk is over the tree of the parser, so it needs no
 * build and cannot fail.
 */

#include "ptx.h"

#include "util/ralloc.h"

#include <string.h>

/* The name of a form: the opcode and its modifiers, joined with a dot. */
static char *
form_name(void *ctx, const struct ptx_insn *insn)
{
   size_t len = strlen(insn->opcode);
   char *name, *p;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++)
      len += 1 + strlen(insn->modifiers[i]);

   name = ralloc_size(ctx, len + 1);
   p = name;

   memcpy(p, insn->opcode, strlen(insn->opcode));
   p += strlen(insn->opcode);
   for (i = 0; i < insn->nmodifiers; i++) {
      *p++ = '.';
      memcpy(p, insn->modifiers[i], strlen(insn->modifiers[i]));
      p += strlen(insn->modifiers[i]);
   }
   *p = '\0';

   return name;
}

/* The form of an instruction, added to the list when it is a new one. */
static void
add_form(void *ctx, struct ptx_op_list *list, const struct ptx_insn *insn)
{
   struct ptx_op_form *form;
   char *name;
   unsigned i;

   name = form_name(ctx, insn);

   for (i = 0; i < list->nforms; i++) {
      if (!strcmp(list->forms[i].name, name)) {
         list->forms[i].count++;
         ralloc_free(name);
         return;
      }
   }

   list->forms = reralloc(ctx, list->forms, struct ptx_op_form,
                          list->nforms + 1);
   form = &list->forms[list->nforms++];
   form->name = name;
   form->opcode = insn->opcode;
   form->count = 1;
   form->first_line = insn->line;
}

/* The statements of a body, and the bodies nested in them. */
static void
collect_stmts(void *ctx, struct ptx_op_list *list, const struct ptx_stmt *stmts,
              unsigned nstmts)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_INSN:
         add_form(ctx, list, &stmt->u.insn);
         break;
      case PTX_STMT_SCOPE:
         collect_stmts(ctx, list, stmt->u.scope.stmts, stmt->u.scope.nstmts);
         break;
      case PTX_STMT_LABEL:
      case PTX_STMT_DECL:
         break;
      }
   }
}

struct ptx_op_list *
ptx_ops_collect(void *mem_ctx, const struct ptx_module *m)
{
   struct ptx_op_list *list = rzalloc(mem_ctx, struct ptx_op_list);
   unsigned i;

   for (i = 0; i < m->nfuncs; i++)
      collect_stmts(mem_ctx, list, m->funcs[i].stmts, m->funcs[i].nstmts);

   return list;
}
