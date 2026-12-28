/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */
typedef unsigned long uintptr_t;
#define K __attribute__((nvptx_kernel))
struct P { int v[4]; };
/* the same with the address of a by-value parameter (constant buffer 0) */
K void rebasep(int *out, const int *in, struct P s, int i)
{
	uintptr_t d = (uintptr_t)&s - (uintptr_t)in;
	const int *p = (const int *)((uintptr_t)&s - d);
	out[i] = p[i & 3];
}
