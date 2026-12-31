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

#include "output.h"
#include "report.h"
#include "targets.h"
#include "ptx_nir.h"
#include "ptx_build_info.h"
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
#include <sys/resource.h>
#include <unistd.h>

/* Memory that compiling a module takes for each statement, end to end (measured: 285 MB for 65000 statements, 2.3 GB for 520000). */
#define NVPTX_BYTES_PER_STATEMENT 4500ULL

/* The part of the memory that a compile leaves free, in percent: the estimate above is not exact. */
#define NVPTX_MEMORY_HEADROOM_PERCENT 10ULL

/* The limits of the parser: the defaults, or with --large the raised set. */
static const struct ptx_limits *parse_limits = &ptx_limits_default;
#define NVPTX_MAX_THREADS 1024
#define NVPTX_NAME_MAX 255 /* libcuda keeps 256 bytes with the end */
_Static_assert(NVPTX_NAME_MAX == PTX_MODDATA_NAME_MAX, "one name limit");

/*
 * NAK asks its user for where the graphics sample tables and the printf
 * buffer live.  A compute kernel of CUDA reads neither, so the tables name
 * nothing.
 */
const struct nak_constant_offset_info nak_const_offsets_base = { 0 };
const struct nak_constant_offset_info nak_const_offsets_turing_graphics = { 0 };

/* The schema version of the JSON that --version --json writes (nvptx-compile.version.schema.json). */
#define VERSION_JSON_SCHEMA_VERSION 1

/*
 * The source this compiler was built from (build_info.py, made at every build): the openmesa revision, and whether the tree had changes
 * that were not recorded in it.  "unknown" is said when it is not known, never guessed.
 */
static void
print_version(bool json)
{
   bool known = strcmp(PTX_BUILD_COMMIT, "unknown") != 0;
   const char *modified = PTX_BUILD_MODIFIED;

   if (!json) {
      printf("nvptx-compile\ncommit: %s\nmodified: %s\nsource: %s\n", PTX_BUILD_COMMIT, modified, PTX_BUILD_SOURCE);
      return;
   }
   /* the commit is null when it is not known, and modified is a boolean when it is known and null when it is not */
   printf("{\"schema_version\": %d, \"commit\": %s%s%s, \"modified\": %s, \"source\": \"%s\"}\n", VERSION_JSON_SCHEMA_VERSION,
          known ? "\"" : "null", known ? PTX_BUILD_COMMIT : "", known ? "\"" : "",
          !strcmp(modified, "yes") ? "true" : !strcmp(modified, "no") ? "false" : "null", PTX_BUILD_SOURCE);
}

static void
usage(FILE *f)
{
   fprintf(f,
           "usage: nvptx-compile --sm <major*10+minor> [--json] [--dry] [--large]\n"
           "                     [--libdevice <ptx>]\n"
           "       nvptx-compile --version [--json]\n"
           "       nvptx-compile --help\n"
           "Reads PTX on standard input.  Writes the code of every kernel on\n"
           "standard output (NVPTXIMG 1, see nvptx-compile(1)), or with --json\n"
           "the description of the kernels (schema version %d) without the\n"
           "code.  With --dry the module is read and the instruction forms it\n"
           "uses are reported (schema version %d with --json) and no code is\n"
           "written.  --libdevice names our libdevice as a PTX module: the\n"
           "functions the module calls are copied into it (and inlined); with\n"
           "--dry the calls that are neither in the module nor in the libdevice\n"
           "are reported on standard error.  --large raises the limits of the\n"
           "parser together, for a module that is built ahead of time: %u\n"
           "statements in a function (%u without it), %u nodes (%u), %u\n"
           "operands (%u) and %u MiB of input (%u).  A module at those limits\n"
           "takes about 4.5 KB of memory for each statement to compile, so up to\n"
           "about %u GB; one line on standard error says when a module really\n"
           "goes over the normal limits, and the compile is refused by name when\n"
           "the memory it needs is more than the machine or the limits of the\n"
           "process give.  Exit status 0 is success, 1 a\n"
           "refusal (the diagnostic is on standard error), 2 a wrong command\n"
           "line, 3 a fault of the compiler.  --version prints the openmesa\n"
           "revision this compiler was built from and whether that tree had\n"
           "changes that were not recorded in it (yes, no or unknown), as text\n"
           "or with --json as one JSON object (schema version %d).\n",
           NVPTX_JSON_SCHEMA_VERSION, DRY_JSON_SCHEMA_VERSION, PTX_LARGE_STMTS_PER_FUNC, PTX_MAX_STMTS_PER_FUNC,
           PTX_LARGE_MODULE_NODES, PTX_MAX_MODULE_NODES, PTX_LARGE_OPERANDS_PER_MODULE, PTX_MAX_OPERANDS_PER_MODULE,
           PTX_LARGE_INPUT_BYTES >> 20, (unsigned)(ptx_limits_default.input_bytes >> 20),
           (unsigned)((PTX_LARGE_MODULE_NODES * NVPTX_BYTES_PER_STATEMENT) >> 30) + 1, VERSION_JSON_SCHEMA_VERSION);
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

         if (cap >= parse_limits->input_bytes) {
            /* The buffer is full at the limit: one more byte is too much. */
            if (fgetc(f) == EOF)
               break;
            free(buf);
            fprintf(stderr, "nvptx-compile: the PTX is larger than %lu bytes\n",
                    (unsigned long)parse_limits->input_bytes);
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

/*
 * The parameters of a kernel, laid out by ptx_param_layout: the function the
 * NIR builder lays them out with, so the offsets reported here are the
 * offsets the code reads.
 */
static bool
report_params(void *ctx, const struct ptx_func *fn, struct nvptx_kernel *k,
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

/* The exit statuses: a refusal and a fault of the compiler are told apart. */
enum nvptx_exit {
   NVPTX_EXIT_REFUSED = 1,
   NVPTX_EXIT_USAGE = 2,
   NVPTX_EXIT_INTERNAL = 3,
};

static int
refuse(const char *fmt, ...)
{
   va_list ap;

   fprintf(stderr, "nvptx-compile: ");
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fprintf(stderr, "\n");
   return NVPTX_EXIT_REFUSED;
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
   md->nrelocs = out->nmodrelocs;
   md->relocs = ralloc_array(ctx, struct ptx_nir_modreloc,
                             out->nmodrelocs ? out->nmodrelocs : 1);
   for (i = 0; i < out->nmodrelocs; i++)
      md->relocs[i] = out->modrelocs[i];
   md->bytes = out->module_bytes;
   md->align = out->module_align;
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

/*
 * Does a build agree with the module data region the first kernel saw?  The
 * image describes one region, so a kernel that lays the .global objects out
 * another way is refused (an object declared inside one kernel, say).  The
 * first difference is named.
 */
static const char *
module_data_difference(const struct module_data *a,
                       const struct ptx_nir_out *out)
{
   unsigned i;

   if (a->nvars != out->nmodvars)
      return "it has another number of .global objects";
   if (a->bytes != out->module_bytes || a->align != out->module_align)
      return "its region has another size or alignment";
   if (a->nrelocs != out->nmodrelocs)
      return "it has another number of addresses in the values of its objects";
   for (i = 0; i < a->nrelocs; i++) {
      if (a->relocs[i].var != out->modrelocs[i].var ||
          a->relocs[i].at != out->modrelocs[i].at)
         return "an address in the values of its objects is another one";
   }
   for (i = 0; i < a->nvars; i++) {
      const struct ptx_nir_modvar *x = &a->vars[i], *y = &out->modvars[i];

      if (strcmp(x->name, y->name) || x->offset != y->offset ||
          x->size != y->size || !x->init != !y->init ||
          (x->init && memcmp(x->init, y->init, x->size)))
         return "an object of it differs in its name, place or values";
   }
   return NULL;
}

/* Compile one kernel; 0, or the exit status of a refusal. */
static int
compile_kernel(void *ctx, const struct ptx_module *m,
               const struct ptx_func *fn, const struct nak_compiler *nak,
               unsigned sm, struct nvptx_kernel *k, const struct nvptx_kernel *first)
{
   const char *differs;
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
      if (diag.internal)
         rc = NVPTX_EXIT_INTERNAL;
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
      differs = first ? module_data_difference(&first->md, &out) : NULL;
      if (differs) {
         ralloc_free(kctx);
         return refuse("the kernel %s lays the .global objects of the module "
                       "out differently from %s (%s): declare them at module "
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
         refuse("internal error: NAK could not compile the kernel %s for sm_%u",
                fn->name, sm);
         rc = NVPTX_EXIT_INTERNAL;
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
   bool have_sm = false, version = false;
   int i;

   *json = false;
   *dry = false;
   *libdevice = NULL;
   for (i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
         usage(stdout);
         return -1;
      } else if (!strcmp(argv[i], "--version")) {
         version = true;
      } else if (!strcmp(argv[i], "--json")) {
         *json = true;
      } else if (!strcmp(argv[i], "--dry")) {
         *dry = true;
      } else if (!strcmp(argv[i], "--large")) {
         parse_limits = &ptx_limits_large;
      } else if (!strcmp(argv[i], "--libdevice") && i + 1 < argc) {
         *libdevice = argv[++i];
      } else if (!strcmp(argv[i], "--sm") && i + 1 < argc) {
         if (!parse_sm(argv[++i], sm)) {
            fprintf(stderr, "nvptx-compile: '%s' is not an SM number\n",
                    argv[i]);
            return NVPTX_EXIT_USAGE;
         }
         have_sm = true;
      } else {
         usage(stderr);
         return NVPTX_EXIT_USAGE;
      }
   }

   if (version) {
      print_version(*json);
      return -1;
   }
   if (!have_sm) {
      usage(stderr);
      return NVPTX_EXIT_USAGE;
   }
   return 0;
}

/* Compile every kernel of the module; 0, or the exit status of a refusal. */
static int
compile_module(void *ctx, const struct ptx_module *m,
               const struct nak_compiler *nak, unsigned sm,
               struct nvptx_kernel *k, unsigned *nk)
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

   /*
    * A module with no kernel (device functions only, or nothing) is an image with no entry: it loads and has nothing to launch.  Module data
    * (a global or a constant) is placed per kernel, so a module that holds data and no kernel has no region to put it in: refused by name.
    */
   if (!rc && *nk == 0 && m->ndecls)
      rc = refuse("the module has no kernel and holds %u data declarations: the data region is placed by the kernels that use it", m->ndecls);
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
   struct nvptx_kernel *k;
   unsigned nk = 0, i;
   int rc;

   memset(&dev, 0, sizeof(dev));
   dev.sm = sm;
   dev.max_warps_per_mp = warps;
   nak = nak_compiler_create(&dev);
   k = rzalloc_array(ctx, struct nvptx_kernel, m->nfuncs ? m->nfuncs : 1);

   ptx_nir_assumed_global_reset();
   rc = compile_module(ctx, m, nak, sm, k, &nk);
   if (!rc && ptx_nir_assumed_global_count())
      fprintf(stderr, "nvptx-compile: warning: %u access%s through a pointer of no known origin take%s the global space (the launch "
              "passes global pointers); an address of shared or local memory that reaches one would be accessed wrongly\n",
              ptx_nir_assumed_global_count(), ptx_nir_assumed_global_count() == 1 ? "" : "es",
              ptx_nir_assumed_global_count() == 1 ? "s" : "");
   if (!rc) {
      static const struct module_data none = { .align = 1 };
      const struct module_data *md = nk ? &k[0].md : &none;

      if (json)
         nvptx_write_json(stdout, sm, k, nk, md);
      else
         nvptx_write_image(stdout, k, nk, md);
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

/* The bytes of memory that the machine gives this process: the smaller of the physical memory and the limits of the process. */
static unsigned long long
memory_available(void)
{
   unsigned long long avail = ~0ULL;
   long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
   struct rlimit rl;

   if (pages > 0 && size > 0)
      avail = (unsigned long long)pages * (unsigned long long)size;
   if (getrlimit(RLIMIT_DATA, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < avail)
      avail = rl.rlim_cur;
   if (getrlimit(RLIMIT_AS, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < avail)
      avail = rl.rlim_cur;
   return avail;
}

/*
 * With --large: say once on standard error when the module really is over the normal limits, and refuse by name, before the code
 * generator starts, a module whose compile needs more memory than the installed memory and the limits of the process give, with a
 * headroom (a failed allocation in the code generator would end the process without a word).  A dry run builds nothing, so it is not
 * asked for the memory of a compile.  The parser has its own check: an allocation that fails there is the diagnostic "out of memory".
 */
static int
large_module_check(const struct ptx_module *m, size_t len, bool dry)
{
   const struct ptx_limits *d = &ptx_limits_default;
   const double gb = 1024.0 * 1024.0 * 1024.0;
   unsigned long long need = (unsigned long long)m->nodes * NVPTX_BYTES_PER_STATEMENT, avail, usable;

   if (m->max_func_stmts > d->stmts_per_func || m->operands > d->operands_per_module || m->nodes > d->module_nodes ||
       len > d->input_bytes) {
      fprintf(stderr,
              "nvptx-compile: the module is over the normal limits (%u statements in its largest function, %llu operands, %llu nodes, "
              "%zu bytes): compiling it takes about %.1f GB of memory\n",
              m->max_func_stmts, (unsigned long long)m->operands, (unsigned long long)m->nodes, len, (double)need / gb);
   }
   if (dry)
      return 0;
   avail = memory_available();
   usable = avail - avail / 100 * NVPTX_MEMORY_HEADROOM_PERCENT;
   if (need > usable) {
      return refuse("the module needs about %.1f GB of memory to compile and this process can have about %.1f GB, of which %.1f GB "
                    "can be used (%llu%% stay free): not started",
                    (double)need / gb, (double)avail / gb, (double)usable / gb, NVPTX_MEMORY_HEADROOM_PERCENT);
   }
   return 0;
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

   m = ptx_parse_limited(ctx, text, len, &diag, parse_limits);
   if (!m)
      rc = refuse("%u:%u: %s", diag.line, diag.col, diag.msg);
   else if (parse_limits != &ptx_limits_default)
      rc = large_module_check(m, len, dry);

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
   } else if (!rc && !nvptx_targets_run(ctx, m, lib, sm, why, sizeof(why)))
      rc = refuse("%s", why);
   else if (!rc && lib && !nvptx_link_for_device(ctx, m, lib, sm, why, sizeof(why)))
      rc = refuse("%s", why);
   else if (!rc)
      rc = compile_all(ctx, m, sm, json, warps);

   ralloc_free(ctx);
   glsl_type_singleton_decref();
   free(text);
   free(libtext);
   return rc;
}
