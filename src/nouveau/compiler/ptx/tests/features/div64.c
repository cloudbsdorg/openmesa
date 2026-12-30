/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/div64.c: the feature test of libnvptx: div, rcp and sqrt of f64 in the four roundings (Track #3063).
 *
 * The NIR of ptx_nir_div_f64 and ptx_nir_sqrt_f64 is evaluated for each case and the bits are compared with the exact result.  The
 * cases come from two places:
 *
 *   - the file named by PTX_FDIV64_CASES (the lines of tests/fdiv64_reference.py: "OP MODE A B WANT", the result made with integers of
 *     any length), run by tests/nvptx_fdiv64_test.py with a hundred thousand random cases for each operation and mode;
 *   - a short table of its own, whose results are made by the host with its rounding mode set (fenv), so that the suite says something
 *     without the file: directed cases and a few thousand random ones.
 *
 * The approximation of the reciprocal (and of the inverse root) that the hardware gives is modelled as the exact value moved by a
 * number of units of 2^-23 relative (the error of the unit of an f32 reciprocal is of that size): every operation is run with the
 * model off by -3 .. 3 units in the table, and by 0 and +-2 in the file; the result must not depend on it.
 */

#include <fenv.h>
#include <math.h>
#include <stdlib.h>

#include "features_test.h"

enum div64_op { OP_DIV, OP_RCP, OP_SQRT, OP_COUNT };
enum { MODES = 4, DELTA_MAX = 3, SEED_SHIFT = 29, TABLE_RANDOM = 1500, MAX_SHOWN = 8 };

static const char *const op_names[OP_COUNT] = { "div", "rcp", "sqrt" };
static const char *const mode_names[MODES] = { "rn", "rz", "rm", "rp" };
static const int mode_fenv[MODES] = { FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };

/* The approximation: the exact reciprocal (or root) moved by a number of units of 2^-23, as an integer add to its bits. */
static nir_def *
approx_off(nir_builder *b, nir_def *x, void *data, bool root)
{
   int delta = *(int *)data;
   nir_def *r = root ? nir_frsq(b, x) : nir_frcp(b, x);

   return delta ? nir_iadd_imm(b, r, (int64_t)delta * (1ll << SEED_SHIFT)) : r;
}

static nir_def *
rcp_off(nir_builder *b, nir_def *x, void *data)
{
   return approx_off(b, x, data, false);
}

static nir_def *
rsq_off(nir_builder *b, nir_def *x, void *data)
{
   return approx_off(b, x, data, true);
}

struct shader {
   nir_shader *s;
   nir_def *res;
};

static nir_def *
load64(nir_builder *b, unsigned word)
{
   nir_def *lo = nir_ldc_nv(b, 1, 32, nir_imm_int(b, 0), nir_imm_int(b, 8 * word), .access = ACCESS_CAN_REORDER, .align_mul = 4,
                            .align_offset = 0);
   nir_def *hi = nir_ldc_nv(b, 1, 32, nir_imm_int(b, 0), nir_imm_int(b, 8 * word + 4), .access = ACCESS_CAN_REORDER, .align_mul = 4,
                            .align_offset = 0);

   return nir_pack_64_2x32_split(b, lo, hi);
}

static struct shader
build(enum div64_op op, int mode, int *delta)
{
   static const nir_shader_compiler_options options = { 0 };
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "div64");
   nir_def *a = load64(&b, 0), *d = load64(&b, 1), *r;
   struct shader out;

   if (op == OP_DIV)
      r = ptx_nir_div_f64(&b, a, d, (enum ptx_round)mode, rcp_off, delta);
   else if (op == OP_RCP)
      r = mode == PTX_ROUND_RN ? ptx_nir_rcp_rn_f64(&b, a, rcp_off, delta)
                               : ptx_nir_div_f64(&b, nir_imm_double(&b, 1.0), a, (enum ptx_round)mode, rcp_off, delta);
   else
      r = ptx_nir_sqrt_f64(&b, a, (enum ptx_round)mode, rsq_off, delta);
   nir_store_global(&b, r, nir_imm_int64(&b, 0), .align_mul = 8, .align_offset = 0, .write_mask = 1);
   out.s = b.shader;
   out.res = find_intr(b.shader, nir_intrinsic_store_global, 0)->src[0].ssa;
   return out;
}

static bool
is_nan_bits(uint64_t v)
{
   return (v & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
}

struct tally {
   unsigned total, bad, shown;
   unsigned short_path, long_path; /* the cases the exponent test sent to each path */
};

/* One case: the operation, its mode, how far the model of the approximation is moved, the operands and the wanted bits. */
struct case_in {
   enum div64_op op;
   int mode, delta;
   uint64_t a, d, want;
   bool want_nan;
};

static void
run_case(struct shader *sh, struct tally *t, const struct case_in *c)
{
   struct ev e = { .in = { (uint32_t)c->a, (uint32_t)(c->a >> 32), (uint32_t)c->d, (uint32_t)(c->d >> 32) } };
   uint64_t got = ev_def(&e, sh->res);

   t->total++;
   t->short_path += e.phi_then;
   t->long_path += e.phi_else;
   if (e.bad || (c->want_nan ? !is_nan_bits(got) : got != c->want)) {
      t->bad++;
      if (t->shown++ < MAX_SHOWN)
         printf("# %s.%s.f64 (seed off by %d) of %016llx %016llx: got %016llx want %016llx\n", op_names[c->op], mode_names[c->mode],
                c->delta, (unsigned long long)c->a, (unsigned long long)c->d, (unsigned long long)got,
                c->want_nan ? 0x7ff8000000000000ull : (unsigned long long)c->want);
   }
}

static uint64_t
bits_of(double x)
{
   uint64_t b;

   memcpy(&b, &x, sizeof(b));
   return b;
}

static double
double_of(uint64_t b)
{
   double x;

   memcpy(&x, &b, sizeof(x));
   return x;
}

/* The host's result with its rounding mode set; the operands go through volatile so that nothing is folded. */
static uint64_t
host_result(enum div64_op op, int mode, uint64_t a, uint64_t d)
{
   volatile double x = double_of(a), y = double_of(d), r;
   int old = fegetround();

   fesetround(mode_fenv[mode]);
   if (op == OP_DIV)
      r = x / y;
   else if (op == OP_RCP)
      r = 1.0 / x;
   else
      r = sqrt(x);
   fesetround(old);
   return bits_of(r);
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint64_t
rng(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 7;
   rng_state ^= rng_state << 17;
   return rng_state;
}

/* A random operand: of any class, with the exponent spread over the whole range. */
static uint64_t
random_operand(void)
{
   uint64_t r = rng();

   switch (r & 7) {
   case 0:
      return rng();
   case 1:
      return rng() & 0x800fffffffffffffull; /* a denormal or zero */
   case 2:
      return (rng() & 0x800fffffffffffffull) | ((uint64_t)(0x7fe - (r >> 8) % 8) << 52); /* near the largest */
   default:
      return (rng() & 0x800fffffffffffffull) | ((uint64_t)(1 + (r >> 8) % 0x7fe) << 52);
   }
}

/* The cases of the table: the results are the host's. */
static void
run_table(void)
{
   static const uint64_t special[] = {
      0x0000000000000000, 0x8000000000000000, 0x0000000000000001, 0x000fffffffffffff, 0x0010000000000000, 0x3ff0000000000000,
      0xbff0000000000000, 0x4008000000000000, 0x3fd5555555555555, 0x7fefffffffffffff, 0xffefffffffffffff, 0x7ff0000000000000,
      0xfff0000000000000, 0x7ff8000000000000, 0x7fe0000000000000, 0x0020000000000000, 0x4005bf0a8b145769, 0x7fdfffffffffffff,
   };

   char name[128];

   for (int op = 0; op < OP_COUNT; op++) {
      for (int mode = 0; mode < MODES; mode++) {
         for (int delta = -DELTA_MAX; delta <= DELTA_MAX; delta++) {
            struct shader sh = build((enum div64_op)op, mode, &delta);
            struct tally t = { 0 };

            for (unsigned i = 0; i < ARRAY_SIZE(special); i++) {
               for (unsigned j = 0; j < ARRAY_SIZE(special); j++) {
                  uint64_t a = special[i], d = op == OP_DIV ? special[j] : 0, want = host_result((enum div64_op)op, mode, a, d);

                  run_case(&sh, &t, &(struct case_in){ (enum div64_op)op, mode, delta, a, d, want, is_nan_bits(want) });
                  if (op != OP_DIV)
                     break;
               }
            }
            for (unsigned i = 0; i < TABLE_RANDOM; i++) {
               uint64_t a = random_operand(), d = op == OP_DIV ? random_operand() : 0;
               uint64_t want = host_result((enum div64_op)op, mode, a, d);

               run_case(&sh, &t, &(struct case_in){ (enum div64_op)op, mode, delta, a, d, want, is_nan_bits(want) });
            }
            snprintf(name, sizeof(name), "%s.%s.f64 of the table is the host's, with the approximation off by %d units", op_names[op],
                     mode_names[mode], delta);
            check(t.bad == 0, name, "%u of %u cases are wrong", t.bad, t.total);
            ralloc_free(sh.s);
         }
      }
   }
}

/* One line of the file: the operation and mode (indexes), the operands and the wanted bits; false when the line is not a case. */
struct file_case {
	int op, mode;
	unsigned long long a, d;
	bool want_nan;
	uint64_t want;
};

static int
index_of(const char *const *names, int count, const char *name)
{
	for (int i = 0; i < count; i++)
		if (!strcmp(name, names[i]))
			return i;
	return -1;
}

static bool
parse_case(const char *line, struct file_case *c)
{
	char op[8], mode[4], want[24];

	if (sscanf(line, "%7s %3s %llx %llx %23s", op, mode, &c->a, &c->d, want) != 5)
		return false;
	c->op = index_of(op_names, OP_COUNT, op);
	c->mode = index_of(mode_names, MODES, mode);
	c->want_nan = !strcmp(want, "nan");
	c->want = c->want_nan ? 0 : strtoull(want, NULL, 16);
	return c->op >= 0 && c->mode >= 0;
}

static const int file_deltas[] = { 0, -2, 2 };

struct file_run {
	struct shader *sh[OP_COUNT][MODES][ARRAY_SIZE(file_deltas)];
	int deltas[ARRAY_SIZE(file_deltas)];
	struct tally tt[OP_COUNT][MODES];
};

static void
run_file_case(struct file_run *fr, const struct file_case *c)
{
	for (unsigned k = 0; k < ARRAY_SIZE(file_deltas); k++) {
		struct shader **sh = &fr->sh[c->op][c->mode][k];

		if (!*sh) {
			*sh = malloc(sizeof(**sh));
			**sh = build((enum div64_op)c->op, c->mode, &fr->deltas[k]);
		}
		run_case(*sh, &fr->tt[c->op][c->mode],
		         &(struct case_in){ (enum div64_op)c->op, c->mode, file_deltas[k], c->a, c->d, c->want, c->want_nan });
	}
}

static void
report_file_run(struct file_run *fr)
{
	char name[128];

	for (int o = 0; o < OP_COUNT; o++) {
		for (int m = 0; m < MODES; m++) {
			snprintf(name, sizeof(name), "%s.%s.f64 is the exact result for every case of the file", op_names[o], mode_names[m]);
			check(fr->tt[o][m].bad == 0, name, "%u of %u cases are wrong", fr->tt[o][m].bad, fr->tt[o][m].total);
			printf("# %s.%s.f64: %u cases (with three models of the approximation), %u wrong; %u took the short path, %u the long one\n",
			       op_names[o], mode_names[m], fr->tt[o][m].total, fr->tt[o][m].bad, fr->tt[o][m].short_path, fr->tt[o][m].long_path);
			snprintf(name, sizeof(name), "%s.%s.f64: the cases of the file take the short path and the long one", op_names[o], mode_names[m]);
			check(fr->tt[o][m].short_path > 0 && fr->tt[o][m].long_path > 0, name, "short %u, long %u", fr->tt[o][m].short_path,
			      fr->tt[o][m].long_path);
			for (unsigned k = 0; k < ARRAY_SIZE(file_deltas); k++) {
				if (fr->sh[o][m][k]) {
					ralloc_free(fr->sh[o][m][k]->s);
					free(fr->sh[o][m][k]);
				}
			}
		}
	}
}

/* The cases of the file: the results are exact (made by tests/fdiv64_reference.py). */
static void
run_file(const char *path)
{
	static struct file_run fr;
	struct file_case c;
	char line[256];
	FILE *f = fopen(path, "r");

	if (!f) {
		check(false, "the cases of div64 can be read", "%s is not readable", path);
		return;
	}
	memset(&fr, 0, sizeof(fr));
	for (unsigned i = 0; i < ARRAY_SIZE(file_deltas); i++)
		fr.deltas[i] = file_deltas[i];
	while (fgets(line, sizeof(line), f)) {
		if (parse_case(line, &c))
			run_file_case(&fr, &c);
	}
	fclose(f);
	report_file_run(&fr);
}

/*
 * What NIR does with a double quotient and root by itself (nir_lower_double_ops, as NAK runs it): lower_fdiv gives a times the reciprocal,
 * lower_drcp builds the reciprocal and flushes it to zero below 2^-1022, lower_dsqrt builds the root.  The same cases are run through it, to
 * show that the file catches what the compiler did before ptx_nir_div_f64 and ptx_nir_sqrt_f64 (the count of wrong results is printed;
 * with PTX_FDIV64_BASELINE=1 the test only measures it and passes).
 */
static struct shader
build_nir_own(enum div64_op op)
{
   static const nir_shader_compiler_options options = { .lower_fdiv = true, .lower_doubles_options = nir_lower_drcp | nir_lower_dsqrt };
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "div64_nir_own");
   nir_def *a = load64(&b, 0), *d = load64(&b, 1), *r;
   struct shader out;

   if (op == OP_DIV)
      r = nir_fdiv(&b, a, d);
   else if (op == OP_RCP)
      r = nir_frcp(&b, a);
   else
      r = nir_fsqrt(&b, a);
   nir_store_global(&b, r, nir_imm_int64(&b, 0), .align_mul = 8, .align_offset = 0, .write_mask = 1);
   nir_opt_algebraic(b.shader);
   nir_lower_doubles(b.shader, NULL, options.lower_doubles_options);
   out.s = b.shader;
   out.res = find_intr(b.shader, nir_intrinsic_store_global, 0)->src[0].ssa;
   return out;
}

static void
run_baseline(const char *path)
{
   struct shader sh[OP_COUNT];
   struct tally tt[OP_COUNT] = { { 0 } };
   char line[256];
   FILE *f = fopen(path, "r");

   if (!f)
      return;
   for (int o = 0; o < OP_COUNT; o++)
      sh[o] = build_nir_own((enum div64_op)o);
   while (fgets(line, sizeof(line), f)) {
      char op[8], mode[4], want[24];
      unsigned long long a, d;

      if (sscanf(line, "%7s %3s %llx %llx %23s", op, mode, &a, &d, want) != 5 || strcmp(mode, "rn"))
         continue;
      for (int o = 0; o < OP_COUNT; o++) {
         if (!strcmp(op, op_names[o]))
            run_case(&sh[o], &tt[o],
                     &(struct case_in){ (enum div64_op)o, 0, 0, a, d, strcmp(want, "nan") ? strtoull(want, NULL, 16) : 0, !strcmp(want, "nan") });
      }
   }
   fclose(f);
   for (int o = 0; o < OP_COUNT; o++) {
      printf("# the lowering of NIR itself, %s.rn.f64: %u of %u cases are wrong\n", op_names[o], tt[o].bad, tt[o].total);
      ralloc_free(sh[o].s);
   }
}

/* The instructions of the front end: the form is checked, the kernel built and evaluated for one case. */
static void
run_kernels(const char *how)
{
   static const struct {
      const char *insn, *reg_decl;
      uint64_t a, d, want;
   } rows[] = {
      { "div.rn.f64 %q3, %q1, %q2;", "", 0x3ff0000000000000ull, 0x4008000000000000ull, 0x3fd5555555555555ull },
      { "div.rp.f64 %q3, %q1, %q2;", "", 0x3ff0000000000000ull, 0x4008000000000000ull, 0x3fd5555555555556ull },
      { "div.rz.f64 %q3, %q1, %q2;", "", 0xbff0000000000000ull, 0x4008000000000000ull, 0xbfd5555555555555ull },
      { "div.rm.f64 %q3, %q1, %q2;", "", 0xbff0000000000000ull, 0x4008000000000000ull, 0xbfd5555555555556ull },
      { "div.rn.f64 %q3, %q1, %q2;", "", 0x7fe0000000000000ull, 0x3fd0000000000000ull, 0x7ff0000000000000ull },
      { "div.rz.f64 %q3, %q1, %q2;", "", 0x7fe0000000000000ull, 0x3fd0000000000000ull, 0x7fefffffffffffffull },
      { "div.rp.f64 %q3, %q1, %q2;", "", 0x0000000000000001ull, 0x4000000000000000ull, 0x0000000000000001ull },
      { "rcp.rz.f64 %q3, %q1;", "", 0x4008000000000000ull, 0, 0x3fd5555555555555ull },
      { "rcp.rp.f64 %q3, %q1;", "", 0x4008000000000000ull, 0, 0x3fd5555555555556ull },
      { "rcp.rn.f64 %q3, %q1;", "", 0x7fe0000000000000ull, 0, 0x0010000000000000ull >> 1 },
      { "sqrt.rn.f64 %q3, %q1;", "", 0x4000000000000000ull, 0, 0x3ff6a09e667f3bcdull },
      { "sqrt.rp.f64 %q3, %q1;", "", 0x4000000000000000ull, 0, 0x3ff6a09e667f3bcdull },
      { "sqrt.rz.f64 %q3, %q1;", "", 0x4000000000000000ull, 0, 0x3ff6a09e667f3bccull },
      { "sqrt.rm.f64 %q3, %q1;", "", 0x4000000000000000ull, 0, 0x3ff6a09e667f3bccull },
   };
   unsigned bad = 0, shown = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      char *body = ralloc_asprintf(NULL,
         ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f64 %%q<4>;\n"
         "\tld.param.u64 %%rd1, [p];\n\tmov.b64 %%q1, 0x%llx;\n\tmov.b64 %%q2, 0x%llx;\n\t%s\n"
         "\tst.global.b64 [%%rd1], %%q3;\n\tret;\n}\n",
         (unsigned long long)rows[i].a, (unsigned long long)rows[i].d, rows[i].insn);

      bad += !eval_case64(body, "k", rows[i].want, &shown, "%s of %llx %llx", rows[i].insn, (unsigned long long)rows[i].a,
                          (unsigned long long)rows[i].d);
      ralloc_free(body);
   }
   check(bad == 0, "div, rcp and sqrt of f64 in the four roundings are built by the instructions", "%s: %u are wrong", how, bad);
}

/*
 * The compiler builds both paths whatever the environment says: a variable of the user must not change what is compiled (it once chose
 * the short path alone, which is wrong outside its window).  The choice of one path for a measurement is an argument of the test
 * programs, set here with ptx_nir_test_force_f64_path.
 */
static void
run_path_choice(void)
{
   setenv("PTX_FDIV64_PATH", "short", 1);
   check(ptx_nir_f64_path() == PTX_F64_PATH_BOTH, "PTX_FDIV64_PATH=short in the environment does not choose a path", "");
   run_kernels("PTX_FDIV64_PATH=short in the environment");
   setenv("PTX_FDIV64_PATH", "long", 1);
   check(ptx_nir_f64_path() == PTX_F64_PATH_BOTH, "PTX_FDIV64_PATH=long in the environment does not choose a path", "");
   unsetenv("PTX_FDIV64_PATH");
   ptx_nir_test_force_f64_path(PTX_F64_PATH_LONG);
   check(ptx_nir_f64_path() == PTX_F64_PATH_LONG, "a test program can force the long path", "");
   run_kernels("the long path forced");
   ptx_nir_test_force_f64_path(PTX_F64_PATH_BOTH);
   check(ptx_nir_f64_path() == PTX_F64_PATH_BOTH, "the choice goes back to both paths", "");
}

static void
run_refusals(void)
{
   refused_insn("div.f64 without a rounding mode", "div.f64 %q1, %q2, %q1;",
                "div.f64 needs a rounding mode: write div.rn.f64 (or .rz, .rm, .rp)");
   refused_insn("div.approx.f64", "div.approx.f64 %q1, %q2, %q1;",
                "div.f64 has no .approx or .full form: write div.rn.f64 (or .rz, .rm, .rp)");
   refused_insn("sqrt.f64 without a rounding mode", "sqrt.f64 %q1, %q2;",
                "sqrt.f64 needs a rounding mode: write sqrt.rn.f64 (or .rz, .rm, .rp)");
   refused_insn("rcp.approx.ftz.f64", "rcp.approx.ftz.f64 %q1, %q2;", "rcp.f64 is supported as rcp.rn.f64, .rz, .rm and .rp only");
}

void
run_div64(void)
{
   const char *file = getenv("PTX_FDIV64_CASES");

   run_kernels("both paths");
   run_path_choice();
   run_refusals();
   if (file && *file && getenv("PTX_FDIV64_BASELINE")) {
      run_baseline(file);
      return;
   }
   if (file && *file)
      run_file(file);
   else
      run_table();
}
