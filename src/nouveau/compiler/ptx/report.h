/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * report.h: the reports of nvptx-compile: the JSON string the tool writes,
 * and the dry run, the report of the instruction forms a module uses.
 */

#ifndef REPORT_H
#define REPORT_H

#include <stdbool.h>
#include <stdio.h>

#include "ptx.h"

/* The version of the JSON document of the dry run. */
#define DRY_JSON_SCHEMA_VERSION 1

/* A string of JSON: quoted, with the escapes JSON needs. */
void
json_string(FILE *f, const char *s);

/* The report of the dry run, as text. */
void
dry_write_text(FILE *f, unsigned sm, const struct ptx_op_list *list);

/* The report of the dry run, as JSON. */
void
dry_write_json(FILE *f, unsigned sm, const struct ptx_op_list *list);

/*
 * The dry run of the module: the report of its forms, on standard output.
 * Returns 0, or 1 when the report could not be written.
 */
int
dry_run(void *ctx, const struct ptx_module *m, unsigned sm, bool json);

#endif
