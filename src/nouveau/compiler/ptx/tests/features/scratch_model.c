/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/scratch_model.c: the feature test of libnvptx: the local memory of a straight-line kernel for the evaluator.
 *
 * The evaluator computes values; a load from the scratch (local memory) is the bytes the stores before it wrote.  The
 * model replays, in program order, every store of the scratch that comes before the load and reads the bytes back.  A
 * byte no store wrote makes the value uncomputable: that is the answer for a kernel that reads memory nobody wrote.
 */

#include "features_test.h"

#define SCRATCH_MODEL_BYTES 4096
#define BITS_PER_BYTE 8
#define MODEL_MAX_BITS 64

struct scratch_bytes {
   uint8_t value[SCRATCH_MODEL_BYTES];
   bool written[SCRATCH_MODEL_BYTES];
};

/* The model holds one scalar of at most 64 bits in an access: a vector or a wider value is no value the evaluator has. */
static bool
model_can_hold(const nir_def *def)
{
   return def->num_components == 1 && def->bit_size <= MODEL_MAX_BITS;
}

static void
put(struct ev *e, struct scratch_bytes *m, const nir_intrinsic_instr *st)
{
   uint64_t off = ev_def(e, st->src[1].ssa), v = ev_def(e, st->src[0].ssa);
   unsigned n = st->src[0].ssa->bit_size / BITS_PER_BYTE;

   if (!model_can_hold(st->src[0].ssa)) {
      e->bad = true;
      return;
   }

   if (off > SCRATCH_MODEL_BYTES || n > SCRATCH_MODEL_BYTES - off) {
      e->bad = true;
      return;
   }
   for (unsigned i = 0; i < n; i++) {
      m->value[off + i] = (uint8_t)(v >> (BITS_PER_BYTE * i));
      m->written[off + i] = true;
   }
}

uint64_t
ev_scratch_load(struct ev *e, const nir_intrinsic_instr *load)
{
   struct scratch_bytes *m = calloc(1, sizeof(*m));
   uint64_t off, v = 0;
   unsigned n = load->def.bit_size / BITS_PER_BYTE;
   bool reached = false;

   nir_foreach_block(block, nir_shader_get_entrypoint(e->shader)) {
      nir_foreach_instr(instr, block) {
         const nir_intrinsic_instr *i = instr->type == nir_instr_type_intrinsic ? nir_instr_as_intrinsic(instr) : NULL;

         reached |= i == load;
         if (!reached && i && i->intrinsic == nir_intrinsic_store_scratch)
            put(e, m, i);
      }
   }
   if (!model_can_hold(&load->def)) {
      e->bad = true;
      free(m);
      return 0;
   }
   off = ev_def(e, load->src[0].ssa);
   if (off > SCRATCH_MODEL_BYTES || n > SCRATCH_MODEL_BYTES - off)
      e->bad = true;
   for (unsigned i = 0; !e->bad && i < n; i++) {
      e->bad = !m->written[off + i];
      v |= (uint64_t)m->value[off + i] << (BITS_PER_BYTE * i);
   }
   free(m);
   return v;
}
