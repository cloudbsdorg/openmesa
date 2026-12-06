/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir_test.h: what the files of the the NIR builder test of libnvptx share.
 *
 * CloudBSD fork, Track #2426.
 */

#ifndef PTX_NIR_TEST_H
#define PTX_NIR_TEST_H

#include "ptx.h"
#include "ptx_nir.h"
#include "ptx_test_util.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "nir.h"
#include "util/macros.h"
#include "util/memstream.h"
#include "util/ralloc.h"

extern const char test_header[46];

char *
print_shader(nir_shader *shader, size_t *len_out);

struct nir_shader *
build_text(void *ctx, const char *text, struct ptx_diag *diag);

void
check_error(const char *name, const char *body, const char *msg);

void
check_error_at(const char *name, const char *body, const char *msg,
               unsigned line);

struct nir_shader *
build_body(void *ctx, const char *body, struct ptx_diag *diag);

unsigned
count_alu(nir_shader *shader, nir_op op);

unsigned
count_intrinsic(nir_shader *shader, nir_intrinsic_op op);

unsigned
ldc_offsets(nir_shader *shader, unsigned *offsets, unsigned max);

bool
read_offset(const unsigned *offsets, unsigned n, unsigned offset);

nir_block *
block_of_alu(nir_shader *shader, nir_op op);

bool
is_conditional(nir_block *block);

const char *
shader_defect(nir_shader *shader);

nir_shader *
build_sane(void *ctx, const char *name, const char *body);

nir_shader *
lower_text(void *ctx, const char *text, const char *entry,
           struct ptx_diag *diag);

void
run_corpus(void);

void
run_structure(void);

void
run_arith(void);

void
run_layout(void);

void
run_lowering(void);

#endif
