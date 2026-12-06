/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_lex_private.h: what the files of the lexer (frontend/lex_*.c and
 * ptx_lex.c) share.
 *
 * CloudBSD fork, Track #2426.
 */

#ifndef PTX_LEX_PRIVATE_H
#define PTX_LEX_PRIVATE_H

#include "ptx_private.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "util/strtod.h"

bool
ptx_lex_error(struct ptx_diag *diag, unsigned line, unsigned col, const char *fmt,
              ...);

void
ptx_lex_skip(struct ptx_lexer *lex, size_t n);

bool
ptx_lex_is_ident_start(char c);

bool
ptx_lex_is_ident_char(char c);

bool
ptx_lex_is_scope_start(char c);

bool
ptx_lex_ident_char(char c, bool dotted);

bool
ptx_lex_skip_space(struct ptx_lexer *lex, struct ptx_diag *diag);

bool
ptx_lex_set_text(struct ptx_token *tok, const char *text, size_t len,
                 struct ptx_diag *diag);

bool
ptx_lex_ident(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag);

bool
ptx_lex_dotword(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag);

bool
ptx_lex_string(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag);

bool
ptx_lex_number(struct ptx_lexer *lex, struct ptx_token *tok, struct ptx_diag *diag);

#endif
