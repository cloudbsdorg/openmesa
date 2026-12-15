/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/evmem.c: the feature test of libnvptx: the memory of the
 * evaluator.  A test fills one image of bytes; the loads of the NIR of the
 * kernel read it, and the stores are evaluated, so that a vector access is
 * checked against a reference computed in the test.
 */

#include "features_test.h"

/* The most bytes the image holds. */
#define EV_IMAGE_BYTES 256

static uint8_t ev_image[EV_IMAGE_BYTES];
static unsigned ev_image_len;

void
ev_mem_set(const uint8_t *bytes, unsigned n)
{
   memset(ev_image, 0, sizeof(ev_image));
   ev_image_len = MIN2(n, EV_IMAGE_BYTES);
   memcpy(ev_image, bytes, ev_image_len);
}

/* The little-endian value of the bytes at an index of the image. */
static bool
image_read(uint64_t idx, unsigned bytes, uint64_t *val)
{
   unsigned i;

   *val = 0;
   if (bytes > sizeof(*val) || idx > ev_image_len ||
       bytes > ev_image_len - idx)
      return false;

   for (i = 0; i < bytes; i++)
      *val |= (uint64_t)ev_image[idx + i] << (8 * i);
   return true;
}

bool
ev_mem_intrinsic(struct ev *e, nir_intrinsic_instr *i, unsigned comp,
                 uint64_t *val)
{
   unsigned bytes = i->def.bit_size / 8;
   uint64_t addr;

   switch (i->intrinsic) {
   case nir_intrinsic_ldc_nv:
      /* The first parameter of the kernel is a global pointer. */
      addr = ev_def(e, i->src[1].ssa);
      if (i->def.bit_size == 64 && addr == PTX_CBUF_PARAMS) {
         *val = EV_GLOBAL_BASE;
         return true;
      }
      /* A word of another parameter is its offset, in a known pattern. */
      if (i->def.bit_size != 32 || addr < PTX_CBUF_PARAMS)
         return false;
      *val = EV_PARAM_BASE + (addr - PTX_CBUF_PARAMS);
      return true;

   case nir_intrinsic_load_global:
      addr = ev_def(e, i->src[0].ssa) - EV_GLOBAL_BASE;
      break;

   case nir_intrinsic_load_shared:
   case nir_intrinsic_load_scratch:
      addr = ev_def(e, i->src[0].ssa);
      break;

   default:
      return false;
   }

   if (e->bad || !image_read(addr + comp * bytes, bytes, val))
      e->bad = true;
   return true;
}

bool
eval_store_vec(void *ctx, const char *body, const char *entry,
               nir_intrinsic_op op, unsigned nth, struct ptx_diag *diag,
               struct ev_store *out)
{
   struct ev e = { 0 };
   nir_intrinsic_instr *st;
   nir_shader *s;
   unsigned c;

   memset(diag, 0, sizeof(*diag));
   s = lower_full(ctx, body, entry, NULL, diag);
   st = s ? find_intr(s, op, nth) : NULL;
   if (!st) {
      if (!diag->msg[0])
         snprintf(diag->msg, sizeof(diag->msg), "the store is not there");
      return false;
   }

   out->ncomp = st->src[0].ssa->num_components;
   out->mask = nir_intrinsic_write_mask(st);
   out->align_mul = nir_intrinsic_align_mul(st);
   out->addr = ev_def(&e, st->src[1].ssa);
   for (c = 0; c < out->ncomp; c++)
      out->vals[c] = ev_def_component(&e, st->src[0].ssa, c);
   if (e.bad) {
      snprintf(diag->msg, sizeof(diag->msg), "the value cannot be computed");
      return false;
   }
   return true;
}
