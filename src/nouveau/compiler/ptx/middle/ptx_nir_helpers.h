/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir_helpers.h: the functions the files of the NIR builder (middle/)
 * share: the diagnostics, the layout, the operands and the registers.  The
 * types are in ptx_nir_private.h, which includes this file after them.
 */

#ifndef PTX_NIR_HELPERS_H
#define PTX_NIR_HELPERS_H

extern const char *const ptx_nir_space_names[PTX_NIR_NSPACES];

void
ptx_nir_fail(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...);

/* The same for a fault of the compiler itself: nvptx-compile exits 3, not 1. */
void
ptx_nir_fail_internal(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...);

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

/* The size of a .local object with an initializer is bounded: false, with a diagnostic, over it. */
bool
ptx_nir_check_local_init_size(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                              unsigned line, uint64_t size);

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

/* The first target of the thread block cluster (the PTX ISA: sm_90). */
#define PTX_NIR_SM_CLUSTER 90

/* The pair "d|p" of the destination, when there is one, names two registers. */
bool
ptx_nir_check_pair(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* The instruction has no .ftz form: it names one, and is refused. */
bool
ptx_nir_refuse_ftz(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* A form of the table of middle/forms.c needs its first target. */
bool
ptx_nir_require_isa_form(struct ptx_nir_ctx *ctx, unsigned line,
                     enum ptx_nir_isa_form form);

/* The first target of nanosleep (the PTX ISA: sm_70). */
#define PTX_NIR_SM_NANOSLEEP 70

/*
 * The state space of the registers at a join of the control flow: a jump
 * to a label records what the builder knows, and the label takes what the
 * ways into it agree on (middle/joins.c).  False and a diagnostic when a
 * jump back to a label changes a space the code after it relied on.
 */
bool
ptx_nir_note_jump(struct ptx_nir_ctx *ctx, const char *label, unsigned line);

void
ptx_nir_enter_label(struct ptx_nir_ctx *ctx, const char *label, bool falls_in);

/* An address register in conflict at a join: a copy of it is in conflict too. */
bool
ptx_nir_operand_conflicts(struct ptx_nir_ctx *ctx, const struct ptx_operand *op);

void
ptx_nir_set_reg_conflict(struct ptx_nir_ctx *ctx, const char *name);

/* A feature of the ISA that needs a target of at least sm_MIN_SM. */
bool
ptx_nir_require_sm(struct ptx_nir_ctx *ctx, unsigned line, unsigned min_sm,
                   const char *what);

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
 * CloudBSD fork: the kinds of the registers (ptx_nir_kinds.h): found for a
 * function (false when it uses no table and no parameter as an address),
 * checked (false and a diagnostic when an instruction is refused), the kind of
 * an operand, whether an address names a local object directly, and the space
 * an access through a TABLE or PARAM register reads.
 */
bool
ptx_nir_find_kinds(struct ptx_nir_ctx *ctx, const struct ptx_stmt *const *stmts,
                   const struct ptx_nir_scope *const *scopes, unsigned nstmts);

void
ptx_nir_install_kinds(struct ptx_nir_ctx *ctx);


bool
ptx_nir_declare_light(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
                      const struct ptx_nir_layout *layout, struct ptx_nir_flat *flat);

bool
ptx_nir_check_kinds(struct ptx_nir_ctx *ctx, const struct ptx_stmt *const *stmts,
                    const struct ptx_nir_scope *const *scopes, unsigned nstmts);

struct ptx_nir_kval
ptx_nir_operand_kval(struct ptx_nir_ctx *ctx, const struct ptx_operand *op);

bool
ptx_nir_kind_is_constdata(enum ptx_nir_kind kind);

bool
ptx_nir_direct_slot(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr,
                    int64_t *offset, const struct ptx_nir_symbol **obj);

bool
ptx_nir_insn_names_space(const struct ptx_insn *insn, enum ptx_nir_space want);

/* The state space the last space modifier of the instruction names, or PTX_NIR_NSPACES. */
enum ptx_nir_space
ptx_nir_named_space(const struct ptx_insn *insn);

bool
ptx_nir_kind_space(struct ptx_nir_ctx *ctx, const struct ptx_operand *base,
                   enum ptx_nir_space *space);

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

/* The same, but the integer rounding modifiers (.rni, .rmi, .rpi) may pass: cvt. */
bool
ptx_nir_refuse_modifiers_but(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                             bool allow_sat, bool allow_integer_rounding);

/* min and max of three f32 values (middle/minmax3.c). */
bool
ptx_nir_lower_minmax3(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_lower_cvt_pack(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* cvt.rn.satfinite to e4m3x2, e5m2x2 or e2m1x2 (middle/cvtf8.c). */
bool
ptx_nir_is_cvt_f8(const struct ptx_insn *insn);

bool
ptx_nir_lower_cvt_f8(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

bool
ptx_nir_is_minmax3(const struct ptx_insn *insn);

/* A form with a builder of its own: true when it is one, and then *result is the build. */
bool
ptx_nir_lower_special_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool *result);

/* rcp.rn.f64 (middle/rcp64.c). */
bool
ptx_nir_lower_rcp_f64(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                      const struct ptx_nir_ty *ty);

/* The builders of one instruction: false when it is refused, with the reason
 * in the diagnostic of the context. */
typedef bool ptx_nir_lower_fn(struct ptx_nir_ctx *ctx,
                              const struct ptx_insn *insn);

ptx_nir_lower_fn
   ptx_nir_lower_atom, ptx_nir_lower_bar, ptx_nir_lower_bfe,
   ptx_nir_lower_bitwise, ptx_nir_lower_brx_idx, ptx_nir_lower_call,
   ptx_nir_lower_count, ptx_nir_lower_cvt, ptx_nir_lower_exp_log, ptx_nir_lower_sincos, ptx_nir_lower_tanh, ptx_nir_lower_dot, ptx_nir_lower_griddepcontrol,
   ptx_nir_lower_fence, ptx_nir_lower_insn, ptx_nir_lower_ldmatrix,
   ptx_nir_lower_mem, ptx_nir_lower_mma, ptx_nir_lower_mov,
   ptx_nir_lower_neg, ptx_nir_lower_prmt, ptx_nir_lower_rcp,
   ptx_nir_lower_redux, ptx_nir_lower_selp, ptx_nir_lower_setp,
   ptx_nir_lower_shfl, ptx_nir_lower_sqrt, ptx_nir_lower_vote,
   ptx_nir_lower_vset4, ptx_nir_lower_vsub4;

/*
 * The modifiers of an instruction are its type, the ones it lists in
 * allowed (nallowed of them) and, when comparisons is true, a comparison of
 * setp; any other is refused with a diagnostic, never ignored.  An
 * instruction that takes no modifier but its type passes NULL, 0, false.
 */
bool
ptx_nir_refuse_foreign_modifiers(struct ptx_nir_ctx *ctx,
                                 const struct ptx_insn *insn,
                                 const char *const *allowed, unsigned nallowed,
                                 bool comparisons);

const struct ptx_nir_op *
ptx_nir_arith_of_name(const char *name);

const struct ptx_nir_op *
ptx_nir_op_of_name(const struct ptx_nir_op *ops, unsigned nops, const char *name);

bool
ptx_nir_lower_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    const struct ptx_nir_op *op);

const struct ptx_nir_symbol *
ptx_nir_param_object(struct ptx_nir_ctx *ctx, const struct ptx_operand *base);

/* Is the .param object declared in these statements only loaded and stored whole, by them and by what it is passed to? */
bool
ptx_nir_param_object_is_scalar(struct ptx_nir_ctx *ctx, const struct ptx_func *owner, const char *name, uint64_t size,
                               const struct ptx_stmt *stmts, unsigned nstmts);

/*
 * The state space of an access: the modifier the instruction names, or the
 * space the address names.
 */
bool
ptx_nir_access_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                     const struct ptx_operand *addr_op, const char *verbs,
                     enum ptx_nir_space *space);

bool
ptx_nir_kernel_workgroup(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
                         struct ptx_nir_wg *wg);

void
ptx_nir_emit_barrier(struct ptx_nir_ctx *ctx, mesa_scope exec, mesa_scope mem,
                     nir_memory_semantics semantics, nir_variable_mode modes);

bool
ptx_nir_scope_of_modifier(const char *mod, mesa_scope *scope, bool *is_sys);


/* The .branchtargets of a label, or NULL when it has none. */
const struct ptx_branchtargets *
ptx_nir_label_targets(struct ptx_nir_ctx *ctx, const char *name);

nir_block *
ptx_nir_new_block(struct ptx_nir_ctx *ctx);

nir_block *
ptx_nir_find_label(struct ptx_nir_ctx *ctx, const char *name);

bool
ptx_nir_lower_function_body(struct ptx_nir_ctx *ctx,
                            const struct ptx_nir_layout *layout);

bool
ptx_nir_lower_func(struct ptx_nir_ctx *ctx, const struct ptx_nir_layout *layout);

/* A function that calls itself, built as copies of itself (recursion.c). */
bool
ptx_nir_recursion_safe(const struct ptx_func *f, const char **why);

unsigned
ptx_nir_active_instances(const struct ptx_nir_ctx *ctx, const struct ptx_func *callee);

bool
ptx_nir_lower_recursion_mark(struct ptx_nir_ctx *ctx, const struct ptx_insn *call);

bool
ptx_nir_bind_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  struct ptx_nir_call *call, const struct ptx_func **callee,
                  const struct ptx_nir_layout **layout, struct hash_table **aliases);

bool
ptx_nir_decl_geometry(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                      unsigned line, const char *what, uint64_t *size,
                      unsigned *align);

bool
ptx_nir_layout_decl(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
                    struct ptx_nir_scope *scope);

bool
ptx_nir_layout_body(struct ptx_nir_ctx *ctx, struct hash_table *scope_of, const struct ptx_stmt *stmts,
                    unsigned nstmts, struct ptx_nir_scope *scope);

bool
ptx_nir_layout_params(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout);

bool
ptx_nir_check_room(struct ptx_nir_ctx *ctx, const struct ptx_func *owner,
                   unsigned line);

int
ptx_nir_find_func(struct ptx_nir_ctx *ctx, const char *name);

bool
ptx_nir_parse_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, struct ptx_nir_call *call);

bool
ptx_nir_layout_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module);

#include "ptx_nir_div64.h"

#endif
