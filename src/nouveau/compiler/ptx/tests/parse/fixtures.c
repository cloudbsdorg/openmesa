/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/fixtures.c: the parser test of libnvptx: the helpers every case uses: parsing, printing, finding and checking.
 */

#include "parse_test.h"

struct ptx_module *
parse_text(void *ctx, const char *text, size_t len, struct ptx_diag *diag)
{
   return ptx_parse(ctx, text, len, diag);
}

/* Print a module into a memory stream and hand back its text. */
void
print_to_string(const struct ptx_module *m, char **buf_out, size_t *len_out)
{
   struct u_memstream mem;
   char *buf = NULL;
   size_t len = 0;

   u_memstream_open(&mem, &buf, &len);
   ptx_print(u_memstream_get(&mem), m);
   u_memstream_close(&mem);

   *buf_out = buf;
   *len_out = len;
}

const struct ptx_insn *
find_insn_opcode(const struct ptx_module *m, const char *opcode,
                 const char *guard)
{
   unsigned f, i;

   /* Time: O(n) Space: O(1) */
   for (f = 0; f < m->nfuncs; f++) {
      /* Time: O(n) Space: O(1) */
      for (i = 0; i < m->funcs[f].nstmts; i++) {
         const struct ptx_stmt *s = &m->funcs[f].stmts[i];

         if (s->kind != PTX_STMT_INSN)
            continue;
         if (strcmp(s->u.insn.opcode, opcode) != 0)
            continue;
         if (guard && (!s->u.insn.guard ||
                       strcmp(s->u.insn.guard, guard) != 0))
            continue;
         return &s->u.insn;
      }
   }

   return NULL;
}

/* Find an instruction with the given opcode, the given single modifier (or
 * NULL) and an operand of the given kind in the second place.
 */
const struct ptx_insn *
find_insn_kind(const struct ptx_module *m, const char *opcode,
               const char *modifier, enum ptx_operand_kind kind)
{
   unsigned f, i;

   /* Time: O(n) Space: O(1) */
   for (f = 0; f < m->nfuncs; f++) {
      /* Time: O(n) Space: O(1) */
      for (i = 0; i < m->funcs[f].nstmts; i++) {
         const struct ptx_stmt *s = &m->funcs[f].stmts[i];
         const struct ptx_insn *insn;

         if (s->kind != PTX_STMT_INSN)
            continue;
         insn = &s->u.insn;
         if (strcmp(insn->opcode, opcode) != 0)
            continue;
         if (modifier && (insn->nmodifiers != 1 ||
                          strcmp(insn->modifiers[0], modifier) != 0))
            continue;
         if (insn->noperands < 2 || insn->operands[1].kind != kind)
            continue;
         return insn;
      }
   }

   return NULL;
}

/* The nth instruction with the given opcode, in the order of the module. */
const struct ptx_insn *
find_insn_nth(const struct ptx_module *m, const char *opcode, unsigned nth)
{
   unsigned f, i;
   unsigned seen = 0;

   /* Time: O(n) Space: O(1) */
   for (f = 0; f < m->nfuncs; f++) {
      /* Time: O(n) Space: O(1) */
      for (i = 0; i < m->funcs[f].nstmts; i++) {
         const struct ptx_stmt *s = &m->funcs[f].stmts[i];

         if (s->kind != PTX_STMT_INSN)
            continue;
         if (strcmp(s->u.insn.opcode, opcode) != 0)
            continue;
         if (seen == nth)
            return &s->u.insn;
         seen++;
      }
   }

   return NULL;
}

bool
has_label(const struct ptx_module *m, const char *name)
{
   unsigned f, i;

   /* Time: O(n) Space: O(1) */
   for (f = 0; f < m->nfuncs; f++) {
      /* Time: O(n) Space: O(1) */
      for (i = 0; i < m->funcs[f].nstmts; i++) {
         const struct ptx_stmt *s = &m->funcs[f].stmts[i];

         if (s->kind == PTX_STMT_LABEL &&
             strcmp(s->u.label.name, name) == 0)
            return true;
      }
   }

   return false;
}

void
check_error_len(const char *name, const char *text, size_t len,
                const char *msg, unsigned line, unsigned col)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text(ctx, text, len, &diag);

   if (m) {
      check(false, name, "expected the error '%s', but the parse succeeded",
            msg);
   } else {
      check(strcmp(diag.msg, msg) == 0 && diag.line == line &&
            diag.col == col, name,
            "expected '%s' at %u:%u, got '%s' at %u:%u",
            msg, line, col, diag.msg, diag.line, diag.col);
   }

   ralloc_free(ctx);
}

void
check_error(const char *name, const char *text,
            const char *msg, unsigned line, unsigned col)
{
   check_error_len(name, text, strlen(text), msg, line, col);
}

/*
 * The number of seconds a parse may take before the test gives up on it.
 *
 * A parser that loops on a token it never moves past would hang the test,
 * the build and the machine with it.  The parse runs under an alarm, so
 * that such a parser fails the case instead of waiting forever.
 */
#define PARSE_TIMEOUT_SECONDS 10

static sigjmp_buf parse_jump;

static volatile sig_atomic_t parse_timed_out;

static void
on_alarm(int sig)
{
   (void)sig;
   parse_timed_out = 1;
   siglongjmp(parse_jump, 1);
}

/*
 * Parse the text with a time limit.
 *
 * The parse that does not finish in PARSE_TIMEOUT_SECONDS is given up on:
 * the module is NULL and the diagnostic says so.
 */
struct ptx_module *
parse_text_timed(void *ctx, const char *text, size_t len, struct ptx_diag *diag)
{
   struct ptx_module *m;
   struct sigaction sa;
   struct sigaction old;

   memset(&sa, 0, sizeof(sa));
   sa.sa_handler = on_alarm;
   sigemptyset(&sa.sa_mask);
   /* The alarm breaks the parse out; it must not restart it. */
   sa.sa_flags = 0;
   sigaction(SIGALRM, &sa, &old);

   parse_timed_out = 0;
   if (sigsetjmp(parse_jump, 1) == 0) {
      alarm(PARSE_TIMEOUT_SECONDS);
      m = parse_text(ctx, text, len, diag);
      alarm(0);
   } else {
      m = NULL;
      memset(diag, 0, sizeof(*diag));
      snprintf(diag->msg, sizeof(diag->msg),
               "the parse did not finish in %d seconds",
               PARSE_TIMEOUT_SECONDS);
      diag->line = 1;
      diag->col = 1;
   }

   sigaction(SIGALRM, &old, NULL);

   return m;
}

/*
 * The module must be refused with the named error, and the parse must not
 * hang: it runs under the alarm of parse_text_timed.
 */
void
check_refused(const char *name, const char *text, const char *msg,
              unsigned line, unsigned col)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text_timed(ctx, text, strlen(text), &diag);

   if (m) {
      check(false, name, "expected the error '%s', but the parse succeeded",
            msg);
   } else {
      check(strcmp(diag.msg, msg) == 0 && diag.line == line &&
            diag.col == col, name,
            "expected '%s' at %u:%u, got '%s' at %u:%u",
            msg, line, col, diag.msg, diag.line, diag.col);
   }

   ralloc_free(ctx);
}

/* The first instruction the match function accepts. */
static const struct ptx_insn *
find_insn(const struct ptx_module *m,
          bool (*match)(const struct ptx_insn *, const void *),
          const void *arg)
{
   unsigned f, i;

   /* Time: O(n) Space: O(1) */
   for (f = 0; f < m->nfuncs; f++) {
      /* Time: O(n) Space: O(1) */
      for (i = 0; i < m->funcs[f].nstmts; i++) {
         const struct ptx_stmt *s = &m->funcs[f].stmts[i];

         if (s->kind != PTX_STMT_INSN)
            continue;
         if (match(&s->u.insn, arg))
            return &s->u.insn;
      }
   }

   return NULL;
}

/* Does the instruction load a global b32? */
static bool
match_ld_global_b32(const struct ptx_insn *insn, const void *arg)
{
   (void)arg;

   if (strcmp(insn->opcode, "ld") != 0)
      return false;
   if (insn->nmodifiers != 2)
      return false;
   if (strcmp(insn->modifiers[0], "global") != 0 ||
       strcmp(insn->modifiers[1], "b32") != 0)
      return false;
   return true;
}

/* Does the instruction load from the address with the given base? */
static bool
match_ld_with_base(const struct ptx_insn *insn, const void *arg)
{
   const char *base_name = arg;

   if (strcmp(insn->opcode, "ld") != 0)
      return false;
   if (insn->noperands != 2)
      return false;
   if (insn->operands[1].kind != PTX_OPERAND_ADDRESS)
      return false;
   if (!insn->operands[1].base ||
       strcmp(insn->operands[1].base->name, base_name) != 0)
      return false;
   return true;
}

/* The ld.global.b32 of the module, if there is one. */
const struct ptx_insn *
find_ld_global_b32(const struct ptx_module *m)
{
   return find_insn(m, match_ld_global_b32, NULL);
}

/* The ld whose address has the given base, if there is one. */
const struct ptx_insn *
find_ld_with_base(const struct ptx_module *m, const char *base_name)
{
   return find_insn(m, match_ld_with_base, base_name);
}

/* The .shared declaration of the module, if there is one. */
const struct ptx_decl *
find_shared_decl(const struct ptx_module *m)
{
   unsigned f, i;

   /* Time: O(n) Space: O(1) */
   for (f = 0; f < m->nfuncs; f++) {
      /* Time: O(n) Space: O(1) */
      for (i = 0; i < m->funcs[f].nstmts; i++) {
         const struct ptx_stmt *s = &m->funcs[f].stmts[i];

         if (s->kind == PTX_STMT_DECL &&
             s->u.decl.space == PTX_SPACE_SHARED)
            return &s->u.decl;
      }
   }

   return NULL;
}
