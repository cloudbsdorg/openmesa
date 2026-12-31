/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_regscope.c: the registers of a function by block.
 *
 * PTX scopes a register by the block that declares it: an inner block may
 * declare a name again, and the name means the inner register inside it and
 * the outer one after it.  The builder keeps the registers of a function by
 * name in one table, so two declarations of one name, nested or side by
 * side, would be one register: an inner block would overwrite the value of
 * an outer register of the same name, and blocks side by side would take
 * the type of the last one.  This pass gives every declaration of a name
 * that was already declared in the function a name of its own ("%x$2") and
 * renames the uses inside its block, so that the builder never sees a name
 * twice.  A name that is declared once keeps its name.
 *
 * CloudBSD fork.
 */

#include "ptx_parse_private.h"

#include "util/hash_table.h"

/* The alias of a name inside the blocks that are open. */
struct reg_alias {
   const char *name;
   const char *alias;
};

struct regscope {
   void *ctx;
   struct hash_table *seen; /* every name declared so far in the function */
   struct ptx_dyn open;     /* struct reg_alias, newest last; cut when a block closes */
   unsigned made;           /* the aliases made so far, for their numbers */
   bool failed;
};

static const char *
resolve(const struct regscope *rs, const char *name)
{
   const struct reg_alias *open = rs->open.data;

   if (!name)
      return NULL;
   for (unsigned i = rs->open.n; i-- > 0;) {
      if (!strcmp(open[i].name, name))
         return open[i].alias;
   }
   return name;
}

static void
rename_operand(const struct regscope *rs, struct ptx_operand *op)
{
   if (op->kind == PTX_OPERAND_REG || op->kind == PTX_OPERAND_SYMBOL)
      op->name = resolve(rs, op->name);
   op->name2 = resolve(rs, op->name2);
   if (op->base)
      rename_operand(rs, op->base);
   for (unsigned i = 0; i < op->nelems; i++)
      rename_operand(rs, &op->elems[i]);
}

static void
rename_insn(const struct regscope *rs, struct ptx_insn *insn)
{
   insn->guard = resolve(rs, insn->guard);
   for (unsigned i = 0; i < insn->noperands; i++)
      rename_operand(rs, &insn->operands[i]);
}

/* The alias of one name for the blocks that are open. */
static void
push_alias(struct regscope *rs, const char *name, const char *alias)
{
   struct reg_alias entry = { name, alias };

   if (!name || !alias || !ptx_dyn_add(&rs->open, &entry))
      rs->failed = true;
}

/* The name of the element i of a declaration, as the builder makes it. */
static const char *
element_name(struct regscope *rs, const char *base, bool family, unsigned i)
{
   return family ? ralloc_asprintf(rs->ctx, "%s%u", base, i) : base;
}

/* Remember a name as declared in the function; a name that is already there stays.  An allocation that failed fails the pass. */
static void
note_seen(struct regscope *rs, const char *name)
{
   if (!name || (!_mesa_hash_table_search(rs->seen, name) && !_mesa_hash_table_insert(rs->seen, name, (void *)name)))
      rs->failed = true;
}

/* Does the function have a register of one of these names? */
static bool
any_seen(struct regscope *rs, const char *base, bool family, unsigned count)
{
   for (unsigned i = 0; i < count && !rs->failed; i++) {
      const char *name = element_name(rs, base, family, i);

      if (!name)
         rs->failed = true;
      else if (_mesa_hash_table_search(rs->seen, name))
         return true;
   }
   return false;
}

/*
 * A name for a declaration that no register of the function has: "%x$2" for a
 * register, "%r$3_" for the family %r<n> (its elements are "%r$3_0", ...).  A
 * '$' may stand in a PTX name, so the name may meet one of the module's
 * own: the numbers go on until none of the new names is taken.  NULL when
 * memory ran out.
 */
static const char *
new_alias_base(struct regscope *rs, const char *name, bool family, unsigned count)
{
   for (;;) {
      const char *base = ralloc_asprintf(rs->ctx, family ? "%s$%u_" : "%s$%u", name, ++rs->made);

      if (!base) {
         rs->failed = true;
         return NULL;
      }
      if (!any_seen(rs, base, family, count))
         return rs->failed ? NULL : base;
      if (rs->failed)
         return NULL;
   }
}

/*
 * One register declaration.  When one of its names was declared before in
 * the function, the whole declaration gets a new name, and the old names mean
 * the new ones until the block closes.  Every name the declaration has in the
 * source is remembered either way, so that a later declaration of one of its
 * elements (a scalar %r2 inside the family %r<3>) is a second declaration.
 */
static void
declare_register(struct regscope *rs, struct ptx_decl *d)
{
   bool family = d->param_count != 0;
   unsigned count = family ? d->param_count : 1;
   bool again = any_seen(rs, d->name, family, count);
   const char *alias_base = NULL;

   if (again)
      alias_base = new_alias_base(rs, d->name, family, count);
   for (unsigned i = 0; i < count && !rs->failed; i++) {
      const char *name = element_name(rs, d->name, family, i);
      const char *alias = alias_base ? element_name(rs, alias_base, family, i) : NULL;

      note_seen(rs, name);
      if (alias_base) {
         push_alias(rs, name, alias);
         note_seen(rs, alias);
      }
   }
   if (alias_base && !rs->failed)
      d->name = alias_base;
}

static void
walk(struct regscope *rs, struct ptx_stmt *stmts, unsigned n)
{
   unsigned mark = rs->open.n;

   for (unsigned i = 0; i < n && !rs->failed; i++) {
      struct ptx_stmt *s = &stmts[i];

      if (s->kind == PTX_STMT_DECL && s->u.decl.space == PTX_SPACE_REG && s->u.decl.name)
         declare_register(rs, &s->u.decl);
      else if (s->kind == PTX_STMT_INSN)
         rename_insn(rs, &s->u.insn);
      else if (s->kind == PTX_STMT_SCOPE)
         walk(rs, s->u.scope.stmts, s->u.scope.nstmts);
   }
   rs->open.n = mark;
}

/*
 * Give the registers of a function names that are not declared twice.
 * Time: O(n) in the statements and the operands Space: O(r) in the
 * registers that are declared again.  False when memory ran out.
 */
bool
ptx_scope_registers(struct ptx_parser *p, struct ptx_func *f)
{
   struct regscope rs = { .ctx = p->ctx };

   rs.seen = _mesa_string_hash_table_create(p->ctx);
   if (!rs.seen)
      return ptx_oom(p);
   ptx_dyn_init(&rs.open, p->ctx, sizeof(struct reg_alias));
   walk(&rs, f->stmts, f->nstmts);
   ralloc_free(rs.seen);
   ralloc_free(rs.open.data);
   if (rs.failed)
      return ptx_oom(p);
   return true;
}
