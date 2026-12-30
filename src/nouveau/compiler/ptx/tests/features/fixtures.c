/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/fixtures.c: the feature test of libnvptx: the helpers every case uses: lowering, counting and evaluating (the refusals are in refusals.c).
 */

#include "features_test.h"
#include "ptx_launch.h"

static uint64_t
ev_def_uncached(struct ev *e, nir_def *d);

static uint64_t
ev_phi(struct ev *e, nir_phi_instr *phi);

static uint64_t
ev_def_component(struct ev *e, nir_def *d, unsigned comp);

static uint64_t
ev_alu_component(struct ev *e, nir_alu_instr *alu, unsigned comp);

const char test_header[] =
   ".version 9.0\n"
   ".target sm_120\n"
   ".address_size 64\n";

/* The lowered NIR of the kernel of a module of text; NULL when refused. */
nir_shader *
lower_full(void *ctx, const char *body, const char *entry,
           struct ptx_nir_out *out, struct ptx_diag *diag)
{
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct ptx_module *m;

   memset(diag, 0, sizeof(*diag));
   m = ptx_parse(ctx, text, strlen(text), diag);
   if (!m)
      return NULL;

   return ptx_to_nak_nir(ctx, m, entry, NULL, out, diag);
}

nir_shader *
accepted(void *ctx, const char *name, const char *body, const char *entry)
{
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, entry, NULL, &diag);

   check(s != NULL, name, "%s at line %u", diag.msg, diag.line);
   return s;
}

nir_intrinsic_instr *
find_intr(nir_shader *shader, nir_intrinsic_op op, unsigned nth)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op && nth-- == 0)
               return nir_instr_as_intrinsic(instr);
         }
      }
   }
   return NULL;
}

unsigned
count_intr(nir_shader *shader, nir_intrinsic_op op)
{
   unsigned n = 0;

   while (find_intr(shader, op, n))
      n++;
   return n;
}

unsigned
count_functions(nir_shader *shader)
{
   unsigned n = 0;

   nir_foreach_function(f, shader)
      n++;
   return n;
}

static uint64_t
cv_get(nir_const_value v, unsigned bits)
{
   switch (bits) {
   case 1:
      return v.b;
   case 8:
      return v.u8;
   case 16:
      return v.u16;
   case 32:
      return v.u32;
   default:
      return v.u64;
   }
}

static nir_const_value
cv_make(uint64_t x, unsigned bits)
{
   nir_const_value v;

   memset(&v, 0, sizeof(v));
   switch (bits) {
   case 1:
      v.b = x & 1;
      break;
   case 8:
      v.u8 = x;
      break;
   case 16:
      v.u16 = x;
      break;
   case 32:
      v.u32 = x;
      break;
   default:
      v.u64 = x;
   }
   return v;
}

/*
 * One component of an ALU instruction: its sources' components, the op, and
 * the component asked for.  Every source contributes all of its components,
 * so a packed half multiply (two 16-bit halves) is evaluated whole.
 */
/* A model of the unit the exp2 and log2 run on: it flushes a denormal input and a denormal result (a test sets it). */
bool ev_mufu_flushes;

static float
ev_flushed(float x)
{
   return fpclassify(x) == FP_SUBNORMAL ? copysignf(0.0f, x) : x;
}

static uint64_t
ev_alu_component(struct ev *e, nir_alu_instr *alu, unsigned comp)
{
   nir_const_value src[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS];
   nir_const_value *srcs[NIR_ALU_MAX_INPUTS], dest[NIR_MAX_VEC_COMPONENTS];
   unsigned bit_size = 0, i, j;
   bool mufu;

   memset(src, 0, sizeof(src));
   memset(dest, 0, sizeof(dest));
   if (!nir_alu_type_get_type_size(nir_op_infos[alu->op].output_type))
      bit_size = alu->def.bit_size;
   for (i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
      nir_def *s = alu->src[i].src.ssa;

      if (bit_size == 0 &&
          !nir_alu_type_get_type_size(nir_op_infos[alu->op].input_types[i]))
         bit_size = s->bit_size;
      for (j = 0; j < s->num_components; j++)
         src[i][j] = cv_make(ev_def_component(e, s, alu->src[i].swizzle[j]),
                             s->bit_size);
      srcs[i] = src[i];
   }
   if (e->bad)
      return 0;

   /* The typed operations know their own sizes; Mesa's default is 32. */
   if (bit_size == 0)
      bit_size = 32;

   mufu = ev_mufu_flushes && (alu->op == nir_op_fexp2 || alu->op == nir_op_flog2 || alu->op == nir_op_frsq);
   if (mufu)
      src[0][0].f32 = ev_flushed(src[0][0].f32);
   nir_eval_const_opcode(alu->op, dest, NULL, alu->def.num_components,
                         bit_size, srcs, 0);
   if (mufu)
      dest[0].f32 = ev_flushed(dest[0].f32);
   return cv_get(dest[comp], alu->def.bit_size);
}

/*
 * The value a kernel stores to the address of its parameter: the kernel is
 * built and lowered, and the stored value is computed with the evaluator.
 * Returns false when the kernel is refused or a value cannot be computed.
 */
bool
eval_stored(void *ctx, const char *body, const char *entry,
            struct ptx_diag *diag, uint64_t *value)
{
   return eval_stored_text(ctx, ralloc_asprintf(ctx, "%s%s", test_header, body), entry, diag, value);
}

/* The same for a whole module: the text names its own version and targets. */
bool
eval_stored_text(void *ctx, const char *text, const char *entry,
                 struct ptx_diag *diag, uint64_t *value)
{
   nir_shader *s = NULL;
   struct ptx_module *m;
   nir_intrinsic_instr *st;
   struct ev e = { 0 };

   /* A caller's failure print reads diag.msg: never leave it as found. */
   memset(diag, 0, sizeof(*diag));
   m = ptx_parse(ctx, text, strlen(text), diag);
   if (m)
      s = ptx_to_nak_nir(ctx, m, entry, NULL, NULL, diag);
   st = s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   if (s) {
      e.cdata = s->constant_data;
      e.csize = s->constant_data_size;
      e.shader = s;
   }
   if (!st) {
      if (!diag->msg[0])
         snprintf(diag->msg, sizeof(diag->msg), "no store to the parameter of the kernel");
      return false;
   }

   *value = ev_def(&e, st->src[0].ssa);
   if (e.bad) {
      snprintf(diag->msg, sizeof(diag->msg), "the value cannot be computed");
      return false;
   }
   return true;
}

uint64_t
ev_def(struct ev *e, nir_def *d)
{
   unsigned i;
   uint64_t v;

   for (i = 0; i < e->n; i++) {
      if (e->key[i] == d)
         return e->val[i];
   }
   v = nir_def_instr(d)->type == nir_instr_type_phi ? ev_phi(e, nir_instr_as_phi(nir_def_instr(d))) : ev_def_uncached(e, d);
   if (e->n < ARRAY_SIZE(e->key)) {
      e->key[e->n] = d;
      e->val[e->n++] = v;
   } else {
      e->bad = true;
   }
   return v;
}

/*
 * One case of a feature test: build the kernel of the body, evaluate the
 * 32-bit value it stores, compare it with the reference and print a wrong one
 * (the first PTX_TEST_MAX_FAILURES of the group, counted in shown).  The body
 * belongs to the caller's context.  Returns true when the value is right.
 */
bool
eval_case64(const char *body, const char *entry, uint64_t want,
            unsigned *shown, const char *what, ...)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   uint64_t got = 0;
   bool stored = eval_stored(ctx, body, entry, &diag, &got);
   bool ok = stored && got == want;
   va_list ap;

   if (!ok && (*shown)++ < PTX_TEST_MAX_FAILURES) {
      printf("# ");
      va_start(ap, what);
      vprintf(what, ap);
      va_end(ap);
      printf(": got %#llx want %#llx (%s)\n", (unsigned long long)got,
             (unsigned long long)want, stored ? "wrong value" : diag.msg);
   }
   ralloc_free(ctx);
   return ok;
}

bool
eval_case(const char *body, const char *entry, uint64_t want,
          unsigned *shown, const char *what, ...)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   uint64_t got = 0;
   bool stored = eval_stored(ctx, body, entry, &diag, &got);
   bool ok = stored && (uint32_t)got == (uint32_t)want;
   va_list ap;

   if (!ok && (*shown)++ < PTX_TEST_MAX_FAILURES) {
      printf("# ");
      va_start(ap, what);
      vprintf(what, ap);
      va_end(ap);
      printf(": got %#x want %#x (%s)\n", (uint32_t)got, (uint32_t)want,
             stored ? "wrong value" : diag.msg);
   }
   ralloc_free(ctx);
   return ok;
}

/* The value of the def in another lane of the warp. */
static uint64_t
ev_lane(struct ev *e, nir_def *d, unsigned lane)
{
   struct ev o = { .lane = lane };
   uint64_t v;

   memcpy(o.in, e->in, sizeof(o.in));
   v = ev_def(&o, d);
   if (o.bad)
      e->bad = true;
   return v;
}

/* The ballot of a predicate over the 32 lanes of a warp. */
static uint64_t
ev_ballot(struct ev *e, nir_def *pred)
{
   uint64_t bits = 0;
   unsigned lane;

   for (lane = 0; lane < 32; lane++) {
      if (ev_lane(e, pred, lane))
         bits |= 1ull << lane;
   }
   return bits;
}

/* The identity of a reduction of the warp. */
static uint64_t
ev_redux_identity(nir_op op)
{
   switch (op) {
   case nir_op_iand:
      return 0xffffffffu;
   case nir_op_imin:
      return 0x7fffffffu;
   case nir_op_imax:
      return 0x80000000u;
   case nir_op_umin:
      return 0xffffffffu;
   case nir_op_iadd:
   case nir_op_ior:
   case nir_op_ixor:
   case nir_op_umax:
      return 0;
   default:
      return 0;
   }
}

/* One lane of a reduction of the warp, combined into the value so far. */
static uint64_t
ev_redux_combine(struct ev *e, nir_op op, uint64_t a, uint64_t b)
{
   switch (op) {
   case nir_op_iadd:
      return (uint32_t)(a + b);
   case nir_op_iand:
      return a & b;
   case nir_op_ior:
      return a | b;
   case nir_op_ixor:
      return a ^ b;
   case nir_op_imin:
      return (int32_t)a < (int32_t)b ? a : b;
   case nir_op_imax:
      return (int32_t)a > (int32_t)b ? a : b;
   case nir_op_umin:
      return (uint32_t)a < (uint32_t)b ? a : b;
   case nir_op_umax:
      return (uint32_t)a > (uint32_t)b ? a : b;
   default:
      e->bad = true;
      return a;
   }
}

/* The reduction of the warp: every lane's value, combined. */
static uint64_t
ev_redux(struct ev *e, nir_intrinsic_instr *i)
{
   nir_op op = nir_intrinsic_reduction_op(i);
   uint64_t acc = ev_redux_identity(op);
   unsigned lane;

   for (lane = 0; lane < 32; lane++)
      acc = ev_redux_combine(e, op, acc, ev_lane(e, i->src[0].ssa, lane));
   return acc;
}

/* The value of one component of a def. */
static uint64_t
ev_def_component(struct ev *e, nir_def *d, unsigned comp)
{
   nir_instr *instr = nir_def_instr(d);

   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *i = nir_instr_as_intrinsic(instr);

      /*
       * The invocation id of a block has three components: the lane of the
       * warp is the x one, and the others are zero for the one-warp kernels
       * of the tests.
       */
      if (i->intrinsic == nir_intrinsic_load_local_invocation_id)
         return comp == 0 ? e->lane : 0;
   }

   /* A constant of several components: the component asked for. */
   if (instr->type == nir_instr_type_load_const)
      return cv_get(nir_instr_as_load_const(instr)->value[comp], d->bit_size);

   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);

      /*
       * A one-component instruction goes through the cache of ev_def; only a
       * packed one (a vector) is evaluated per component, and those are few.
       */
      if (alu->def.num_components == 1)
         return ev_def(e, d);
      return ev_alu_component(e, alu, comp);
   }

   return ev_def(e, d);
}

/* The value of the constant data at an offset: little endian. */
static uint64_t
ev_const_read(struct ev *e, uint64_t offset, unsigned bits)
{
   uint64_t v = 0;
   unsigned i, bytes = bits / 8;

   if (offset + bytes > e->csize) {
      e->bad = true;
      return 0;
   }
   for (i = 0; i < bytes; i++)
      v |= (uint64_t)e->cdata[offset + i] << (8 * i);
   return v;
}

/*
 * CloudBSD fork (Track #3063): a read of the parameters of the kernel (constant buffer 0) of 64 bits is two words of e->in; one of 16
 * bits or less is the low bits of its word, shifted by the byte offset inside the word.
 */
static uint64_t
ldc_param_read(struct ev *e, const nir_intrinsic_instr *i)
{
   uint64_t off = nir_src_as_uint(i->src[1]), v = e->in[off / 4];
   unsigned shift = (off % 4) * 8;

   if (i->def.bit_size == 64)
      return v | ((uint64_t)(off / 4 + 1 < ARRAY_SIZE(e->in) ? e->in[off / 4 + 1] : 0) << 32);
   return v >> shift;
}

/*
 * A phi after an if: the value of the branch the condition takes (only that branch is evaluated, so a long path that is not taken costs
 * nothing).  The builder makes this pair and nothing else, so another shape is not computed.
 */
static uint64_t
ev_phi(struct ev *e, nir_phi_instr *phi)
{
   nir_cf_node *prev = nir_cf_node_prev(&phi->instr.block->cf_node);
   nir_if *nif;
   nir_block *pred;

   if (!prev || prev->type != nir_cf_node_if) {
      e->bad = true;
      return 0;
   }
   nif = nir_cf_node_as_if(prev);
   if (ev_def(e, nif->condition.ssa) & 1) {
      pred = nir_if_last_then_block(nif);
      e->phi_then++;
   } else {
      pred = nir_if_last_else_block(nif);
      e->phi_else++;
   }
   nir_foreach_phi_src(src, phi) {
      if (src->pred == pred)
         return ev_def(e, src->src.ssa);
   }
   e->bad = true;
   return 0;
}

static uint64_t
ev_def_uncached(struct ev *e, nir_def *d)
{
   nir_instr *instr = nir_def_instr(d);

   /*
    * The intrinsics are asked before the width is checked: a system value
    * of three components (the invocation id) is read by a swizzle that takes
    * one of them, and the swizzle evaluates its source as one value.
    */
   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *i = nir_instr_as_intrinsic(instr);

      if (i->intrinsic == nir_intrinsic_load_subgroup_invocation)
         return e->lane;
      if (i->intrinsic == nir_intrinsic_load_scratch && e->shader)
         return ev_scratch_load(e, i);
      if (i->intrinsic == nir_intrinsic_ballot)
         return ev_ballot(e, i->src[0].ssa);
      if (i->intrinsic == nir_intrinsic_reduce)
         return ev_redux(e, i);
      if (i->intrinsic == nir_intrinsic_ldc_nv &&
          nir_src_is_const(i->src[0]) &&
          nir_src_as_uint(i->src[0]) == PTX_CBUF_INDEX &&
          nir_src_is_const(i->src[1]) &&
          nir_src_as_uint(i->src[1]) / 4 < ARRAY_SIZE(e->in))
         return ldc_param_read(e, i);
      if (i->intrinsic == nir_intrinsic_ldc_nv &&
          nir_src_is_const(i->src[0]) &&
          nir_src_as_uint(i->src[0]) == PTX_CBUF_CONST_INDEX)
         return ev_const_read(e, ev_def(e, i->src[1].ssa), i->def.bit_size);
      e->bad = true;
      return 0;
   }

   if (d->num_components != 1) {
      e->bad = true;
      return 0;
   }

   switch (instr->type) {
   case nir_instr_type_load_const:
      return cv_get(nir_instr_as_load_const(instr)->value[0], d->bit_size);

   case nir_instr_type_alu:
      return ev_alu_component(e, nir_instr_as_alu(instr), 0);

   default:
      e->bad = true;
      return 0;
   }
}
