/* Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * A helper that takes a pointer to a shared, local or by-value object: ordinary C, and it
 * has to read the memory the pointer points into (tests/nvptx_spaces_test.py).
 */
typedef unsigned long uintptr_t;
#define K __attribute__((nvptx_kernel)) void
#define NI __attribute__((noinline))
__attribute__((address_space(3))) static float sh[256];
struct P{float*out;const float*in;int n;};
NI float red(float*s,int n){float a=0;for(int j=0;j<n;j++)a+=s[j];return a;} K k(float*out,const float*in,int n,int i){sh[i&255]=in[i];out[i]=red((float*)sh,n);}
