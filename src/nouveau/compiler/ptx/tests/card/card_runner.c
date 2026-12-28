/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * card_runner.c: run the card programs made by card_gen.py on a device through a libcuda.
 *
 * usage: card_runner --libcuda PATH [--compiler PATH] [--device N] DIR [NAME...]
 *
 * For each program of DIR/programs.txt (or the names given) it reads NAME.spec, NAME.ptx, NAME.in and NAME.poison,
 * loads the PTX with cuModuleLoadData (the driver runs the compiler named by --compiler, or by
 * CUDA_NATIVE_PTX_COMPILER), fills the output with the poison, launches n / block blocks of block threads and writes
 * NAME.got (the output words, then the scratch words) and NAME.status: "ran", or "notrun REASON".  A program
 * counts as run when every step answered: a step that failed is never a pass.  The right answers are not known here;
 * card_compare.py compares.
 *
 * The libcuda is opened with dlopen, so that nothing is linked and the same runner goes against the driver
 * of the card and against the stand-in of the test (card_standin.c), which computes nothing.
 *
 * Exit status: 0 every program ran, 1 a program did not run, 2 a wrong command line or a result that could not be written.
 */

#include <dlfcn.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CARD_SUCCESS 0
#define MAX_LINE 512
#define MAX_REASON 256
#define WORD_BYTES 4

typedef int CUresult;
typedef int CUdevice;
typedef uint64_t CUdeviceptr;
typedef void *CUhandle;

/* The entry points of the driver that a run needs. */
struct driver {
   CUresult (*init)(unsigned);
   CUresult (*device_get)(CUdevice *, int);
   CUresult (*ctx_create)(CUhandle *, unsigned, CUdevice);
   CUresult (*module_load)(CUhandle *, const void *);
   CUresult (*module_unload)(CUhandle);
   CUresult (*module_function)(CUhandle *, CUhandle, const char *);
   CUresult (*mem_alloc)(CUdeviceptr *, size_t);
   CUresult (*mem_free)(CUdeviceptr);
   CUresult (*copy_to)(CUdeviceptr, const void *, size_t);
   CUresult (*copy_from)(void *, CUdeviceptr, size_t);
   CUresult (*launch)(CUhandle, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, CUhandle,
                      void **, void **);
   CUresult (*sync)(void);
   CUresult (*error_name)(CUresult, const char **);
};

/* One program: what the spec file says. */
struct spec {
   char name[MAX_LINE];
   unsigned n, block, in_words, out_words, scratch_words, sm, needs_sm;
   int compiled;
};

/* The names of the entry points, in the order of struct driver. */
static const char *const driver_symbols[] = {
   "cuInit", "cuDeviceGet", "cuCtxCreate", "cuModuleLoadData", "cuModuleUnload", "cuModuleGetFunction",
   "cuMemAlloc", "cuMemFree", "cuMemcpyHtoD", "cuMemcpyDtoH", "cuLaunchKernel", "cuCtxSynchronize", "cuGetErrorName",
};

static int
load_driver(struct driver *d, const char *path, char *why, size_t len)
{
   void *lib = dlopen(path, RTLD_NOW);
   void **slots = (void **)d;

   if (!lib) {
      snprintf(why, len, "cannot open %s: %s", path, dlerror());
      return 0;
   }
   for (size_t i = 0; i < sizeof(driver_symbols) / sizeof(driver_symbols[0]); i++) {
      slots[i] = dlsym(lib, driver_symbols[i]);
      if (!slots[i]) {
         snprintf(why, len, "%s has no %s", path, driver_symbols[i]);
         return 0;
      }
   }
   return 1;
}

static void *
read_file(const char *dir, const char *name, const char *suffix, size_t *len)
{
   char path[MAX_LINE * 2];
   FILE *f;
   void *data;
   long size;

   snprintf(path, sizeof(path), "%s/%s%s", dir, name, suffix);
   f = fopen(path, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   size = ftell(f);
   fseek(f, 0, SEEK_SET);
   data = malloc(size > 0 ? (size_t)size + 1 : 1);
   if (data && fread(data, 1, (size_t)size, f) != (size_t)size) {
      free(data);
      data = NULL;
   }
   fclose(f);
   if (data) {
      ((char *)data)[size] = '\0';
      *len = (size_t)size;
   }
   return data;
}

/* Set when an answer or a status could not be written: the run then ends with status 2, whatever the programs did. */
static int write_failed;

static int
write_file(const char *dir, const char *name, const char *suffix, const void *data, size_t len)
{
   char path[MAX_LINE * 2];
   FILE *f;
   int ok;

   snprintf(path, sizeof(path), "%s/%s%s", dir, name, suffix);
   f = fopen(path, "wb");
   if (!f)
      return 0;
   ok = fwrite(data, 1, len, f) == len;
   return fclose(f) == 0 && ok;
}

/* The spec file: "key value" lines. */
static int
read_spec(const char *dir, const char *name, struct spec *s)
{
   size_t len;
   char *text = read_file(dir, name, ".spec", &len), *line, *save = NULL;

   memset(s, 0, sizeof(*s));
   if (!text)
      return 0;
   for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
      char *value = strchr(line, ' ');

      if (!value)
         continue;
      *value++ = '\0';
      if (!strcmp(line, "name"))
         snprintf(s->name, sizeof(s->name), "%s", value);
      else if (!strcmp(line, "n"))
         s->n = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "block"))
         s->block = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "in_words"))
         s->in_words = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "out_words"))
         s->out_words = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "scratch_words"))
         s->scratch_words = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "sm"))
         s->sm = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "needs_sm"))
         s->needs_sm = (unsigned)strtoul(value, NULL, 10);
      else if (!strcmp(line, "compiled"))
         s->compiled = !strcmp(value, "yes");
   }
   free(text);
   return s->n && s->block && s->n % s->block == 0 && s->out_words;
}

/* The status of a step that failed, in words. */
static void
step_failed(const struct driver *d, char *why, const char *step, CUresult res)
{
   const char *name = NULL;

   if (d->error_name)
      d->error_name(res, &name);
   snprintf(why, MAX_REASON, "%s answered %s (%d)", step, name ? name : "an error", res);
}

/* The buffers of one program on the device and on the host. */
struct run {
   CUdeviceptr d_in, d_out;
   uint32_t *in, *poison, *got;
   size_t in_bytes, out_bytes, scratch_bytes;
   CUhandle module, fn;
};

static CUresult
upload(const struct driver *d, const struct spec *s, struct run *r, char *why)
{
   CUresult res = d->mem_alloc(&r->d_in, r->in_bytes + r->scratch_bytes + WORD_BYTES);

   if (res == CARD_SUCCESS)
      res = d->mem_alloc(&r->d_out, r->out_bytes + WORD_BYTES);
   if (res != CARD_SUCCESS) {
      step_failed(d, why, "cuMemAlloc", res);
      return res;
   }
   res = d->copy_to(r->d_in, r->in, r->in_bytes + r->scratch_bytes);
   if (res == CARD_SUCCESS)
      res = d->copy_to(r->d_out, r->poison, r->out_bytes);
   if (res != CARD_SUCCESS)
      step_failed(d, why, "cuMemcpyHtoD", res);
   (void)s;
   return res;
}

static CUresult
launch_and_wait(const struct driver *d, const struct spec *s, const struct run *r, char *why)
{
   unsigned n = s->n;
   void *args[3] = { (void *)&r->d_in, (void *)&r->d_out, &n };
   CUresult res = d->launch(r->fn, s->n / s->block, 1, 1, s->block, 1, 1, 0, NULL, args, NULL);

   if (res != CARD_SUCCESS) {
      step_failed(d, why, "cuLaunchKernel", res);
      return res;
   }
   res = d->sync();
   if (res != CARD_SUCCESS)
      step_failed(d, why, "cuCtxSynchronize", res);
   return res;
}

static CUresult
load_kernel(const struct driver *d, const char *dir, const char *name, struct run *r, char *why)
{
   size_t len;
   char *ptx = read_file(dir, name, ".ptx", &len);
   CUresult res;

   if (!ptx) {
      snprintf(why, MAX_REASON, "no %s.ptx in %s", name, dir);
      return -1;
   }
   res = d->module_load(&r->module, ptx);
   free(ptx);
   if (res != CARD_SUCCESS) {
      step_failed(d, why, "cuModuleLoadData (compile and load)", res);
      return res;
   }
   res = d->module_function(&r->fn, r->module, "k");
   if (res != CARD_SUCCESS)
      step_failed(d, why, "cuModuleGetFunction", res);
   return res;
}

static int
read_inputs(const char *dir, const struct spec *s, struct run *r, char *why)
{
   size_t len, plen;

   r->in = read_file(dir, s->name, ".in", &len);
   r->poison = read_file(dir, s->name, ".poison", &plen);
   r->in_bytes = (size_t)s->n * s->in_words * WORD_BYTES;
   r->out_bytes = (size_t)s->n * s->out_words * WORD_BYTES;
   r->scratch_bytes = (size_t)s->scratch_words * WORD_BYTES;
   if (!r->in || len != r->in_bytes + r->scratch_bytes || !r->poison || plen != r->out_bytes) {
      snprintf(why, MAX_REASON, "the input or poison file of %s is missing or has the wrong size", s->name);
      return 0;
   }
   r->got = malloc(r->out_bytes + r->scratch_bytes + WORD_BYTES);
   return r->got != NULL;
}

/* Run one program; the reason is empty when it ran. */
static int
run_program(const struct driver *d, const char *dir, const struct spec *s, char *why)
{
   struct run r;
   int ok = 0;

   memset(&r, 0, sizeof(r));
   if (!s->compiled) {
      snprintf(why, MAX_REASON, "the compiler refused the program: see %s.spec", s->name);
      return 0;
   }
   if (read_inputs(dir, s, &r, why) && load_kernel(d, dir, s->name, &r, why) == CARD_SUCCESS &&
       upload(d, s, &r, why) == CARD_SUCCESS && launch_and_wait(d, s, &r, why) == CARD_SUCCESS) {
      CUresult res = d->copy_from(r.got, r.d_out, r.out_bytes);

      if (res == CARD_SUCCESS && r.scratch_bytes)
         res = d->copy_from((char *)r.got + r.out_bytes, r.d_in + r.in_bytes, r.scratch_bytes);
      if (res != CARD_SUCCESS)
         step_failed(d, why, "cuMemcpyDtoH", res);
      ok = res == CARD_SUCCESS &&
           write_file(dir, s->name, ".got", r.got, r.out_bytes + r.scratch_bytes);
      if (res == CARD_SUCCESS && !ok) {
         write_failed = 1; /* an answer that cannot be written is no program that did not run: the run is not valid */
         snprintf(why, MAX_REASON, "cannot write %s.got", s->name);
      }
   }
   if (r.module && d->module_unload)
      d->module_unload(r.module);
   if (r.d_in)
      d->mem_free(r.d_in);
   if (r.d_out)
      d->mem_free(r.d_out);
   free(r.in);
   free(r.poison);
   free(r.got);
   return ok;
}

static int
start_driver(const struct driver *d, int device, char *why)
{
   CUdevice dev;
   CUhandle ctx;
   CUresult res = d->init(0);

   if (res != CARD_SUCCESS) {
      step_failed(d, why, "cuInit", res);
      return 0;
   }
   res = d->device_get(&dev, device);
   if (res == CARD_SUCCESS)
      res = d->ctx_create(&ctx, 0, dev);
   if (res != CARD_SUCCESS) {
      step_failed(d, why, "cuDeviceGet or cuCtxCreate", res);
      return 0;
   }
   return 1;
}

/* The names of the programs: the arguments, or the lines of programs.txt. */
static char **
program_names(const char *dir, int argc, char **argv, unsigned *count)
{
   size_t len;
   char **names = calloc(argc + 1, sizeof(char *)), *text, *line, *save = NULL;
   unsigned n = 0;

   if (!names)
      return NULL;
   if (argc > 0) {
      for (int i = 0; i < argc; i++)
         names[n++] = argv[i];
   } else if ((text = read_file(dir, "programs", ".txt", &len))) {
      free(names);
      names = calloc(len + 2, sizeof(char *));
      for (line = strtok_r(text, "\n", &save); names && line; line = strtok_r(NULL, "\n", &save))
         names[n++] = line;
   }
   *count = n;
   return names;
}

/* The files of an earlier run of the program go before it starts: a result that cannot be written never passes as an old one. */
static void
forget_old(const char *dir, const char *name)
{
   static const char *const suffixes[] = { ".got", ".status" };
   char path[MAX_LINE * 2];

   for (unsigned i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
      snprintf(path, sizeof(path), "%s/%s%s", dir, name, suffixes[i]);
      if (remove(path) != 0 && access(path, F_OK) == 0)
         write_failed = 1;
   }
}

/* A program for a newer target than the run's: it is not run and it is not "not run". */
static void
report_skip(const char *dir, const struct spec *s)
{
   char text[MAX_REASON];
   int n = snprintf(text, sizeof(text), "skip not for this target: needs sm_%u, the target is sm_%u\n", s->needs_sm,
                    s->sm);

   write_failed |= !write_file(dir, s->name, ".status", text, (size_t)n);
   printf("skipped  %s: %s", s->name, text + 5);
}

static void
report(const char *dir, const char *name, int ran, const char *why)
{
   char text[MAX_REASON + 16];
   int n = ran ? snprintf(text, sizeof(text), "ran\n") : snprintf(text, sizeof(text), "notrun %s\n", why);

   write_failed |= !write_file(dir, name, ".status", text, (size_t)n);
   if (ran)
      printf("ran      %s\n", name);
   else
      printf("NOT RUN  %s: %s\n", name, why);
}

/* The options before the directory: the index of the first argument that is not one, or -1 for a wrong command line. */
static int
parse_options(int argc, char **argv, const char **libcuda, int *device)
{
   int i = 1;

   for (; i < argc && !strncmp(argv[i], "--", 2); i += 2) {
      int known = !strcmp(argv[i], "--libcuda") || !strcmp(argv[i], "--device") || !strcmp(argv[i], "--compiler");

      if (!known || i + 1 >= argc) {
         fprintf(stderr, "card_runner: %s %s\n", known ? "no value for" : "unknown option", argv[i]);
         return -1;
      }
      if (!strcmp(argv[i], "--libcuda"))
         *libcuda = argv[i + 1];
      else if (!strcmp(argv[i], "--device"))
         *device = atoi(argv[i + 1]);
      else
         setenv("CUDA_NATIVE_PTX_COMPILER", argv[i + 1], 1);
   }
   return i;
}

/* Run the program of each name; the number of those that did not run (a program for a newer target is skipped, not counted). */
static int
run_all(const struct driver *d, const char *dir, char **names, unsigned count)
{
   char why[MAX_REASON];
   int not_run = 0;

   for (unsigned k = 0; k < count; k++) {
      struct spec s;
      int ran;

      why[0] = '\0';
      forget_old(dir, names[k]);
      if (read_spec(dir, names[k], &s) && s.needs_sm > s.sm) {
         report_skip(dir, &s);
         continue;
      }
      ran = read_spec(dir, names[k], &s) ? run_program(d, dir, &s, why)
                                         : (snprintf(why, sizeof(why), "no usable %s.spec in %s", names[k], dir), 0);
      report(dir, names[k], ran, why);
      not_run += !ran;
   }
   return not_run;
}

int
main(int argc, char **argv)
{
   const char *libcuda = NULL, *dir;
   int device = 0, i = parse_options(argc, argv, &libcuda, &device), not_run;
   struct driver d;
   char why[MAX_REASON];
   unsigned count = 0;
   char **names;

   if (i < 0 || !libcuda || i >= argc) {
      fprintf(stderr, "usage: card_runner --libcuda PATH [--compiler PATH] [--device N] DIR [NAME...]\n");
      return 2;
   }
   dir = argv[i++];
   names = program_names(dir, argc - i, argv + i, &count);
   if (!names || !count) {
      fprintf(stderr, "card_runner: no programs in %s\n", dir);
      return 2;
   }
   memset(&d, 0, sizeof(d));
   why[0] = '\0';
   if (!load_driver(&d, libcuda, why, sizeof(why)) || !start_driver(&d, device, why)) {
      for (unsigned k = 0; k < count; k++) {
         forget_old(dir, names[k]);
         report(dir, names[k], 0, why);
      }
      return write_failed ? 2 : 1;
   }
   not_run = run_all(&d, dir, names, count);
   free(names);
   if (write_failed)
      fprintf(stderr, "card_runner: a result or a status could not be written or an old one removed: the run is not valid\n");
   return write_failed ? 2 : not_run ? 1 : 0;
}
