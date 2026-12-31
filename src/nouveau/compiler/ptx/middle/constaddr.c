/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constaddr.c: the NIR builder of libnvptx (CloudBSD fork): what the
 * kind of an address allows (ptx_nir_kinds.h, constmark.c).
 *
 * An address of kind TABLE is an offset into constant buffer 1 and one of
 * kind PARAM an offset into constant buffer 0: an access through it reads that
 * buffer, whatever space the instruction names or leaves out (the builder
 * does not ask what space it guesses for such a register).  The instruction
 * may name no space, .global or .const for a TABLE and no space or .param for
 * a PARAM; it may only read.  MIXED, and a register no definition reaches, is
 * refused as an address, and a TABLE, PARAM or MIXED value is refused as a
 * stored value unless the store is to a local slot named directly.  One text
 * for each reason, and each names the instruction, the register and the line.
 */

#include "ptx_nir_private.h"

static bool
reads_memory(const struct ptx_insn *insn)
{
   return !strcmp(insn->opcode, "ld") || !strcmp(insn->opcode, "ldu") ||
          !strcmp(insn->opcode, "ldmatrix");
}

static bool
writes_memory(const struct ptx_insn *insn)
{
   return !strcmp(insn->opcode, "st") || !strcmp(insn->opcode, "red") ||
          !strcmp(insn->opcode, "atom");
}

/* The name of the base of an address operand, for a message. */
static const char *
base_name(const struct ptx_operand *addr)
{
   return addr->base && addr->base->name ? addr->base->name : "the address";
}

/* Is the symbol a .param object of a call (a slot that the caller and the callee name .param)? */
static bool
is_call_object(struct ptx_nir_ctx *ctx, const struct ptx_operand *sym)
{
   const struct ptx_nir_symbol *s = ptx_nir_find_symbol(ctx, sym->name);

   return s && s->is_param;
}

/* An access through the address of a shared or a local object: it may name its own space or none. */
static bool
check_own_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_operand *addr, bool shared)
{
   enum ptx_nir_space named = ptx_nir_named_space(insn);

   if (named == PTX_NIR_NSPACES || named == (shared ? PTX_NIR_SHARED : PTX_NIR_LOCAL))
      return true;

   ptx_nir_fail(ctx, insn->line, "the instruction %s names a state space "
                "that %s does not point into: it is the address of %s, which "
                "is accessed with %s", insn->opcode, base_name(addr),
                shared ? "a shared object" : "a local object",
                shared ? "no space or .shared" : "no space or .local");
   return false;
}

/*
 * An access through an address that is lost (MIXED) or may be any (UNKNOWN): refused,
 * unless the instruction says the space (.shared, .local): that is believed,
 * whatever the address was made of.
 */
static bool
check_lost(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           const struct ptx_operand *addr, bool unknown)
{
   enum ptx_nir_space named = ptx_nir_named_space(insn);

   if (named == PTX_NIR_SHARED || named == PTX_NIR_LOCAL)
      return true;
   if (unknown) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s reads or writes "
                   "through %s, a pointer read from memory in a program that "
                   "stores the address of a parameter, a shared or a local "
                   "object in memory: the pointer may be an address of any "
                   "of them, and the compiler does not know which memory it "
                   "points into", insn->opcode, base_name(addr));
      return false;
   }
   ptx_nir_fail(ctx, insn->line, "the instruction %s reads or writes "
                "through %s, an address that comes from a table or from a "
                "parameter of the kernel (or of a local object) that was "
                "changed on the way (a mask, a shift, a cvta to another "
                "space) or that two paths give differently, so it cannot "
                "be read as ordinary memory: read the table with ld, the "
                "parameter with ld.param, keep the address in one register "
                "and compute the offset separately, or pass the data "
                "instead of its address", insn->opcode, base_name(addr));
   return false;
}

/* An access through the address of a table or of a parameter: it reads the constant buffer, and only reads. */
static bool
check_const_buffer(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   const struct ptx_operand *addr, bool table)
{
   enum ptx_nir_space named = ptx_nir_named_space(insn);

   if (!reads_memory(insn)) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s writes through %s, "
                   "the address of %s, whose data is in a constant buffer of "
                   "the launch and cannot be changed: use an object without "
                   "an initializer, or copy the value into a writable buffer "
                   "first", insn->opcode, base_name(addr),
                   table ? "an initialized object" : "a parameter of the kernel");
      return false;
   }
   if (named == PTX_NIR_NSPACES || (table && (named == PTX_NIR_GLOBAL ||
                                              named == PTX_NIR_CONST)) ||
       (!table && named == PTX_NIR_PARAM))
      return true;

   ptx_nir_fail(ctx, insn->line, "the instruction %s names a state space "
                "that %s does not point into: it is the address of %s, which "
                "is read with %s", insn->opcode, base_name(addr),
                table ? "a table" : "a parameter of the kernel",
                table ? "no space, .global or .const" : "no space or .param");
   return false;
}

/*
 * The two addresses a selp chose from may be built as two accesses when each is a local or a shared address, or a pointer of no special
 * kind; not the address of a table or of a parameter (a constant buffer, read only), and not a value that was lost.  CloudBSD fork: for a
 * READ, one of the two may be the address of a table or of a parameter when the other is a pointer of no special kind ("p ? *p : field":
 * the copy through the pointer is a global load behind the predicate, the other reads the constant buffer); two constant-buffer addresses,
 * or one of them and a local or shared address, stay refused.
 */
static bool
split_sources_ok(struct ptx_nir_ctx *ctx, const struct ptx_nir_reg *reg, bool writes)
{
   enum ptx_nir_kind kinds[ARRAY_SIZE(reg->split_names)];
   unsigned read_only = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(reg->split_names); i++) {
      struct ptx_operand op = { .kind = PTX_OPERAND_REG, .name = reg->split_names[i] };

      kinds[i] = ptx_nir_operand_kval(ctx, &op).kind;
      read_only += kinds[i] == PTX_KIND_PARAM || kinds[i] == PTX_KIND_TABLE;
   }
   for (unsigned i = 0; i < ARRAY_SIZE(kinds); i++) {
      bool is_read_only = kinds[i] == PTX_KIND_PARAM || kinds[i] == PTX_KIND_TABLE;

      if (is_read_only && !writes && read_only == 1)
         continue;
      if (kinds[i] != PTX_KIND_NONE && kinds[i] != PTX_KIND_LOCAL && kinds[i] != PTX_KIND_LOCALX && kinds[i] != PTX_KIND_SHARED)
         return false;
   }
   /* the one constant-buffer address is paired with a pointer of no special kind alone */
   for (unsigned i = 0; read_only == 1 && i < ARRAY_SIZE(kinds); i++)
      if (kinds[i] != PTX_KIND_PARAM && kinds[i] != PTX_KIND_TABLE && kinds[i] != PTX_KIND_NONE)
         return false;
   return true;
}

/* CloudBSD fork: the result of a selp of two addresses is built as two accesses (splitaddr.c). */
static bool
is_split_address(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_operand *addr, const struct ptx_nir_kval *b)
{
   const struct ptx_nir_reg *reg;

   /* an access that names a space does not go through the split: .global of a local address is wrong */
   if (b->kind != PTX_KIND_MIXED || addr->base->kind != PTX_OPERAND_REG ||
       ptx_nir_named_space(insn) != PTX_NIR_NSPACES)
      return false;
   reg = ptx_nir_find_reg(ctx, addr->base->name);
   return reg && reg->split_ok && split_sources_ok(ctx, reg, writes_memory(insn));
}

/* An address of a shared or a local object, in a register or as a name: it may name its own space or none. */
static bool
names_own_space(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr,
                const struct ptx_nir_kval *b)
{
   bool shared = b->kind == PTX_KIND_SHARED, local = b->kind == PTX_KIND_LOCAL;

   if (addr->base->kind == PTX_OPERAND_REG)
      return shared || local || b->kind == PTX_KIND_LOCALX;
   return addr->base->kind == PTX_OPERAND_SYMBOL && !is_call_object(ctx, addr->base) &&
          (shared || local);
}

/* An access through an address: the refusals of the kind of its base. */
static bool
check_address(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const struct ptx_operand *addr)
{
   struct ptx_nir_kval b;

   if (!addr->base)
      return true;
   b = ptx_nir_operand_kval(ctx, addr->base);

   if (b.kind == PTX_KIND_UNSET && addr->base->kind == PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s reads or writes "
                   "through %s, whose value no instruction gives before "
                   "it is read (it is written only from itself, or not at "
                   "all): write it first", insn->opcode,
                   base_name(addr));
      return false;
   }
   if (is_split_address(ctx, insn, addr, &b))
      return true;
   if (b.kind == PTX_KIND_UNKNOWN || b.kind == PTX_KIND_MIXED)
      return check_lost(ctx, insn, addr, b.kind == PTX_KIND_UNKNOWN);
   if (names_own_space(ctx, addr, &b))
      return check_own_space(ctx, insn, addr, b.kind == PTX_KIND_SHARED);
   if (b.kind != PTX_KIND_TABLE && b.kind != PTX_KIND_PARAM)
      return true;

   return check_const_buffer(ctx, insn, addr, b.kind == PTX_KIND_TABLE);
}

/* A value stored: a TABLE, PARAM or MIXED one only to a local slot named directly. */
static bool
check_stored(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_operand *value, bool slot)
{
   struct ptx_nir_kval k = ptx_nir_operand_kval(ctx, value);
   unsigned i;

   if (value->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < value->nelems; i++) {
         if (!check_stored(ctx, insn, &value->elems[i], slot))
            return false;
      }
      return true;
   }
   /* a table's address is never allowed into memory, and a value that lost its address is lost for good: refused;
    * the address of a parameter, a shared or a local object may be stored (every later load is then UNKNOWN) */
   if ((k.kind != PTX_KIND_TABLE && k.kind != PTX_KIND_MIXED) || slot)
      return true;

   ptx_nir_fail(ctx, insn->line, "the instruction %s stores %s, which may "
                "hold the address of a table or of a parameter of the "
                "kernel: it is followed only into a local slot named "
                "directly, and not into global, shared or call memory, not "
                "as a parameter or a return value of a function, and not "
                "through a pointer", insn->opcode,
                value->name ? value->name : "the value");
   return false;
}

/* The checks of one instruction. */
static bool
check_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct ptx_nir_symbol *obj;
   int64_t off;
   unsigned i;
   bool slot = false;

   /* CloudBSD fork: cp.async names both of its spaces and checks its addresses itself (cpasync.c) */
   if (ptx_nir_is_op(insn, "cp"))
      return true;

   for (i = 0; i < insn->noperands; i++) {
      const struct ptx_operand *op = &insn->operands[i];

      if (op->kind != PTX_OPERAND_ADDRESS)
         continue;
      if (!check_address(ctx, insn, op))
         return false;
      /* only a plain store (not atom or red) goes to a slot of a local object */
      if (i == 0 && !strcmp(insn->opcode, "st"))
         slot = ptx_nir_direct_slot(ctx, op, &off, &obj) &&
                (ptx_nir_named_space(insn) == PTX_NIR_NSPACES ||
                 ptx_nir_named_space(insn) == PTX_NIR_LOCAL ||
                 ptx_nir_named_space(insn) == PTX_NIR_PARAM);
   }

   if (writes_memory(insn)) {
      for (i = 1; i < insn->noperands; i++) {
         if (!check_stored(ctx, insn, &insn->operands[i], slot))
            return false;
      }
   }
   return true;
}

/* Refuse every instruction of the function that the kinds do not allow. */
bool
ptx_nir_check_kinds(struct ptx_nir_ctx *ctx, const struct ptx_stmt *const *stmts,
                    const struct ptx_nir_scope *const *scopes, unsigned nstmts)
{
   const struct ptx_nir_scope *scope = ctx->scope;
   unsigned i;
   bool ok = true;

   if (ctx->escape_line) {
      ptx_nir_fail(ctx, ctx->escape_line, "the address of a local object is "
                   "used here as a value, not only as the base of an access, "
                   "in a function that keeps the address of a table or of a "
                   "parameter of the kernel in a local slot: a pointer made "
                   "from it could read or write that slot and is not followed; "
                   "read the table with ld, or use the object only as the "
                   "base of its accesses");
      return false;
   }

   for (i = 0; ok && i < nstmts; i++) {
      if (stmts[i]->kind != PTX_STMT_INSN)
         continue;
      ctx->scope = scopes[i];
      ok = check_insn(ctx, &stmts[i]->u.insn);
   }

   ctx->scope = scope;
   return ok;
}

/*
 * The lowering of an access: when the base is a register of kind TABLE or
 * PARAM the access reads that buffer, whatever space the front end tracked.
 */
bool
ptx_nir_kind_space(struct ptx_nir_ctx *ctx, const struct ptx_operand *base,
                   enum ptx_nir_space *space)
{
   struct ptx_nir_kval k;

   if (!base || base->kind != PTX_OPERAND_REG)
      return false;
   k = ptx_nir_operand_kval(ctx, base);
   if (k.kind == PTX_KIND_TABLE)
      *space = PTX_NIR_CONST;
   else if (k.kind == PTX_KIND_PARAM)
      *space = PTX_NIR_PARAM;
   else if (k.kind == PTX_KIND_SHARED)
      *space = PTX_NIR_SHARED;
   else if (k.kind == PTX_KIND_LOCAL || k.kind == PTX_KIND_LOCALX)
      *space = PTX_NIR_LOCAL;
   else
      return false;
   return true;
}
