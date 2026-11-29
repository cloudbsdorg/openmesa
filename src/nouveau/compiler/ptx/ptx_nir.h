/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir.h: libnvptx, the PTX front end of native CUDA (CloudBSD fork).
 *
 * The NIR builder: it turns the syntax tree of a PTX module into NIR.
 * This header is the whole public surface of the builder.
 */

#ifndef PTX_NIR_H
#define PTX_NIR_H

#include <stddef.h>

#include "nir.h"
#include "ptx.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Build the NIR of a PTX module.
 *
 * The module is read into the shader of a compute stage: every function of
 * the module becomes a NIR function and the entry functions of the module
 * become the entry points of the shader.
 *
 * The builder lowers the module far enough that nir_validate passes: the
 * registers of a function are NIR variables of the mode
 * nir_var_function_temp, not SSA values yet, and the control flow graph of
 * a function is unstructured.  The pass that turns the registers into SSA
 * values (nir_lower_vars_to_ssa) needs a structured function.
 *
 * Everything the shader needs is allocated under mem_ctx.  On success the
 * shader is returned and diag is cleared; on failure NULL is returned and
 * diag holds the line, the column and the message of the first error.  diag
 * may be NULL, in which case the error is only reported by the NULL return.
 * The module may be NULL as well: the builder refuses it and returns NULL.
 */
struct nir_shader *
ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
           struct ptx_diag *diag);

#ifdef __cplusplus
}
#endif

#endif
