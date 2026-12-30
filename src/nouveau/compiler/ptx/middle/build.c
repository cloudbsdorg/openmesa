/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/build.c: the NIR builder of libnvptx, the PTX front end of native CUDA
 * (CloudBSD fork).
 *
 * The builder turns the syntax tree of a PTX module into NIR: every function
 * of the module becomes a NIR function and the entry functions of the module
 * become the entry points of a compute shader.
 *
 * The model
 * --------
 *
 * PTX has one flat address space: an address is a 64-bit integer and the
 * arithmetic on the addresses is integer arithmetic.  NIR has no flat
 * address space: a pointer names a memory space and the arithmetic on the
 * addresses is the arithmetic on the indices of an array.
 *
 * The builder therefore gives every state space of the module one NIR
 * variable: a byte-addressed array.  An address is a byte offset into the
 * variable of its space, so the arithmetic of PTX stays the arithmetic of
 * NIR: the offsets are 64-bit integers and they are added, subtracted and
 * multiplied as they are.
 *
 *   .param   the parameters of every function of the module
 *   .global  the memory the kernel works on
 *   .shared  the memory the invocations of a work group share
 *   .local   the memory of one invocation
 *
 * The parameter space holds the arguments of the kernels and the parameters
 * of the functions of the module.  It is a variable of its own because PTX
 * writes to it: a function that calls another one writes the arguments of
 * the call into the parameter space and the callee reads them there.
 *
 * The registers of a function are NIR variables of the mode
 * nir_var_function_temp.  They hold the value of the register until the
 * next instruction writes to it.  They are not SSA values yet: the pass
 * that turns the variables of a function into SSA values
 * (nir_lower_vars_to_ssa) needs a structured function, and the builder
 * does not build one yet.
 *
 * What the builder does not do: it does not touch the vector types, it does
 * not call a function through a register and it does not follow a recursive
 * call.  A call to a function of the module is inlined (call.c) and the
 * barriers, fences and shuffles are built (sync.c).  What it refuses, it
 * refuses with a message that names it.
 */

#include "ptx_nir_private.h"

/* The options of the shader.  The shader keeps the pointer to them. */
static const struct nir_shader_compiler_options ptx_nir_options = { 0 };

/*
 * The variable that holds a state space.
 *
 * The global space stands for the memory the kernel works on.  Its size is
 * not known when the module is read, so the variable that holds it has the
 * size of a run time array and every access to it uses an index that is only
 * known at run time.  The other spaces are arrays of bytes whose length NIR
 * keeps in 32 bits: ptx_nir_layout_module has refused a space that needs more.
 */
static bool
make_arena(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
           const char *name, nir_variable_mode mode, bool runtime_size,
           unsigned line)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type;

   arena->mode = mode;

   if (runtime_size) {
      type = glsl_array_type(glsl_uint8_t_type(), 0, 1);
   } else {
      /*
       * CloudBSD fork: the size of the space is the length of the array of
       * the variable, and NIR keeps that length in a signed int.  The check
       * of the room (ptx_nir_check_room) has the owner of the space and the line of
       * the declaration that took it; this one is the last word of the
       * builder, and it must not vanish in a release build.
       */
      if (arena->used > PTX_NIR_MAX_SPACE_BYTES) {
         ptx_nir_fail(ctx, line, "the %s space of %llu bytes is too large: the limit "
                         "is %llu bytes", ptx_nir_space_names[space],
                      (unsigned long long)arena->used,
                      (unsigned long long)PTX_NIR_MAX_SPACE_BYTES);
         return false;
      }

      type = glsl_array_type(glsl_uint8_t_type(),
                             arena->used ? (unsigned)arena->used : 1, 1);
   }

   arena->var = nir_variable_create(ctx->shader, mode, type, name);
   return true;
}

/*
 * The registers a thread may use, from the size of its block: the register
 * file of 65536 over the threads (the block rounded up to whole groups of 4
 * warps), in multiples of 8, at most 255.  This is the budget NAK gives the
 * kernel (nak/ir.rs, gpr_limit_from_local_size); a block that is set at
 * launch is taken at the hardware's 1024 threads.
 */
#define PTX_NIR_REGISTER_FILE 65536u
#define PTX_NIR_MAX_GPRS 255u
#define PTX_NIR_WARP_GROUP 128u
#define PTX_NIR_GPR_UNIT 8u
#define PTX_NIR_MAX_THREADS 1024u

static unsigned
register_budget(const struct ptx_nir_wg *wg)
{
   unsigned threads = wg->kind == WG_NONE
      ? PTX_NIR_MAX_THREADS : wg->size[0] * wg->size[1] * wg->size[2];
   unsigned budget;

   threads = DIV_ROUND_UP(threads, PTX_NIR_WARP_GROUP) * PTX_NIR_WARP_GROUP;
   budget = PTX_NIR_REGISTER_FILE / threads;
   budget -= budget % PTX_NIR_GPR_UNIT;
   return MIN2(budget, PTX_NIR_MAX_GPRS);
}

/*
 * .maxnreg caps the registers of a thread.  NAK takes its budget from the
 * size of the block only and has no field for a cap, so a cap below that
 * budget cannot be kept, and the kernel is refused instead of compiled with
 * more registers than it asked for.  A cap at or above the budget changes
 * nothing and passes.
 */
static bool
check_maxnreg(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
              const struct ptx_nir_wg *wg)
{
   unsigned budget;

   if (!func->maxnreg)
      return true;
   budget = register_budget(wg);
   if (func->maxnreg >= budget)
      return true;

   ptx_nir_fail(ctx, func->line, "the kernel %s asks for at most %u registers with "
                         ".maxnreg, and the compiler gives a kernel the %u its "
                         "block size allows and no fewer: .maxnreg is not applied "
                         "below that budget; remove it, or ask for a number of "
                         "at least %u", func->name, func->maxnreg, budget, budget);
   return false;
}

/*
 * The work group of the shader.  A shader has one work group size, so the
 * kernels of a module must agree: all of them name the same .reqntid, or the
 * same .maxntid, or none of them names one.  With .reqntid the size is
 * fixed.  Otherwise it is set at launch, and a .maxntid is kept as the bound
 * in the hint the shader info has for the size.
 */
static bool
set_workgroup_size(struct ptx_nir_ctx *ctx)
{
   struct ptx_nir_wg wg = { WG_NONE, { 0, 0, 0 } };
   const struct ptx_func *first = NULL;
   unsigned i, j;

   for (i = 0; i < ctx->nlayouts; i++) {
      const struct ptx_func *func = ctx->layouts[i].func;
      struct ptx_nir_wg mine;

      if (!func->is_entry)
         continue;

      if (!ptx_nir_kernel_workgroup(ctx, func, &mine) ||
          !check_maxnreg(ctx, func, &mine))
         return false;

      if (!first) {
         first = func;
         wg = mine;
         continue;
      }

      if ((mine.kind == WG_NONE) != (wg.kind == WG_NONE)) {
         const struct ptx_func *none = mine.kind == WG_NONE ? func : first;
         const struct ptx_func *named = mine.kind == WG_NONE ? first : func;

         ptx_nir_fail(ctx, func->line, "the kernel %s names no work group size but "
                               "the kernel %s does: add .reqntid or .maxntid "
                               "to %s, or remove it from %s", none->name,
                      named->name, none->name, named->name);
         return false;
      }

      if (mine.kind != wg.kind) {
         ptx_nir_fail(ctx, func->line, "the kernel %s gives its work group size with "
                               "%s and the kernel %s with %s: use the same "
                               "directive in both", func->name,
                      mine.kind == WG_EXACT ? ".reqntid" : ".maxntid", first->name,
                      wg.kind == WG_EXACT ? ".reqntid" : ".maxntid");
         return false;
      }

      if (memcmp(mine.size, wg.size, sizeof(wg.size))) {
         ptx_nir_fail(ctx, func->line, "the kernel %s names the work group size "
                               "%u, %u, %u and the kernel %s names %u, %u, %u",
                      func->name, mine.size[0], mine.size[1], mine.size[2],
                      first->name, wg.size[0], wg.size[1], wg.size[2]);
         return false;
      }
   }

   /*
    * CloudBSD fork: PTX flushes a denormal only where the instruction says
    * .ftz (middle/ftz.c flushes by itself), so the shader preserves denormals
    * at every width: NAK sets FTZ on f32 when the shader says nothing.
    */
   ctx->shader->info.float_controls_execution_mode = FLOAT_CONTROLS_DENORM_PRESERVE_FP16 |
                                                     FLOAT_CONTROLS_DENORM_PRESERVE_FP32 |
                                                     FLOAT_CONTROLS_DENORM_PRESERVE_FP64;

   ctx->shader->info.workgroup_size_variable = wg.kind != WG_EXACT;
   for (j = 0; j < 3; j++) {
      ctx->shader->info.workgroup_size[j] = wg.kind == WG_EXACT ? wg.size[j] : 0;
      ctx->shader->info.cs.workgroup_size_hint[j] =
         wg.kind == WG_BOUND ? wg.size[j] : 0;
   }

   return true;
}

/*
 * The name of every function of the module, with its index: the walk of the
 * calls looks the callees up in it, so that it does not scan the functions
 * of the module at every call.
 */
static void
build_funcs_by_name(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   unsigned i;

   /*
    * The first function of a name wins, as the scan it replaces did, except
    * that a definition wins over a prototype of the name that came before
    * it: the compiler writes the prototypes ahead of the code.
    */
   for (i = 0; i < module->nfuncs; i++) {
      void *prev = ptx_nir_hash_find(ctx->funcs_by_name, module->funcs[i].name);

      if (!prev ||
          (!module->funcs[(uintptr_t)prev - 1].has_body &&
           module->funcs[i].has_body))
         _mesa_hash_table_insert(ctx->funcs_by_name, module->funcs[i].name,
                                 (void *)(uintptr_t)(i + 1));
   }
}

/* The line of the module: the line of its first function. */
static unsigned
line_of_module(const struct ptx_module *module)
{
   return module && module->nfuncs ? module->funcs[0].line : 0;
}

/* The variable of every state space, and the constant data in the shader. */
static bool
make_arenas(struct ptx_nir_ctx *ctx, unsigned line)
{
   struct ptx_nir_arena *cnst = &ctx->arenas[PTX_NIR_CONST];

   if (!make_arena(ctx, PTX_NIR_PARAM, "param", nir_var_mem_ssbo, false, line) ||
       !make_arena(ctx, PTX_NIR_GLOBAL, "global", nir_var_mem_global, true,
                   line) ||
       !make_arena(ctx, PTX_NIR_SHARED, "shared", nir_var_mem_shared, false,
                   line) ||
       !make_arena(ctx, PTX_NIR_LOCAL, "local", nir_var_shader_temp, false,
                   line) ||
       !make_arena(ctx, PTX_NIR_CONST, "const", nir_var_mem_constant, false,
                   line))
      return false;

   /* CloudBSD fork: the values of the initialized objects (constdata.c). */
   if (cnst->used) {
      ctx->shader->constant_data_size = (unsigned)cnst->used;
      ctx->shader->constant_data = ralloc_memdup(ctx->shader, ctx->const_data,
                                                 ctx->shader->constant_data_size);
   }

   return true;
}

/*
 * Build the NIR of a PTX module.
 *
 * See ptx_nir.h for what this returns and what it does with diag.
 */
struct nir_shader *
ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
           struct ptx_diag *diag)
{
   return ptx_to_nir_ex(mem_ctx, module, NULL, diag);
}

/*
 * CloudBSD fork: the same build with the choices of a compiler: one kernel
 * of the module alone, and the options of the shader of the back end.
 */
struct nir_shader *
ptx_to_nir_ex(void *mem_ctx, const struct ptx_module *module,
              const struct ptx_nir_params *params, struct ptx_diag *diag)
{
   struct ptx_nir_ctx ctx;
   unsigned i, line;

   memset(&ctx, 0, sizeof(ctx));
   ctx.mem_ctx = mem_ctx;
   ctx.only_entry = params ? params->entry : NULL;
   ctx.out = params ? params->out : NULL;
   ctx.module = module;
   ctx.dyn_align = 1;
   ctx.symbols = ptx_nir_scope_create(&ctx, NULL);
   ctx.scope_of = _mesa_pointer_hash_table_create(mem_ctx);
   ctx.declared = _mesa_string_hash_table_create(mem_ctx);
   ctx.funcs_by_name = _mesa_string_hash_table_create(mem_ctx);

   /* The line of the module: the line of its first function. */
   line = line_of_module(module);

   if (!module) {
      ptx_nir_fail(&ctx, 0, "there is no module to build");
      goto out_fail;
   }

   if (module->address_size != 64) {
      ptx_nir_fail(&ctx, 0, "the address size %u is not supported yet",
                   module->address_size);
      goto out_fail;
   }

   /* The name of every function of the module, with its index. */
   build_funcs_by_name(&ctx, module);

   if (!ptx_nir_layout_module(&ctx, module))
      goto out_fail;

   ctx.shader = nir_shader_create(mem_ctx, MESA_SHADER_COMPUTE,
                                  params && params->options ? params->options
                                                            : &ptx_nir_options);

   if (!make_arenas(&ctx, line))
      goto out_fail;

   for (i = 0; i < ctx.nlayouts; i++) {
      /* A plain function is built where it is called, unless the module is
       * built whole. */
      if (ctx.only_entry && !ctx.layouts[i].func->is_entry)
         continue;
      if (!ptx_nir_lower_func(&ctx, &ctx.layouts[i]))
         goto out_fail;
   }

   if (!set_workgroup_size(&ctx))
      goto out_fail;

   if (!ptx_nir_resolve_relocs(&ctx))
      goto out_fail;

   /* CloudBSD fork: the room the kernel takes in the shared and local space. */
   ctx.shader->info.shared_size = (unsigned)ctx.arenas[PTX_NIR_SHARED].used;
   if (ctx.out) {
      ctx.out->dynamic_shared = ctx.ndyn != 0;
      ctx.out->dynamic_shared_offset = ctx.shader->info.shared_size;
      ctx.out->dynamic_shared_align = ctx.dyn_align;
      ctx.out->const_bytes = ctx.shader->constant_data_size;
      ctx.out->modvars = ctx.modvars;
      ctx.out->nmodvars = ctx.nmodvars;
      ctx.out->modrelocs = ctx.modrelocs;
      ctx.out->nmodrelocs = ctx.nrelocs;
      ctx.out->module_bytes = ctx.nmodvars ? MAX2(ctx.region.used, 1) : 0;
      ctx.out->module_align = ctx.nmodvars ? ctx.region_align : 1;
   }
   ctx.shader->scratch_size = (unsigned)ctx.arenas[PTX_NIR_LOCAL].used;

   /* The blocks of the functions are sorted and numbered, so that the NIR
    * can be checked and printed.
    */
   nir_foreach_function(func, ctx.shader) {
      nir_sort_unstructured_blocks(func->impl);
   }

   if (diag) {
      memset(diag, 0, sizeof(*diag));
   }

   return ctx.shader;

out_fail:
   if (diag) {
      *diag = ctx.diag;
   }

   return NULL;
}
