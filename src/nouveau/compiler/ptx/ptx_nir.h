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

/*
 * CloudBSD fork: the choices of a compiler.
 *
 * entry names the one kernel to build: the shader then holds that kernel and
 * its own objects alone, so its shared and local sizes are the kernel's.  It
 * is NULL to build every function of the module.  options is the options of
 * the shader of the back end that is to take it (nak_nir_options for NAK),
 * or NULL for the options of the builder.  The shader keeps the pointer.
 */
struct ptx_nir_params {
   const char *entry;
   const struct nir_shader_compiler_options *options;
};

struct nir_shader *
ptx_to_nir_ex(void *mem_ctx, const struct ptx_module *module,
              const struct ptx_nir_params *params, struct ptx_diag *diag);

/*
 * The ABI of the constant buffer of a launch.  The kernel reads what the
 * launch gives it from the constant buffer PTX_CBUF_INDEX:
 *
 *   PTX_CBUF_NCTAID   %nctaid.x, .y and .z, three 32-bit values
 *   PTX_CBUF_NTID     %ntid.x, .y and .z, three 32-bit values; read only by
 *                     a kernel that does not name its block with .reqntid
 *   PTX_CBUF_PARAMS   the parameters of the kernel, laid out as the .param
 *                     list of the kernel says (each at its alignment, from
 *                     offset zero)
 *
 * The buffer holds PTX_CBUF_PARAMS plus the bytes of the parameters, up to
 * PTX_CBUF_MAX_PARAM_BYTES of them.
 */
#define PTX_CBUF_INDEX 0
#define PTX_CBUF_NCTAID 0x00
#define PTX_CBUF_NTID 0x0c
#define PTX_CBUF_PARAMS 0x20
#define PTX_CBUF_MAX_PARAM_BYTES 32764

/*
 * Lower the NIR of the builder so that NAK can take it: the memory spaces
 * become explicit memory operations (global, shared, scratch and constant
 * buffer reads), the control flow is structured, the registers are SSA
 * values and the launch system values come from the constant buffer.  The
 * shader holds one kernel at the end (build it with ptx_nir_params.entry).
 * shared_size and scratch_size of the shader are set to the bytes the
 * kernel takes.
 *
 * Returns true; on failure returns false and fills diag (line 0, with a
 * message): a store to the parameter space, parameters beyond
 * PTX_CBUF_MAX_PARAM_BYTES, a shader of more or less than one kernel.
 */
bool ptx_nir_lower(struct nir_shader *shader, struct ptx_diag *diag);

/* Build one kernel of a module and lower it: ptx_to_nir_ex, ptx_nir_lower. */
struct nir_shader *
ptx_to_nak_nir(void *mem_ctx, const struct ptx_module *module,
               const char *entry,
               const struct nir_shader_compiler_options *options,
               struct ptx_diag *diag);

#ifdef __cplusplus
}
#endif

#endif
