/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * targets.c: nvptx-compile (CloudBSD fork): the checks of the PTX target
 * and of the instructions against the device.
 */

#include "targets.h"
#include "ptx_nir.h"

#include <stdio.h>
#include <string.h>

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
bool
nvptx_link_for_device(void *ctx, struct ptx_module *m, const struct ptx_module *lib,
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
bool
nvptx_targets_run(void *ctx, const struct ptx_module *m, const struct ptx_module *lib,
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
