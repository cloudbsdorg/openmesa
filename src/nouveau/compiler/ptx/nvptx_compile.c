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
#define NVPTX_JSON_SCHEMA_VERSION 3

/*
 * NAK asks its user for where the graphics sample tables and the printf
 * buffer live.  A compute kernel of CUDA reads neither, so the tables name
 * nothing.
 */
const struct nak_constant_offset_info nak_const_offsets_base = { 0 };
const struct nak_constant_offset_info nak_const_offsets_turing_graphics = { 0 };

/* One compiled kernel. */
struct kernel {
   const char *name;
   struct nak_shader_bin *bin;
   unsigned gprs, shared, local, param_bytes;
   struct ptx_nir_out dyn; /* the dynamic shared memory of the kernel */
   unsigned const_bytes;   /* the constant data of the module */
   uint8_t *const_data;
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

/*
 * The module uses no instruction the device has no encoding for: trap and
 * brkpt are BPT.TRAP, which NAK encodes from SM 7.0 on.
 */
static bool
device_has_forms(void *ctx, const struct ptx_module *m, unsigned sm, char *why,
                 size_t n)
{
   const struct ptx_op_list *list;
   unsigned i;

   if (sm >= PTX_NIR_DEVICE_SM_TRAP)
      return true;

   list = ptx_ops_collect(ctx, m);
   for (i = 0; i < list->nforms; i++) {
      const char *op = list->forms[i].opcode;

      if (!strcmp(op, "trap") || !strcmp(op, "brkpt")) {
         snprintf(why, n, "line %u: %s needs a device of SM %u.%u or newer "
                  "and the device is sm_%u", list->forms[i].first_line, op,
                  PTX_NIR_DEVICE_SM_TRAP / 10, PTX_NIR_DEVICE_SM_TRAP % 10, sm);
         return false;
      }
   }

   return true;
}

/*
 * Link the libdevice into the module, then ask the device again for the forms
 * of the module: the functions it copied in may hold a trap.
 */
static bool
link_for_device(void *ctx, struct ptx_module *m, const struct ptx_module *lib,
                unsigned sm, char *why, size_t n)
{
   struct ptx_diag diag;

   if (!ptx_nir_link_module(ctx, m, lib, &diag)) {
      snprintf(why, n, "%s", diag.msg);
      return false;
   }
   if (!device_has_forms(ctx, m, sm, why, n)) {
      size_t len = strlen(why);

      snprintf(why + len, n - len, " (in a function of the libdevice)");
      return false;
   }

   return true;
}

/* The module and the libdevice both target an architecture the device runs. */
static bool
targets_run(void *ctx, const struct ptx_module *m, const struct ptx_module *lib,
            unsigned sm, char *why, size_t n)
{
   char lib_why[192];

   if (!target_runs_on(m, sm, why, n) || !device_has_forms(ctx, m, sm, why, n))
      return false;
   if (lib && !target_runs_on(lib, sm, lib_why, sizeof(lib_why))) {
      snprintf(why, n, "the libdevice: %s", lib_why);
      return false;
   }

   return true;
}

static void
write_json(FILE *f, unsigned sm, const struct kernel *k, unsigned nk)
{
   unsigned i, j;

   fprintf(f, "{\"schema_version\":%d,\"sm\":%u,", NVPTX_JSON_SCHEMA_VERSION,
           sm);
   fprintf(f,
           "\"abi\":{\"cbuf_index\":%d,\"nctaid_offset\":%d,\"ntid_offset\":%d,"
           "\"params_offset\":%d,\"max_param_bytes\":%d,"
           "\"const_cbuf_index\":%d,\"max_const_bytes\":%d},\"kernels\":[",
           PTX_CBUF_INDEX, PTX_CBUF_NCTAID, PTX_CBUF_NTID, PTX_CBUF_PARAMS,
           PTX_CBUF_MAX_PARAM_BYTES, PTX_CBUF_CONST_INDEX,
           PTX_CBUF_CONST_MAX_BYTES);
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
write_image(FILE *f, const struct kernel *k, unsigned nk)
{
   unsigned i;
   bool has_const = false;

   /*
    * Version 2 is an image with constant data: each entry line ends with the
    * bytes of the data, which follow the code (ptx_launch.h).  A reader of
    * version 1 refuses it, so that no launch runs a table that it did not
    * bind.  An image without constant data stays version 1.
    */
   for (i = 0; i < nk; i++)
      has_const = has_const || k[i].const_bytes;

   fprintf(f, "NVPTXIMG %d\n", has_const ? 2 : 1);
   for (i = 0; i < nk; i++) {
      fprintf(f, "entry %s %u %u %u %u", k[i].name, k[i].bin->code_size,
              k[i].gprs, k[i].shared, k[i].local);
      if (has_const)
         fprintf(f, " %u", k[i].const_bytes);
      fputc('\n', f);
      fwrite(k[i].bin->code, 1, k[i].bin->code_size, f);
      fputc('\n', f);
      if (has_const) {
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

/* Compile one kernel; 0, or the exit status of a refusal. */
static int
compile_kernel(void *ctx, const struct ptx_module *m,
               const struct ptx_func *fn, const struct nak_compiler *nak,
               unsigned sm, struct kernel *k)
{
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
      rc = compile_kernel(ctx, m, &m->funcs[i], nak, sm, &k[*nk]);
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
   bool cut;

   names = ptx_nir_unresolved_calls(ctx, m, lib, &n, &cut);
   if (cut)
      fprintf(stderr, "nvptx-compile: warning: the calls of the libdevice are "
              "nested deeper than %u: the calls that cannot be linked are not "
              "all named\n", PTX_NIR_LINK_MAX_DEPTH);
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
      if (json)
         write_json(stdout, sm, k, nk);
      else
         write_image(stdout, k, nk);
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

int
main(int argc, char **argv)
{
   unsigned sm = 0, warps;
   bool json, dry;
   const char *libdevice;
   char *text = NULL, *libtext = NULL, why[256];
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
   } else if (!rc && !targets_run(ctx, m, lib, sm, why, sizeof(why)))
      rc = refuse("%s", why);
   else if (!rc && lib && !link_for_device(ctx, m, lib, sm, why, sizeof(why)))
      rc = refuse("%s", why);
   else if (!rc)
      rc = compile_all(ctx, m, sm, json, warps);

   ralloc_free(ctx);
   glsl_type_singleton_decref();
   free(text);
   free(libtext);
   return rc;
}
