/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * output.h: the kernels nvptx-compile compiled and the two ways it writes
 * them: the image libcuda loads (NVPTXIMG) and the JSON description.
 */

#ifndef NVPTX_OUTPUT_H
#define NVPTX_OUTPUT_H

#include <stdint.h>
#include <stdio.h>

#include "nak.h"
#include "ptx_nir.h"

#define NVPTX_JSON_SCHEMA_VERSION 4

/*
 * The module data region of the module (ptx_launch.h): the same for every
 * kernel, so it is kept once, from the first kernel that was built.
 */
struct module_data {
   struct ptx_nir_modvar *vars;
   unsigned nvars;
   struct ptx_nir_modreloc *relocs;
   unsigned nrelocs;
   uint64_t bytes;
   unsigned align;
};

/* One compiled kernel. */
struct nvptx_kernel {
   const char *name;
   struct nak_shader_bin *bin;
   unsigned gprs, shared, local, param_bytes;
   struct ptx_nir_out dyn; /* the dynamic shared memory of the kernel */
   unsigned const_bytes;   /* the constant data of the module */
   uint8_t *const_data;
   struct module_data md;  /* the module data region, as this kernel saw it */
   struct {
      uint64_t offset, size;
   } *params;
   unsigned nparams;
};

/* The description of the kernels as JSON (schema NVPTX_JSON_SCHEMA_VERSION). */
void
nvptx_write_json(FILE *f, unsigned sm, const struct nvptx_kernel *k,
                 unsigned nk, const struct module_data *md);

/*
 * The image of the kernels: NVPTXIMG 1, or 2 when a kernel has constant data
 * or the module has a data region of .global objects (see nvptx-compile(1)).
 */
void
nvptx_write_image(FILE *f, const struct nvptx_kernel *k, unsigned nk,
                  const struct module_data *md);

#endif
