/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * Kernels that keep pointers in the frame (c1) and 64-bit parameters changed in loops (g):
 * each has to read the memory its pointer points into, or be refused (tests/nvptx_spaces_test.py).
 */
#define K __attribute__((nvptx_kernel))
K void halve(int *g, int *out, unsigned long n) { int s = 0; do { s += g[n]; n >>= 1; } while (n); *out = s; }
K void gcdk(long *out, unsigned long a, unsigned long b) { while (b) { unsigned long t = a % b; a = b; b = t; } *out = a; }
K void count(int *g, int *out, long n) { int s = 0; for (long i = n; i > 0; i = i / 2 - 1) s += g[i]; *out = s; }
K void hash(unsigned long *out, unsigned long x, int n) { for (int i = 0; i < n; i++) x = x * 31 + 7; *out = x; }
K void list(long **g, long *out) { long *p = (long *)g; long s = 0; while (p) { s++; p = *(long **)p; } *out = s; }
