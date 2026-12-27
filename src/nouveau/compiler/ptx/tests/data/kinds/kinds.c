/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */
#define G __attribute__((address_space(1)))
#define K __attribute__((nvptx_kernel))
#define NI __attribute__((noinline))
static const G int A[8] = {1,2,3,4,5,6,7,8}; static const G int B[8] = {9,8,7,6,5,4,3,2};
static const G char CA[16] = {1,2,3,4,5,6,7,8,9}; static const G char CB[16] = {9,8,7,6,5,4,3,2,1};
struct S { const char *p; };
struct V { char b[16]; };
K void gsel(int *out, int c, int i) { const int *t = c ? (const int *)A : (const int *)B; *out = t[i & 7]; }
K void gselb(int *out, int c, int i) { const int *t; if (c) t = (const int *)A; else t = (const int *)B; *out = t[i & 7]; }
K void csel(int *out, int c, long i) { const G char *t = c ? CA : CB; *out = t[i]; }
K void cselb(int *out, int c, long i) { const char *t = c ? (const char *)CA : (const char *)CB; *out = t[i]; }
K void cone(int *out, long i) { *out = CA[i]; }
K void lut(int *out, int i) { const int *t = (const int *)A; *out = t[i & 7]; }
K void lutsum(int *out, int *in, int n) { const int *t = (const int *)A; int s = 0; for (int i = 0; i < n; i++) s += t[in[i] & 7]; *out = s; }
K void tabbuf(int *out, char *buf, int c, int i) { const char *t = c ? (const char *)CA : buf; *out = t[i]; }
K void tabbufc(int *out, char *buf, int c, long i) { const char *t = c ? (const char *)CA : buf; *out = t[i]; }
NI void pick(const char **pp, int c) { *pp = c ? (const char *)CA : (const char *)CB; }
K void picked(int *out, int c, long i) { const char *t = 0; pick(&t, c); *out = t[i]; }
NI void maybe(const char **pp, int c) { if (c) *pp = (const char *)CA; }
K void maybek(int *out, char *buf, int c, long i) { const char *t = buf; maybe(&t, c); *out = t[i]; }
NI void one(const char **pp) { *pp = (const char *)CA; }
K void onek(int *out, char *buf, long i) { const char *t = buf; one(&t); *out = t[i]; }
NI void fill(struct S *s, int c) { s->p = c ? (const char *)CA : (const char *)CB; }
K void inst(int *out, int c, long i) { struct S s; fill(&s, c); *out = s.p[i]; }
K void byvl(int *out, struct V v, char *buf, int c, long o) { const char *p = c ? v.b : buf; *out = p[o]; }
K void byvf(int *out, struct V v, int i) { *out = v.b[i & 15]; }
K void tabsum(int *out, int n) { int s = 0; for (int i = 0; i < n; i++) s += A[i & 7] + B[i & 7]; *out = s; }
