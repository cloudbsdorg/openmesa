/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: the options read from the environment.
 */
#ifndef NVKMD_NVRM_OPTIONS_H
#define NVKMD_NVRM_OPTIONS_H

#include "util/u_debug.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * NVK_NVRM_NO_TRANSFER_QUEUE=1 hides the queue family of the copy engine, so
 * that every copy goes through the graphics and compute queue: a diagnostic,
 * to tell a fault of one queue from a fault of the other.  Read with Mesa's
 * own helper: 1, y, yes, t and true are yes, 0, n, no, f and false are no, and
 * any other value is the default (which is no).  The option and the idea are
 * the work of the author of the patch.
 */
#define NVKMD_NVRM_NO_TRANSFER_QUEUE_OPTION "NVK_NVRM_NO_TRANSFER_QUEUE"
#define NVKMD_NVRM_NO_TRANSFER_QUEUE_DEFAULT false

/* Does the device have a queue family of the copy engine: it has a copy class and the option does not hide it. */
static inline bool
nvkmd_nvrm_has_transfer_queue(uint32_t cls_copy)
{
   return cls_copy != 0 &&
          !debug_get_bool_option(NVKMD_NVRM_NO_TRANSFER_QUEUE_OPTION,
                                 NVKMD_NVRM_NO_TRANSFER_QUEUE_DEFAULT);
}

#endif
