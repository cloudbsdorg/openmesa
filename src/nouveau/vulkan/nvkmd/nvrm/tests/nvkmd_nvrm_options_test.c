/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * The queue families of the copy engine in the nvrm backend.  NVK makes one
 * family for graphics and compute and, when the device has a copy engine
 * (a copy class) and the backend says so, a second one for transfers
 * (nvk_physical_device.c: has_transfer_queue).  NVK_NVRM_NO_TRANSFER_QUEUE=1
 * hides the second one, for the diagnosis of a fault of one queue against the
 * other: a program then runs on the one compute queue.  A value that is not
 * a yes is not taken for one.
 *
 * The test sets the variable and asks the decision (nvkmd_nvrm_options.h):
 * the number of families is the one of nvk_physical_device.c, a function of
 * that decision.  A test of the same on the whole driver needs the driver
 * built with a fake libnvrm.
 */

#include "../nvkmd_nvrm_options.h"

#include <stdio.h>
#include <stdlib.h>

#define COPY_CLASS 0xc7b5u
#define NO_COPY_CLASS 0u
#define GRAPHICS_COMPUTE_FAMILY 1u

/* The families nvk_physical_device.c makes from the decision (video aside). */
static unsigned
queue_families(uint32_t cls_copy)
{
   return GRAPHICS_COMPUTE_FAMILY + (nvkmd_nvrm_has_transfer_queue(cls_copy) ? 1u : 0u);
}

struct row {
   const char *value; /* NULL: the variable is not set */
   uint32_t cls_copy;
   unsigned families;
};

static const struct row rows[] = {
   { NULL, COPY_CLASS, 2 },       /* the default: the copy engine has its family */
   { "1", COPY_CLASS, 1 },        /* hidden */
   { "true", COPY_CLASS, 1 },
   { "yes", COPY_CLASS, 1 },
   { "0", COPY_CLASS, 2 },        /* an explicit no changes nothing */
   { "false", COPY_CLASS, 2 },
   { "", COPY_CLASS, 2 },         /* unknown values are not a yes */
   { "maybe", COPY_CLASS, 2 },
   { "2", COPY_CLASS, 2 },
   { "11", COPY_CLASS, 2 },
   { "enable", COPY_CLASS, 2 },
   { NULL, NO_COPY_CLASS, 1 },    /* no copy engine: one family whatever the variable says */
   { "1", NO_COPY_CLASS, 1 },
   { "0", NO_COPY_CLASS, 1 },
};

int
main(void)
{
   int failed = 0;

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      unsigned got;

      if (rows[i].value)
         setenv(NVKMD_NVRM_NO_TRANSFER_QUEUE_OPTION, rows[i].value, 1);
      else
         unsetenv(NVKMD_NVRM_NO_TRANSFER_QUEUE_OPTION);
      got = queue_families(rows[i].cls_copy);
      if (got != rows[i].families) {
         printf("not ok - %s=%s with copy class %#x: %u families, want %u\n",
                NVKMD_NVRM_NO_TRANSFER_QUEUE_OPTION, rows[i].value ? rows[i].value : "(unset)",
                rows[i].cls_copy, got, rows[i].families);
         failed++;
      } else {
         printf("ok - %s=%s with copy class %#x: %u families\n", NVKMD_NVRM_NO_TRANSFER_QUEUE_OPTION,
                rows[i].value ? rows[i].value : "(unset)", rows[i].cls_copy, got);
      }
   }
   return failed != 0;
}
