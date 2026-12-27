/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */
#define K __attribute__((nvptx_kernel))
#define NI __attribute__((noinline))
struct V { char b[16]; };
struct P { int a; int b; long c; };
NI void setone(int *p) { *p = 1; }
NI void swapi(int *a, int *b) { int t = *a; *a = *b; *b = t; }
NI void fillp(struct P *s, int v) { s->a = v; s->b = v + 1; s->c = v + 2; }
NI int sumarr(const int *p, int n) { int s = 0; for (int i = 0; i < n; i++) s += p[i]; return s; }
K void alias(int *out, int i) { int a[4] = {1,2,3,4}; int *p = a; p[i & 3] = 9; *out = a[0] + p[1]; }
K void arrw(int *out, int i, int v) { int a[8]; for (int k = 0; k < 8; k++) a[k] = k * v; *out = a[i & 7]; }
K void outparam(int *out) { int x = 0; setone(&x); *out = x; }
K void structref(int *out, int v) { struct P s; fillp(&s, v); *out = s.a + s.b + (int)s.c; }
K void swapk(int *out, int x, int y) { swapi(&x, &y); *out = x * 10 + y; }
K void condalias(int *out, int c) { int a = 1, b = 2; int *p = c ? &a : &b; *p = 5; *out = a + b; }
K void sellg(int *out, int *g, int c) { int a = 7; int *p = c ? &a : g; *out = *p; }
K void nul(int *out, int c) { int a = 3; int *p = c ? &a : (int *)0; *out = p ? *p : -1; }
K void loc(int *out, int n) { int a[16]; for (int i = 0; i < 16; i++) a[i] = i + n; int s = 0; for (int i = 0; i < 16; i++) s += a[i]; *out = s; }
K void callk(int *out, int n) { int a[8]; for (int i = 0; i < 8; i++) a[i] = i; *out = sumarr(a, n & 7); }
K void twocalls(int *out, int n) { int a[4] = {1,2,3,4}, b[4] = {5,6,7,8}; *out = sumarr(a, n & 3) + sumarr(b, n & 3); }
K void list(int *out, int n) { struct P s[4]; for (int i = 0; i < 4; i++) fillp(&s[i], i + n); *out = s[n & 3].b; }
K void hash(unsigned *out, unsigned *in, int n) { unsigned h = 5381; for (int i = 0; i < n; i++) h = h * 33 + in[i]; *out = h; }
K void halve(int *out, int n) { int c = 0; while (n > 1) { n >>= 1; c++; } *out = c; }
K void gcdk(int *out, int a, int b) { while (b) { int t = a % b; a = b; b = t; } *out = a; }
K void mcpy(int *out, struct V v, int i) { struct V w = v; *out = w.b[i & 15]; }
K void byvl(int *out, struct V v, char *buf, int c, long o) { const char *p = c ? v.b : buf; *out = p[o]; }
K void byvf(int *out, struct V v, int i) { *out = v.b[i & 15]; }
K void pick2(int *out, int c) { int a = 1, b = 2; int *p = c ? &a : &b; *out = *p; }
