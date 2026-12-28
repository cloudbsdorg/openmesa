/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/parse_names.c: the parser of libnvptx, the PTX front end of native CUDA:
 * the names of the types, the state spaces, the special registers and the linkages.
 */

#include "ptx_parse_private.h"

/* The types, in the order of enum ptx_type.  The last entry ends the table. */
static const struct {
   const char *name;
   unsigned bits;
} ptx_types[] = {
   { "none", 0 },      { "pred", 1 },      { "b8", 8 },
   { "b16", 16 },      { "b32", 32 },      { "b64", 64 },
   { "b128", 128 },    { "u8", 8 },        { "u16", 16 },
   { "u32", 32 },      { "u64", 64 },      { "s8", 8 },
   { "s16", 16 },      { "s32", 32 },      { "s64", 64 },
   { "f16", 16 },      { "f16x2", 32 },    { "bf16", 16 },
   { "bf16x2", 32 },   { "f32", 32 },      { "f64", 64 },
   { NULL, 0 },
};

_Static_assert(sizeof(ptx_types) / sizeof(ptx_types[0]) == PTX_TYPE_F64 + 2,
               "the type table must match enum ptx_type");

const char *
ptx_type_name(enum ptx_type type)
{
   if ((unsigned)type >= PTX_TYPE_F64 + 1)
      return "none";

   return ptx_types[type].name;
}

unsigned
ptx_type_bits(enum ptx_type type)
{
   if ((unsigned)type >= PTX_TYPE_F64 + 1)
      return 0;

   return ptx_types[type].bits;
}

/* The special registers of the PTX ISA. */
static const char *const ptx_sregs[] = {
   "clock",     "clock64",  "cluster_ctaid", "cluster_ctarank", "cluster_nctaid",
   "cluster_nctarank", "clusterid", "ctaid", "globaltimer", "globaltimer_hi",
   "globaltimer_lo", "gridid", "is_explicit_cluster", "laneid", "lanemask_eq",
   "lanemask_lt", "maxnreg", "maxntid", "nclusterid", "nctaid", "nsmid",
   "ntid",      "nwarpid",  "pm",         "smid",        "tid",
   "warpid",    "warpsz",
};

#define PTX_N_SREGS (sizeof(ptx_sregs) / sizeof(ptx_sregs[0]))

/* The state space of a declaration. */
bool
ptx_space_from_name(const char *name, enum ptx_space *out)
{
   if (!strcmp(name, ".reg")) {
      *out = PTX_SPACE_REG;
      return true;
   }
   if (!strcmp(name, ".sreg")) {
      *out = PTX_SPACE_SREG;
      return true;
   }
   if (!strcmp(name, ".param")) {
      *out = PTX_SPACE_PARAM;
      return true;
   }
   if (!strcmp(name, ".local")) {
      *out = PTX_SPACE_LOCAL;
      return true;
   }
   if (!strcmp(name, ".shared")) {
      *out = PTX_SPACE_SHARED;
      return true;
   }
   if (!strcmp(name, ".global")) {
      *out = PTX_SPACE_GLOBAL;
      return true;
   }
   if (!strcmp(name, ".const")) {
      *out = PTX_SPACE_CONST;
      return true;
   }

   return false;
}

/* The name of a state space, without the leading dot ("reg"). */
const char *
ptx_space_name(enum ptx_space space)
{
   switch (space) {
   case PTX_SPACE_REG:
      return "reg";
   case PTX_SPACE_SREG:
      return "sreg";
   case PTX_SPACE_PARAM:
      return "param";
   case PTX_SPACE_LOCAL:
      return "local";
   case PTX_SPACE_SHARED:
      return "shared";
   case PTX_SPACE_GLOBAL:
      return "global";
   case PTX_SPACE_CONST:
      return "const";
   }

   return "reg";
}

/* The type of a declaration, from its name. */
bool
ptx_type_from_name(const char *name, enum ptx_type *out)
{
   unsigned i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < PTX_TYPE_F64 + 1; i++) {
      if (!strcmp(ptx_types[i].name, name + 1)) {
         *out = (enum ptx_type)i;
         return true;
      }
   }

   return false;
}

/* Is the name one of the special registers? */
bool
ptx_is_sreg(const char *name)
{
   unsigned i;

   if (name[0] != '%')
      return false;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < PTX_N_SREGS; i++) {
      size_t len = strlen(ptx_sregs[i]);

      if (strncmp(name + 1, ptx_sregs[i], len) != 0)
         continue;
      if (name[1 + len] == '\0')
         return true;
      if (name[1 + len] == '.' &&
          (name[2 + len] == 'x' || name[2 + len] == 'y' ||
           name[2 + len] == 'z' || name[2 + len] == 'w') &&
          name[3 + len] == '\0')
         return true;
   }

   return false;
}

/* Keep the name of a register that has no '%': r<4> is r0, r1, r2 and r3. */
bool
ptx_note_reg(struct ptx_parser *p, const struct ptx_decl *d)
{
   unsigned count = d->param_count ? d->param_count : 1;

   if (d->space != PTX_SPACE_REG || !d->name || d->name[0] == '%')
      return true;
   for (unsigned i = 0; i < count; i++) {
      const char *name = d->param_count ? ralloc_asprintf(p->ctx, "%s%u", d->name, i) : d->name;

      if (!name || !ptx_dyn_add(&p->regs, &name))
         return ptx_oom(p);
   }
   return true;
}

bool
ptx_is_declared_reg(const struct ptx_parser *p, const char *name)
{
   const char *const *regs = p->regs.data;

   /* the newest declaration first: a scope may hide the name of an outer one */
   for (unsigned i = p->regs.n; i-- > 0;) {
      if (!strcmp(regs[i], name))
         return true;
   }
   return false;
}

/* Is the name one of the words that may follow .target? */
bool
ptx_is_target_flag(const char *name)
{
   return !strcmp(name, "texmode_independent") || !strcmp(name, "debug") ||
          !strcmp(name, "map_f64_to_f32");
}

/* The linkage of a function. */
bool
ptx_linkage_from_name(const char *name, enum ptx_linkage *out)
{
   if (!strcmp(name, ".visible")) {
      *out = PTX_LINKAGE_VISIBLE;
      return true;
   }
   if (!strcmp(name, ".extern")) {
      *out = PTX_LINKAGE_EXTERN;
      return true;
   }
   if (!strcmp(name, ".weak")) {
      *out = PTX_LINKAGE_WEAK;
      return true;
   }

   return false;
}
