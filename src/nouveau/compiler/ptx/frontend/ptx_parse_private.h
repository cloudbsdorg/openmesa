/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_parse_private.h: what the files of the parser (frontend/parse_*.c)
 * share: the state of the parser and the prototypes of the functions that
 * cross a file.
 *
 * CloudBSD fork, Track #2426.
 */

#ifndef PTX_PARSE_PRIVATE_H
#define PTX_PARSE_PRIVATE_H

#include "ptx_private.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/ralloc.h"

/* A growable array of tree nodes. */
struct ptx_dyn {
   void *ctx;
   void *data;
   unsigned n;
   unsigned cap;
   size_t esize;
   uint64_t copies; /* the elements the array copied when it grew */
};

/* The state of the parser. */
struct ptx_parser {
   void *ctx;
   struct ptx_lexer lex;
   struct ptx_token tok;
   struct ptx_token ahead;
   bool has_ahead;
   bool failed; /* the lexer failed: no token comes any more */
   bool in_call; /* the instruction being read is a call: it takes lists */
   bool in_tensor; /* it is a tensor instruction: an address takes coordinates */
   struct ptx_diag diag;
   const struct ptx_limits *limits; /* what the module may hold */
   /* The number of elements the lists of the module copied when they
    * grew.
    */
   uint64_t copies;
   /* The module scope lists.  They grow by doubling and they move into the
    * module when the whole module has been read.
    */
   struct ptx_dyn targets;
   struct ptx_dyn target_flags;
   struct ptx_dyn funcs;
   struct ptx_dyn decls;
   /* The names of the registers declared without a '%' in the scopes that are open ("b0"): an operand with such a name is a register. */
   struct ptx_dyn regs;
   /* The statements of the function that is being read, the operands of
    * the module and the nodes of the tree of the module: they have a
    * limit, so that a module cannot grow its tree without bound.
    */
   unsigned func_stmts;
   unsigned max_func_stmts; /* the most statements of one function so far */
   uint64_t operands;
   uint64_t nodes;
};

void
ptx_dyn_init(struct ptx_dyn *a, void *ctx, size_t esize);

bool
ptx_dyn_add(struct ptx_dyn *a, const void *elem);

bool
ptx_error(struct ptx_parser *p, const struct ptx_token *tok, const char *fmt, ...);

bool
ptx_oom(struct ptx_parser *p);

bool
ptx_count_stmt(struct ptx_parser *p);

bool
ptx_count_operand(struct ptx_parser *p);

bool
ptx_count_node(struct ptx_parser *p);

bool
ptx_next(struct ptx_parser *p);

const struct ptx_token *
ptx_peek(struct ptx_parser *p);

bool
ptx_is_punct(const struct ptx_parser *p, const char *punct);

bool
ptx_is_dotword(const struct ptx_parser *p, const char *word);

bool
ptx_space_from_name(const char *name, enum ptx_space *out);

bool
ptx_type_from_name(const char *name, enum ptx_type *out);

bool
ptx_is_sreg(const char *name);

/* The registers of a declaration, named without a '%', are kept for the operands that name them. */
bool
ptx_note_reg(struct ptx_parser *p, const struct ptx_decl *d);

/* Give the registers of a function names that are not declared twice (parse_regscope.c). */
bool
ptx_scope_registers(struct ptx_parser *p, struct ptx_func *f);

/* Does the name belong to such a register of an open scope? */
bool
ptx_is_declared_reg(const struct ptx_parser *p, const char *name);

bool
ptx_is_target_flag(const char *name);

bool
ptx_linkage_from_name(const char *name, enum ptx_linkage *out);

bool
ptx_parse_version(struct ptx_parser *p, struct ptx_module *m);

bool
ptx_parse_target(struct ptx_parser *p);

bool
ptx_parse_address_size(struct ptx_parser *p, struct ptx_module *m);

bool
ptx_skip_file(struct ptx_parser *p);

bool
ptx_skip_loc(struct ptx_parser *p);

bool
ptx_parse_decl(struct ptx_parser *p, struct ptx_decl *d, bool in_params);

bool
ptx_parse_decl_tail(struct ptx_parser *p, struct ptx_decl *d, bool in_params);

/* The next name of "a, b, c;", after the ',' that ptx_parse_decl left. */
bool
ptx_parse_decl_next(struct ptx_parser *p, struct ptx_decl *d);

bool
ptx_parse_param_list(struct ptx_parser *p, struct ptx_decl **out,
                     unsigned *nout);

bool
ptx_parse_insn(struct ptx_parser *p, struct ptx_insn *insn);

/*
 * One value of an initializer: an integer, a float or a symbol.
 */
bool
ptx_parse_init_value(struct ptx_parser *p, struct ptx_operand *op);

bool
ptx_is_perf_directive(const char *name);

bool
ptx_parse_perf_directives(struct ptx_parser *p, struct ptx_func *f,
                          bool in_header);

bool
ptx_parse_func(struct ptx_parser *p);

#endif
