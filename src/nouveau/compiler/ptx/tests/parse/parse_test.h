/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse_test.h: what the files of the the parser test of libnvptx share.
 *
 * CloudBSD fork, Track #2426.
 */

#ifndef PTX_PARSE_TEST_H
#define PTX_PARSE_TEST_H

#include "ptx.h"
#include "ptx_test_util.h"

#include <locale.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "util/memstream.h"
#include "util/ralloc.h"

extern const char hand_func[495];

extern const char hand_loc[113];

/* What a generated module holds. */
enum module_kind {
   MODULE_SCOPES,   /* one function whose body holds nested scopes */
   MODULE_FUNCTIONS, /* many functions that hold no operand */
   MODULE_DECLS,    /* many module declarations */
   MODULE_PARAMS,   /* one function with many parameters */
};

struct ptx_module *
parse_text(void *ctx, const char *text, size_t len, struct ptx_diag *diag);

void
print_to_string(const struct ptx_module *m, char **buf_out, size_t *len_out);

const struct ptx_insn *
find_insn_opcode(const struct ptx_module *m, const char *opcode,
                 const char *guard);

const struct ptx_insn *
find_insn_kind(const struct ptx_module *m, const char *opcode,
               const char *modifier, enum ptx_operand_kind kind);

const struct ptx_insn *
find_insn_nth(const struct ptx_module *m, const char *opcode, unsigned nth);

bool
has_label(const struct ptx_module *m, const char *name);

void
check_error_len(const char *name, const char *text, size_t len,
                const char *msg, unsigned line, unsigned col);

void
check_error(const char *name, const char *text,
            const char *msg, unsigned line, unsigned col);

struct ptx_module *
parse_text_timed(void *ctx, const char *text, size_t len, struct ptx_diag *diag);

void
check_refused(const char *name, const char *text, const char *msg,
              unsigned line, unsigned col);

const struct ptx_insn *
find_ld_global_b32(const struct ptx_module *m);

const struct ptx_insn *
find_ld_with_base(const struct ptx_module *m, const char *base_name);

const struct ptx_decl *
find_shared_decl(const struct ptx_module *m);

void
check_round_trip(const char *name, const char *text, size_t len);

size_t
module_header(char *text, size_t size);

char *
module_generated(enum module_kind kind, unsigned count, size_t *used_out);

void
run_samples(void);

void
run_forms(void);

void
run_hand(void);

void
run_roundtrip(void);

void
run_limits(void);

void
run_diagnostics(void);

void
run_lists(void);

void
run_scopes(void);

void
run_modifiers(void);

void
run_namelist(void);

void
run_tree(void);

/* The head of a module of one kernel with two pointers and four registers. */
#define SCOPE_MODULE_HEAD \
      ".version 9.0\n" \
      ".target sm_120\n" \
      ".address_size 64\n" \
      ".visible .entry k(\n" \
      ".param .u64 .ptr .align 1 p0,\n" \
      ".param .u64 .ptr .align 1 p1\n" \
      ")\n" \
      "{\n" \
      "\t.reg .b32 %r<5>;\n"

/* The module of the text, or NULL with the failure checked and reported. */
struct ptx_module *
parse_scope_module(void *ctx, const char *source, size_t len, const char *what);

/* The module of the text with its arena; NULL, the arena freed, on a failure. */
struct ptx_module *
open_scope_module(void **ctx, const char *source, size_t len, const char *what);

/* The text the printer writes holds every needle, and it parses again. */
void
check_printed(const struct ptx_module *m, const char *source, size_t len,
              const char *const *needles, unsigned nneedles, const char *what);

#endif
