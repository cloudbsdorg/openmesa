/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * targets.h: nvptx-compile (CloudBSD fork): what the device must have for a
 * module: the PTX target, and the instructions it has an encoding for.
 */

#ifndef NVPTX_TARGETS_H
#define NVPTX_TARGETS_H

#include <stdbool.h>
#include <stddef.h>

#include "ptx.h"

/*
 * The module and the libdevice target an architecture the device runs, and
 * the module uses no instruction the device has no encoding for.  False, with
 * the reason in why.
 */
bool
nvptx_targets_run(void *ctx, const struct ptx_module *m,
                  const struct ptx_module *lib, unsigned sm, char *why,
                  size_t n);

/*
 * Link the libdevice into the module and ask the device again for the forms
 * of the module.  False, with the reason in why.
 */
bool
nvptx_link_for_device(void *ctx, struct ptx_module *m,
                      const struct ptx_module *lib, unsigned sm, char *why,
                      size_t n);

#endif
