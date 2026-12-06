/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir/fixtures.c: the NIR builder test of libnvptx: the helpers every case uses: building, printing, counting and checking.
 */

#include "nir_test.h"

/* Print a shader into a memory stream and hand back its text. */
char *
print_shader(nir_shader *shader, size_t *len_out)
{
   struct u_memstream mem;
   char *buf = NULL;
   size_t len = 0;

   u_memstream_open(&mem, &buf, &len);
   nir_print_shader(shader, u_memstream_get(&mem));
   u_memstream_close(&mem);

   *len_out = len;
   return buf;
}

/* The NIR of a module of text. */
struct nir_shader *
build_text(void *ctx, const char *text, struct ptx_diag *diag)
{
   struct ptx_module *m;

   m = ptx_parse(ctx, text, strlen(text), diag);
   if (!m)
      return NULL;

   return ptx_to_nir(ctx, m, diag);
}

/* The header of a module of the tests. */
const char test_header[] =
   ".version 9.0\n"
   ".target sm_120\n"
   ".address_size 64\n";

/* Check that a module of text is refused with the message. */
void
check_error(const char *name, const char *body, const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = build_text(ctx, text, &diag);

   check(shader == NULL && strcmp(diag.msg, msg) == 0, name,
         "expected '%s', got '%s'", msg, shader ? "a shader" : diag.msg);

   ralloc_free(ctx);
}

/* Check that a module of text is refused with the message at the line. */
void
check_error_at(const char *name, const char *body, const char *msg,
               unsigned line)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = build_text(ctx, text, &diag);

   check(shader == NULL && strcmp(diag.msg, msg) == 0 && diag.line == line,
         name, "expected '%s' at line %u, got '%s' at line %u", msg, line,
         shader ? "a shader" : diag.msg, diag.line);

   ralloc_free(ctx);
}

/* The NIR of a module made of the header and a body; NULL when refused. */
struct nir_shader *
build_body(void *ctx, const char *body, struct ptx_diag *diag)
{
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);

   memset(diag, 0, sizeof(*diag));
   return build_text(ctx, text, diag);
}

/* How many ALU instructions of the operation does the shader hold? */
unsigned
count_alu(nir_shader *shader, nir_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               n++;
         }
      }
   }

   return n;
}

/* How many intrinsics of the kind does the shader hold? */
unsigned
count_intrinsic(nir_shader *shader, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/*
 * The offsets of the constant buffer of the launch that the shader reads,
 * and the number of them.  The test does not count the reads: the number
 * depends on the dead reads that a pass of NIR happens to remove, and it
 * says nothing.  What matters is which values are read.
 *
 * A read of the launch system values has a constant offset.  A read of a
 * parameter has the base of the parameters plus the offset of the
 * parameter, so its base is the constant of the add.
 */
unsigned
ldc_offsets(nir_shader *shader, unsigned *offsets, unsigned max)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;
            nir_def *offset;
            nir_instr *oinstr;

            if (instr->type != nir_instr_type_intrinsic)
               continue;

            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_ldc_nv)
               continue;

            offset = intr->src[1].ssa;
            oinstr = nir_def_instr(offset);
            if (!oinstr)
               continue;

            if (oinstr->type == nir_instr_type_load_const) {
               if (n < max)
                  offsets[n] = nir_instr_as_load_const(oinstr)->value[0].u32;
               n++;
               continue;
            }

            if (oinstr->type == nir_instr_type_alu &&
                nir_instr_as_alu(oinstr)->op == nir_op_iadd) {
               nir_def *base = nir_instr_as_alu(oinstr)->src[1].src.ssa;
               nir_instr *binstr = nir_def_instr(base);

               if (binstr && binstr->type == nir_instr_type_load_const) {
                  if (n < max)
                     offsets[n] = nir_instr_as_load_const(binstr)->value[0].u32;
                  n++;
               }
            }
         }
      }
   }

   return n;
}

/* Is the offset among the ones that were read? */
bool
read_offset(const unsigned *offsets, unsigned n, unsigned offset)
{
   unsigned i;

   for (i = 0; i < n; i++)
      if (offsets[i] == offset)
         return true;

   return false;
}

/* The block of the first ALU instruction of the operation, or NULL. */
nir_block *
block_of_alu(nir_shader *shader, nir_op op)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               return block;
         }
      }
   }

   return NULL;
}

/* Is the block reached only through a conditional jump? */
bool
is_conditional(nir_block *block)
{
   bool all = block != nir_start_block(nir_cf_node_get_function(&block->cf_node));
   unsigned n = 0;

   util_dynarray_foreach(&block->predecessors, nir_block *, entry) {
      const nir_block *pred = *entry;

      n++;
      if (!pred->successors[0] || !pred->successors[1])
         all = false;
   }

   return all && n > 0;
}

/*
 * What nir_validate_shader checks but compiles away under NDEBUG, and what
 * it does not check at all: a swizzle inside its source, a jump at the end
 * of every block and an index as wide as the address it is made from.
 * Returns NULL when the shader is sane, the first thing that is not else.
 */
const char *
shader_defect(nir_shader *shader)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         if (!nir_block_ends_in_jump(block))
            return "a block does not end with a jump";

         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_deref) {
               nir_deref_instr *d = nir_instr_as_deref(instr);

               if (d->deref_type == nir_deref_type_array &&
                   d->arr.index.ssa->bit_size != 64)
                  return "an index is narrower than an address";
            }
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            for (unsigned s = 0; s < nir_op_infos[alu->op].num_inputs; s++) {
               unsigned n = alu->src[s].src.ssa->num_components;

               for (unsigned c = 0; c < alu->def.num_components; c++) {
                  if (alu->src[s].swizzle[c] >= n)
                     return "a swizzle reads a channel that is not there";
               }
            }
         }
      }
   }

   return NULL;
}

/* Build a body that must be accepted and sane, and hand back the shader. */
nir_shader *
build_sane(void *ctx, const char *name, const char *body)
{
   struct ptx_diag diag;
   nir_shader *shader = build_body(ctx, body, &diag);
   const char *defect;

   check(shader != NULL, name, "%s at %u:%u", diag.msg, diag.line, diag.col);
   if (!shader)
      return NULL;

   defect = shader_defect(shader);
   check(defect == NULL, name, "%s", defect ? defect : "");
   return shader;
}
