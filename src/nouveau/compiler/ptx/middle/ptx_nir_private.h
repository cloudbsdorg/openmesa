/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir_private.h: what the files of the NIR builder (middle/) share.
 * The design of the builder is in build.c.
 */

#ifndef PTX_NIR_PRIVATE_H
#define PTX_NIR_PRIVATE_H

#include "ptx_nir.h"
#include "ptx_nir_kinds.h"
#include "ptx_nir_modrelocs.h"

#include "nir_builder.h"
#include "util/hash_table.h"
#include "util/u_math.h"
#include "util/u_string.h"

#include <limits.h>
#include <stdarg.h>
#include <string.h>

/* The state spaces of the module, one arena each. */
enum ptx_nir_space {
   PTX_NIR_PARAM,
   PTX_NIR_GLOBAL,
   PTX_NIR_SHARED,
   PTX_NIR_LOCAL,
   PTX_NIR_CONST,
   PTX_NIR_NSPACES,
};

/*
 * The largest space the builder lays out.  The size of a space is the
 * length of the array of the variable that holds it, and NIR keeps that
 * length in a signed int: a space of more than INT_MAX bytes cannot be
 * described, and the compiler must refuse it rather than build a variable
 * of a negative length.
 */
#define PTX_NIR_MAX_SPACE_BYTES INT_MAX

/* One state space: the variable that holds it and its layout. */
struct ptx_nir_arena {
   nir_variable_mode mode;
   nir_variable *var;
   uint64_t used; /* the bytes that are taken */
};

/* The type of a value: its width and what it holds. */
struct ptx_nir_ty {
   unsigned bits;
   bool is_float;
   bool is_signed;
   enum ptx_type type; /* the type the name of the type gave */
};

struct ptx_nir_reg;

/* What a selp of two addresses chose from, while it is true (splitaddr.c). */
struct ptx_nir_split {
   bool valid;
   struct ptx_operand pred;
   const char *a_name, *b_name;
   struct ptx_nir_reg *a, *b, *p;
   unsigned writes_a, writes_b, writes_pred, writes_dst;
};

/* One register of the function being built. */
struct ptx_nir_reg {
   nir_variable *var;
   struct ptx_nir_ty ty;
   enum ptx_type type; /* the type the declaration named */

   /*
    * CloudBSD fork: the state space the value in the register names, when the
    * builder knows it (a cvta, an address plus an offset, a pointer loaded
    * from the kernel's parameters), or PTX_NIR_NSPACES when it does not.
    * Every ordinary write clears it; only the instructions that keep an
    * address set it.
    */
   enum ptx_nir_space space;

   /* The ways into a label gave the register two spaces: it has none. */
   bool space_conflict;

   /* The index of the register in the bit sets of the liveness (live.c). */
   unsigned live_index;

   /* Some access, store, call or atomic of the function uses its value as an address (addruse.c). */
   bool address_used;

   /* Every definition is a selp of two 64-bit registers (splitaddr.c), the count of the writes, and the record. */
   bool split_ok, split_seen, split_bad;
   const char *split_names[2]; /* the registers the one selp chose from */
   unsigned writes;
   struct ptx_nir_split split;

   /*
    * A label the register is not live at forgot it (joins.c): nothing is
    * known of its space, and an instruction that reads it before a write is
    * refused.  The space and the conflict it had are kept for a label that
    * only a jump back reaches, which takes the state of the code above it: a
    * register that is live again there takes what it had before.  A write
    * clears all of it.
    */
   bool forgotten;
   enum ptx_nir_space carry_space;
   bool carry_conflict;

   /*
    * The kind of the register for the whole function (ptx_nir_kinds.h,
    * constmark.c): from all its definitions, and whether one of them is not
    * under a guard.
    */
   struct ptx_nir_kval kval;
   bool unguarded_def;
};

/* One object of the module: a shared or a local array. */
struct ptx_nir_symbol {
   uint64_t offset;
   uint64_t size;  /* the bytes the object takes */
   bool is_param;  /* a .param object of a call: it lives in local memory */
   enum ptx_nir_space space; /* the state space the object lives in */
   /*
    * CloudBSD fork: a .param object that every access loads or stores whole (a scalar of a call) is a NIR variable and
    * not local memory, so that the arguments of a call are values the constants can follow.  The layout decides it from
    * all the accesses (paramscalar.c); `scalar` says the decision, `var` is made at the first access.
    */
   struct nir_variable *var;
   bool scalar;
   bool in_region;           /* a .global object: in the module data region */
};

/*
 * CloudBSD fork: a pointer spilled to the local memory.  The builder
 * remembers the space of the value stored at an address of the local memory,
 * so that a pointer loaded back keeps the space it names.
 */
struct ptx_nir_spill {
   const void *base; /* the variable or object the address is based on */
   uint64_t offset;
   unsigned bytes;   /* the width of the value stored */
   enum ptx_nir_space space; /* the space the value names, or NSPACES */
   bool conflict;    /* the ways into the code gave it two spaces (joins.c) */
};

/* A copy of the map of the spilled values at a point of the control flow. */
struct ptx_nir_spill_set {
   struct ptx_nir_spill *v;
   unsigned n;
   bool set; /* a way has been recorded */
};

/*
 * A scope of objects: the objects a module or a block of a function
 * declares.  A name is found in the scope that declares it or in the ones
 * around it, so two blocks side by side may declare the same name.
 */
struct ptx_nir_scope {
   struct ptx_nir_scope *parent;
   struct hash_table *symbols; /* the name of an object to where it lives */
};

/*
 * The parameters and the objects of one function of the module.  They are
 * private to the function: another function may use the same names, and its
 * parameters start at offset zero of the parameter space.
 */
struct ptx_nir_layout {
   const struct ptx_func *func;
   struct hash_table *params;  /* the name of a parameter to its offset */
   struct ptx_nir_scope *scope; /* the objects of the body of the function */

   /*
    * CloudBSD fork: the parameters and the return values of a plain
    * function, as objects of local memory (the name to its symbol).  A call
    * replaces them with the objects of the caller.
    */
   struct hash_table *formals;

   /*
    * CloudBSD fork: the blocks of the function (the statement of a block to its scope), and, for a function that is part of
    * a recursion, the layouts of its copies: a copy is a call that is nested in a call of the same function, and it has
    * objects of its own, as a call frame has (callgraph.c).  copies[k] is the layout of the call that has k + 1 calls of the
    * function above it.
    */
   struct hash_table *scope_of;
   struct ptx_nir_layout **copies;
   unsigned ncopies;
};

/* The most functions that are inlined into one another. */
#define PTX_NIR_MAX_CALL_DEPTH 64

/* The state of the build. */
struct ptx_nir_ctx {
   void *mem_ctx;
   nir_shader *shader;

   const char *only_entry;        /* the kernel to build alone, or NULL to build every function */
   bool names_open;               /* an initializer names something: the names the kernel mentions are not determined (shared_refs.c) */
   struct hash_table *used_names; /* the names that kernel and its callees mention (shared_refs.c); NULL when built whole */
   struct ptx_diag diag;
   bool failed;
   /* A slot of a local object of the function holds the address of constant data (constmark.c). */
   bool kinded_slot;
   bool kunit_active;       /* the unit uses a table, a parameter, a shared or a local address (constunit.c) */
   bool light_regs;         /* declare registers without NIR variables (the analysis) */
   struct ptx_nir_kunit *kunit;
   unsigned escape_line; /* the line of the first use of a local object's address as a value, or 0 */

   /* The arenas, one per state space. */
   struct ptx_nir_arena arenas[PTX_NIR_NSPACES];

   /* The objects of the module scope. */
   struct ptx_nir_scope *symbols;

   /* The scope of every block of a function: the statement to its scope. */
   struct hash_table *scope_of;

   /*
    * CloudBSD fork: the line of the declaration of every name of the
    * module: the name to the line of its first declaration.  A name that is
    * used where it is not in scope is declared somewhere else, and this
    * table says where, so that the diagnostic can name it.
    */
   struct hash_table *declared;

   /*
    * CloudBSD fork: the index of every function of the module: the name to
    * its index.  The walk of the calls looks the callees up in it.
    */
   struct hash_table *funcs_by_name;

   /* The scope of the statement being built. */
   const struct ptx_nir_scope *scope;

   /* The layouts of the functions of the module. */
   struct ptx_nir_layout *layouts;
   unsigned nlayouts;
   bool *recursive; /* for each function of the module: it is part of a recursion (callgraph.c) */

   /* The function being built. */
   const struct ptx_nir_layout *layout;
   nir_function_impl *impl;
   nir_builder b;

   /* The registers of the function: the name of a register to its variable. */
   struct hash_table *regs;

   /* The labels of the function: the name of a label to its block. */
   struct hash_table *labels;

   /* The .branchtargets of a label: the name to its target list. */
   struct hash_table *label_targets;

   /* The spaces of the registers at the labels (joins.c). */
   struct hash_table *label_spaces;

   /* The live registers at the labels of the function: the label to its block (live.c). */
   struct hash_table *live;

   /* The block the builder writes into, or NULL after a jump. */
   nir_block *block;

   /*
    * CloudBSD fork: calls are inlined.  The kernel that is built, the module
    * it is in, what the parameter names of the function being built stand
    * for (a hash table of ptx_nir_symbol), where a ret of an inlined
    * function goes, and how deep the inlining is.
    */
   const struct ptx_module *module;
   const struct ptx_func *root;
   struct hash_table *aliases;
   nir_block *ret_block;
   unsigned call_depth;
   /* The functions being inlined, outermost first (call_depth of them): how deep a recursion is. */
   const struct ptx_func *call_stack[PTX_NIR_MAX_CALL_DEPTH];

   /*
    * CloudBSD fork: the "extern .shared" arrays, whose size is set at launch.
    * They all start at the end of the static shared memory, padded to the
    * largest alignment of them (ptx_launch.h).
    */
   struct ptx_nir_symbol **dyn;
   unsigned ndyn;
   unsigned dyn_align;
   struct ptx_nir_out *out;

   /*
    * CloudBSD fork: the pointers spilled to the local memory, so that a
    * generic address loaded back from the stack keeps its state space.
    */
   struct ptx_nir_spill *spills;
   unsigned nspills;

   /* Counts the changes of the map above, to see that a guarded instruction made none. */
   unsigned spill_gen;

   /* The map of the spilled values at the rets of an inlined function. */
   struct ptx_nir_spill_set ret_spills;

   /* CloudBSD fork: the constant data of the module: the values of the initialized
    * .const objects, in the order of their rooms in the const arena (zero between
    * them); constdata.c fills them. */
   uint8_t *const_data;
   uint64_t const_cap;
   /* CloudBSD fork: the module data region: the .global objects. */
   struct ptx_nir_modvar *modvars;
   unsigned nmodvars;
   uint64_t init_bytes; /* the bytes of values that the objects carry */
   /* the addresses in the values of .global objects (modrelocs.c) */
   struct ptx_nir_reloc *relocs;
   unsigned nrelocs;
   struct ptx_nir_modreloc *modrelocs;
   struct hash_table *modnames; /* the names of the objects of the region */
   struct ptx_nir_arena region;
   unsigned region_align;
};

/*
 * The operands of a call: the return values, the function and the arguments
 * ("call.uni (retval0), f, (param0, param1);").
 */
/* The statements of a function without its blocks, with the scope of each (body.c). */
struct ptx_nir_flat {
   const struct ptx_stmt **stmts;
   const struct ptx_nir_scope **scopes; /* the scope of each statement */
   unsigned nstmts;
};

struct ptx_nir_call {
   const struct ptx_operand *rets; /* a list, or NULL */
   const struct ptx_operand *args; /* a list, or NULL */
   const char *callee;
};

/*
 * An operation of the module (tables: ptx_nir_ariths in arith.c, ptx_nir_cmps
 * in bitwise.c): the NIR operation for two floats, two signed and two
 * unsigned integers.  An operation of zero is one the form does not have (rem
 * has no float form).  swap puts the operands the other way round (NIR has no
 * less-or-equal); has_hi (mul, mad) has a .hi form that keeps the high half
 * of the product.
 */
struct ptx_nir_op {
   const char *name;
   nir_op float_op;
   nir_op signed_op;
   nir_op unsigned_op;
   bool swap;
   bool is_mad;
   bool has_hi;
   bool models_ftz; /* the float form flushes the denormals itself */
};

/* How a kernel names its work group size. */
enum ptx_nir_wg_kind {
   WG_NONE,  /* neither .reqntid nor .maxntid: the size is set at launch */
   WG_BOUND, /* .maxntid alone: an upper bound, the size is set at launch */
   WG_EXACT, /* .reqntid: the size */
};

/* One kernel's work group size: how it is named and the three components. */
struct ptx_nir_wg {
   enum ptx_nir_wg_kind kind;
   unsigned size[3];
};

/* How the builder lowers an opcode: by a lowering of its own, by the end of
 * a function, or by the arithmetic table. */
enum ptx_nir_lowering_kind {
   PTX_NIR_LOWERING_INSN,
   PTX_NIR_LOWERING_RET,
   PTX_NIR_LOWERING_ARITH,
};

/* The lowering of one opcode. */
struct ptx_nir_lowering {
   enum ptx_nir_lowering_kind kind;
   bool (*insn)(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);
   const struct ptx_nir_op *arith;
};

/*
 * The lowering of an opcode, or false when the builder has none.  This is
 * the one place that knows which opcode the builder lowers and how: the
 * build and the dry run both ask it.
 */
bool
ptx_nir_find_lowering(const char *opcode, struct ptx_nir_lowering *out);

#include "ptx_nir_helpers.h"
#include "ptx_nir_joins.h"

#endif
