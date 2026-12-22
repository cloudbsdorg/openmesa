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

   /*
    * CloudBSD fork: what the tracking of the space may trust.  The builder
    * lowers in the order of the text, and a join (a label, or a guarded
    * write) or a branch back can bring another value than the last one it
    * lowered.  spaces_set is the mask of the known spaces the register was
    * given; spaces_read is the mask of the ones an access read through it
    * after a label (a branch back may bring another one to that read);
    * ambiguous says that two known spaces were given across a join, and the
    * register then names no space.
    */
   unsigned spaces_set;
   unsigned spaces_read;
   bool ambiguous;
};

/* One object of the module: a shared or a local array. */
struct ptx_nir_symbol {
   uint64_t offset;
   uint64_t size;  /* the bytes the object takes */
   bool is_param;  /* a .param object of a call: it lives in local memory */
   enum ptx_nir_space space; /* the state space the object lives in */
   bool in_region;           /* a .global object: in the module data region */
   uint8_t *init;            /* a .local object with values: its bytes, once */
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
   unsigned read;    /* the mask of the spaces read after a label */
   bool ambiguous;   /* two known spaces were stored across a join */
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
};

/* The state of the build. */
struct ptx_nir_ctx {
   void *mem_ctx;
   nir_shader *shader;

   /* The kernel to build alone, or NULL to build every function. */
   const char *only_entry;
   struct ptx_diag diag;
   bool failed;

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

   /* The block the builder writes into, or NULL after a jump. */
   nir_block *block;

   /*
    * CloudBSD fork: the instruction being lowered carries a guard (@p), so
    * its effects run on some paths only.
    */
   bool guarded;

   /*
    * CloudBSD fork: the labels lowered so far (a join, and the target of a
    * branch back, for the tracking of the spaces of addresses) and the line
    * of the instruction being lowered (for the diagnostics of that tracking).
    */
   unsigned nlabels;
   unsigned line;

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

   /*
    * CloudBSD fork: the constant data of the module: the values of the
    * initialized .const and .global objects, in the order of their rooms in
    * the const arena.  The bytes of the arena that no object covers (the
    * padding of an alignment) are zero.  constdata.c fills them.
    */
   uint8_t *const_data;
   uint64_t const_cap;

   /* CloudBSD fork: the module data region: the .global objects. */
   struct ptx_nir_modvar *modvars;
   unsigned nmodvars;
   struct hash_table *modnames; /* the names of the .global and
                                * .const objects of the module */
   uint64_t init_bytes;         /* the bytes of values of those objects */
   struct ptx_nir_modvar *constvars; /* the .const objects */
   unsigned nconstvars;
   struct ptx_nir_arena region;
   unsigned region_align;
};

/*
 * The operands of a call: the return values, the function and the arguments
 * ("call.uni (retval0), f, (param0, param1);").
 */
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

/* The most functions that are inlined into one another. */
#define PTX_NIR_MAX_CALL_DEPTH 64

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

extern const char *const ptx_nir_space_names[PTX_NIR_NSPACES];

void
ptx_nir_fail(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...);

bool
ptx_nir_ty_of_ptx_type(enum ptx_type type, struct ptx_nir_ty *ty);

/*
 * The values of the initializer of a declaration as the bytes of its object,
 * little endian, size bytes of them at dst.  False, with a diagnostic, for an
 * initializer the builder cannot represent: it is refused, never zero filled
 * (constdata.c).
 */
bool
ptx_nir_encode_init(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                    unsigned line, uint8_t *dst, uint64_t size);

/* Grow the constant data of the module to cover the bytes of the arena. */
bool
ptx_nir_const_reserve(struct ptx_nir_ctx *ctx, unsigned line, uint64_t used);

/* The stores that initialize the .local objects of a function body. */
bool
ptx_nir_init_locals(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
                    unsigned nstmts);

bool
ptx_nir_ty_of_modifier(const char *mod, struct ptx_nir_ty *ty);

const struct glsl_type *
ptx_nir_glsl_type_of_access(const struct ptx_nir_ty *ty);

bool
ptx_nir_space_of_modifier(const char *mod, enum ptx_nir_space *space);

bool
ptx_nir_has_modifier(const struct ptx_insn *insn, const char *mod);

/*
 * CloudBSD fork: an instruction that has no .ftz form is refused when it
 * carries the modifier (a flush of the denormals this builder does not model).
 */
bool
ptx_nir_refuse_ftz(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/*
 * CloudBSD fork: the one place that refuses a bf16 or a packed half type on
 * an instruction that would read its bits as a half.  cvt, mul, mov, ld and st
 * take these types and do not call it; neg, setp and selp call it, and the
 * arithmetic (min, max, abs ...) is refused by its own check.
 */
bool
ptx_nir_refuse_packed_type(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                           const struct ptx_nir_ty *ty);

bool
ptx_nir_ty_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   struct ptx_nir_ty *ty);

void *
ptx_nir_hash_find(struct hash_table *ht, const char *key);

struct ptx_nir_reg *
ptx_nir_find_reg(struct ptx_nir_ctx *ctx, const char *name);

struct ptx_nir_scope *
ptx_nir_scope_create(struct ptx_nir_ctx *ctx, struct ptx_nir_scope *parent);

struct ptx_nir_symbol *
ptx_nir_scope_find(const struct ptx_nir_scope *scope, const char *name);

/* The object of a name in the call's aliases or in the scope, or NULL. */
const struct ptx_nir_symbol *
ptx_nir_find_symbol(struct ptx_nir_ctx *ctx, const char *name);

void
ptx_nir_remember_decl(struct ptx_nir_ctx *ctx, const char *name, unsigned line);

unsigned
ptx_nir_declared_line(struct ptx_nir_ctx *ctx, const char *name);

bool
ptx_nir_symbol_offset(struct ptx_nir_ctx *ctx, const char *name, uint64_t *offset);

nir_def *
ptx_nir_operand_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                      const struct ptx_nir_ty *ty, const struct ptx_insn *insn);

/*
 * The value of a predicate operand, with the ISA's '!' applied.
 */
nir_def *
ptx_nir_predicate_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                        const struct ptx_insn *insn);

/* The destination register of an instruction, or NULL with a diagnostic. */
struct ptx_nir_reg *
ptx_nir_dest_reg(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* Is a register a 32-bit integer register (not a predicate, not a float)? */
bool
ptx_nir_reg_is_int32(const struct ptx_nir_reg *reg);

nir_def *
ptx_nir_address_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                      const struct ptx_insn *insn);

nir_deref_instr *
ptx_nir_deref_of_address(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
                         nir_def *addr, const struct ptx_nir_ty *ty);

bool
ptx_nir_reg_ty(struct ptx_nir_ctx *ctx, const char *name, struct ptx_nir_ty *ty,
               unsigned line);

/*
 * CloudBSD fork: the state space of an operand, when the builder knows it: a
 * register whose value came from a cvta or an address, or an object of a
 * state space.  PTX_NIR_NSPACES when it does not know.
 */
enum ptx_nir_space
ptx_nir_operand_space(struct ptx_nir_ctx *ctx, const struct ptx_operand *op);

void
ptx_nir_set_reg_space(struct ptx_nir_ctx *ctx, const char *name,
                      enum ptx_nir_space space);

/* Forget the pointers spilled through the address based on a variable. */
void
ptx_nir_spill_forget(struct ptx_nir_ctx *ctx, const void *base);

bool
ptx_nir_store_to_reg(struct ptx_nir_ctx *ctx, const char *name, nir_def *value,
                     unsigned line);

nir_def *
ptx_nir_widen(struct ptx_nir_ctx *ctx, nir_def *value, const struct ptx_nir_ty *ty,
              unsigned bits);

bool
ptx_nir_check_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   unsigned noperands, bool has_dest);

bool
ptx_nir_refuse_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                         bool allow_sat);

bool
ptx_nir_lower_mov(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_neg(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_selp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_bfe(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_dot(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_rcp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

const struct ptx_nir_op *
ptx_nir_arith_of_name(const char *name);

const struct ptx_nir_op *
ptx_nir_op_of_name(const struct ptx_nir_op *ops, unsigned nops, const char *name);

bool
ptx_nir_lower_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    const struct ptx_nir_op *op);

bool
ptx_nir_lower_bitwise(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_setp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_cvt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

const struct ptx_nir_symbol *
ptx_nir_param_object(struct ptx_nir_ctx *ctx, const struct ptx_operand *base);

bool
ptx_nir_lower_mem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/*
 * The state space of an access: the modifier the instruction names, or the
 * space the address names.
 */
bool
ptx_nir_access_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                     const struct ptx_operand *addr_op, const char *verbs,
                     enum ptx_nir_space *space);

bool
ptx_nir_lower_ldmatrix(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_mma(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_kernel_workgroup(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
                         struct ptx_nir_wg *wg);

void
ptx_nir_emit_barrier(struct ptx_nir_ctx *ctx, mesa_scope exec, mesa_scope mem,
                     nir_memory_semantics semantics, nir_variable_mode modes);

bool
ptx_nir_scope_of_modifier(const char *mod, mesa_scope *scope, bool *is_sys);

bool
ptx_nir_lower_bar(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_fence(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_shfl(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_vote(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_redux(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_brx_idx(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_vsub4(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_vset4(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* The .branchtargets of a label, or NULL when it has none. */
const struct ptx_branchtargets *
ptx_nir_label_targets(struct ptx_nir_ctx *ctx, const char *name);

bool
ptx_nir_lower_atom(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

nir_block *
ptx_nir_new_block(struct ptx_nir_ctx *ctx);

nir_block *
ptx_nir_find_label(struct ptx_nir_ctx *ctx, const char *name);

bool
ptx_nir_lower_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_function_body(struct ptx_nir_ctx *ctx,
                            const struct ptx_nir_layout *layout);

bool
ptx_nir_lower_func(struct ptx_nir_ctx *ctx, const struct ptx_nir_layout *layout);

bool
ptx_nir_lower_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_decl_geometry(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                      unsigned line, const char *what, uint64_t *size,
                      unsigned *align);

bool
ptx_nir_layout_decl(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
                    struct ptx_nir_scope *scope);

bool
ptx_nir_layout_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
                    unsigned nstmts, struct ptx_nir_scope *scope);

bool
ptx_nir_layout_params(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout);

bool
ptx_nir_check_room(struct ptx_nir_ctx *ctx, const struct ptx_func *owner,
                   unsigned line);

int
ptx_nir_find_func(struct ptx_nir_ctx *ctx, const char *name);

bool
ptx_nir_parse_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   struct ptx_nir_call *call);

bool
ptx_nir_layout_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module);

#endif
