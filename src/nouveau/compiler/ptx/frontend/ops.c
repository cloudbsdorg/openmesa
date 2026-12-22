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

#include "util/hash_table.h"
#include "util/ralloc.h"

#include <stdint.h>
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

/*
 * The list being built.  The forms are found by name in a hash table (the
 * value is the index of the form plus one, as the array moves when it grows)
 * and the array grows by doubling, so a module of N distinct forms costs N
 * lookups and log N copies, not N*N/2 compares and N copies.
 */
struct collector {
   void *mem_ctx;
   struct ptx_op_list *list;
   unsigned capacity;          /* the forms the array has room for */
   struct hash_table *by_name; /* name -> index + 1 */
};

/* The first size of the array of forms. */
#define PTX_OPS_FIRST_CAPACITY 16

/* The form of an instruction, added to the list when it is a new one. */
static void
add_form(struct collector *c, const struct ptx_insn *insn)
{
   struct ptx_op_list *list = c->list;
   struct ptx_op_form *form;
   struct hash_entry *entry;
   char *name = form_name(c->mem_ctx, insn);

   entry = _mesa_hash_table_search(c->by_name, name);
   if (entry) {
      list->forms[(uintptr_t)entry->data - 1].count++;
      ralloc_free(name);
      return;
   }

   if (list->nforms == c->capacity) {
      c->capacity = c->capacity ? c->capacity * 2 : PTX_OPS_FIRST_CAPACITY;
      list->forms = reralloc(c->mem_ctx, list->forms, struct ptx_op_form,
                             c->capacity);
   }
   form = &list->forms[list->nforms++];
   form->name = name;
   form->opcode = insn->opcode;
   form->count = 1;
   form->first_line = insn->line;
   _mesa_hash_table_insert(c->by_name, name,
                           (void *)(uintptr_t)list->nforms);
}

/* The statements of a body, and the bodies nested in them. */
static void
collect_stmts(struct collector *c, const struct ptx_stmt *stmts,
              unsigned nstmts)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_INSN:
         add_form(c, &stmt->u.insn);
         break;
      case PTX_STMT_SCOPE:
         collect_stmts(c, stmt->u.scope.stmts, stmt->u.scope.nstmts);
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
   struct collector c = { .mem_ctx = mem_ctx, .list = list };
   unsigned i;

   c.by_name = _mesa_string_hash_table_create(mem_ctx);
   for (i = 0; i < m->nfuncs; i++)
      collect_stmts(&c, m->funcs[i].stmts, m->funcs[i].nstmts);

   return list;
}
