/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_directives.c: the parser of libnvptx, the PTX front end of native CUDA:
 * the directives: .version, .target, .address_size, .file, .loc and the performance tuning ones.
 */

#include "ptx_parse_private.h"

/* Read the .version of the module. */
bool
ptx_parse_version(struct ptx_parser *p, struct ptx_module *m)
{
   const struct ptx_token *t;
   const char *text;
   char *end;
   unsigned long major;
   unsigned long minor;

   ptx_next(p);
   t = &p->tok;

   if (t->kind != PTX_TOKEN_FLOAT && t->kind != PTX_TOKEN_INT)
      return ptx_error(p, t, "expected a version number");

   /*
    * The version is read with strtoul and not with sscanf: a number that
    * does not fit in an unsigned long is an error and not a wrapped
    * value.
    */
   text = t->text;
   errno = 0;
   major = strtoul(text, &end, 10);
   if (errno == ERANGE || end == text || *end != '.' || major > UINT_MAX)
      return ptx_error(p, t, "invalid version '%s'", t->text);

   text = end + 1;
   errno = 0;
   minor = strtoul(text, &end, 10);
   if (errno == ERANGE || end == text || *end != '\0' || minor > UINT_MAX)
      return ptx_error(p, t, "invalid version '%s'", t->text);

   if (major < 7 || major > 9) {
      return ptx_error(p, t,
                       "unsupported PTX version %lu.%lu; the supported "
                       "versions are 7.0 to 9.x", major, minor);
   }

   m->version_major = (unsigned)major;
   m->version_minor = (unsigned)minor;

   return ptx_next(p);
}

/* Read one word of the .target list. */
static bool
ptx_parse_target_word(struct ptx_parser *p)
{
   const struct ptx_token *t = &p->tok;
   struct ptx_target target;
   char *end;
   unsigned long sm;

   if (t->kind != PTX_TOKEN_IDENT)
      return ptx_error(p, t, "expected a target name");

   if (ptx_is_target_flag(t->text)) {
      const char *flag = ralloc_strdup(p->ctx, t->text);

      if (!flag)
         return ptx_oom(p);
      if (!ptx_dyn_add(&p->target_flags, &flag))
         return ptx_oom(p);

      return ptx_next(p);
   }

   if (strncmp(t->text, "sm_", 3) != 0)
      return ptx_error(p, t, "invalid target %s", t->text);

   sm = strtoul(t->text + 3, &end, 10);
   if (end == t->text + 3 || sm > 999)
      return ptx_error(p, t, "invalid target %s", t->text);

   target.name = ralloc_strdup(p->ctx, t->text);
   if (!target.name)
      return ptx_oom(p);
   target.sm = (unsigned)sm;
   target.suffix = 0;
   if (*end == 'a' || *end == 'f') {
      target.suffix = *end;
      end++;
   }
   if (*end != '\0')
      return ptx_error(p, t, "invalid target %s", t->text);

   if (!ptx_dyn_add(&p->targets, &target))
      return ptx_oom(p);

   return ptx_next(p);
}

/* Read the .target list of the module. */
bool
ptx_parse_target(struct ptx_parser *p)
{
   ptx_next(p);

   /* Time: O(n) Space: O(n) */
   for (;;) {
      if (!ptx_parse_target_word(p))
         return false;
      if (ptx_is_punct(p, ",")) {
         if (!ptx_next(p))
            return false;
         continue;
      }
      break;
   }

   return true;
}

/* Read the .address_size of the module. */
bool
ptx_parse_address_size(struct ptx_parser *p, struct ptx_module *m)
{
   const struct ptx_token *t;

   ptx_next(p);
   t = &p->tok;

   if (t->kind != PTX_TOKEN_INT)
      return ptx_error(p, t, "expected an address size");

   if (t->bits != 32 && t->bits != 64)
      return ptx_error(p, t, "invalid address size %" PRIu64, t->bits);

   m->address_size = (unsigned)t->bits;

   return ptx_next(p);
}

/* Skip a .file line: it is parsed and dropped. */
bool
ptx_skip_file(struct ptx_parser *p)
{
   if (!ptx_next(p)) /* the .file */
      return false;
   if (p->tok.kind == PTX_TOKEN_INT && !ptx_next(p))
      return false;
   if (p->tok.kind == PTX_TOKEN_STRING && !ptx_next(p))
      return false;
   if (ptx_is_punct(p, ";") && !ptx_next(p))
      return false;

   return true;
}

/* Skip a .loc line: it is parsed and dropped. */
bool
ptx_skip_loc(struct ptx_parser *p)
{
   struct ptx_token loc = p->tok;
   unsigned numbers = 0;

   if (!ptx_next(p)) /* the .loc */
      return false;
   if (ptx_is_dotword(p, ".file") && !ptx_next(p))
      return false;
   /* Time: O(n) Space: O(1) */
   while (p->tok.kind == PTX_TOKEN_INT) {
      numbers++;
      if (!ptx_next(p))
         return false;
   }
   /* CloudBSD fork: the file, the line and the column are not optional. */
   if (numbers < 3)
      return ptx_error(p, &loc, ".loc needs a file, a line and a column");
   if (ptx_is_punct(p, ";") && !ptx_next(p))
      return false;

   return true;
}

/* Read the numbers of a performance directive. */
static bool
ptx_parse_perf_values(struct ptx_parser *p, unsigned *values, unsigned *count,
                      const char *directive)
{
   /* Time: O(n) Space: O(1) */
   for (;;) {
      if (*count == 3)
         return ptx_error(p, &p->tok, "too many values");
      if (p->tok.kind != PTX_TOKEN_INT)
         return ptx_error(p, &p->tok, "expected a number");
      /* The value must fit in the field it is stored in. */
      if (p->tok.bits == 0 || p->tok.bits > UINT_MAX) {
         return ptx_error(p, &p->tok, "the value of %s is out of range",
                          directive);
      }
      values[(*count)++] = (unsigned)p->tok.bits;
      if (!ptx_next(p))
         return false;

      if (ptx_is_punct(p, ",")) {
         if (!ptx_next(p))
            return false;
         continue;
      }
      break;
   }

   return true;
}

/* The performance directives of a function. */
enum perf_which {
   PERF_MAXNTID,
   PERF_REQNTID,
   PERF_REQNCTAPERCLUSTER,
   PERF_MINNCTAPERSM,
   PERF_MAXNREG,
   PERF_MAXCLUSTERRANK,
   PERF_EXPLICITCLUSTER,
   PERF_PRAGMA,
};

struct perf_directive {
   const char *name;
   enum perf_which which;
};

static const struct perf_directive perf_directives[] = {
   { ".maxntid", PERF_MAXNTID },
   { ".reqntid", PERF_REQNTID },
   { ".reqnctapercluster", PERF_REQNCTAPERCLUSTER },
   { ".minnctapersm", PERF_MINNCTAPERSM },
   { ".maxnreg", PERF_MAXNREG },
   { ".maxclusterrank", PERF_MAXCLUSTERRANK },
   { ".explicitcluster", PERF_EXPLICITCLUSTER },
   { ".pragma", PERF_PRAGMA },
};

#define PERF_N_DIRECTIVES (sizeof(perf_directives) / sizeof(perf_directives[0]))

/* The directive of a name, or NULL when the name is not one. */
static const struct perf_directive *
perf_directive_of(const char *name)
{
   unsigned i;

   for (i = 0; i < PERF_N_DIRECTIVES; i++) {
      if (!strcmp(name, perf_directives[i].name))
         return &perf_directives[i];
   }

   return NULL;
}

/* Is the name one of the performance directives of a function? */
bool
ptx_is_perf_directive(const char *name)
{
   return perf_directive_of(name) != NULL;
}

/* Read the number of a performance directive that holds one. */
static bool
ptx_parse_perf_number(struct ptx_parser *p, unsigned *value,
                      const char *directive)
{
   if (p->tok.kind != PTX_TOKEN_INT)
      return ptx_error(p, &p->tok, "expected a number");
   /* The value must fit in the field it is stored in. */
   if (p->tok.bits == 0 || p->tok.bits > UINT_MAX) {
      return ptx_error(p, &p->tok, "the value of %s is out of range",
                       directive);
   }
   *value = (unsigned)p->tok.bits;

   return ptx_next(p);
}

/*
 * The end of a performance directive: a semicolon always ends it.  Between
 * the parameter list and the body the semicolon may be left out, as clang
 * writes the directives: then another directive, .noreturn or the body's '{'
 * follows.  Inside a body a missing semicolon is an error.
 */
static bool
perf_directive_end(struct ptx_parser *p, bool in_header)
{
   if (ptx_is_punct(p, ";")) {
      const struct ptx_token *nx;

      if (!in_header)
         return ptx_next(p);

      /*
       * In the header a ';' is the directive's when another directive,
       * .noreturn or the body's '{' follows it, and the function's prototype
       * terminator otherwise.  Only the first is consumed here.
       *
       * CloudBSD fork: the grammar is ambiguous here.  A directive and a
       * prototype both end with ';', so ".func f() .maxnreg 4; .pragma "x";"
       * can be one function with two directives or a prototype (with its
       * directive) followed by a directive of the module.  The parser reads
       * it as one function with two directives: the printer writes a
       * function's directives one after the other and then the body or the
       * ';', so its canonical form reads back the same.  A prototype
       * without a directive has no such ambiguity: its ';' ends it, and a
       * directive after it is the module's.
       */
      nx = ptx_peek(p);
      if (nx && nx->kind == PTX_TOKEN_DOTWORD &&
          (ptx_is_perf_directive(nx->text) || !strcmp(nx->text, ".noreturn")))
         return ptx_next(p);
      if (nx && nx->kind == PTX_TOKEN_PUNCT && !strcmp(nx->text, "{"))
         return ptx_next(p);
      return true;
   }

   if (!in_header)
      return ptx_error(p, &p->tok, "expected ';'");

   if (p->tok.kind == PTX_TOKEN_DOTWORD &&
       (ptx_is_perf_directive(p->tok.text) ||
        !strcmp(p->tok.text, ".noreturn")))
      return true;

   if (!ptx_is_punct(p, "{"))
      return ptx_error(p, &p->tok, "expected ';', '{', a performance "
                        "directive or .noreturn");

   return true;
}

/* Read one performance directive, the token being its name. */
static bool
ptx_parse_perf_directive(struct ptx_parser *p, struct ptx_func *f)
{
   const struct perf_directive *d = perf_directive_of(p->tok.text);

   if (!d)
      return ptx_error(p, &p->tok, "%s is not a performance directive",
                       p->tok.text);
   if (!ptx_next(p))
      return false;

   switch (d->which) {
   case PERF_MAXNTID:
      return ptx_parse_perf_values(p, f->maxntid, &f->nmaxntid, d->name);
   case PERF_REQNTID:
      return ptx_parse_perf_values(p, f->reqntid, &f->nreqntid, d->name);
   case PERF_REQNCTAPERCLUSTER:
      return ptx_parse_perf_values(p, f->reqnctapercluster,
                                   &f->nreqnctapercluster, d->name);
   case PERF_MINNCTAPERSM:
      return ptx_parse_perf_number(p, &f->minnctapersm, d->name);
   case PERF_MAXNREG:
      return ptx_parse_perf_number(p, &f->maxnreg, d->name);
   case PERF_MAXCLUSTERRANK:
      return ptx_parse_perf_number(p, &f->maxclusterrank, d->name);
   case PERF_EXPLICITCLUSTER:
      f->explicitcluster = true;
      return true;
   case PERF_PRAGMA:
      if (p->tok.kind != PTX_TOKEN_STRING)
         return ptx_error(p, &p->tok, "expected a string");
      f->pragma = ralloc_strdup(p->ctx, p->tok.text);
      if (!f->pragma)
         return ptx_oom(p);
      return ptx_next(p);
   }

   /* Every name of the table has a case above; a new one without it lands here. */
   return ptx_error(p, &p->tok, "the directive %s has no form", d->name);
}

/*
 * Read the performance directives of a function.  They belong to the
 * function and not to its statement list, wherever they stand: the PTX ISA
 * puts them between the parameter list and the body, and some producers put
 * them inside the body.
 */
bool
ptx_parse_perf_directives(struct ptx_parser *p, struct ptx_func *f,
                          bool in_header)
{
   /* Time: O(n) Space: O(1) */
   while (p->tok.kind == PTX_TOKEN_DOTWORD &&
          ptx_is_perf_directive(p->tok.text)) {
      if (!ptx_parse_perf_directive(p, f))
         return false;

      /*
       * The directives may stand without a semicolon between the parameter
       * list and the body, as clang writes them.  Inside a body they end
       * with one, so a missing semicolon there is an error.
       */
      if (!perf_directive_end(p, in_header))
         return false;
   }

   return true;
}
