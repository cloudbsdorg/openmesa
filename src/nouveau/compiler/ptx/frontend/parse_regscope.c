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

/* The alias of a name inside the blocks that are open; prev is the alias it hides (NULL when it hides none), put back when the block closes. */
struct reg_alias {
   const char *name;
   const char *alias;
   const char *prev;
};

struct regscope {
   void *ctx;
   struct hash_table *seen;   /* every name declared so far in the function */
   struct hash_table *active; /* the name of a register to its alias in the blocks that are open */
   struct ptx_dyn open;       /* struct reg_alias, newest last; undone when a block closes */
   unsigned made;           /* the aliases made so far, for their numbers */
   bool failed;
};

static const char *
resolve(const struct regscope *rs, const char *name)
{
   const struct hash_entry *e;

   if (!name)
      return NULL;
   e = _mesa_hash_table_search(rs->active, name);
   return e ? (const char *)e->data : name;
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
   struct reg_alias entry = { name, alias, NULL };

   if (!name || !alias) {
      rs->failed = true;
      return;
   }
   entry.prev = resolve(rs, name) == name ? NULL : resolve(rs, name);
   if (!ptx_dyn_add(&rs->open, &entry) || !_mesa_hash_table_insert(rs->active, name, (void *)alias))
      rs->failed = true;
}

/* A block closes: the aliases it made go, and the ones they hid come back. */
static void
undo_aliases(struct regscope *rs, unsigned mark)
{
   const struct reg_alias *open = rs->open.data;

   for (unsigned i = rs->open.n; i-- > mark;) {
      struct hash_entry *e = _mesa_hash_table_search(rs->active, open[i].name);

      if (!e)
         continue;
      if (open[i].prev)
         e->data = (void *)open[i].prev;
      else
         _mesa_hash_table_remove(rs->active, e);
   }
   rs->open.n = mark;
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
   undo_aliases(rs, mark);
}

/*
 * Give the registers of a function names that are not declared twice.
 * Time: O(n) in the statements and the operands (an alias is found and
 * undone in a table) Space: O(d) in the names that are declared.  False when
 * memory ran out.
 */
bool
ptx_scope_registers(struct ptx_parser *p, struct ptx_func *f)
{
   struct regscope rs = { .ctx = p->ctx };

   rs.seen = _mesa_string_hash_table_create(p->ctx);
   rs.active = _mesa_string_hash_table_create(p->ctx);
   if (!rs.seen || !rs.active)
      return ptx_oom(p);
   ptx_dyn_init(&rs.open, p->ctx, sizeof(struct reg_alias));
   walk(&rs, f->stmts, f->nstmts);
   ralloc_free(rs.seen);
   ralloc_free(rs.active);
   ralloc_free(rs.open.data);
   if (rs.failed)
      return ptx_oom(p);
   return true;
}
