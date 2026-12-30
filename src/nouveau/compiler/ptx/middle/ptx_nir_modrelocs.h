/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * The addresses inside the values of a .global object (modrelocs.c).
 */

#ifndef PTX_NIR_MODRELOCS_H
#define PTX_NIR_MODRELOCS_H

#include <stdbool.h>
#include <stdint.h>

struct ptx_decl;
struct ptx_nir_ctx;

/* One address noted while the values were read, to resolve afterwards. */
struct ptx_nir_reloc {
   const char *holder; /* the name of the object that holds it (looked up when the address is resolved) */
   uint64_t at;         /* the byte of its values */
   const char *target;  /* the name of the object whose address it is */
   unsigned line;
};

/*
 * The value of an initializer of a .global object that is the address of
 * another object: noted now, resolved when every object has its place in the
 * region (ptx_nir_resolve_relocs).  `at` is the byte of the object that holds
 * it.
 */
bool
ptx_nir_note_reloc(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                   const char *target, unsigned line, uint64_t at);

/*
 * The offsets of the objects the noted addresses name, written into the
 * values of the objects that hold them, and the list of them for the image
 * (ctx->modrelocs).  False, with a diagnostic, for a name that is no .global
 * object of the module.
 */
bool
ptx_nir_resolve_relocs(struct ptx_nir_ctx *ctx);

#endif
