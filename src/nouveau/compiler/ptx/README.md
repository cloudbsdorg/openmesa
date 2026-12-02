# libnvptx: the PTX front end of native CUDA

CloudBSD fork of Mesa (Track #2426).  This directory is ours; nothing here
comes from upstream Mesa.

## What it is

`libnvptx` reads a PTX module into a syntax tree.  It is the first part of
our native CUDA pipeline.

The NIR and the NAK side are later slices of #2426.  Slice 1 is the
parser: it reads a module, reports the first error with its line and
column, and prints the tree back as canonical PTX text.  Slice 2, this one,
is the NIR builder: it turns the tree into NIR.

```
CUDA C --clang 23--> PTX text --libnvptx--> syntax tree --> NIR --> NAK
                                    slice 1        slice 2
```

## What slice 1 covers

- the module header: `.version`, `.target` (with its flags), `.address_size`;
- the module scope declarations and the functions (`.entry`, `.func`, the
  `.visible`, `.extern` and `.weak` linkage, the parameter and the return
  parameter lists, the `.maxntid`, `.reqntid`, `.minnctapersm`, `.maxnreg`
  and `.pragma` directives);
- the arrays: an array has a size ("name[1024]") or none at all ("name[]"),
  whose size is set at launch or at link time.  The second form is the
  dynamic shared memory of CUDA, which clang writes as
  ".extern .shared .align 16 .b8 smem[];";
- the bodies: the declarations, the labels, the nested scopes (kept in the
  tree, because a declaration of PTX lives in the scope it was made in) and
  the instructions with their guard, their modifiers and their operands;
- the operand forms: registers, special registers, symbols, integers in four
  bases, the float literals, the addresses, the vectors and the sink;
- the errors: an unknown directive, an unsupported version, a missing `;`, an
  initializer and the rest, each with the line and the column.

The literals follow the PTX ISA: an integer literal is signed unless its
magnitude does not fit in `.s64` or it carries the `U` suffix, and a decimal
float literal takes no suffix and is always 64 bits wide (the ISA, section
4.5).  A string keeps the spelling it had in the source, so that a pragma
with an escape in it is written back with the same escape.

A modifier that carries a scope keeps it whole: `ld.global.L1::no_allocate`,
`cp.async.bulk.shared::cluster` and `mma.sync.aligned.kind::mxf4` are read
as one word each, and the modifier is stored as `L1::no_allocate`.  The scope
that follows a `::` is an identifier: it starts with a letter or an
underscore, and it may hold digits after that, so `L1::123` is a number and
not a modifier and is refused.  A `::` that follows no identifier of the word
names no scope and is refused too.

A module names its version and its target: a module without `.version` or
without `.target` is refused with a named error.

The tree of a module has a size, and every limit says what it counts:

- `PTX_MAX_STMTS_PER_FUNC` (65536) counts the statements of **one function**:
  the count starts again at every function, so a module of many functions may
  hold more statements than that in all;
- `PTX_MAX_OPERANDS_PER_MODULE` (1048576) counts the instruction operands of
  **the whole module**: that count never starts again;
- `PTX_MAX_MODULE_NODES` (524288) counts the nodes of the tree of **the whole
  module**: a function, a module declaration, a parameter of a function, a
  statement (an instruction, a declaration or a label) and a nested scope.  The
  count is made before the node is allocated, so that a module whose tree
  would grow without bound is refused before the memory is taken;
- `PTX_MAX_SCOPE_DEPTH` (64) is the depth of the nesting of the scopes of a
  body.  The parser reads a nested scope with a recursive call, so that depth
  is the depth of the C stack that the parse uses.

A module that holds more than a limit is refused with a named error: "the
function holds more than 65536 statements", "the module holds more than
1048576 operands", "the module holds more than 524288 nodes" and "the scopes
are nested more than 64 deep".  The limits are above what the PTX of a
compiler holds, so that no real module is refused.

## What slice 1 does not cover

- initializers (`.shared .b8 buf[4] = {0}` is refused on purpose);
- NAK: a later slice of #2426.

## What slice 2 covers

The builder turns the tree of a module into NIR.  The model:

- PTX has one flat address space: an address is a 64-bit integer.  NIR has
  none: a pointer names a memory space.  The builder therefore gives every
  state space of the module one NIR variable, a byte-addressed array, and an
  address is a byte offset into the variable of its space.  The offset keeps
  all 64 bits.  The spaces are the parameter space (the arguments of the
  kernels and the parameters of the functions), the global space, the shared
  space and the local space;
- the parameters and the objects a function declares belong to that
  function: its parameters start at offset zero of the parameter space and
  another function may use the same names.  Each space is as large as the
  largest function needs, because a launch runs one kernel;
- the registers of a function are NIR variables of the mode
  `nir_var_function_temp`.  They hold the value of the register until the
  next instruction writes to it;
- the instructions: `mov`, `add`, `sub`, `mul`, `mad`, `fma`, `div`, `rem`, `setp`,
  `cvt`, `cvta`, `ld`, `st`, `bra` and `ret`.  A widening operation
  (`add.wide.s32` and the rest) takes 32-bit operands and writes 64 bits.
  The result of an operation has the width of the register it goes into.
  `mul.hi` and `mad.hi` keep the high half of the product, `div` and `rem`
  of integers truncate toward zero, and a float has no `rem`;
- `fma` takes `.f32` and `.f64` and, as the ISA says, needs a rounding mode:
  `.rn` builds one fused `ffma`, marked exact so that no pass splits it into
  a multiply and an add.  `.rz`, `.rm` and `.rp` are refused (NIR has no
  rounding mode on one operation), `fma` without a mode is refused, and so
  are the integer, `f16`, `f16x2` and `bf16` forms (the builder has no
  half-float type).  On `f32`, `.ftz` flushes the denormals of the operands
  and of the result and `.sat` saturates the result.  `mad.rn.f32` and
  `mad.rn.f64` are fused in the same way; `mad` of floats without a mode
  and `mad.f16` forms stay as before (no `f16` forms);
- a guard (`@%p1`, `@!%p1`) is honoured on every instruction: the
  instruction runs in a block that is entered only when the predicate says
  so;
- the special registers `%tid`, `%ctaid`, `%ntid` and `%nctaid` with the
  components x, y and z (`%tid.w` is the zero the ISA gives it);
- the work group of the shader follows the PTX ISA: `.reqntid` is the exact
  size and makes it fixed; `.maxntid` is only an upper bound, so the size
  stays variable and the bound is kept in `info.cs.workgroup_size_hint`.  A
  kernel that names both must not ask for more than the bound.  The kernels
  of a module must agree, or none of them names a size.  A component outside
  1 to 65535 is refused, with the line and the name of the kernel;
- the name of an object is unique within its scope; blocks side by side may
  declare the same name, and an inner block may shadow an outer one;
- the errors: an instruction that is not supported yet, a register that is
  not declared, a state space that is not named, an address that is not an
  address, a comparison that is not supported or does not exist, a modifier
  the builder cannot honour (`.sat` outside `fma` and `mad` of `f32`, a rounding mode other than the default
  round to nearest, `.cc`), a wrong operand count, a duplicate label or
  object, a special register or component that does not exist, a state
  space that is too large (with the limit), each with the line of the
  instruction.

## What slice 2 does not cover yet

- the vector types, the warp-level instructions other than `shfl.sync`, and
  the rest of the ISA: each is refused with a message that names it.
- refused on purpose, with the reason in the message: `bar.arrive` and
  `bar.red` (NAK has one barrier that arrives and waits together), a barrier
  number other than 0, a thread count of `bar.sync` that is not the
  `.reqntid` size, `bar.warp.sync`, a fence or an acquire/release atomic at
  `.sys` scope (NIR has no system scope), calls through a register, calls of
  a function with no body, and recursion.

## Slice 4: barriers, calls, atomics, division, dynamic shared memory

- `bar.sync` and `barrier.sync` (barrier 0) are a NIR workgroup barrier that
  orders shared and global memory; `membar.{cta,gl}` and
  `fence.{sc,acq_rel}.{cta,gpu}` are NIR memory barriers of that scope.
- `atom` and `red` (global and shared; add, min, max, and, or, xor, exch, cas;
  32 and 64 bits; `add.f32`) become NIR atomics; `.acquire`, `.release` and
  `.acq_rel` add a fence after, before or around.  `shfl.sync.{up,down,bfly,idx}.b32`
  follows the ISA (clamp, segment mask, out-of-range lanes keep their value);
  the member mask is assumed to name the running threads.  `and`, `or`,
  `xor`, `not`, `shl` and `shr` follow the ISA, including counts of the width
  or more.
- `.func` calls are inlined where they stand.  The `.param` objects of the
  call live in local memory; the parameters of the function are those
  objects.  A function nothing calls takes no room, and the shared and local
  objects of a called function sit beside the kernel's.  Recursion is
  refused before the build, with the names.
- `div.rn.f32` is IEEE division, correctly rounded for every input
  (`ptx_nir_div.c`, from fused multiply-adds, branch free; `.ftz` flushes
  denormals).  `div.approx.f32` and `div.full.f32` use the reciprocal as the
  ISA allows; `div.f32` with no form is refused.  The test checks the result
  against the division of the host for every class of input and for a
  reciprocal that is exact and off by up to three ulps.
- dynamic shared memory: `.extern .shared` arrays all start at the end of the
  static shared memory, which the compiler pads to their alignment; the launch
  adds its dynamic bytes to `shared_bytes`.  `--json` reports
  `dynamic_shared` (`used`, `offset`, `align`).
- `ptx_launch.h` is the one exported header: the layout of constant buffer 0
  and `ptx_param_layout`, the one function that lays the `.param` list out
  (the builder and `nvptx-compile` both use it).

## Slice 3: NAK and `nvptx-compile`

`ptx_nir_lower` (`ptx_nir_lower.c`) takes the NIR of the builder, built for
one kernel (`ptx_to_nir_ex` with `ptx_nir_params.entry`), to what NAK reads:

- the memory: `.global` is an access with the 64-bit address, `.shared` and
  `.local` take the 32-bit offset (shared and scratch), and `.param` is a read
  of constant buffer 0 (below);
- the control flow: `nir_lower_goto_ifs` makes the `bra` graph into ifs and
  loops, `nir_lower_returns` takes the returns of the middle out;
- the registers: `nir_lower_vars_to_ssa` makes them SSA values with phis;
- `%nctaid` and `%ntid` come from constant buffer 0 (`%ntid` is a constant
  for a kernel with `.reqntid`).

The constant buffer 0 of a launch holds `%nctaid` at 0x00, `%ntid` at 0x0c
and the parameters of the kernel, laid out as its `.param` list says, at 0x20
(at most 32764 bytes of them).  The launch (libnvrm) fills it.

`nvptx-compile --sm N` is the helper libcuda starts: PTX on standard input,
the answer of `lib/libcuda/cuda_compiler.c` (`NVPTXIMG 1`) on standard
output, a refusal as exit status 1 with the diagnostic on standard error.
`--json` describes the kernels instead (`nvptx-compile.schema.json`).  See
`nvptx-compile.1`.  It refuses: bad PTX, an instruction or a form that is not
supported yet, a `.target` newer than the SM, an SM it does not know,
parameters over 32764 bytes, a block over 1024 threads, shared memory over
65535 bytes and a kernel name over 255 bytes.

NAK knows SM 12.0 (Blackwell, the RTX 5060 Ti): the encoder, the latencies
and the legalization all have it, so nothing is missing for 120.  The code
has not run on a device yet.  A block whose size is set at launch is compiled
for `.maxntid`, or 1024 threads, so the register limit lets every legal launch
run.

## The API

```c
struct ptx_module *ptx_parse(void *mem_ctx, const char *text, size_t len,
                              struct ptx_diag *diag);
void ptx_print(FILE *f, const struct ptx_module *m);
struct nir_shader *ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
                              struct ptx_diag *diag);
```

`ptx_parse` returns NULL and fills `diag` on the first error, and clears
`diag` when the module is good; `diag` may be NULL.  Everything it allocates
is `ralloc`ed under `mem_ctx`.  `ptx_print` writes canonical PTX text that
`ptx_parse` reads back into an equal module.  `ptx_to_nir` returns the NIR of
the module and fills `diag` the same way; the NIR of a module is not SSA yet,
so the caller keeps the types of GLSL alive (`glsl_type_singleton_init_or_ref`)
while it holds it.

## The test

```
meson test -C cloudbsd-build/mesa --suite nvptx --print-errorlogs
```

`nvptx_compile` runs the helper on the corpus, reads the answer the way
libcuda does, compares the golden answer for vector_add
(`tests/data/golden/vector_add.sm120.nvptximg`; written when
`NVPTX_COMPILE_TEST_UPDATE=1`) and drives every refusal.

The test programs are `tests/ptx_parse_test.c`, `tests/ptx_nir_test.c`,
`tests/ptx_features_test.c` (barriers, atomics, shuffles, shifts, calls,
dynamic shared memory, division) and `tests/ptx_layout_test.c`;
their data is the PTX that our own clang 23 produced, in `tests/data/`.

The NIR test builds the kernels of the corpus, checks that the NIR is valid
and compares it with the reference file that goes with the kernel, in
`tests/data/golden/`.  The reference files are written when the environment
holds `PTX_NIR_TEST_UPDATE=1`; without it, a kernel whose reference file is
missing or different fails the test.

The two programs share what they have in common, the counts of the checks,
the reading of the files and the parsing of a file: that is
`tests/ptx_test_util.h`.
