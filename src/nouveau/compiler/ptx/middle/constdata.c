/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constdata.c: the NIR builder of libnvptx (CloudBSD fork): the
 * initializers of the declarations of a module.
 *
 * What the PTX ISA lets a declaration hold: .const and .global objects take
 * an initializer, and the values are the contents of the object when the
 * module is loaded.  The builder keeps those of a .const object as the
 * constant data of the shader: the bytes of the const arena, which the launch
 * binds as the constant buffer PTX_CBUF_CONST_INDEX (ptx_launch.h); a write
 * to it is refused where it is written (mem.c).  A .global object is
 * writable: it is in the module data region with its values (layout.c).  A
 * .local object takes its values from stores at the start of the function
 * body that declares it.
 *
 * An initializer that the builder cannot represent is refused with a message
 * that names the object and the reason.  It is never zero filled: a table
 * that reads as zero would be a wrong kernel that runs.
 */

#include "ptx_nir_private.h"
#include "ptx_launch.h"

#define BITS_PER_BYTE 8
#define PTX_MAX_INIT_BITS 64u

/*
 * The size of a .local object with an initializer, in bytes: the object is
 * built by stores in the shader, so the size of what is stored is bounded.
 */
#define PTX_MAX_LOCAL_INIT_BYTES (64u * 1024u)

/* The elements of such an object: each is one store in the shader. */
#define PTX_MAX_LOCAL_INIT_ELEMS 16384u

/* Is a type one of the floats that a float literal can give? */
static bool
is_float_literal_type(enum ptx_type type)
{
   return type == PTX_TYPE_F32 || type == PTX_TYPE_F64;
}

/* A half type, packed or not: it has no literal, its values are written in bits. */
static bool
is_half_type(enum ptx_type type)
{
   return type == PTX_TYPE_F16 || type == PTX_TYPE_BF16 ||
          type == PTX_TYPE_F16X2 || type == PTX_TYPE_BF16X2;
}

/* A half value has no literal: it is refused with the way to write it. */
static bool
half_value_fail(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                unsigned line)
{
   ptx_nir_fail(ctx, line, "initializer of %s: the object is %s, and a half "
                "value is written in bits: declare it .b16 (.b32 for two "
                "halves) and write the values as integers", decl->name, ptx_type_name(decl->type));
   return false;
}

/* The mask of a value of a width in bits (64 keeps every bit). */
static uint64_t
width_mask(unsigned bits)
{
   return bits >= 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
}

/*
 * Does an integer literal fit in a width?  A literal that fits as an unsigned
 * number of the width does; so does a negative one that fits as a signed
 * number of the width.  The literal that does not is refused, never cut.
 */
static bool
int_fits(const struct ptx_operand *op, unsigned bits)
{
   uint64_t mask = width_mask(bits);

   if ((op->imm_bits & ~mask) == 0)
      return true;

   if (op->imm_unsigned || bits >= 64)
      return false;

   /* A negative literal: every bit above the width must be a copy of the
    * sign bit of the width. */
   return op->imm < 0 && (op->imm_bits | mask) == UINT64_MAX &&
          (op->imm_bits >> (bits - 1) & 1);
}

/* The bits of one value of an initializer, or false with a diagnostic. */
static bool
init_value_bits(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                const struct ptx_operand *op, unsigned index, unsigned line,
                unsigned bits, uint64_t at, uint64_t *out)
{
   switch (op->kind) {
   case PTX_OPERAND_IMM_INT:
      if (is_half_type(decl->type))
         return half_value_fail(ctx, decl, line);
      if (is_float_literal_type(decl->type)) {
         ptx_nir_fail(ctx, line, "initializer of %s: the value %u is an integer "
                      "and the object is %s: write the bits of the float as "
                      "0f or 0d", decl->name, index,
                      ptx_type_name(decl->type));
         return false;
      }
      if (!int_fits(op, bits)) {
         ptx_nir_fail(ctx, line, "initializer of %s: the value %u does not fit "
                      "in %u bits", decl->name, index, bits);
         return false;
      }
      *out = op->imm_bits & width_mask(bits);
      return true;

   case PTX_OPERAND_IMM_FLOAT:
      if (is_half_type(decl->type))
         return half_value_fail(ctx, decl, line);
      if (!is_float_literal_type(decl->type) || op->fwidth != bits) {
         ptx_nir_fail(ctx, line, "initializer of %s: the value %u is a float "
                      "literal of %u bits and the object is %s: only an f32 "
                      "object takes 0f and an f64 object takes 0d",
                      decl->name, index, op->fwidth, ptx_type_name(decl->type));
         return false;
      }
      *out = op->fbits & width_mask(bits);
      return true;

   case PTX_OPERAND_SYMBOL:
      /*
       * CloudBSD fork: the address of an object in the values of a .global
       * object.  The place of the object in the region is known when the
       * layout is done, and the base of the region only when the launch
       * fills it: the bytes hold the offset and the image says that the base
       * is to be added (ptx_nir_resolve_relocs).
       */
      if (decl->space != PTX_SPACE_GLOBAL) {
         ptx_nir_fail(ctx, line, "initializer of %s: the value %u is the "
                      "address of %s: only the values of a .global object "
                      "hold addresses, because only the region of the "
                      ".global objects has an address in memory",
                      decl->name, index, op->name);
         return false;
      }
      if (bits != 64) {
         ptx_nir_fail(ctx, line, "initializer of %s: the value %u is the "
                      "address of %s, which takes 64 bits, and the object "
                      "holds %u-bit values: use .u64", decl->name, index,
                      op->name, bits);
         return false;
      }
      *out = 0;
      return ptx_nir_note_reloc(ctx, decl, op->name, line, at);

   default:
      ptx_nir_fail(ctx, line, "initializer of %s: the value %u is not a number",
                   decl->name, index);
      return false;
   }
}

bool
ptx_nir_encode_init(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                    unsigned line, uint8_t *dst, uint64_t size)
{
   unsigned bits = ptx_type_bits(decl->type);
   unsigned bytes = (bits + BITS_PER_BYTE - 1) / BITS_PER_BYTE;
   uint64_t elems = decl->count ? decl->count : 1;
   unsigned i, b;

   if (decl->vec != 1) {
      ptx_nir_fail(ctx, line, "initializer of %s: a vector object is not "
                   "supported yet", decl->name);
      return false;
   }
   if (bits == 0 || bits > PTX_MAX_INIT_BITS) {
      ptx_nir_fail(ctx, line, "initializer of %s: the type %s is not "
                   "supported yet", decl->name, ptx_type_name(decl->type));
      return false;
   }
   /*
    * The ISA zero fills the elements an initializer leaves out (clang writes
    * a string without its last zero); more values than elements is refused
    * by the parser, and is refused here for a tree that did not come from it.
    */
   if (decl->ninit > elems) {
      ptx_nir_fail(ctx, line, "initializer of %s: it has %u values and the "
                   "object holds %llu elements", decl->name, decl->ninit,
                   (unsigned long long)elems);
      return false;
   }
   if (elems * bytes != size || decl->unsized) {
      ptx_nir_fail(ctx, line, "initializer of %s: the object takes %llu bytes "
                   "and its values take %llu", decl->name,
                   (unsigned long long)size, (unsigned long long)(elems * bytes));
      return false;
   }

   for (i = 0; i < decl->ninit; i++) {
      uint64_t value;

      if (!init_value_bits(ctx, decl, &decl->init[i], i, line, bits,
                           (uint64_t)i * bytes, &value))
         return false;

      for (b = 0; b < bytes; b++)
         dst[(uint64_t)i * bytes + b] = (uint8_t)(value >> (b * BITS_PER_BYTE));
   }

   return true;
}

bool
ptx_nir_const_reserve(struct ptx_nir_ctx *ctx, unsigned line, uint64_t used)
{
   if (used > PTX_CBUF_CONST_MAX_BYTES) {
      ptx_nir_fail(ctx, line, "the constant data of the module takes %llu "
                   "bytes: the limit is %u bytes (one constant buffer)",
                   (unsigned long long)used, PTX_CBUF_CONST_MAX_BYTES);
      return false;
   }

   if (used > ctx->const_cap) {
      ctx->const_data = reralloc(ctx->mem_ctx, ctx->const_data, uint8_t, used);
      memset(ctx->const_data + ctx->const_cap, 0, used - ctx->const_cap);
      ctx->const_cap = used;
   }

   return true;
}

/* The size of a .local object with an initializer is bounded (before any room is made for it). */
bool
ptx_nir_check_local_init_size(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                              unsigned line, uint64_t size)
{
   if (size <= PTX_MAX_LOCAL_INIT_BYTES &&
       (decl->count ? decl->count : 1) <= PTX_MAX_LOCAL_INIT_ELEMS)
      return true;

   ptx_nir_fail(ctx, line, "initializer of %s: the object takes %llu bytes "
                "and %llu elements, and a .local object with an initializer "
                "takes at most %u bytes and %u elements (each element is a "
                "store): make it .const or .global", decl->name,
                (unsigned long long)size,
                (unsigned long long)(decl->count ? decl->count : 1),
                PTX_MAX_LOCAL_INIT_BYTES, PTX_MAX_LOCAL_INIT_ELEMS);
   return false;
}

/*
 * One .local object with an initializer: a store of every element at the
 * object's room in the scratch memory, written at the cursor.
 */
static bool
init_local(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
           const struct ptx_nir_scope *scope)
{
   const struct ptx_nir_symbol *sym = ptx_nir_scope_find(scope, decl->name);
   struct ptx_nir_ty ty;
   uint64_t size;
   unsigned align, bytes, i, b;
   uint64_t elems;
   uint8_t *buf;

   if (!sym || !ptx_nir_ty_of_ptx_type(decl->type, &ty) ||
       !ptx_nir_decl_geometry(ctx, decl, line, "object", &size, &align))
      return false;

   if (!ptx_nir_check_local_init_size(ctx, decl, line, size))
      return false;

   buf = rzalloc_array(ctx->mem_ctx, uint8_t, size ? size : 1);
   if (!ptx_nir_encode_init(ctx, decl, line, buf, size))
      return false;

   /*
    * Every element is stored: the ISA zero fills the ones the initializer
    * leaves out, and scratch memory holds whatever it held.  The value is
    * the bits of the element: a constant of NIR has no type, so a float
    * element keeps every bit, a NaN payload included.
    */
   bytes = (ty.bits + BITS_PER_BYTE - 1) / BITS_PER_BYTE;
   elems = decl->count ? decl->count : 1;
   for (i = 0; i < elems; i++) {
      uint64_t value = 0;
      nir_def *addr = nir_imm_int64(&ctx->b, sym->offset + (uint64_t)i * bytes);

      for (b = 0; b < bytes; b++)
         value |= (uint64_t)buf[(uint64_t)i * bytes + b] << (b * BITS_PER_BYTE);

      nir_store_deref(&ctx->b,
                      ptx_nir_deref_of_address(ctx, PTX_NIR_LOCAL, addr, &ty),
                      nir_imm_intN_t(&ctx->b, value, ty.bits), 1);
   }

   return true;
}

/* The statements of a block and of the blocks inside it, with their scopes. */
static bool
init_locals_in(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
               unsigned nstmts, const struct ptx_nir_scope *scope)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      if (stmt->kind == PTX_STMT_DECL) {
         const struct ptx_decl *decl = &stmt->u.decl;

         if (decl->space == PTX_SPACE_LOCAL && decl->has_init &&
             !init_local(ctx, decl, stmt->line, scope))
            return false;
      } else if (stmt->kind == PTX_STMT_SCOPE) {
         struct hash_entry *entry = _mesa_hash_table_search(ctx->layout->scope_of, stmt);

         if (!entry)
            continue;
         if (!init_locals_in(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts,
                             entry->data))
            return false;
      }
   }

   return true;
}

bool
ptx_nir_init_locals(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
                    unsigned nstmts)
{
   return init_locals_in(ctx, stmts, nstmts, ctx->layout->scope);
}
