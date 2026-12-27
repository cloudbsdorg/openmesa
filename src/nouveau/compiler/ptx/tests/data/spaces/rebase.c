/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */
typedef unsigned long uintptr_t;
#define K __attribute__((nvptx_kernel))
static const int A[4] = {1, 2, 3, 4};
/* p equals in, a global pointer: a table address minus a pointer, taken away again */
K void rebase(int *out, const int *in, int i)
{
	uintptr_t d = (uintptr_t)A - (uintptr_t)in;
	const int *p = (const int *)((uintptr_t)A - d);
	out[i] = p[i & 3];
}
