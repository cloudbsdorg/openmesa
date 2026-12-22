/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvptx-compile: the PTX compiler of native CUDA (CloudBSD fork, Track
 * #2426).  PTX text in on standard input, the code of the GPU out on
 * standard output: libnvptx reads the PTX, the NIR builder and its lowering
 * make NIR, and NAK makes the code.  See nvptx-compile(1).
 */

#include "report.h"
#include "ptx_nir.h"
#include "chips/ptx_chips.h"

#include "compiler/glsl_types.h"
#include "nak.h"
#include "nv_device_info.h"
#include "util/ralloc.h"

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NVPTX_INPUT_MAX (64UL * 1024 * 1024)
#define NVPTX_MAX_THREADS 1024
#define NVPTX_NAME_MAX 255 /* libcuda keeps 256 bytes with the end */
_Static_assert(NVPTX_NAME_MAX == PTX_MODDATA_NAME_MAX, "one name limit");
#define NVPTX_JSON_SCHEMA_VERSION 5

/*
 * NAK asks its user for where the graphics sample tables and the printf
 * buffer live.  A compute kernel of CUDA reads neither, so the tables name
 * nothing.
 */
const struct nak_constant_offset_info nak_const_offsets_base = { 0 };
const struct nak_constant_offset_info nak_const_offsets_turing_graphics = { 0 };

/*
 * The module data region of the module (ptx_launch.h): the same for every
 * kernel, so it is kept once, from the first kernel that was built.
 */
struct module_data {
   struct ptx_nir_modvar *vars;
   unsigned nvars;
   uint64_t bytes;
   unsigned align;
   struct ptx_nir_modvar *cvars; /* the .const objects, by offset */
   unsigned ncvars;
};

/* One compiled kernel. */
struct kernel {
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

static void
usage(FILE *f)
{
   fprintf(f,
           "usage: nvptx-compile --sm <major*10+minor> [--json] [--dry]\n"
           "                     [--libdevice <ptx>]\n"
           "       nvptx-compile --help\n"
           "Reads PTX on standard input.  Writes the code of every kernel on\n"
           "standard output (NVPTXIMG 1, see nvptx-compile(1)), or with --json\n"
           "the description of the kernels (schema version %d) without the\n"
           "code.  With --dry the module is read and the instruction forms it\n"
           "uses are reported (schema version %d with --json) and no code is\n"
           "written.  --libdevice names our libdevice as a PTX module: the\n"
           "functions the module calls are copied into it (and inlined); with\n"
           "--dry the calls that are neither in the module nor in the libdevice\n"
           "are reported on standard error.  Exit status 0 is success, 1 a\n"
           "refusal (the diagnostic is on standard error), 2 a wrong command\n"
           "line.\n",
           NVPTX_JSON_SCHEMA_VERSION, DRY_JSON_SCHEMA_VERSION);
}

static bool
read_all(FILE *f, char **text, size_t *len)
{
   size_t cap = 65536, n = 0;
   char *buf = malloc(cap);

   if (!buf)
      return false;

   for (;;) {
      size_t r;

      if (n == cap) {
         char *g;

         if (cap >= NVPTX_INPUT_MAX) {
            /* The buffer is full at the limit: one more byte is too much. */
            if (fgetc(f) == EOF)
               break;
            free(buf);
            fprintf(stderr, "nvptx-compile: the PTX is larger than %lu bytes\n",
                    NVPTX_INPUT_MAX);
            exit(1);
         }
         g = realloc(buf, cap * 2);
         if (!g) {
            free(buf);
            return false;
         }
         buf = g;
         cap *= 2;
      }
      r = fread(buf + n, 1, cap - n, f);
      if (r == 0)
         break;
      n += r;
   }

   if (ferror(f)) {
      free(buf);
      return false;
   }

   *text = buf;
   *len = n;
   return true;
}

static bool
parse_sm(const char *text, unsigned *sm)
{
   char *end;
   unsigned long v;

   if (!*text)
      return false;
   errno = 0;
   v = strtoul(text, &end, 10);
   if (*end || errno || v > 1000)
      return false;
   *sm = (unsigned)v;
   return true;
}

/* Does the PTX target run on the device SM?  The ISA's rule. */
static bool
target_runs_on(const struct ptx_module *m, unsigned sm, char *why, size_t n)
{
   unsigned i;

   for (i = 0; i < m->ntargets; i++) {
      const struct ptx_target *t = &m->targets[i];
      bool ok;

      if (t->suffix == 'a')
         ok = t->sm == sm;
      else if (t->suffix == 'f')
         ok = t->sm / 10 == sm / 10 && sm >= t->sm;
      else
         ok = t->sm <= sm;

      if (ok)
         return true;
   }

   if (m->ntargets) {
      snprintf(why, n, "the PTX targets %s and the device is sm_%u",
               m->targets[0].name, sm);
      return false;
   }
   return true;
}

/* The first device SM whose encoder has the trap: the BPT. */
#define TRAP_MIN_SM PTX_SM(7, 5)

/*
 * Do the instructions of the module have an encoding on the device SM?  The
 * encoders of the targets below TRAP_MIN_SM have no trap, so a module with a
 * trap or a brkpt is refused here, before the back end would stop on it.
 */
static bool
opcodes_run_on(void *ctx, const struct ptx_module *m, unsigned sm, char *why,
               size_t n)
{
   const struct ptx_op_list *list = ptx_ops_collect(ctx, m);
   unsigned i;

   if (sm >= TRAP_MIN_SM)
      return true;

   for (i = 0; i < list->nforms; i++) {
      const char *op = list->forms[i].opcode;

      if (!strcmp(op, "trap") || !strcmp(op, "brkpt")) {
         snprintf(why, n, "line %u: the instruction %s has no encoding on "
                  "sm_%u: compile for sm_%u or above (--sm %u)",
                  list->forms[i].first_line, op, sm, TRAP_MIN_SM, TRAP_MIN_SM);
         return false;
      }
   }
   return true;
}

static void
write_json_module(FILE *f, const struct module_data *md)
{
   unsigned i;

   fprintf(f, "\"module_data\":{\"bytes\":%llu,\"align\":%u,\"vars\":[",
           (unsigned long long)md->bytes, md->align);
   for (i = 0; i < md->nvars; i++) {
      fprintf(f, "%s{\"name\":", i ? "," : "");
      json_string(f, md->vars[i].name);
      fprintf(f, ",\"offset\":%llu,\"size\":%llu,\"initialized\":%s}",
              (unsigned long long)md->vars[i].offset,
              (unsigned long long)md->vars[i].size,
              md->vars[i].init ? "true" : "false");
   }
   fprintf(f, "],\"const_vars\":[");
   for (i = 0; i < md->ncvars; i++) {
      fprintf(f, "%s{\"name\":", i ? "," : "");
      json_string(f, md->cvars[i].name);
      fprintf(f, ",\"offset\":%llu,\"size\":%llu}",
              (unsigned long long)md->cvars[i].offset,
              (unsigned long long)md->cvars[i].size);
   }
   fprintf(f, "]},");
}

static void
write_json(FILE *f, unsigned sm, const struct kernel *k, unsigned nk,
           const struct module_data *md)
{
   unsigned i, j;

   fprintf(f, "{\"schema_version\":%d,\"sm\":%u,", NVPTX_JSON_SCHEMA_VERSION,
           sm);
   fprintf(f,
           "\"abi\":{\"cbuf_index\":%d,\"nctaid_offset\":%d,\"ntid_offset\":%d,"
           "\"params_offset\":%d,\"max_param_bytes\":%d,"
           "\"const_cbuf_index\":%d,\"max_const_bytes\":%d,"
           "\"moddata_offset\":%d,\"moddata_max_bytes\":%u,"
           "\"moddata_max_vars\":%u,\"moddata_max_align\":%u,"
           "\"moddata_max_name\":%u,\"moddata_max_init\":%u},",
           PTX_CBUF_INDEX, PTX_CBUF_NCTAID, PTX_CBUF_NTID, PTX_CBUF_PARAMS,
           PTX_CBUF_MAX_PARAM_BYTES, PTX_CBUF_CONST_INDEX,
           PTX_CBUF_CONST_MAX_BYTES, PTX_CBUF_MODDATA, PTX_MODDATA_MAX_BYTES,
           PTX_MODDATA_MAX_VARS, PTX_MODDATA_MAX_ALIGN,
           PTX_MODDATA_NAME_MAX, PTX_MODDATA_MAX_INIT_BYTES);
   write_json_module(f, md);
   fprintf(f, "\"kernels\":[");
   for (i = 0; i < nk; i++) {
      fprintf(f, "%s{\"name\":", i ? "," : "");
      json_string(f, k[i].name);
      fprintf(f,
              ",\"code_bytes\":%u,\"gprs\":%u,\"shared_bytes\":%u,"
              "\"local_bytes\":%u,\"param_bytes\":%u,\"const_bytes\":%u,"
              "\"dynamic_shared\":{\"used\":%s,\"offset\":%u,\"align\":%u},"
              "\"params\":[",
              k[i].bin->code_size, k[i].gprs, k[i].shared, k[i].local,
              k[i].param_bytes, k[i].const_bytes,
              k[i].dyn.dynamic_shared ? "true" : "false",
              k[i].dyn.dynamic_shared_offset, k[i].dyn.dynamic_shared_align);
      for (j = 0; j < k[i].nparams; j++)
         fprintf(f, "%s{\"offset\":%llu,\"size\":%llu}", j ? "," : "",
                 (unsigned long long)k[i].params[j].offset,
                 (unsigned long long)k[i].params[j].size);
      fprintf(f, "]}");
   }
   fprintf(f, "]}\n");
}

static void
write_image(FILE *f, const struct kernel *k, unsigned nk,
            const struct module_data *md)
{
   unsigned i;
   bool v2 = md->nvars != 0 || md->ncvars != 0;

   /*
    * Version 2 is an image with data: each entry line ends with the bytes of
    * the constant data, which follow the code, and the lines "module" and
    * "var" (before the first entry) describe the module data region
    * (ptx_launch.h; nvptx-compile(1) has the grammar).  A reader of
    * version 1 refuses it, so that no launch runs a table or an object that
    * it did not place.  An image without data stays version 1.
    */
   for (i = 0; i < nk; i++)
      v2 = v2 || k[i].const_bytes;

   fprintf(f, "NVPTXIMG %d\n", v2 ? 2 : 1);
   if (md->nvars) {
      fprintf(f, "module %llu %u %u\n", (unsigned long long)md->bytes,
              md->align, md->nvars);
      for (i = 0; i < md->nvars; i++) {
         const struct ptx_nir_modvar *v = &md->vars[i];

         fprintf(f, "var %s %llu %llu %llu\n", v->name,
                 (unsigned long long)v->offset, (unsigned long long)v->size,
                 (unsigned long long)(v->init ? v->size : 0));
         if (v->init) {
            fwrite(v->init, 1, v->size, f);
            fputc('\n', f);
         }
      }
   }
   if (md->ncvars) {
      fprintf(f, "consts %u\n", md->ncvars);
      for (i = 0; i < md->ncvars; i++)
         fprintf(f, "cvar %s %llu %llu\n", md->cvars[i].name,
                 (unsigned long long)md->cvars[i].offset,
                 (unsigned long long)md->cvars[i].size);
   }
   for (i = 0; i < nk; i++) {
      fprintf(f, "entry %s %u %u %u %u", k[i].name, k[i].bin->code_size,
              k[i].gprs, k[i].shared, k[i].local);
      if (v2)
         fprintf(f, " %u", k[i].const_bytes);
      fputc('\n', f);
      fwrite(k[i].bin->code, 1, k[i].bin->code_size, f);
      fputc('\n', f);
      if (v2) {
         fwrite(k[i].const_data, 1, k[i].const_bytes, f);
         fputc('\n', f);
      }
   }
   fprintf(f, "end\n");
}

/*
 * The parameters of a kernel, laid out by ptx_param_layout: the function the
 * NIR builder lays them out with, so the offsets reported here are the
 * offsets the code reads.
 */
static bool
report_params(void *ctx, const struct ptx_func *fn, struct kernel *k,
              char *err, unsigned err_size)
{
   struct ptx_param_slot *slots =
      ralloc_array(ctx, struct ptx_param_slot, fn->nparams ? fn->nparams : 1);
   uint64_t total;
   unsigned i;

   if (!ptx_param_layout(fn->params, fn->nparams, slots, &total, err,
                         err_size))
      return false;

   k->params = ralloc_array_size(ctx, 16, fn->nparams ? fn->nparams : 1);
   k->nparams = fn->nparams;
   for (i = 0; i < fn->nparams; i++) {
      k->params[i].offset = slots[i].offset;
      k->params[i].size = slots[i].size;
   }
   k->param_bytes = (unsigned)total;
   return true;
}

static int
refuse(const char *fmt, ...)
{
   va_list ap;

   fprintf(stderr, "nvptx-compile: ");
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fprintf(stderr, "\n");
   return 1;
}

/* The block of a kernel the register limit is computed for. */
static bool
set_block_for_nak(nir_shader *nir, const char *name, int *rc)
{
   uint16_t *wg = nir->info.workgroup_size;
   uint16_t *hint = nir->info.cs.workgroup_size_hint;
   bool variable = nir->info.workgroup_size_variable;
   uint64_t prod = variable ? (uint64_t)hint[0] * hint[1] * hint[2]
                            : (uint64_t)wg[0] * wg[1] * wg[2];

   if (!variable && prod > NVPTX_MAX_THREADS) {
      *rc = refuse("the kernel %s asks for a block of %llu threads: the "
                   "limit is %u", name, (unsigned long long)prod,
                   NVPTX_MAX_THREADS);
      return false;
   }

   /*
    * NAK limits the registers by the size of the block.  A block that is
    * set at launch is assumed to be as large as the kernel allows
    * (.maxntid) or as the hardware allows, so that every launch that the
    * kernel permits can run.
    */
   if (variable) {
      if (prod == 0 || prod > NVPTX_MAX_THREADS) {
         wg[0] = NVPTX_MAX_THREADS;
         wg[1] = wg[2] = 1;
      } else {
         memcpy(wg, hint, 3 * sizeof(*wg));
      }
   }
   return true;
}

static void
copy_module_data(void *ctx, const struct ptx_nir_out *out,
                 struct module_data *md)
{
   unsigned i;

   md->nvars = out->nmodvars;
   md->bytes = out->module_bytes;
   md->align = out->module_align;
   md->ncvars = out->nconstvars;
   md->cvars = ralloc_array(ctx, struct ptx_nir_modvar,
                            out->nconstvars ? out->nconstvars : 1);
   for (i = 0; i < out->nconstvars; i++) {
      md->cvars[i] = out->constvars[i];
      md->cvars[i].name = ralloc_strdup(ctx, out->constvars[i].name);
   }
   md->vars = ralloc_array(ctx, struct ptx_nir_modvar,
                           out->nmodvars ? out->nmodvars : 1);
   for (i = 0; i < out->nmodvars; i++) {
      md->vars[i] = out->modvars[i];
      md->vars[i].name = ralloc_strdup(ctx, out->modvars[i].name);
      if (out->modvars[i].init)
         md->vars[i].init = ralloc_memdup(ctx, out->modvars[i].init,
                                          out->modvars[i].size);
   }
}

/* Is an object of this kernel (y) the one of the first kernel (x), in the same
 * place?  When not, the difference is written to why. */
static bool
same_place(const char *kind, const struct ptx_nir_modvar *x,
           const struct ptx_nir_modvar *y, char *why, size_t n)
{
   if (!strcmp(x->name, y->name) && x->offset == y->offset &&
       x->size == y->size)
      return true;
   snprintf(why, n, "the %s object %s is at offset %llu with %llu bytes and "
            "the first kernel has %s at %llu with %llu", kind, y->name,
            (unsigned long long)y->offset, (unsigned long long)y->size,
            x->name, (unsigned long long)x->offset,
            (unsigned long long)x->size);
   return false;
}

/*
 * Does a build agree with the module data the first kernel saw?  The image
 * describes one region and one list of .const objects, so a kernel that lays
 * them out another way is refused (an object declared inside one kernel, say).
 * The first difference is named in why; true when there is none.
 */
static bool
module_data_agrees(const struct module_data *a, const struct ptx_nir_out *out,
                   char *why, size_t n)
{
   unsigned i;

   if (a->nvars != out->nmodvars || a->ncvars != out->nconstvars) {
      snprintf(why, n, "this kernel has %u .global and %u .const objects and "
               "the first kernel has %u and %u", out->nmodvars,
               out->nconstvars, a->nvars, a->ncvars);
      return false;
   }
   if (a->bytes != out->module_bytes || a->align != out->module_align) {
      snprintf(why, n, "its region is %llu bytes aligned %u and the first "
               "kernel's is %llu aligned %u",
               (unsigned long long)out->module_bytes, out->module_align,
               (unsigned long long)a->bytes, a->align);
      return false;
   }
   for (i = 0; i < a->nvars; i++) {
      const struct ptx_nir_modvar *x = &a->vars[i], *y = &out->modvars[i];

      if (!same_place(".global", x, y, why, n))
         return false;
      if (!x->init != !y->init ||
          (x->init && memcmp(x->init, y->init, x->size))) {
         snprintf(why, n, "the .global object %s has other values than in "
                  "the first kernel", y->name);
         return false;
      }
   }
   for (i = 0; i < a->ncvars; i++) {
      const struct ptx_nir_modvar *x = &a->cvars[i], *y = &out->constvars[i];

      if (!same_place(".const", x, y, why, n))
         return false;
   }
   return true;
}

/* Compile one kernel; 0, or the exit status of a refusal. */
static int
compile_kernel(void *ctx, const struct ptx_module *m,
               const struct ptx_func *fn, const struct nak_compiler *nak,
               unsigned sm, struct kernel *k, const struct kernel *first)
{
   /* room for the text and two names of the longest length */
   char differs[2 * NVPTX_NAME_MAX + 256];
   struct ptx_diag diag;
   nir_shader *nir;
   void *kctx;
   char why[160];
   struct ptx_nir_out out;
   int rc = 0;

   if (strlen(fn->name) > NVPTX_NAME_MAX)
      return refuse("the kernel name %.40s... is longer than %d bytes",
                    fn->name, NVPTX_NAME_MAX);

   kctx = ralloc_context(ctx);
   nir = ptx_to_nak_nir(kctx, m, fn->name, nak_nir_options(nak), &out,
                        &diag);
   if (!nir) {
      if (diag.line)
         rc = refuse("%u:%u: %s", diag.line, diag.col, diag.msg);
      else
         rc = refuse("%s", diag.msg);
   } else if (nir->info.shared_size > UINT16_MAX) {
      rc = refuse("the kernel %s holds %u bytes of shared memory: the limit "
                  "is %u", fn->name, nir->info.shared_size, UINT16_MAX);
   } else if (set_block_for_nak(nir, fn->name, &rc)) {
      unsigned shared = nir->info.shared_size;

      k->name = fn->name;
      k->dyn = out;
      if (!report_params(ctx, fn, k, why, sizeof(why))) {
         ralloc_free(kctx);
         return refuse("%s", why);
      }
      k->shared = shared;
      k->const_bytes = out.const_bytes;
      if (out.const_bytes) {
         k->const_data = ralloc_memdup(ctx, nir->constant_data, out.const_bytes);
      }
      /* The module data region is kept once: the first kernel's. */
      if (first && !module_data_agrees(&first->md, &out, differs,
                                       sizeof(differs))) {
         ralloc_free(kctx);
         return refuse("the kernel %s lays the objects of the module out "
                       "differently from %s (%s): declare them at module "
                       "scope", fn->name, first->name, differs);
      }
      if (!first)
         copy_module_data(ctx, &out, &k->md);

      nak_preprocess_nir(nir, nak);
      nak_lower_nir_before_linking(nir, nak);
      nir->info.io_lowered = true;
      nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
      nir->info.shared_size = shared;

      k->bin = nak_compile_shader(nir, false, nak, 0, NULL, false);
      if (!k->bin) {
         rc = refuse("NAK could not compile the kernel %s for sm_%u",
                     fn->name, sm);
      } else {
         k->gprs = k->bin->info.num_gprs;
         k->local = k->bin->info.slm_size;
      }
   }

   ralloc_free(kctx);
   return rc;
}

/* The warps of an SM the registry knows, or 0. */
static unsigned
warps_of_sm(unsigned sm)
{
   const struct ptx_chip *chip = ptx_chip_find(&ptx_chip_registry_default, sm);

   return chip ? chip->max_warps_per_sm : 0;
}

/* The command line: 0 to go on, else the exit status (the usage is shown). */
static int
parse_args(int argc, char **argv, unsigned *sm, bool *json, bool *dry,
           const char **libdevice)
{
   bool have_sm = false;
   int i;

   *json = false;
   *dry = false;
   *libdevice = NULL;
   for (i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
         usage(stdout);
         return -1;
      } else if (!strcmp(argv[i], "--json")) {
         *json = true;
      } else if (!strcmp(argv[i], "--dry")) {
         *dry = true;
      } else if (!strcmp(argv[i], "--libdevice") && i + 1 < argc) {
         *libdevice = argv[++i];
      } else if (!strcmp(argv[i], "--sm") && i + 1 < argc) {
         if (!parse_sm(argv[++i], sm)) {
            fprintf(stderr, "nvptx-compile: '%s' is not an SM number\n",
                    argv[i]);
            return 2;
         }
         have_sm = true;
      } else {
         usage(stderr);
         return 2;
      }
   }

   if (!have_sm) {
      usage(stderr);
      return 2;
   }
   return 0;
}

/* Compile every kernel of the module; 0, or the exit status of a refusal. */
static int
compile_module(void *ctx, const struct ptx_module *m,
               const struct nak_compiler *nak, unsigned sm,
               struct kernel *k, unsigned *nk)
{
   unsigned i;
   int rc = 0;

   for (i = 0; i < m->nfuncs && !rc; i++) {
      if (!m->funcs[i].is_entry)
         continue;
      rc = compile_kernel(ctx, m, &m->funcs[i], nak, sm, &k[*nk],
                          *nk > 0 ? &k[0] : NULL);
      if (!rc)
         (*nk)++;
   }

   if (!rc && *nk == 0)
      rc = refuse("the module has no kernel");
   return rc;
}

/* Read the libdevice module of a file; 0, or the refusal's status. */
static int
read_libdevice(void *ctx, const char *path, struct ptx_module **lib,
               char **text, size_t *len, struct ptx_diag *diag)
{
   FILE *f = fopen(path, "r");
   int rc = 0;

   *lib = NULL;
   if (!f)
      return refuse("cannot read the libdevice %s: %s", path,
                    strerror(errno));
   if (!read_all(f, text, len))
      rc = refuse("cannot read the libdevice %s: %s", path, strerror(errno));
   fclose(f);
   if (!rc) {
      *lib = ptx_parse(ctx, *text, *len, diag);
      if (!*lib)
         rc = refuse("the libdevice %s: %u:%u: %s", path, diag->line,
                     diag->col, diag->msg);
   }
   return rc;
}

/* Name the calls neither the module nor the libdevice defines, for --dry. */
static void
report_unresolved(void *ctx, const struct ptx_module *m,
                  const struct ptx_module *lib)
{
   const char **names;
   unsigned n, i;

   names = ptx_nir_unresolved_calls(ctx, m, lib, &n);
   for (i = 0; i < n; i++)
      fprintf(stderr, "nvptx-compile: warning: the call of %s is not in the "
              "module or the libdevice\n", names[i]);
   if (n)
      fprintf(stderr, "nvptx-compile: warning: %u call%s cannot be linked\n",
              n, n == 1 ? "" : "s");
}

/* Compile every kernel of the module and write the answer. */
static int
compile_all(void *ctx, const struct ptx_module *m, unsigned sm, bool json,
            unsigned warps)
{
   struct nv_device_info dev;
   struct nak_compiler *nak;
   struct kernel *k;
   unsigned nk = 0, i;
   int rc;

   memset(&dev, 0, sizeof(dev));
   dev.sm = sm;
   dev.max_warps_per_mp = warps;
   nak = nak_compiler_create(&dev);
   k = rzalloc_array(ctx, struct kernel, m->nfuncs ? m->nfuncs : 1);

   rc = compile_module(ctx, m, nak, sm, k, &nk);
   if (!rc) {
      static const struct module_data none = { .align = 1 };
      const struct module_data *md = nk ? &k[0].md : &none;

      if (json)
         write_json(stdout, sm, k, nk, md);
      else
         write_image(stdout, k, nk, md);
      if (fflush(stdout) != 0)
         rc = refuse("cannot write the answer: %s", strerror(errno));
   }

   for (i = 0; i < nk; i++) {
      if (k[i].bin)
         nak_shader_bin_destroy(k[i].bin);
   }
   nak_compiler_destroy(nak);
   return rc;
}

/*
 * Does the module run on the device SM, once it is linked against the
 * libdevice (which is NULL when there is none)?  The targets of the module and
 * of the libdevice are checked, the libdevice is linked in, and then the
 * instructions are checked, so the functions copied from the libdevice are
 * covered too.  Prints the refusal and returns false when it does not.
 */
static bool
module_runs_on(void *ctx, struct ptx_module *m, const struct ptx_module *lib,
               unsigned sm)
{
   struct ptx_diag diag;
   char why[256];

   if (!target_runs_on(m, sm, why, sizeof(why))) {
      refuse("%s", why);
      return false;
   }
   if (lib && !target_runs_on(lib, sm, why, sizeof(why))) {
      refuse("the libdevice: %s", why);
      return false;
   }
   if (lib && !ptx_nir_link_module(ctx, m, lib, &diag)) {
      refuse("%s", diag.msg);
      return false;
   }
   if (!opcodes_run_on(ctx, m, sm, why, sizeof(why))) {
      refuse("%s", why);
      return false;
   }
   return true;
}

int
main(int argc, char **argv)
{
   unsigned sm = 0, warps;
   bool json, dry;
   const char *libdevice;
   char *text = NULL, *libtext = NULL;
   size_t len = 0, liblen = 0;
   void *ctx;
   struct ptx_module *m, *lib = NULL;
   struct ptx_diag diag;
   int rc = parse_args(argc, argv, &sm, &json, &dry, &libdevice);

   if (rc)
      return rc < 0 ? 0 : rc;

   warps = warps_of_sm(sm);
   if (!warps) {
      const struct ptx_chip *chip;
      unsigned i;

      fprintf(stderr, "nvptx-compile: the SM %u is not known to the compiler; "
              "the SMs it knows are:", sm);
      for (i = 0; (chip = ptx_chip_at(&ptx_chip_registry_default, i)); i++)
         fprintf(stderr, " %u", chip->sm);
      fprintf(stderr, " (for example --sm 120 for SM 12.0)\n");
      return 1;
   }

   if (!read_all(stdin, &text, &len)) {
      fprintf(stderr, "nvptx-compile: cannot read the PTX: %s\n",
              strerror(errno));
      return 1;
   }

   glsl_type_singleton_init_or_ref();
   ctx = ralloc_context(NULL);

   m = ptx_parse(ctx, text, len, &diag);
   if (!m)
      rc = refuse("%u:%u: %s", diag.line, diag.col, diag.msg);

   if (!rc && libdevice)
      rc = read_libdevice(ctx, libdevice, &lib, &libtext, &liblen, &diag);

   if (!rc && dry) {
      /*
       * The dry run builds nothing: it reports the instruction forms the
       * module uses and which of them the builder has no lowering for.  With
       * the libdevice, the calls it does not resolve are named first.
       */
      if (lib)
         report_unresolved(ctx, m, lib);
      rc = dry_run(ctx, m, sm, json);
   } else if (!rc && !module_runs_on(ctx, m, lib, sm))
      rc = 1;
   else if (!rc)
      rc = compile_all(ctx, m, sm, json, warps);

   ralloc_free(ctx);
   glsl_type_singleton_decref();
   free(text);
   free(libtext);
   return rc;
}
