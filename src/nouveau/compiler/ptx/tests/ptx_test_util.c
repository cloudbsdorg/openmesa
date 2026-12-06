/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_test_util.c: the counters of the checks of a test program of libnvptx
 * (CloudBSD fork, Track #2426).  The files of one program count into the same
 * pair; ptx_test_util.h has the rest.
 */

#include "ptx_test_util.h"

unsigned ok_count;
unsigned bad_count;
