/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/lower.c: the lowering of the NIR of the builder for NAK, in the
 * libnvptx front end of native CUDA (CloudBSD fork).
 *
 * The builder (the files of middle/) gives a function that is valid NIR but is not what
 * NAK reads: the state spaces are arrays that are reached through
 * dereferences, the control flow is a graph of blocks that jump to each
 * other, and the registers are variables.  This file turns it into what NAK
 * reads, in this order:
 *
 *   1. the memory: a read or a write of a state space becomes the memory
 *      operation of its space.  The address of PTX is the byte offset the
 *      builder keeps, so the operations take it as it is:
 *        .global  an access with the 64-bit address (the address of PTX is
 *                 the address of the device)
 *        .shared  an access with the 32-bit offset into the shared memory
 *        .local   a scratch access with the 32-bit offset
 *        .param   a read of the constant buffer of the launch, at the base
 *                 of the parameters plus the offset (see ptx_nir.h)
 *   2. the control flow: nir_lower_goto_ifs makes the blocks and the jumps
 *      into ifs and loops, and nir_lower_returns takes the returns of the
 *      middle of a function out;
 *   3. the registers: nir_lower_vars_to_ssa makes the variables of a
 *      function SSA values, with the phi nodes the loops and the ifs need;
 *   4. the launch system values: the grid size and the block size of a
 *      launch are not registers of the hardware, so they are read from the
 *      constant buffer of the launch.  A block size that the kernel fixes
 *      with .reqntid is a constant.
 */

#include "ptx_nir.h"
#include "ptx_nir_insns.h"

#include "nir_builder.h"
#include "util/ralloc.h"
#include "util/u_math.h"

#include <stdarg.h>
#include <string.h>

struct lower_ctx {
   bool failed;
   struct ptx_diag diag;
};

/*
 * Report the first error of the lowering.  The line is the line of the
 * statement the error is about; the column is not reported: the builder
 * reports the line of a statement, not the column of a word in it.
 */
static void
lower_fail(struct lower_ctx *ctx, unsigned line, const char *fmt, ...)
{
   va_list ap;

   if (ctx->failed)
      return;

   ctx->failed = true;
   ctx->diag.line = line;
   ctx->diag.col = 1;

   va_start(ap, fmt);
   vsnprintf(ctx->diag.msg, sizeof(ctx->diag.msg), fmt, ap);
   va_end(ap);
}

/*
 * The line of a function of the module, or 0 when the module does not hold
 * it.  The NIR does not carry the line of the function it came from, so the
 * lowering asks the module.
 */
static unsigned
line_of_func(const struct ptx_module *module, const char *name)
{
   unsigned i;

   if (!module || !name)
      return 0;

   for (i = 0; i < module->nfuncs; i++)
      if (!strcmp(module->funcs[i].name, name))
         return module->funcs[i].line;

   return 0;
}

/*
 * The line of the first kernel of the module that is not the one that was
 * built: the lowering takes one kernel, and the other one is what it names
 * when the shader holds more than one.
 */
static unsigned
line_of_other_kernel(const struct ptx_module *module, const char *name)
{
   unsigned i;

   if (!module)
      return 0;

   for (i = 0; i < module->nfuncs; i++)
      if (module->funcs[i].is_entry &&
          (!name || strcmp(module->funcs[i].name, name) != 0))
         return module->funcs[i].line;

   return 0;
}

/*
 * The state space and the address of a memory access of the builder: the
 * dereference is a cast of an element of the array of a space, and the index
 * of the element is the address.  NULL when the dereference has another
 * shape, which the builder does not make.
 */
static nir_variable *
space_of_access(nir_deref_instr *deref, nir_def **addr)
{
   nir_deref_instr *elem, *root;

   if (deref->deref_type != nir_deref_type_cast)
      return NULL;

   elem = nir_src_as_deref(deref->parent);
   if (!elem || elem->deref_type != nir_deref_type_array)
      return NULL;

   root = nir_src_as_deref(elem->parent);
   if (!root || root->deref_type != nir_deref_type_var)
      return NULL;

   *addr = elem->arr.index.ssa;
   return root->var;
}

/* The access of the builder as the memory operation of its space. */
static bool
lower_access(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct lower_ctx *ctx = data;
   bool is_load = intr->intrinsic == nir_intrinsic_load_deref;
   nir_deref_instr *deref;
   nir_variable *var;
   nir_def *addr = NULL, *res = NULL, *off;
   unsigned bits, bytes, comps;

   if (intr->intrinsic != nir_intrinsic_load_deref &&
       intr->intrinsic != nir_intrinsic_store_deref)
      return false;

   deref = nir_src_as_deref(intr->src[0]);
   if (!deref || !nir_deref_mode_is_one_of(deref, nir_var_mem_ssbo |
                                                     nir_var_mem_global |
                                                     nir_var_mem_shared |
                                                     nir_var_mem_constant |
                                                     nir_var_shader_temp))
      return false;

   var = space_of_access(deref, &addr);
   if (!var)
      return false;

   bits = is_load ? intr->def.bit_size : intr->src[1].ssa->bit_size;
   /*
    * CloudBSD fork: ld and st with .v2 and .v4 access a vector: one access
    * of comps elements, aligned as the whole vector (the ISA requires it).
    */
   comps = is_load ? intr->def.num_components
                   : intr->src[1].ssa->num_components;
   bytes = bits / 8 * comps;
   b->cursor = nir_before_instr(&intr->instr);

   /* Every space but the global one is addressed with 32 bits. */
   off = var->data.mode == nir_var_mem_global ? addr : nir_u2u32(b, addr);

   switch (var->data.mode) {
   case nir_var_mem_global:
      if (is_load) {
         res = nir_load_global(b, comps, bits, addr, .align_mul = bytes,
                               .align_offset = 0);
      } else {
         nir_store_global(b, intr->src[1].ssa, addr, .align_mul = bytes,
                          .align_offset = 0, .write_mask = BITFIELD_MASK(comps));
      }
      break;

   case nir_var_mem_shared:
      if (is_load) {
         res = nir_load_shared(b, comps, bits, off, .base = 0, .align_mul = bytes,
                               .align_offset = 0);
      } else {
         nir_store_shared(b, intr->src[1].ssa, off, .base = 0,
                          .align_mul = bytes, .align_offset = 0,
                          .write_mask = BITFIELD_MASK(comps));
      }
      break;

   case nir_var_shader_temp:
      if (is_load) {
         res = nir_load_scratch(b, comps, bits, off, .align_mul = bytes,
                                .align_offset = 0);
      } else {
         nir_store_scratch(b, intr->src[1].ssa, off, .align_mul = bytes,
                           .align_offset = 0, .write_mask = BITFIELD_MASK(comps));
      }
      break;

   case nir_var_mem_constant:
      if (!is_load) {
         lower_fail(ctx, 0, "a store to the constant data is not supported");
         return false;
      }
      res = nir_ldc_nv(b, comps, bits, nir_imm_int(b, PTX_CBUF_CONST_INDEX), off,
                       .access = ACCESS_CAN_REORDER, .align_mul = bytes,
                       .align_offset = 0);
      break;

   case nir_var_mem_ssbo:
      if (!is_load) {
         /* The parameters of a kernel are the launch's: they are read only. */
         /*
          * The builder refuses a store to the parameter space with the line
          * of the instruction (ptx_nir_lower_mem); this is the last word of the
          * lowering, for a shader that was not built by the builder.
          */
         lower_fail(ctx, 0, "a store to the parameter space is not supported "
                            "yet");
         return false;
      }
      res = nir_ldc_nv(b, comps, bits, nir_imm_int(b, PTX_CBUF_INDEX),
                       nir_iadd_imm(b, off, PTX_CBUF_PARAMS),
                       .access = ACCESS_CAN_REORDER, .align_mul = bytes,
                       .align_offset = 0);
      break;

   default:
      return false;
   }

   if (res)
      nir_def_rewrite_uses(&intr->def, res);
   nir_instr_remove(&intr->instr);
   return true;
}

/*
 * A pass over the intrinsics of every function.  The builder's functions are
 * not structured yet when the memory is lowered, and the passes of NIR that
 * walk the tree of a function need a structured one: this walks the blocks.
 */
typedef bool (*intrinsic_cb)(nir_builder *b, nir_intrinsic_instr *intr,
                             void *data);

static void
for_each_intrinsic(nir_shader *shader, intrinsic_cb cb, void *data)
{
   nir_foreach_function_impl(impl, shader) {
      nir_builder b = nir_builder_create(impl);

      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type == nir_instr_type_intrinsic)
               cb(&b, nir_instr_as_intrinsic(instr), data);
         }
      }
      nir_progress(true, impl, nir_metadata_none);
   }
}

/* One 32-bit value of the constant buffer of the launch. */
static nir_def *
launch_u32(nir_builder *b, unsigned offset)
{
   return nir_ldc_nv(b, 1, 32, nir_imm_int(b, PTX_CBUF_INDEX),
                     nir_imm_int(b, offset), .access = ACCESS_CAN_REORDER,
                     .align_mul = 4, .align_offset = 0);
}

/* Three 32-bit values of the constant buffer of the launch. */
static nir_def *
launch_uvec3(nir_builder *b, unsigned offset)
{
   return nir_vec3(b, launch_u32(b, offset), launch_u32(b, offset + 4),
                   launch_u32(b, offset + 8));
}

static bool
lower_launch_values(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const nir_shader *shader = b->shader;
   nir_def *res;

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_num_workgroups:
      res = launch_uvec3(b, PTX_CBUF_NCTAID);
      break;

   case nir_intrinsic_load_workgroup_size:
      if (shader->info.workgroup_size_variable) {
         res = launch_uvec3(b, PTX_CBUF_NTID);
      } else {
         res = nir_imm_ivec3(b, shader->info.workgroup_size[0],
                             shader->info.workgroup_size[1],
                             shader->info.workgroup_size[2]);
      }
      break;

   default:
      return false;
   }

   nir_def_rewrite_uses(&intr->def, res);
   nir_instr_remove(&intr->instr);
   return true;
}

/* The bytes the space of the variable holds. */
static unsigned
space_bytes(const nir_variable *var)
{
   int size = glsl_array_size(var->type);

   return size > 0 ? size : 0;
}

/* Is a dereference of a state space left after the memory is lowered? */
static bool
deref_left(nir_shader *shader)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_deref &&
                nir_deref_mode_is_one_of(nir_instr_as_deref(instr),
                                         nir_var_mem_ssbo | nir_var_mem_global |
                                            nir_var_mem_shared |
                                            nir_var_mem_constant |
                                            nir_var_shader_temp))
               return true;
         }
      }
   }
   return false;
}

/* The folding of constants that decides which branches are dead. */
static void
fold_constants(nir_shader *shader)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, shader, nir_opt_constant_folding);
      NIR_PASS(progress, shader, nir_opt_copy_prop);
      NIR_PASS(progress, shader, nir_opt_if, 0);
      NIR_PASS(progress, shader, nir_opt_dead_cf);
      NIR_PASS(progress, shader, nir_opt_remove_phis);
      NIR_PASS(progress, shader, nir_opt_dce);
   } while (progress);
}

bool
ptx_nir_lower(struct nir_shader *shader, const struct ptx_module *module,
              struct ptx_diag *diag)
{
   struct lower_ctx ctx;
   struct ptx_nir_mark_left left = { 0 };
   nir_function_impl *entry = NULL;
   unsigned nentries = 0;

   memset(&ctx, 0, sizeof(ctx));

   nir_foreach_function(func, shader) {
      if (func->is_entrypoint) {
         entry = func->impl;
         nentries++;
      }
   }

   if (nentries != 1) {
      /* The line of the kernel that is not the one that was built. */
      lower_fail(&ctx, line_of_other_kernel(module, entry ? entry->function->name
                                                           : NULL),
                 "the shader holds %u kernels: it must hold one", nentries);
      goto fail;
   }

   /* The parameters of the kernel must fit the constant buffer. */
   nir_foreach_variable_with_modes(var, shader, nir_var_mem_ssbo) {
      if (space_bytes(var) > PTX_CBUF_MAX_PARAM_BYTES) {
         lower_fail(&ctx, line_of_func(module, entry->function->name),
                    "the parameters of the kernel %s weigh %u bytes: "
                    "the limit is %u bytes",
                    entry->function->name,
                    space_bytes(var), PTX_CBUF_MAX_PARAM_BYTES);
         goto fail;
      }
   }

   for_each_intrinsic(shader, lower_access, &ctx);
   if (ctx.failed)
      goto fail;

   nir_lower_goto_ifs(shader);
   nir_lower_returns(shader);

   /* The derefs of the spaces are dead now, and so are the spaces. */
   nir_opt_dce(shader);
   if (deref_left(shader)) {
      lower_fail(&ctx, 0, "an access to a state space has a shape that is "
                           "not supported yet");
      goto fail;
   }
   nir_foreach_variable_with_modes_safe(var, shader,
                                        nir_var_mem_ssbo | nir_var_mem_global |
                                           nir_var_mem_shared |
                                           nir_var_mem_constant |
                                           nir_var_shader_temp) {
      exec_node_remove(&var->node);
   }
   nir_lower_vars_to_ssa(shader);
   nir_opt_copy_prop(shader);
   nir_opt_dce(shader);

   /* A recursion deeper than the copies is allowed when the constants end it: fold them, and a mark left is a refusal. */
   if (ptx_nir_recursion_mark_left(shader, module, NULL))
      fold_constants(shader);
   if (ptx_nir_recursion_mark_left(shader, module, &left)) {
      if (left.unconditional)
         lower_fail(&ctx, left.line, "%s calls %s here, and the recursion goes deeper than the %u copies of a function that this "
                                      "compiler builds (the limit is %u): no value that the program computes at run time ends it "
                                      "sooner", left.caller, left.callee, PTX_NIR_RECURSION_INSTANCES, PTX_NIR_RECURSION_INSTANCES);
      else
         lower_fail(&ctx, left.line, "%s calls %s here, and a function calls itself deeper than %u levels and the arguments of "
                                      "the calls do not end it (the depth is not decided by constants): recursion on the input "
                                      "is not supported", left.caller, left.callee, PTX_NIR_RECURSION_INSTANCES);
      goto fail;
   }

   nir_shader_intrinsics_pass(shader, lower_launch_values, nir_metadata_none,
                              NULL);
   nir_opt_dce(shader);

   /* bar.warp.sync is accepted where the warp is provably together (the card runs it there) and refused in other code, with no switch: on
    * the one card tried a barrier met at different places by lanes of different paths does not end. */
   {
      unsigned divergent = ptx_nir_divergent_warp_syncs(shader);

      if (divergent) {
         lower_fail(&ctx, line_of_func(module, entry->function->name),
                    "%u bar.warp.sync not provably executed by the whole warp together (a branch, a return or a member mask that depends on a "
                    "thread number, or a loaded value; it hangs on the one card tried, sm_86): move it out of the branch, or make the condition "
                    "and the mask the same for the warp (kernel %s)",
                    divergent, entry->function->name);
         goto fail;
      }
   }

   nir_validate_shader(shader, "ptx_nir_lower");

   if (diag)
      memset(diag, 0, sizeof(*diag));
   return true;

fail:
   if (diag)
      *diag = ctx.diag;
   return false;
}

struct nir_shader *
ptx_to_nak_nir(void *mem_ctx, const struct ptx_module *module,
               const char *entry,
               const struct nir_shader_compiler_options *options,
               struct ptx_nir_out *out, struct ptx_diag *diag)
{
   struct ptx_nir_params params = { entry, options, out };
   struct nir_shader *shader = ptx_to_nir_ex(mem_ctx, module, &params, diag);

   if (!shader)
      return NULL;

   if (!ptx_nir_lower(shader, module, diag))
      return NULL;

   return shader;
}
