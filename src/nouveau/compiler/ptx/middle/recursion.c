/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/recursion.c: the NIR builder of libnvptx (CloudBSD fork): a function that calls itself.
 *
 * NIR has no call and NAK has no call instruction, so every call is inlined and there is no stack to recurse on.  A
 * recursion is still built when its depth is decided by what the program computes with constants: clang's
 * cn_ph_bitsi(n) calls cn_ph_bitsi(1), which does not call again.  The builder makes PTX_NIR_RECURSION_INSTANCES
 * copies one inside the other, each with the .param objects of its own as a call frame has (callgraph.c: the layout of
 * every function of a recursion is made once for each copy, and the formals of a copy are the objects of the copy that
 * called it); a call that would be one copy more is built as a MARK: a nanosleep whose time is a 64-bit number (the number
 * of the call in the module), then a trap.  The ISA's nanosleep takes a 32-bit time, so no instruction of a program is one.
 * After the constants are folded, a mark that is still reachable means the depth is not decided by constants (a recursion
 * on the input): the kernel is then refused with the function and the line of the call, never built to trap at run time.
 * When every mark is dead, the result is exactly that of the recursion.
 *
 * What is still not built: a function of a recursion that declares an object of memory of its own (.local, .shared,
 * .global, .const: the copies would share or duplicate it), and one that uses the address of a .param object or of a
 * parameter as a value (a pointer into a frame is not followed from one copy to another).
 */

#include "ptx_nir_insns.h"

/* The bits of the time of a mark: a 64-bit source, which the 32-bit nanosleep of the ISA never has. */
#define RECURSION_MARK_BITS 64

/* Does the function declare the name as a .param object (in any scope)? */
static bool
declares_param(const struct ptx_stmt *stmts, unsigned n, const char *name)
{
   for (unsigned i = 0; i < n; i++) {
      if (stmts[i].kind == PTX_STMT_DECL && stmts[i].u.decl.space == PTX_SPACE_PARAM && !strcmp(stmts[i].u.decl.name, name))
         return true;
      if (stmts[i].kind == PTX_STMT_SCOPE && declares_param(stmts[i].u.scope.stmts, stmts[i].u.scope.nstmts, name))
         return true;
   }
   return false;
}

static bool
is_formal(const struct ptx_func *f, const char *name)
{
   for (unsigned i = 0; i < f->nparams; i++) {
      if (!strcmp(f->params[i].name, name))
         return true;
   }
   for (unsigned i = 0; i < f->nret_params; i++) {
      if (!strcmp(f->ret_params[i].name, name))
         return true;
   }
   return false;
}

/* An operand that names a parameter or an object of a call: anything but the address of a ld.param or a st.param. */
static bool
param_as_value(const struct ptx_func *f, const struct ptx_insn *insn, bool is_access)
{
   for (unsigned i = 0; i < insn->noperands; i++) {
      const struct ptx_operand *op = &insn->operands[i];
      const struct ptx_operand *base = op->kind == PTX_OPERAND_ADDRESS ? op->base : op;

      if (op->kind == PTX_OPERAND_LIST || !base || base->kind != PTX_OPERAND_SYMBOL || !base->name)
         continue;
      if ((is_formal(f, base->name) || declares_param(f->stmts, f->nstmts, base->name)) &&
          !(is_access && op->kind == PTX_OPERAND_ADDRESS))
         return true;
   }
   return false;
}

static bool
stmts_safe(const struct ptx_func *f, const struct ptx_stmt *stmts, unsigned n, const char **why)
{
   for (unsigned i = 0; i < n; i++) {
      const struct ptx_insn *insn = &stmts[i].u.insn;
      bool is_access;

      if (stmts[i].kind == PTX_STMT_DECL && stmts[i].u.decl.space != PTX_SPACE_REG && stmts[i].u.decl.space != PTX_SPACE_PARAM) {
         *why = "declares an object of memory of its own";
         return false;
      }
      if (stmts[i].kind == PTX_STMT_SCOPE && !stmts_safe(f, stmts[i].u.scope.stmts, stmts[i].u.scope.nstmts, why))
         return false;
      if (stmts[i].kind != PTX_STMT_INSN)
         continue;
      is_access = (!strcmp(insn->opcode, "ld") || !strcmp(insn->opcode, "st")) && ptx_nir_has_modifier(insn, "param");
      if (param_as_value(f, insn, is_access)) {
         *why = "takes the address of a parameter or of an object of a call, or uses its name as a value";
         return false;
      }
   }
   return true;
}

/* May the function be built as copies of itself?  false, and why, when a copy could reach another's frame. */
bool
ptx_nir_recursion_safe(const struct ptx_func *f, const char **why)
{
   return stmts_safe(f, f->stmts, f->nstmts, why);
}

/* How many copies of the callee are being built already. */
unsigned
ptx_nir_active_instances(const struct ptx_nir_ctx *ctx, const struct ptx_func *callee)
{
   unsigned n = 0;

   for (unsigned i = 0; i < ctx->call_depth; i++)
      n += ctx->call_stack[i] == callee;
   return n;
}

/* The name of the function a call names: after the list of its results, when it has one. */
static const char *
callee_name(const struct ptx_insn *call)
{
   unsigned at = call->noperands && call->operands[0].kind == PTX_OPERAND_LIST ? 1 : 0;

   return at < call->noperands && call->operands[at].name ? call->operands[at].name : "?";
}

/* The calls of the module in the order of the text: the mark of a call is its number. */
struct call_walk {
   const struct ptx_insn *want;  /* the call whose number is asked, or NULL */
   unsigned number;              /* the number of the call asked for or found */
   unsigned count;               /* the calls seen so far */
   const struct ptx_func *func;  /* the function the call number is in */
   const struct ptx_insn *found;
   bool done;
};

static void
walk_calls(struct call_walk *w, const struct ptx_func *f, const struct ptx_stmt *stmts, unsigned n)
{
   for (unsigned i = 0; i < n && !w->done; i++) {
      if (stmts[i].kind == PTX_STMT_SCOPE)
         walk_calls(w, f, stmts[i].u.scope.stmts, stmts[i].u.scope.nstmts);
      if (stmts[i].kind != PTX_STMT_INSN || strcmp(stmts[i].u.insn.opcode, "call"))
         continue;
      if (w->want ? &stmts[i].u.insn == w->want : w->count == w->number) {
         w->found = &stmts[i].u.insn;
         w->func = f;
         w->number = w->count;
         w->done = true;
      }
      w->count++;
   }
}

static struct call_walk
walk_module_calls(const struct ptx_module *module, const struct ptx_insn *want, unsigned number)
{
   struct call_walk w = { .want = want, .number = number };

   for (unsigned i = 0; i < module->nfuncs && !w.done; i++)
      walk_calls(&w, &module->funcs[i], module->funcs[i].stmts, module->funcs[i].nstmts);
   return w;
}

/*
 * The call that would be one copy too many: a nanosleep of a 64-bit time, the number of the call in the module, and a trap, in
 * a block of their own, which the constants of the program should leave dead.  The block after it is the call's continuation,
 * which nothing reaches from here.
 */
bool
ptx_nir_lower_recursion_mark(struct ptx_nir_ctx *ctx, const struct ptx_insn *call)
{
   nir_block *loop = ptx_nir_new_block(ctx);
   unsigned number = walk_module_calls(ctx->module, call, 0).number;

   nir_goto(&ctx->b, loop);
   ctx->block = loop;
   ctx->b.cursor = nir_after_block(loop);
   nir_nanosleep_nv(&ctx->b, nir_imm_int64(&ctx->b, number));
   nir_trap_nv(&ctx->b);
   nir_goto(&ctx->b, loop);
   ctx->block = NULL;
   return true;
}

/*
 * Does nothing that the program computes at run time stand between the start of the kernel and the block?  The mark is a loop of
 * its own (the nanosleep, the trap and the jump back), which is skipped; a branch, or a loop that holds more, is a condition.
 */
static bool
unconditional(nir_block *block)
{
   nir_cf_node *node = &block->cf_node;

   while (node->parent->type != nir_cf_node_function) {
      nir_cf_node *parent = node->parent;

      if (parent->type == nir_cf_node_if)
         return false;
      if (parent->type == nir_cf_node_loop && exec_list_length(&nir_cf_node_as_loop(parent)->body) != 1)
         return false;
      node = parent;
   }
   return true;
}

/* Is a mark left in the shader (after the folding of the constants)?  The line and the functions of the first one. */
bool
ptx_nir_recursion_mark_left(nir_shader *shader, const struct ptx_module *module, struct ptx_nir_mark_left *left)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *i = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;

            if (i && i->intrinsic == nir_intrinsic_nanosleep_nv && i->src[0].ssa->bit_size == RECURSION_MARK_BITS) {
               struct call_walk w = walk_module_calls(module, NULL, nir_src_is_const(i->src[0]) ? nir_src_as_uint(i->src[0]) : 0);

               if (left && w.found) {
                  left->unconditional = unconditional(block);
                  left->line = w.found->line;
                  left->caller = w.func->name;
                  left->callee = callee_name(w.found);
               }
               return true;
            }
         }
      }
   }
   return false;
}
