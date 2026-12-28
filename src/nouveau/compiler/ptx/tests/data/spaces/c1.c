/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * Kernels that keep pointers in the frame (c1) and 64-bit parameters changed in loops (g):
 * each has to read the memory its pointer points into, or be refused (tests/nvptx_spaces_test.py).
 */
#define S __attribute__((address_space(3)))
#define K __attribute__((nvptx_kernel))
#define NI __attribute__((noinline))
S int sh[32];
K void alias(int *g, int *out) { int *q = (int *)g; int **pp = &q; *pp = (int *)sh; *out = *q; }
NI void setp_(int **pp) { *pp = (int *)sh; }
K void outparam(int *g, int *out) { int *q = (int *)g; setp_(&q); *out = *q; }
K void condalias(int *g, int *out, int c) { int *q = (int *)g; int **pp = &q; if (c) *pp = (int *)sh; *out = *q; }
struct st { int *p; long n; };
NI void setst(struct st *s) { s->p = (int *)sh; s->n = 3; }
K void structref(int *g, int *out) { struct st s; s.p = (int *)g; s.n = 1; setst(&s); *out = s.p[s.n]; }
K void arrw(int *g, int *out, int i) { int *q[2]; q[0] = (int *)g; q[1] = (int *)g; q[i & 1] = (int *)sh; *out = *q[1]; }
NI void swp(int **a, int **b) { int *t = *a; *a = *b; *b = t; }
K void swapk(int *g, int *out) { int *a = (int *)g, *b = (int *)sh; swp(&a, &b); *out = *a; }
K void loopk(int *g, int *out, int n) { int *q = (int *)g; int s = 0; for (int i = 0; i < n; i++) { s += q[i]; q = (int *)sh; } *out = s; }
NI int *pick(int *a, int *b, int c) { if (c) return a; return b; }
K void callk(int *g, int *out, int c) { *out = *pick((int *)sh, (int *)g, c); }
K void loc(int *g, int *out, int c) { int l[4]; l[c & 3] = c; int *q = c ? l : (int *)g; *out = *q; }
K void nul(int *g, int *out, int c) { int *volatile q = (int *)sh; *out = q ? 1 : 2; }
